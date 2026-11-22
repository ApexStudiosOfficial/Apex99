/*
 * apexport.cpp - SDL2, SDL_mixer and the C library for Space Cadet Pinball on
 * ApexOS. Everything here runs on the desktop thread and reaches the kernel
 * only through the Scp* bridge in apexwin/pinball.c.
 */
#include "../pch.h"
#include "../options.h"
#include "../winmain.h"
#include <cstdarg>

extern "C" {
	void* ScpAlloc(unsigned n);
	void ScpFree(void* p);
	int  ScpReadFile(const char* path, void** data, unsigned* size);     /* 0 = ok; free with ScpFree */
	int  ScpWriteFile(const char* path, const void* data, unsigned size);
	int  ScpFileExists(const char* path);
	unsigned long long ScpMicroseconds(void);
	void ScpPlayWave(const void* wav, unsigned size, unsigned volume);   /* volume 0..256 */
	void ScpMusicStart(const void* wav, unsigned size, unsigned volume);
	void ScpMusicStop(void);
	int  ScpMusicActive(void);
	void ScpMusicVolume(unsigned volume);
	void ScpLog(const char* text);
	void ScpFatal(const char* text);
	void ScpSettingsPath(char* out, int size);
	/* apexmidi.cpp */
	void* ApexMidiOpen(const unsigned char* midi, unsigned size, void** wav, unsigned* wavSize);
	int  ApexMidiRenderUntil(void* state, unsigned frame);
	void ApexMidiClose(void* state);
}

std::string ApexPort_DataFolder;

/* ================================================================ libc */
extern "C" {
int errno_value;
int* __errno_location(void) { return &errno_value; }

void __assert_fail(const char* expr, const char* file, unsigned line, const char* func)
{
	char b[300];
	snprintf(b, sizeof b, "assertion failed: %s (%s:%u)", expr, file, line);
	ScpFatal(b);
	for (;;) {}
}

int abs(int x) { return x < 0 ? -x : x; }
int tolower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
int toupper(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
static unsigned RandState = 12345;
int rand(void) { RandState = RandState * 1103515245u + 12345u; return (RandState >> 16) & 0x7FFF; }
void srand(unsigned s) { RandState = s; }

long strtol(const char* s, char** end, int base)
{
	while (*s == ' ' || *s == '\t' || *s == '\n') s++;
	bool neg = false;
	if (*s == '-' || *s == '+') neg = *s++ == '-';
	if ((base == 0 || base == 16) && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { s += 2; base = 16; }
	if (!base) base = 10;
	long v = 0;
	for (;; s++) {
		int d = *s >= '0' && *s <= '9' ? *s - '0' : *s >= 'a' && *s <= 'z' ? *s - 'a' + 10 : *s >= 'A' && *s <= 'Z' ? *s - 'A' + 10 : 99;
		if (d >= base) break;
		v = v * base + d;
	}
	if (end) *end = const_cast<char*>(s);
	return neg ? -v : v;
}
unsigned long strtoul(const char* s, char** end, int base) { return (unsigned long)strtol(s, end, base); }

double strtod(const char* s, char** end)
{
	const char* p = s;
	while (*p == ' ' || *p == '\t') p++;
	bool neg = false;
	if (*p == '-' || *p == '+') neg = *p++ == '-';
	double v = 0;
	bool any = false;
	while (*p >= '0' && *p <= '9') { v = v * 10 + (*p++ - '0'); any = true; }
	if (*p == '.') {
		p++;
		double f = 0.1;
		while (*p >= '0' && *p <= '9') { v += (*p++ - '0') * f; f *= 0.1; any = true; }
	}
	if (any && (*p == 'e' || *p == 'E')) {
		char* e;
		long x = strtol(p + 1, &e, 10);
		if (e != p + 1) {
			p = e;
			for (; x > 0; x--) v *= 10;
			for (; x < 0; x++) v /= 10;
		}
	}
	if (end) *end = const_cast<char*>(any ? p : s);
	return neg ? -v : v;
}
int atoi(const char* s) { return (int)strtol(s, nullptr, 10); }
float strtof(const char* s, char** end) { return (float)strtod(s, end); }

/* ---------------------------------------------------------------- printf */
static void Out(char* b, size_t n, size_t& pos, char c) { if (pos + 1 < n) b[pos] = c; pos++; }

int vsnprintf(char* buf, size_t n, const char* f, va_list ap)
{
	size_t pos = 0;
	for (; *f; f++) {
		if (*f != '%') { Out(buf, n, pos, *f); continue; }
		f++;
		bool left = false, zero = false, plus = false;
		for (;; f++) {
			if (*f == '-') left = true;
			else if (*f == '0') zero = true;
			else if (*f == '+') plus = true;
			else if (*f == ' ' || *f == '#') {}
			else break;
		}
		int width = 0, prec = -1;
		if (*f == '*') { width = va_arg(ap, int); f++; }
		else while (*f >= '0' && *f <= '9') width = width * 10 + (*f++ - '0');
		if (*f == '.') {
			f++;
			prec = 0;
			if (*f == '*') { prec = va_arg(ap, int); f++; }
			else while (*f >= '0' && *f <= '9') prec = prec * 10 + (*f++ - '0');
		}
		int lng = 0;
		while (*f == 'l' || *f == 'h' || *f == 'z' || *f == 'j' || *f == 't' || *f == 'L') { if (*f == 'l') lng++; f++; }
		char tmp[64];
		const char* s = tmp;
		int len = 0;
		bool neg = false;
		switch (*f) {
		case 'd': case 'i': case 'u': case 'x': case 'X': case 'p': case 'o': {
			unsigned long long v;
			if (*f == 'p') { v = (unsigned long)va_arg(ap, void*); }
			else if (*f == 'd' || *f == 'i') {
				long long x = lng >= 2 ? va_arg(ap, long long) : va_arg(ap, long);
				neg = x < 0;
				v = neg ? -(unsigned long long)x : (unsigned long long)x;
			} else v = lng >= 2 ? va_arg(ap, unsigned long long) : va_arg(ap, unsigned long);
			unsigned base = *f == 'x' || *f == 'X' || *f == 'p' ? 16 : *f == 'o' ? 8 : 10;
			const char* digits = *f == 'X' ? "0123456789ABCDEF" : "0123456789abcdef";
			char r[32];
			int k = 0;
			do { r[k++] = digits[v % base]; v /= base; } while (v);
			while (k < prec) r[k++] = '0';
			if (neg) tmp[len++] = '-';
			else if (plus) tmp[len++] = '+';
			while (k) tmp[len++] = r[--k];
			break;
		}
		case 'f': case 'F': case 'g': case 'e': {
			double v = va_arg(ap, double);
			if (prec < 0) prec = 6;
			if (prec > 9) prec = 9;
			if (v != v) { strcpy(tmp, "nan"); len = 3; break; }
			if (v < 0) { neg = true; v = -v; }
			double scale = 1;
			for (int i = 0; i < prec; i++) scale *= 10;
			double r = v * scale + 0.5;
			if (r > 1.8e19) { strcpy(tmp, neg ? "-inf" : "inf"); len = (int)strlen(tmp); break; }
			unsigned long long whole = (unsigned long long)r;
			unsigned long long ip = whole, fp = 0;
			unsigned long long sc = (unsigned long long)scale;
			ip = whole / sc;
			fp = whole % sc;
			if (neg) tmp[len++] = '-';
			else if (plus) tmp[len++] = '+';
			char d[24];
			int k = 0;
			do { d[k++] = (char)('0' + ip % 10); ip /= 10; } while (ip);
			while (k) tmp[len++] = d[--k];
			if (prec) {
				tmp[len++] = '.';
				for (int i = prec - 1; i >= 0; i--) { d[i] = (char)('0' + fp % 10); fp /= 10; }
				for (int i = 0; i < prec; i++) tmp[len++] = d[i];
			}
			break;
		}
		case 'c': tmp[0] = (char)va_arg(ap, int); len = 1; break;
		case 's': s = va_arg(ap, const char*); if (!s) s = "(null)"; len = (int)strlen(s); if (prec >= 0 && len > prec) len = prec; break;
		case '%': tmp[0] = '%'; len = 1; break;
		case 0: f--; continue;
		default: tmp[0] = *f; len = 1; break;
		}
		int pad = width > len ? width - len : 0;
		if (!left) {
			if (zero && s == tmp && (tmp[0] == '-' || tmp[0] == '+') && *f != 's') { Out(buf, n, pos, tmp[0]); s++; len--; }
			while (pad--) Out(buf, n, pos, zero && *f != 's' ? '0' : ' ');
			pad = 0;
		}
		for (int i = 0; i < len; i++) Out(buf, n, pos, s[i]);
		while (pad-- > 0) Out(buf, n, pos, ' ');
	}
	if (n) buf[pos < n ? pos : n - 1] = 0;
	return (int)pos;
}

int snprintf(char* b, size_t n, const char* f, ...) { va_list ap; va_start(ap, f); int r = vsnprintf(b, n, f, ap); va_end(ap); return r; }
int sprintf(char* b, const char* f, ...) { va_list ap; va_start(ap, f); int r = vsnprintf(b, 1024, f, ap); va_end(ap); return r; }

int vsscanf(const char* s, const char* f, va_list ap)
{
	int got = 0;
	while (*f) {
		if (*f == ' ') { while (*s == ' ' || *s == '\t') s++; f++; continue; }
		if (*f != '%') { if (*s != *f) break; s++; f++; continue; }
		f++;
		while (*s == ' ' || *s == '\t') s++;
		char* e;
		if (*f == 'd' || *f == 'i' || *f == 'u') { long v = strtol(s, &e, 10); if (e == s) break; *va_arg(ap, int*) = (int)v; }
		else if (*f == 'f') { double v = strtod(s, &e); if (e == s) break; *va_arg(ap, float*) = (float)v; }
		else break;
		s = e;
		f++;
		got++;
	}
	return got;
}
int sscanf(const char* s, const char* f, ...) { va_list ap; va_start(ap, f); int r = vsscanf(s, f, ap); va_end(ap); return r; }

/* ---------------------------------------------------------------- FILE: whole files in memory, read only */
struct ScpFile { unsigned char* data; unsigned size, pos; bool console; };
static ScpFile ConsoleOut = { nullptr, 0, 0, true }, ConsoleErr = { nullptr, 0, 0, true };
FILE* stdout = reinterpret_cast<FILE*>(&ConsoleOut);
FILE* stderr = reinterpret_cast<FILE*>(&ConsoleErr);

FILE* fopen(const char* path, const char* mode)
{
	if (strchr(mode, 'w') || strchr(mode, 'a')) return nullptr;
	void* d;
	unsigned n;
	if (ScpReadFile(path, &d, &n)) return nullptr;
	auto f = static_cast<ScpFile*>(ScpAlloc(sizeof(ScpFile)));
	if (!f) { ScpFree(d); return nullptr; }
	*f = { static_cast<unsigned char*>(d), n, 0, false };
	return reinterpret_cast<FILE*>(f);
}

int fclose(FILE* fp)
{
	auto f = reinterpret_cast<ScpFile*>(fp);
	if (!f || f->console) return 0;
	ScpFree(f->data);
	ScpFree(f);
	return 0;
}

size_t fread(void* buf, size_t size, size_t count, FILE* fp)
{
	auto f = reinterpret_cast<ScpFile*>(fp);
	if (!f || f->console || !size) return 0;
	size_t left = f->size - f->pos, items = left / size;
	if (items > count) items = count;
	memcpy(buf, f->data + f->pos, items * size);
	f->pos += (unsigned)(items * size);
	return items;
}

size_t fwrite(const void* buf, size_t size, size_t count, FILE* fp)
{
	auto f = reinterpret_cast<ScpFile*>(fp);
	if (!f) return 0;
	if (f->console) {
		char b[512];
		size_t n = size * count < sizeof b - 1 ? size * count : sizeof b - 1;
		memcpy(b, buf, n);
		b[n] = 0;
		ScpLog(b);
		return count;
	}
	return 0;
}

int fseek(FILE* fp, long off, int whence)
{
	auto f = reinterpret_cast<ScpFile*>(fp);
	if (!f || f->console) return -1;
	long base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? (long)f->pos : (long)f->size;
	long p = base + off;
	if (p < 0 || p > (long)f->size) return -1;
	f->pos = (unsigned)p;
	return 0;
}

long ftell(FILE* fp)
{
	auto f = reinterpret_cast<ScpFile*>(fp);
	return f && !f->console ? (long)f->pos : -1;
}

int fprintf(FILE* fp, const char* fmt, ...)
{
	char b[512];
	va_list ap;
	va_start(ap, fmt);
	int r = vsnprintf(b, sizeof b, fmt, ap);
	va_end(ap);
	(void)fp;
	ScpLog(b);
	return r;
}

int printf(const char* fmt, ...)
{
	char b[512];
	va_list ap;
	va_start(ap, fmt);
	int r = vsnprintf(b, sizeof b, fmt, ap);
	va_end(ap);
	ScpLog(b);
	return r;
}
int puts(const char* s) { ScpLog(s); ScpLog("\n"); return 0; }
int putchar(int c) { char b[2] = { (char)c, 0 }; ScpLog(b); return c; }
} /* extern "C" */

/* ================================================================ settings */
void ApexPort_LoadSettings(std::unordered_map<std::string, std::string>& settings)
{
	char path[300];
	ScpSettingsPath(path, sizeof path);
	void* d;
	unsigned n;
	if (!path[0] || ScpReadFile(path, &d, &n)) return;
	std::string text(static_cast<char*>(d), n);
	ScpFree(d);
	size_t at = 0;
	while (at < text.size()) {
		size_t end = text.find('\n', at);
		if (end == std::string::npos) end = text.size();
		std::string line = text.substr(at, end - at);
		at = end + 1;
		if (!line.empty() && line.back() == '\r') line.pop_back();
		auto eq = line.find('=');
		if (eq == std::string::npos || line[0] == '[' || line[0] == ';') continue;
		settings[line.substr(0, eq)] = line.substr(eq + 1);
	}
}

void ApexPort_SaveSettings(const std::unordered_map<std::string, std::string>& settings)
{
	char path[300];
	ScpSettingsPath(path, sizeof path);
	if (!path[0]) return;
	std::string text = "[Space Cadet Pinball]\r\n";
	for (auto& kv : settings)
		text += kv.first + "=" + kv.second + "\r\n";
	ScpWriteFile(path, text.data(), (unsigned)text.size());
}

/* ================================================================ SDL */
struct SDL_Texture { int w, h; Uint32* pixels; bool blend; };
struct SDL_Renderer { Uint32* bits; int stride, w, h; };
struct SDL_RWops { unsigned char* data; unsigned size; bool owned; };

static char NoError[1];
const char* SDL_GetError(void) { return NoError; }
void SDL_ClearError(void) {}
int SDL_SetHint(const char*, const char*) { return 1; }
const char* SDL_GetHint(const char*) { return nullptr; }
void SDL_free(void* p) { if (p) ScpFree(p); }
Uint32 SDL_GetTicks(void) { return (Uint32)(ScpMicroseconds() / 1000); }
Uint64 SDL_GetPerformanceCounter(void) { return ScpMicroseconds(); }
Uint64 SDL_GetPerformanceFrequency(void) { return 1000000; }
int SDL_ShowSimpleMessageBox(Uint32 flags, const char* title, const char* message, SDL_Window*)
{
	ApexPort_ShowText(title, message, flags == SDL_MESSAGEBOX_ERROR);
	return 0;
}
int SDL_SetWindowFullscreen(SDL_Window*, Uint32) { return -1; }

SDL_Renderer* ApexPort_CreateRenderer()
{
	auto r = new SDL_Renderer;
	*r = { nullptr, 0, 0, 0 };
	return r;
}
void ApexPort_SetTarget(SDL_Renderer* r, unsigned int* bits, int stride, int width, int height)
{
	*r = { bits, stride, width, height };
}
void ApexPort_FillTarget(SDL_Renderer* r, unsigned int color)
{
	for (int y = 0; y < r->h; y++)
		for (int x = 0; x < r->w; x++) r->bits[y * r->stride + x] = color;
}
int SDL_GetRendererOutputSize(SDL_Renderer* r, int* w, int* h)
{
	*w = r && r->w ? r->w : 600;
	*h = r && r->h ? r->h : 416;
	return 0;
}

SDL_Texture* SDL_CreateTexture(SDL_Renderer*, Uint32, int, int w, int h)
{
	if (w <= 0 || h <= 0) return nullptr;
	auto t = new SDL_Texture;
	t->w = w; t->h = h; t->blend = false;
	t->pixels = static_cast<Uint32*>(ScpAlloc((unsigned)(w * h * 4)));
	if (!t->pixels) { delete t; return nullptr; }
	memset(t->pixels, 0, (size_t)w * h * 4);
	return t;
}
void SDL_DestroyTexture(SDL_Texture* t) { if (t) { ScpFree(t->pixels); delete t; } }
int SDL_SetTextureBlendMode(SDL_Texture* t, SDL_BlendMode m) { if (t) t->blend = m == SDL_BLENDMODE_BLEND; return 0; }

int SDL_UpdateTexture(SDL_Texture* t, const SDL_Rect* rect, const void* pixels, int pitch)
{
	if (!t) return -1;
	SDL_Rect r = rect ? *rect : SDL_Rect{ 0, 0, t->w, t->h };
	for (int y = 0; y < r.h; y++)
		memcpy(t->pixels + (r.y + y) * t->w + r.x, static_cast<const char*>(pixels) + y * pitch, (size_t)r.w * 4);
	return 0;
}
int SDL_LockTexture(SDL_Texture* t, const SDL_Rect* rect, void** pixels, int* pitch)
{
	if (!t) return -1;
	int x = rect ? rect->x : 0, y = rect ? rect->y : 0;
	*pixels = t->pixels + y * t->w + x;
	*pitch = t->w * 4;
	return 0;
}
void SDL_UnlockTexture(SDL_Texture*) {}

/* nearest-neighbour stretch of a texture area into the window */
static void Blit(SDL_Renderer* r, SDL_Texture* t, SDL_Rect s, float dx, float dy, float dw, float dh)
{
	if (!r || !r->bits || !t || dw <= 0 || dh <= 0) return;
	int x0 = (int)(dx + 0.5f), y0 = (int)(dy + 0.5f), x1 = (int)(dx + dw + 0.5f), y1 = (int)(dy + dh + 0.5f);
	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 > r->w) x1 = r->w;
	if (y1 > r->h) y1 = r->h;
	if (x0 >= x1 || y0 >= y1) return;
	/* 16.16 steps */
	int stepX = (int)(s.w * 65536.0f / dw), stepY = (int)(s.h * 65536.0f / dh);
	int startX = (int)((x0 + 0.5f - dx) * s.w * 65536.0f / dw), startY = (int)((y0 + 0.5f - dy) * s.h * 65536.0f / dh);
	for (int y = y0, fy = startY; y < y1; y++, fy += stepY) {
		int sy = s.y + (fy >> 16);
		if (sy >= s.y + s.h) sy = s.y + s.h - 1;
		const Uint32* src = t->pixels + sy * t->w + s.x;
		Uint32* dst = r->bits + y * r->stride;
		int maxX = s.w - 1;
		for (int x = x0, fx = startX; x < x1; x++, fx += stepX) {
			int sx = fx >> 16;
			if (sx > maxX) sx = maxX;
			dst[x] = src[sx] | 0xFF000000u;
		}
	}
}

int SDL_RenderCopy(SDL_Renderer* r, SDL_Texture* t, const SDL_Rect* src, const SDL_Rect* dst)
{
	if (!t) return -1;
	SDL_Rect s = src ? *src : SDL_Rect{ 0, 0, t->w, t->h };
	SDL_Rect d = dst ? *dst : SDL_Rect{ 0, 0, r ? r->w : 0, r ? r->h : 0 };
	Blit(r, t, s, (float)d.x, (float)d.y, (float)d.w, (float)d.h);
	return 0;
}
int SDL_RenderCopyF(SDL_Renderer* r, SDL_Texture* t, const SDL_Rect* src, const SDL_FRect* dst)
{
	if (!t) return -1;
	SDL_Rect s = src ? *src : SDL_Rect{ 0, 0, t->w, t->h };
	if (!dst) return SDL_RenderCopy(r, t, &s, nullptr);
	Blit(r, t, s, dst->x, dst->y, dst->w, dst->h);
	return 0;
}

const char* SDL_GetKeyName(SDL_Keycode key)
{
	static char b[16];
	if (key >= SDLK_F1 && key <= SDLK_F12) { snprintf(b, sizeof b, "F%d", key - SDLK_F1 + 1); return b; }
	switch (key) {
	case SDLK_SPACE: return "Space";
	case SDLK_UP: return "Up";
	case SDLK_DOWN: return "Down";
	case SDLK_LEFT: return "Left";
	case SDLK_RIGHT: return "Right";
	case SDLK_ESCAPE: return "Escape";
	case SDLK_RETURN: return "Return";
	case SDLK_LSHIFT: return "Left Shift";
	case SDLK_RSHIFT: return "Right Shift";
	case SDLK_LCTRL: return "Left Ctrl";
	case SDLK_RCTRL: return "Right Ctrl";
	default: break;
	}
	b[0] = key >= 32 && key < 127 ? (char)toupper(key) : '?';
	b[1] = 0;
	return b;
}

SDL_RWops* SDL_RWFromFile(const char* file, const char* mode)
{
	(void)mode;
	void* d;
	unsigned n;
	if (ScpReadFile(file, &d, &n)) return nullptr;
	auto rw = new SDL_RWops;
	*rw = { static_cast<unsigned char*>(d), n, true };
	return rw;
}
SDL_RWops* SDL_RWFromMem(void* mem, int size)
{
	auto rw = new SDL_RWops;
	*rw = { static_cast<unsigned char*>(mem), (unsigned)size, false };
	return rw;
}

/* ================================================================ SDL_mixer */
/* Sound effects go to the ApexOS mixer, which has no per-sound stop: "channels"
   here just remember until when each one is busy. */
struct Mix_Chunk { void* wav; unsigned size; unsigned ms; };
struct Mix_Music { unsigned char* midi; unsigned size; void* wav; unsigned wavSize; bool opened; void* synth; unsigned renderedTo; Uint64 startedAt; };

static std::vector<Uint64> ChannelBusyUntil;
static int SfxVolume = MIX_MAX_VOLUME, MusicVolume = MIX_MAX_VOLUME;
static bool SfxPaused;
static Mix_Music* PlayingMusic;

int Mix_Init(int flags) { return flags; }
void Mix_Quit(void) {}
int Mix_OpenAudio(int, Uint16, int, int) { return 0; }
void Mix_CloseAudio(void) { ScpMusicStop(); }
int Mix_AllocateChannels(int n) { ChannelBusyUntil.assign(n > 0 ? n : 8, 0); return n; }
int Mix_Volume(int, int v) { if (v >= 0) SfxVolume = v; return SfxVolume; }

static unsigned Rd32(const unsigned char* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((unsigned)p[3] << 24); }

Mix_Chunk* Mix_LoadWAV(const char* file)
{
	void* d;
	unsigned n;
	if (ScpReadFile(file, &d, &n)) return nullptr;
	auto p = static_cast<unsigned char*>(d);
	if (n < 44 || memcmp(p, "RIFF", 4) || memcmp(p + 8, "WAVE", 4)) { ScpFree(d); return nullptr; }
	/* the length, for Mix_Playing */
	unsigned rate = 22050, align = 1, data = 0;
	for (unsigned o = 12; o + 8 <= n;) {
		unsigned len = Rd32(p + o + 4);
		if (!memcmp(p + o, "fmt ", 4) && len >= 16) { rate = Rd32(p + o + 12); align = p[o + 20] | (p[o + 21] << 8); }
		if (!memcmp(p + o, "data", 4)) { data = len; break; }
		o += 8 + len + (len & 1);
	}
	auto c = new Mix_Chunk;
	c->wav = d;
	c->size = n;
	c->ms = rate && align ? (unsigned)((unsigned long long)data * 1000 / align / rate) : 100;
	return c;
}
void Mix_FreeChunk(Mix_Chunk* c) { if (c) { ScpFree(c->wav); delete c; } }

int Mix_PlayChannel(int channel, Mix_Chunk* c, int)
{
	if (!c || SfxPaused) return -1;
	auto now = ScpMicroseconds();
	if (channel < 0) {
		for (size_t i = 0; i < ChannelBusyUntil.size(); i++)
			if (ChannelBusyUntil[i] <= now) { channel = (int)i; break; }
		if (channel < 0) return -1;
	}
	if ((size_t)channel >= ChannelBusyUntil.size()) return -1;
	ChannelBusyUntil[channel] = now + (Uint64)c->ms * 1000;
	ScpPlayWave(c->wav, c->size, (unsigned)SfxVolume * 256 / MIX_MAX_VOLUME);
	return channel;
}
int Mix_HaltChannel(int channel)
{
	if (channel < 0) { for (auto& t : ChannelBusyUntil) t = 0; }
	else if ((size_t)channel < ChannelBusyUntil.size()) ChannelBusyUntil[channel] = 0;
	return 0;
}
int Mix_Playing(int channel)
{
	auto now = ScpMicroseconds();
	if (channel >= 0) return (size_t)channel < ChannelBusyUntil.size() && ChannelBusyUntil[channel] > now;
	int n = 0;
	for (auto t : ChannelBusyUntil) if (t > now) n++;
	return n;
}
void Mix_Pause(int) { SfxPaused = true; }
void Mix_Resume(int) { SfxPaused = false; }
int Mix_SetPosition(int, Sint16, Uint8) { return 1; }

Mix_Music* Mix_LoadMUS_RW(SDL_RWops* src, int freesrc)
{
	if (!src) return nullptr;
	auto m = new Mix_Music;
	m->midi = static_cast<unsigned char*>(ScpAlloc(src->size));
	m->size = src->size;
	m->wav = nullptr;
	m->wavSize = 0;
	m->opened = false;
	m->synth = nullptr;
	m->renderedTo = 0;
	if (m->midi) memcpy(m->midi, src->data, src->size);
	if (freesrc) { if (src->owned) ScpFree(src->data); delete src; }
	if (!m->midi) { delete m; return nullptr; }
	return m;
}
void Mix_FreeMusic(Mix_Music* m)
{
	if (!m) return;
	if (PlayingMusic == m) { ScpMusicStop(); PlayingMusic = nullptr; }
	ScpFree(m->midi);
	if (m->synth) ApexMidiClose(m->synth);
	if (m->wav) ScpFree(m->wav);
	delete m;
}
int Mix_PlayMusic(Mix_Music* m, int)
{
	if (!m) return -1;
	if (!m->opened) {
		/* the synthesizer renders the start now and the rest while it plays (ApexPort_Tick) */
		m->opened = true;
		m->synth = ApexMidiOpen(m->midi, m->size, &m->wav, &m->wavSize);
		if (m->synth) { m->renderedTo = 22050 * 3; if (ApexMidiRenderUntil(m->synth, m->renderedTo)) { ApexMidiClose(m->synth); m->synth = nullptr; } }
	}
	if (!m->wav) return -1;
	PlayingMusic = m;
	m->startedAt = ScpMicroseconds();
	ScpMusicStart(m->wav, m->wavSize, (unsigned)MusicVolume * 256 / MIX_MAX_VOLUME);
	return 0;
}
int Mix_HaltMusic(void) { PlayingMusic = nullptr; ScpMusicStop(); return 0; }
int Mix_VolumeMusic(int v)
{
	if (v >= 0) { MusicVolume = v; ScpMusicVolume((unsigned)v * 256 / MIX_MAX_VOLUME); }
	return MusicVolume;
}

/* the music loops: start it again when it ends */
extern "C" void ApexPort_Tick(void)
{
	auto m = PlayingMusic;
	if (!m || !m->wav) return;
	if (m->synth) {
		/* keep about 6 seconds ahead of the playback, at most a second of music per call */
		auto played = (unsigned)((ScpMicroseconds() - m->startedAt) * 22050 / 1000000);
		unsigned want = played + 22050 * 6;
		if (want > m->renderedTo) {
			m->renderedTo = std::min(want, m->renderedTo + 22050);
			if (ApexMidiRenderUntil(m->synth, m->renderedTo)) { ApexMidiClose(m->synth); m->synth = nullptr; }
		}
	}
	static Uint64 lastCheck;
	auto now = ScpMicroseconds();
	if (now - lastCheck > 500000) {
		lastCheck = now;
		if (!ScpMusicActive()) {
			m->startedAt = now;
			ScpMusicStart(m->wav, m->wavSize, (unsigned)MusicVolume * 256 / MIX_MAX_VOLUME);
		}
	}
}
