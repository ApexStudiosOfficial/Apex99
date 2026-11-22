/*
 * apexmidi.cpp - a small General MIDI synthesizer for the game's music.
 *
 * SDL_mixer would play PINBALL.MID with a sound font; ApexOS has no MIDI
 * device, so the song is rendered once, when it's first played, into a WAV
 * that the mixer's stream voice plays (and the game loops). Each instrument
 * family gets a band-limited waveform and an envelope; drums are made from
 * noise and pitch sweeps. Not a Roland SC-55, but recognisably the song.
 */
#include <cstdint>
#include <cstring>
#include <cmath>
#include <vector>
#include <algorithm>

extern "C" {
	void* ScpAlloc(unsigned n);
	void ScpFree(void* p);
}

namespace {

constexpr int Rate = 22050;
constexpr int TableSize = 2048;
constexpr int MaxVoices = 32;

enum Wave { WSine, WTriangle, WSaw, WSquare, WOrgan, WCount };
float Tables[WCount][TableSize];
bool TablesReady;

void BuildTables()
{
	if (TablesReady) return;
	TablesReady = true;
	for (int i = 0; i < TableSize; i++) {
		double ph = 2.0 * 3.14159265358979 * i / TableSize;
		double saw = 0, sq = 0, tri = 0;
		for (int h = 1; h <= 12; h++) {
			saw += sin(ph * h) / h;
			if (h & 1) {
				sq += sin(ph * h) / h;
				tri += ((h / 2) & 1 ? -1.0 : 1.0) * sin(ph * h) / (h * h);
			}
		}
		Tables[WSine][i] = (float)sin(ph);
		Tables[WTriangle][i] = (float)(tri * 0.81);
		Tables[WSaw][i] = (float)(saw * 0.55);
		Tables[WSquare][i] = (float)(sq * 0.7);
		Tables[WOrgan][i] = (float)((sin(ph) + 0.5 * sin(ph * 2) + 0.3 * sin(ph * 3) + 0.2 * sin(ph * 4)) * 0.5);
	}
}

struct Patch { Wave wave; float attack, decay, sustain, release; float gain; };

/* the General MIDI program groups of 8 */
Patch PatchFor(int program)
{
	switch (program / 8) {
	case 0: return { WTriangle, 0.005f, 1.2f, 0.25f, 0.3f, 1.0f };     /* piano */
	case 1: return { WSine, 0.002f, 0.6f, 0.0f, 0.3f, 0.9f };          /* chromatic percussion */
	case 2: return { WOrgan, 0.01f, 0.1f, 0.9f, 0.1f, 0.7f };          /* organ */
	case 3: return { WSaw, 0.005f, 0.8f, 0.3f, 0.2f, 0.6f };           /* guitar */
	case 4: return { WTriangle, 0.005f, 0.6f, 0.5f, 0.1f, 1.2f };      /* bass */
	case 5: case 6: return { WSaw, 0.08f, 0.3f, 0.8f, 0.4f, 0.45f };   /* strings, ensemble */
	case 7: return { WSaw, 0.03f, 0.2f, 0.8f, 0.15f, 0.5f };           /* brass */
	case 8: case 9: return { WSquare, 0.03f, 0.2f, 0.8f, 0.15f, 0.45f }; /* reed, pipe */
	case 10: return { WSquare, 0.01f, 0.3f, 0.7f, 0.2f, 0.45f };       /* synth lead */
	case 11: return { WSaw, 0.2f, 0.5f, 0.8f, 0.6f, 0.4f };            /* synth pad */
	case 12: return { WSquare, 0.05f, 0.5f, 0.5f, 0.5f, 0.4f };        /* synth effects */
	default: return { WTriangle, 0.01f, 0.5f, 0.5f, 0.3f, 0.6f };
	}
}

struct Voice {
	bool on, released, drum;
	int channel, note;
	float phase, step, amp, level, time, releaseLevel, releaseTime;
	Patch patch;
	int drumKind;
	float drumFreq;
	unsigned noise;
};

struct Event { uint32_t tick; uint8_t status, a, b; uint32_t tempo; int order; };

uint32_t ReadVar(const uint8_t*& p, const uint8_t* end)
{
	uint32_t v = 0;
	while (p < end) {
		uint8_t c = *p++;
		v = (v << 7) | (c & 0x7F);
		if (!(c & 0x80)) break;
	}
	return v;
}

uint32_t Be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

bool Parse(const uint8_t* d, unsigned n, std::vector<Event>& events, int& division)
{
	if (n < 14 || memcmp(d, "MThd", 4)) return false;
	unsigned hl = Be32(d + 4);
	int tracks = d[10] << 8 | d[11];
	division = d[12] << 8 | d[13];
	if (division & 0x8000) division = 480;                 /* SMPTE timing: not in these files */
	const uint8_t* p = d + 8 + hl;
	const uint8_t* end = d + n;
	int order = 0;
	for (int t = 0; t < tracks && p + 8 <= end; t++) {
		if (memcmp(p, "MTrk", 4)) break;
		unsigned len = Be32(p + 4);
		const uint8_t* q = p + 8;
		const uint8_t* te = std::min(q + len, end);
		p = q + len;
		uint32_t tick = 0;
		uint8_t running = 0;
		while (q < te) {
			tick += ReadVar(q, te);
			if (q >= te) break;
			uint8_t st = *q;
			if (st & 0x80) q++; else st = running;
			if (st == 0xFF) {
				if (q >= te) break;
				uint8_t type = *q++;
				uint32_t ml = ReadVar(q, te);
				if (type == 0x51 && ml >= 3 && q + 3 <= te)
					events.push_back({ tick, 0xFF, 0, 0, (uint32_t)q[0] << 16 | q[1] << 8 | q[2], order++ });
				if (type == 0x2F) break;
				q += ml;
				continue;
			}
			if (st == 0xF0 || st == 0xF7) { q += ReadVar(q, te); continue; }
			if (!(st & 0x80)) { q++; continue; }
			running = st;
			int kind = st & 0xF0;
			uint8_t a = q < te ? *q++ : 0, b = 0;
			if (kind != 0xC0 && kind != 0xD0) b = q < te ? *q++ : 0;
			events.push_back({ tick, st, a, b, 0, order++ });
		}
	}
	std::sort(events.begin(), events.end(), [](const Event& x, const Event& y) {
		return x.tick != y.tick ? x.tick < y.tick : x.order < y.order;
	});
	return !events.empty();
}

float NoteFreq(float note) { return 440.0f * powf(2.0f, (note - 69.0f) / 12.0f); }



struct Renderer {
	std::vector<Event> events;
	int division;
	unsigned frames;
	uint8_t* out;
	int16_t* pcm;
	int program[16];
	float volume[16], expression[16], bend[16];
	Voice voices[MaxVoices];
	unsigned noiseSeed;
	double samplesPerTick, pos;
	uint32_t lastTick;
	size_t next;                 /* the next event */
	unsigned rendered;
	bool done;
	float chunk[1024];

	void RenderChunk(unsigned from, unsigned to, float* mix);
	void RenderTo(unsigned to);
	void Release(int ch, int note);
	void Handle(const Event& e);
};

void Renderer::RenderChunk(unsigned from, unsigned to, float* mix)
{
	mix -= from;
	for (auto& v : voices) {
		if (!v.on) continue;
		for (unsigned i = from; i < to && v.on; i++) {
			float env;
			if (v.drum) {
				float t = v.time;
				v.time += 1.0f / Rate;
				float s;
				v.noise = v.noise * 1103515245u + 12345u;
				float noise = ((v.noise >> 16) & 0x7FFF) / 16384.0f - 1.0f;
				switch (v.drumKind) {
				case 0: {                                   /* kick: falling sine */
					float f = 50 + 120 * expf(-t * 30);
					v.phase += f / Rate;
					s = Tables[WSine][(int)(v.phase * TableSize) & (TableSize - 1)] * expf(-t * 9);
					if (t > 0.5f) v.on = false;
					break;
				}
				case 1: {                                   /* snare */
					v.phase += 190.0f / Rate;
					s = (noise * 0.7f + Tables[WSine][(int)(v.phase * TableSize) & (TableSize - 1)] * 0.4f) * expf(-t * 18);
					if (t > 0.35f) v.on = false;
					break;
				}
				case 2:                                     /* hi-hat */
					s = noise * 0.45f * expf(-t * (v.drumFreq > 0 ? 8 : 40));
					if (t > (v.drumFreq > 0 ? 0.6f : 0.12f)) v.on = false;
					break;
				case 3:                                     /* cymbal */
					s = noise * 0.4f * expf(-t * 3);
					if (t > 1.5f) v.on = false;
					break;
				default: {                                  /* toms and the rest */
					float f = v.drumFreq * (1 + 0.5f * expf(-t * 20));
					v.phase += f / Rate;
					s = Tables[WSine][(int)(v.phase * TableSize) & (TableSize - 1)] * expf(-t * 7);
					if (t > 0.6f) v.on = false;
					break;
				}
				}
				mix[i] += s * v.amp;
				continue;
			}
			float t = v.time;
			v.time += 1.0f / Rate;
			const Patch& p = v.patch;
			if (!v.released) {
				if (t < p.attack) env = t / p.attack;
				else {
					float d = (t - p.attack) / p.decay;
					env = p.sustain + (1 - p.sustain) * expf(-d * 3);
				}
				v.level = env;
			} else {
				float r = (t - v.releaseTime) / p.release;
				env = v.releaseLevel * expf(-r * 4);
				if (r > 1.5f || env < 0.001f) { v.on = false; break; }
			}
			if (!v.released && p.sustain == 0 && t > p.attack + p.decay * 2) { v.on = false; break; }
			float s = Tables[p.wave][(int)(v.phase * TableSize) & (TableSize - 1)];
			v.phase += v.step;
			if (v.phase >= 1) v.phase -= (float)(int)v.phase;
			mix[i] += s * env * v.amp;
		}
	}
}

void Renderer::RenderTo(unsigned to)
{
	unsigned from = rendered;
	while (from < to) {
		unsigned n = std::min(to - from, 1024u);
		memset(chunk, 0, n * sizeof(float));
		RenderChunk(from, from + n, chunk);
		for (unsigned i = 0; i < n; i++) {
			float x = chunk[i] * 0.9f;
			float y = x / (1.0f + fabsf(x) * 0.6f);            /* a soft limiter instead of normalising */
			pcm[from + i] = (int16_t)(y * 30000.0f);
		}
		from += n;
	}
	if (to > rendered) rendered = to;
}

void Renderer::Release(int ch, int note)
{
	for (auto& v : voices)
		if (v.on && !v.released && !v.drum && v.channel == ch && v.note == note) {
			v.released = true;
			v.releaseLevel = v.level;
			v.releaseTime = v.time;
		}
}

void Renderer::Handle(const Event& e)
{
	int ch = e.status & 15, kind = e.status & 0xF0;
	if (kind == 0x90 && e.b) {
		/* a free voice, or the quietest one */
		Voice* v = nullptr;
		for (auto& x : voices) if (!x.on) { v = &x; break; }
		if (!v) {
			v = &voices[0];
			for (auto& x : voices) if (x.released && (!v->released || x.level < v->level)) v = &x;
		}
		float vel = e.b / 127.0f;
		*v = {};
		v->on = true;
		v->channel = ch;
		v->note = e.a;
		v->noise = noiseSeed = noiseSeed * 69069u + 1;
		float chanAmp = volume[ch] * expression[ch];
		if (ch == 9) {
			v->drum = true;
			v->amp = vel * vel * chanAmp * 0.9f;
			switch (e.a) {
			case 35: case 36: v->drumKind = 0; break;
			case 38: case 40: case 37: case 39: v->drumKind = 1; break;
			case 42: case 44: v->drumKind = 2; break;
			case 46: v->drumKind = 2; v->drumFreq = 1; break;
			case 49: case 51: case 52: case 55: case 57: case 59: v->drumKind = 3; break;
			default: v->drumKind = 4; v->drumFreq = 80 + (e.a - 35) * 6.0f; break;
			}
		} else {
			v->patch = PatchFor(program[ch]);
			v->amp = vel * vel * chanAmp * v->patch.gain * 0.5f;
			v->step = NoteFreq(e.a + bend[ch]) / Rate;
		}
	} else if (kind == 0x80 || kind == 0x90) {
		Release(ch, e.a);
	} else if (kind == 0xC0) {
		program[ch] = e.a & 127;
	} else if (kind == 0xB0) {
		if (e.a == 7) volume[ch] = e.b / 127.0f;
		else if (e.a == 11) expression[ch] = e.b / 127.0f;
		else if (e.a == 120 || e.a == 123) for (int n = 0; n < 128; n++) Release(ch, n);
	} else if (kind == 0xE0) {
		bend[ch] = ((e.b << 7 | e.a) - 8192) / 8192.0f * 2.0f;
		for (auto& v : voices)
			if (v.on && !v.drum && v.channel == ch) v.step = NoteFreq(v.note + bend[ch]) / Rate;
	}
}

} // namespace

/* starts rendering: *Wav gets the whole song's WAV (silent until rendered) */
extern "C" void* ApexMidiOpen(const unsigned char* midi, unsigned size, void** wav, unsigned* wavSize)
{
	*wav = nullptr;
	*wavSize = 0;
	auto r = new Renderer();
	if (!Parse(midi, size, r->events, r->division)) { delete r; return nullptr; }
	BuildTables();
	/* the song's length in samples, with the tempo changes */
	double spt = 500000.0 / 1e6 * Rate / r->division, total = 0;
	uint32_t last = 0;
	for (auto& e : r->events) {
		total += (e.tick - last) * spt;
		last = e.tick;
		if (e.status == 0xFF) spt = e.tempo / 1e6 * Rate / r->division;
	}
	r->frames = (unsigned)total + Rate * 2;               /* plus the last notes' release */
	if (r->frames > Rate * 60 * 15) r->frames = Rate * 60 * 15;
	unsigned bytes = 44 + r->frames * 2;
	r->out = static_cast<uint8_t*>(ScpAlloc(bytes));
	if (!r->out) { delete r; return nullptr; }
	memset(r->out, 0, bytes);
	r->pcm = reinterpret_cast<int16_t*>(r->out + 44);
	auto out = r->out;
	auto put32 = [&](int at, uint32_t v) { out[at] = v; out[at + 1] = v >> 8; out[at + 2] = v >> 16; out[at + 3] = v >> 24; };
	memcpy(out, "RIFF", 4); put32(4, bytes - 8); memcpy(out + 8, "WAVEfmt ", 8);
	put32(16, 16); out[20] = 1; out[21] = 0; out[22] = 1; out[23] = 0;
	put32(24, Rate); put32(28, Rate * 2); out[32] = 2; out[33] = 0; out[34] = 16; out[35] = 0;
	memcpy(out + 36, "data", 4); put32(40, r->frames * 2);
	for (int c = 0; c < 16; c++) { r->volume[c] = 100 / 127.0f; r->expression[c] = 1; r->bend[c] = 0; r->program[c] = 0; }
	r->noiseSeed = 1;
	r->samplesPerTick = 500000.0 / 1e6 * Rate / r->division;
	*wav = r->out;
	*wavSize = bytes;
	return r;
}

/* renders the song up to Frame (a sample position); returns 1 once it's all there */
extern "C" int ApexMidiRenderUntil(void* state, unsigned frame)
{
	auto r = static_cast<Renderer*>(state);
	if (!r || r->done) return 1;
	if (frame > r->frames) frame = r->frames;
	while (r->next < r->events.size()) {
		auto& e = r->events[r->next];
		double pos = r->pos + (e.tick - r->lastTick) * r->samplesPerTick;
		unsigned at = std::min((unsigned)pos, r->frames);
		if (at > frame) break;
		r->RenderTo(at);
		r->pos = pos;
		r->lastTick = e.tick;
		r->next++;
		if (e.status == 0xFF) r->samplesPerTick = e.tempo / 1e6 * Rate / r->division;
		else r->Handle(e);
	}
	if (r->next >= r->events.size()) {
		/* let the last notes ring out */
		for (auto& v : r->voices) if (v.on && !v.drum && !v.released) { v.released = true; v.releaseLevel = v.level; v.releaseTime = v.time; }
		r->RenderTo(frame);
		if (frame >= r->frames) r->done = true;
		return r->done;
	}
	r->RenderTo(frame);
	return 0;
}

/* frees the renderer (not the WAV) */
extern "C" void ApexMidiClose(void* state)
{
	delete static_cast<Renderer*>(state);
}
