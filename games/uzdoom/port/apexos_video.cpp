/*
** apexos_video.cpp - UZDoom on ApexOS: the game window and a frame buffer drawn
** entirely by the processor.
**
** ApexOS has no OpenGL 3 or Vulkan, so UZDoom runs its software renderer in true
** colour (vid_rendermode 1) straight into this frame buffer's canvas, as it once did
** with "softpoly". Everything 2D (menus, the status bar, the console, text) comes as
** the 2D drawer's list of triangles, which are drawn here with the same rules the
** hardware renderers' 2D shader follows: texture modes, translations, overlay
** colours, desaturation, special colormaps and blend styles.
**
** SPDX-License-Identifier: GPL-3.0-or-later
*/

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdio.h>
#include <vector>
#include <algorithm>

#include "c_cvars.h"
#include "engineerrors.h"
#include "i_video.h"
#include "m_argv.h"
#include "printf.h"
#include "v_video.h"
#include "v_2ddrawer.h"
#include "v_draw.h"
#include "version.h"
#include "textures.h"
#include "hw_ihwtexture.h"
#include "hw_renderstate.h"
#include "flatvertices.h"
#include "palutil.h"
#include "renderstyle.h"
#include "r_videoscale.h"
#include "apexos_port.h"

EXTERN_CVAR(Bool, vid_vsync)
EXTERN_CVAR(Int, vid_defwidth)
EXTERN_CVAR(Int, vid_defheight)

// the OpenGL renderer's settings other code still refers to
CVAR(Int, gl_multisample, 0, CVAR_ARCHIVE | CVAR_GLOBALCONFIG)
void UpdateVRModes(bool considerQuadBuffered) {}
void PrintVRAM_NV(FString &out) {}
void PrintVRAM_ATI(FString &out) {}

IVideo *Video;

// ============================================================================
// the window
// ============================================================================

namespace
{
	int Win;
	bool Keys[256];
	std::vector<uint32_t> StatusPixels;
}

int ApexPort::ExistingWindow() { return Win; }

int ApexPort::Window()
{
	if (Win) return Win;
	int w = win_w, h = win_h;
	int sw = 0, sh = 0;
	ApexScreenGetSize(&sw, &sh);
	if (w < VID_MIN_WIDTH || h < VID_MIN_HEIGHT)
	{
		// 4:3, as big as fits comfortably
		w = 800; h = 600;
		if (sw >= 1280 && sh >= 1000) { w = 1024; h = 768; }
		if (sw > 0 && w > sw - 40) { w = sw - 40; h = w * 3 / 4; }
	}
	FString caption;
	caption.Format(GAMENAME " %s", GetVersionString());
	Win = ApexWinCreate(caption.GetChars(), w, h, 0);
	if (!Win) I_FatalError("Could not make the game window.");

	char path[PATH_MAX];
	ssize_t n = readlink("/proc/self/exe", path, sizeof(path) - 16);
	while (n > 0 && path[n - 1] != '/') n--;
	if (n > 0)
	{
		memcpy(path + n, "UZDOOM16.AIM", 13);
		ApexWinSetIcon(Win, path);
	}
	if (vid_fullscreen) ApexWinSetFullscreen(Win, 1);
	return Win;
}

void ApexPort::CloseWindow()
{
	if (Win)
	{
		ApexWinCaptureMouse(Win, 0);
		ApexWinDestroy(Win);
		Win = 0;
	}
}

void ApexPort::GetClientSize(int &w, int &h)
{
	w = h = 0;
	if (Win) ApexWinGetSize(Win, &w, &h);
	if (w <= 0 || h <= 0) { w = 640; h = 480; }
}

bool ApexPort::IsKeyDown(int dik) { return dik >= 0 && dik < 256 && Keys[dik]; }
void ApexPort::SetKeyDown(int dik, bool down) { if (dik >= 0 && dik < 256) Keys[dik] = down; }
bool ApexPort::HasFocus() { return Win && ApexWinHasFocus(Win); }

// the startup screen: a dark window with a progress bar
void ApexPort::ShowStatus(const char *text, int pos, int max)
{
	int win = Window();
	int w, h;
	GetClientSize(w, h);
	StatusPixels.assign((size_t)w * h, 0x101418);
	int bw = w * 2 / 3, bh = 12, bx = (w - bw) / 2, by = h * 3 / 4;
	int fill = max > 0 ? (int)((int64_t)bw * pos / max) : 0;
	for (int y = by - 2; y < by + bh + 2; y++)
		for (int x = bx - 2; x < bx + bw + 2; x++)
		{
			uint32_t c = 0x50565e;
			if (y >= by && y < by + bh && x >= bx && x < bx + bw)
				c = x - bx < fill ? 0xc83c28 - (y - by) * 0x060100 : 0x202428;
			StatusPixels[(size_t)y * w + x] = c;
		}
	ApexWinPresent(win, StatusPixels.data(), w, h, w);
}

void I_SetWindowTitle(const char* caption)
{
	int win = ApexPort::ExistingWindow();
	if (!win) return;
	if (caption) ApexWinSetTitle(win, caption);
	else
	{
		FString c;
		c.Format(GAMENAME " %s", GetVersionString());
		ApexWinSetTitle(win, c.GetChars());
	}
}

// ============================================================================
// buffers: plain memory, as the hardware renderers' buffers would be mapped
// ============================================================================

class ApexBuffer : public IVertexBuffer, public IIndexBuffer, public IDataBuffer
{
	std::vector<uint8_t> mem;
public:
	void SetData(size_t size, const void *data, BufferUsageType type) override
	{
		mem.resize(size);
		if (data && size) memcpy(mem.data(), data, size);
		buffersize = size;
		map = mem.data();
	}
	void SetSubData(size_t offset, size_t size, const void *data) override
	{
		if (offset + size > mem.size()) return;
		memcpy(mem.data() + offset, data, size);
	}
	void *Lock(unsigned int size) override
	{
		if (size > mem.size()) { mem.resize(size); buffersize = size; }
		map = mem.data();
		return map;
	}
	void Unlock() override {}
	void Resize(size_t newsize) override
	{
		mem.resize(newsize);
		buffersize = newsize;
		map = mem.data();
	}
	void SetFormat(int numBindingPoints, int numAttributes, size_t stride, const FVertexBufferAttribute *attrs) override {}
	void BindRange(FRenderState *state, size_t start, size_t length) override {}
	const uint8_t *Data() const { return mem.data(); }
	size_t Bytes() const { return mem.size(); }
};

// ============================================================================
// the render state the hardware renderer's entry point wants to exist
// ============================================================================

class ApexRenderState : public FRenderState
{
public:
	void ClearScreen() override {}
	void Draw(int dt, int index, int count, bool apply) override {}
	void DrawIndexed(int dt, int index, int count, bool apply) override {}
	bool SetDepthClamp(bool on) override { return false; }
	void SetDepthMask(bool on) override {}
	void SetDepthFunc(int func) override {}
	void SetDepthRange(float min, float max) override {}
	void SetColorMask(bool r, bool g, bool b, bool a) override {}
	void SetStencil(int offs, int op, int flags) override {}
	void SetCulling(int mode) override {}
	void EnableClipDistance(int num, bool state) override {}
	void Clear(int targets) override {}
	void EnableStencil(bool on) override {}
	void SetScissor(int x, int y, int w, int h) override {}
	void SetViewport(int x, int y, int w, int h) override {}
	void EnableDepthTest(bool on) override {}
	void EnableMultisampling(bool on) override {}
	void EnableLineSmooth(bool on) override {}
	void EnableDrawBuffers(int count, bool apply) override {}
};

// ============================================================================
// textures: each one's picture, as 32-bit pixels, made the first time it's drawn
// ============================================================================

class ApexHWTexture : public IHardwareTexture
{
public:
	int W = 0, H = 0;
	bool Ready = false;
	std::vector<uint32_t> Px;

	void AllocateBuffer(int w, int h, int texelsize) override
	{
		W = w; H = h;
		Px.assign((size_t)w * h, 0);
		bufferpitch = w;
	}
	uint8_t *MapBuffer() override { return (uint8_t *)Px.data(); }
	unsigned int CreateTexture(unsigned char *buffer, int w, int h, int texunit, bool mipmap, const char *name) override
	{
		if (buffer)
		{
			W = w; H = h;
			Px.resize((size_t)w * h);
			memcpy(Px.data(), buffer, (size_t)w * h * 4);
		}
		Ready = true;
		return 1;
	}
};

// ============================================================================
// the frame buffer
// ============================================================================

class ApexFrameBuffer : public DFrameBuffer
{
	typedef DFrameBuffer Super;
	std::unique_ptr<DCanvas> Canvas;
	ApexRenderState State;
	std::vector<uint32_t> Scaled;
	bool Fullscreen = false;

public:
	ApexFrameBuffer(bool fullscreen) : DFrameBuffer(vid_defwidth, vid_defheight)
	{
		ApexPort::Window();
		Fullscreen = fullscreen;
		int w, h;
		ApexPort::GetClientSize(w, h);
		SetVirtualSize(w, h);
	}

	~ApexFrameBuffer()
	{
		delete mVertexData;
		mVertexData = nullptr;
	}

	void InitializeState() override
	{
		vendorstring = "ApexOS";
		hwcaps = 0;
		glslversion = 0;
		mPipelineNbr = 1;
		SetViewportRects(nullptr);
		mVertexData = new FFlatVertexBuffer(GetWidth(), GetHeight(), 1);
		Canvas.reset(new DCanvas(GetWidth(), GetHeight(), true));
	}

	bool IsPoly() override { return true; }
	DCanvas *GetCanvas() override { return Canvas.get(); }
	FRenderState *RenderState() override { return &State; }
	const char *DeviceName() const override { return "ApexOS software"; }

	IHardwareTexture *CreateHardwareTexture(int numchannels) override { return new ApexHWTexture; }
	IVertexBuffer *CreateVertexBuffer() override { return new ApexBuffer; }
	IIndexBuffer *CreateIndexBuffer() override { return new ApexBuffer; }
	IDataBuffer *CreateDataBuffer(int bindingpoint, bool ssbo, bool needsresize) override { return new ApexBuffer; }

	int GetClientWidth() override { int w, h; ApexPort::GetClientSize(w, h); return w; }
	int GetClientHeight() override { int w, h; ApexPort::GetClientSize(w, h); return h; }
	bool IsFullscreen() override { return ApexPort::ExistingWindow() && ApexWinIsFullscreen(ApexPort::ExistingWindow()); }

	void ToggleFullscreen(bool yes) override
	{
		ApexWinSetFullscreen(ApexPort::Window(), yes);
	}

	void SetWindowSize(int w, int h) override
	{
		if (w < VID_MIN_WIDTH || h < VID_MIN_HEIGHT) { w = VID_MIN_WIDTH; h = VID_MIN_HEIGHT; }
		win_w = w;
		win_h = h;
		if (vid_fullscreen) vid_fullscreen = false;
		else ApexWinSetSize(ApexPort::Window(), w, h);
	}

	void SetVSync(bool vsync) override {}

	void BeginFrame() override
	{
		SetViewportRects(nullptr);
		if (Canvas->GetWidth() != GetWidth() || Canvas->GetHeight() != GetHeight())
			Canvas->Resize(GetWidth(), GetHeight(), false);
		uint8_t *p = Canvas->GetPixels();
		for (int y = 0; y < Canvas->GetHeight(); y++)
			memset(p + (size_t)y * Canvas->GetPitch() * 4, 0, Canvas->GetWidth() * 4);
	}

	// the 3D view's palette effects that the hardware does after drawing
	void PostProcessScene(bool swscene, int fixedcm, float flash, const std::function<void()> &afterBloomDrawEndScene2D) override
	{
		if (fixedcm >= CM_FIRSTSPECIALCOLORMAP && fixedcm < CM_MAXCOLORMAP)
		{
			const FSpecialColormap &scm = SpecialColormaps[fixedcm - CM_FIRSTSPECIALCOLORMAP];
			int lut[3][256];
			for (int c = 0; c < 3; c++)
				for (int g = 0; g < 256; g++)
				{
					float v = (scm.ColorizeStart[c] + (scm.ColorizeEnd[c] - scm.ColorizeStart[c]) * g / 255.f) * 255.f;
					lut[c][g] = (int)clamp(v, 0.f, 255.f);
				}
			IntRect r = mSceneViewport;
			int x0 = max(r.left, 0), x1 = min(r.left + r.width, Canvas->GetWidth());
			int y0 = max(r.top, 0), y1 = min(r.top + r.height, Canvas->GetHeight());
			for (int y = y0; y < y1; y++)
			{
				uint32_t *row = (uint32_t *)Canvas->GetPixels() + (size_t)y * Canvas->GetPitch();
				for (int x = x0; x < x1; x++)
				{
					uint32_t px = row[x];
					int g = (((px >> 16) & 255) * 77 + ((px >> 8) & 255) * 143 + (px & 255) * 37) >> 8;
					row[x] = (lut[0][g] << 16) | (lut[1][g] << 8) | lut[2][g];
				}
			}
		}
		if (afterBloomDrawEndScene2D) afterBloomDrawEndScene2D();
	}

	void Draw2D() override;

	void Update() override
	{
		Draw2D();
		twod->Clear();
		FPSLimit();
		Present();
		Super::Update();
	}

	void Present()
	{
		int cw, ch;
		ApexPort::GetClientSize(cw, ch);
		int w = Canvas->GetWidth(), h = Canvas->GetHeight();
		const uint32_t *src = (const uint32_t *)Canvas->GetPixels();
		int pitch = Canvas->GetPitch();
		IntRect lb = mOutputLetterbox;
		if (cw == w && ch == h && lb.left == 0 && lb.top == 0 && lb.width == w && lb.height == h)
		{
			ApexWinPresent(ApexPort::Window(), src, w, h, pitch);
			return;
		}
		// scaled into the window's letterbox
		Scaled.assign((size_t)cw * ch, 0);
		if (lb.width > 0 && lb.height > 0)
		{
			std::vector<int> xs(lb.width);
			for (int x = 0; x < lb.width; x++) xs[x] = (int)((int64_t)x * w / lb.width);
			for (int y = 0; y < lb.height; y++)
			{
				int dy = lb.top + y;
				if (dy < 0 || dy >= ch) continue;
				const uint32_t *srow = src + (size_t)((int64_t)y * h / lb.height) * pitch;
				uint32_t *drow = Scaled.data() + (size_t)dy * cw;
				for (int x = 0; x < lb.width; x++)
				{
					int dx = lb.left + x;
					if (dx >= 0 && dx < cw) drow[dx] = srow[xs[x]];
				}
			}
		}
		ApexWinPresent(ApexPort::Window(), Scaled.data(), cw, ch, cw);
	}

	TArray<uint8_t> GetScreenshotBuffer(int &pitch, ESSType &color_type, float &gamma) override
	{
		int w = Canvas->GetWidth(), h = Canvas->GetHeight();
		TArray<uint8_t> out(w * h * 3, true);
		for (int y = 0; y < h; y++)
		{
			const uint32_t *row = (const uint32_t *)Canvas->GetPixels() + (size_t)y * Canvas->GetPitch();
			for (int x = 0; x < w; x++)
			{
				uint8_t *d = &out[(y * w + x) * 3];
				d[0] = row[x] >> 16; d[1] = row[x] >> 8; d[2] = row[x];
			}
		}
		pitch = w * 3;
		color_type = SS_RGB;
		gamma = 1.f;
		return out;
	}

	// a picture of the screen, for saved games: what was last drawn, scaled
	void CopyScreenToBuffer(int width, int height, uint8_t *buffer) override
	{
		int w = Canvas->GetWidth(), h = Canvas->GetHeight();
		for (int y = 0; y < height; y++)
		{
			// rows go bottom to top, as OpenGL reads them
			const uint32_t *row = (const uint32_t *)Canvas->GetPixels() + (size_t)((height - 1 - y) * h / height) * Canvas->GetPitch();
			for (int x = 0; x < width; x++)
			{
				uint32_t p = row[x * w / width];
				uint8_t *d = buffer + (y * width + x) * 3;
				d[0] = p >> 16; d[1] = p >> 8; d[2] = p;
			}
		}
	}

	// screen wipes: copies of the screen before and after
	FTexture *WipeScreen()
	{
		int w = Canvas->GetWidth(), h = Canvas->GetHeight();
		auto tex = new FWrapperTexture(w, h, 1);
		auto sys = static_cast<ApexHWTexture *>(tex->GetSystemTexture());
		sys->AllocateBuffer(w, h, 4);
		for (int y = 0; y < h; y++)
			memcpy(&sys->Px[(size_t)y * w], (const uint32_t *)Canvas->GetPixels() + (size_t)y * Canvas->GetPitch(), w * 4);
		for (auto &p : sys->Px) p |= 0xff000000;
		sys->Ready = true;
		return tex;
	}
	// our copies of the screen are top to bottom, not upside down like an OpenGL render target's
	bool RenderTextureIsFlipped() const override { return false; }
	FTexture *WipeStartScreen() override { return WipeScreen(); }
	FTexture *WipeEndScreen() override
	{
		Draw2D();
		twod->Clear();
		return WipeScreen();
	}

private:
	struct Vtx { float x, y, u, v; int r, g, b, a; };
	struct Shade
	{
		const ApexHWTexture *tex;
		bool wrap;
		int mode;                       // ETexMode
		bool fixedcm; int cmStart[3], cmEnd[3];
		int desat;
		int ovr, ovg, ovb;
		int light;
		int op, src, dst;
		int clipx0, clipy0, clipx1, clipy1;
	};
	void DrawTriangle(const Vtx &a, const Vtx &b, const Vtx &c, const Shade &s);
	void DrawLine(const Vtx &a, const Vtx &b, const Shade &s);
	inline void PutPixel(uint32_t *dst, int r, int g, int b, int al, const Shade &s);
	inline void ShadePixel(uint32_t *dst, float u, float v, int vr, int vg, int vb, int va, const Shade &s);
};

static inline int BlendFactor(int sel, int sa, int sc, int dc)
{
	switch (sel)
	{
	case STYLEALPHA_Zero: return 0;
	case STYLEALPHA_One: return 256;
	case STYLEALPHA_Src: return sa + (sa >> 7);
	case STYLEALPHA_InvSrc: return 256 - (sa + (sa >> 7));
	case STYLEALPHA_SrcCol: return sc + (sc >> 7);
	case STYLEALPHA_InvSrcCol: return 256 - (sc + (sc >> 7));
	case STYLEALPHA_DstCol: return dc + (dc >> 7);
	case STYLEALPHA_InvDstCol: return 256 - (dc + (dc >> 7));
	case STYLEALPHA_Dst: return 256;          // the canvas is opaque
	default: return 0;                        // InvDst
	}
}

inline void ApexFrameBuffer::PutPixel(uint32_t *dst, int r, int g, int b, int al, const Shade &s)
{
	uint32_t d = *dst;
	int dr = (d >> 16) & 255, dg = (d >> 8) & 255, db = d & 255;
	if (s.op == STYLEOP_Add && s.src == STYLEALPHA_Src && s.dst == STYLEALPHA_InvSrc)
	{
		int f = al + (al >> 7);
		r = dr + (((r - dr) * f) >> 8);
		g = dg + (((g - dg) * f) >> 8);
		b = db + (((b - db) * f) >> 8);
	}
	else
	{
		int c[3] = { r, g, b }, dc[3] = { dr, dg, db }, o[3];
		for (int i = 0; i < 3; i++)
		{
			int sf = BlendFactor(s.src, al, c[i], dc[i]), df = BlendFactor(s.dst, al, c[i], dc[i]);
			int sv = c[i] * sf, dv = dc[i] * df, v;
			if (s.op == STYLEOP_Sub) v = sv - dv;
			else if (s.op == STYLEOP_RevSub) v = dv - sv;
			else v = sv + dv;
			v >>= 8;
			o[i] = v < 0 ? 0 : v > 255 ? 255 : v;
		}
		r = o[0]; g = o[1]; b = o[2];
	}
	*dst = (r << 16) | (g << 8) | b;
}

inline void ApexFrameBuffer::ShadePixel(uint32_t *dst, float u, float v, int vr, int vg, int vb, int va, const Shade &s)
{
	int r = 255, g = 255, b = 255, a = 255;
	if (s.tex)
	{
		int tw = s.tex->W, th = s.tex->H;
		int tx = (int)floorf(u * tw), ty = (int)floorf(v * th);
		if (s.mode == TM_CLAMPY && (v < 0.f || v > 1.f)) return;
		if (s.wrap)
		{
			tx %= tw; if (tx < 0) tx += tw;
			ty %= th; if (ty < 0) ty += th;
		}
		else
		{
			tx = tx < 0 ? 0 : tx >= tw ? tw - 1 : tx;
			ty = ty < 0 ? 0 : ty >= th ? th - 1 : ty;
		}
		uint32_t t = s.tex->Px[(size_t)ty * tw + tx];
		b = t & 255; g = (t >> 8) & 255; r = (t >> 16) & 255; a = t >> 24;
	}
	if (s.fixedcm)
	{
		int gray = (r * 77 + g * 143 + b * 37) >> 8;
		r = s.cmStart[0] + (((s.cmEnd[0] - s.cmStart[0]) * gray) >> 8);
		g = s.cmStart[1] + (((s.cmEnd[1] - s.cmStart[1]) * gray) >> 8);
		b = s.cmStart[2] + (((s.cmEnd[2] - s.cmStart[2]) * gray) >> 8);
		r = clamp(r, 0, 255); g = clamp(g, 0, 255); b = clamp(b, 0, 255);
	}
	else switch (s.mode)
	{
	case TM_STENCIL: r = g = b = 255; break;
	case TM_OPAQUE: a = 255; break;
	case TM_INVERSE: r = 255 - r; g = 255 - g; b = 255 - b; break;
	case TM_ALPHATEXTURE: a = (((r * 77 + g * 143 + b * 37) >> 8) * a) / 255; r = g = b = 255; break;
	case TM_INVERTOPAQUE: r = 255 - r; g = 255 - g; b = 255 - b; a = 255; break;
	default: break;
	}
	if (s.desat)
	{
		int gray = (r * 77 + g * 143 + b * 37) >> 8;
		r += ((gray - r) * s.desat) >> 8;
		g += ((gray - g) * s.desat) >> 8;
		b += ((gray - b) * s.desat) >> 8;
	}
	r = (r * vr * s.light) / (255 * 255) + s.ovr;
	g = (g * vg * s.light) / (255 * 255) + s.ovg;
	b = (b * vb * s.light) / (255 * 255) + s.ovb;
	a = a * va / 255;
	if (a <= 0) return;
	PutPixel(dst, r > 255 ? 255 : r, g > 255 ? 255 : g, b > 255 ? 255 : b, a, s);
}

void ApexFrameBuffer::DrawTriangle(const Vtx &a, const Vtx &b, const Vtx &c, const Shade &s)
{
	float area = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
	if (fabsf(area) < 1e-6f) return;
	float minx = std::min({ a.x, b.x, c.x }), maxx = std::max({ a.x, b.x, c.x });
	float miny = std::min({ a.y, b.y, c.y }), maxy = std::max({ a.y, b.y, c.y });
	int y0 = std::max((int)ceilf(miny - 0.5f), s.clipy0), y1 = std::min((int)ceilf(maxy - 0.5f), s.clipy1);
	int xlim0 = std::max((int)floorf(minx), s.clipx0), xlim1 = std::min((int)ceilf(maxx), s.clipx1);
	if (y0 >= y1 || xlim0 >= xlim1) return;

	// attribute gradients: attr = attr(a) + dx * (x - a.x) + dy * (y - a.y)
	float inv = 1.f / area;
	auto grad = [&](float fa, float fb, float fc, float &dx, float &dy)
	{
		dx = ((fb - fa) * (c.y - a.y) - (fc - fa) * (b.y - a.y)) * inv;
		dy = ((fc - fa) * (b.x - a.x) - (fb - fa) * (c.x - a.x)) * inv;
	};
	float dudx, dudy, dvdx, dvdy, drdx, drdy, dgdx, dgdy, dbdx, dbdy, dadx, dady;
	grad(a.u, b.u, c.u, dudx, dudy);
	grad(a.v, b.v, c.v, dvdx, dvdy);
	bool flatColor = a.r == b.r && a.r == c.r && a.g == b.g && a.g == c.g && a.b == b.b && a.b == c.b && a.a == b.a && a.a == c.a;
	if (!flatColor)
	{
		grad((float)a.r, (float)b.r, (float)c.r, drdx, drdy);
		grad((float)a.g, (float)b.g, (float)c.g, dgdx, dgdy);
		grad((float)a.b, (float)b.b, (float)c.b, dbdx, dbdy);
		grad((float)a.a, (float)b.a, (float)c.a, dadx, dady);
	}

	// the three edges as half-planes, oriented so the inside is >= 0
	const Vtx *p[3] = { &a, &b, &c };
	float ea[3], eb[3], ec[3];
	float sign = area > 0 ? 1.f : -1.f;
	for (int i = 0; i < 3; i++)
	{
		const Vtx &p0 = *p[i], &p1 = *p[(i + 1) % 3];
		ea[i] = -(p1.y - p0.y) * sign;
		eb[i] = (p1.x - p0.x) * sign;
		ec[i] = -(ea[i] * p0.x + eb[i] * p0.y);
	}

	uint32_t *pixels = (uint32_t *)Canvas->GetPixels();
	int pitch = Canvas->GetPitch();
	for (int y = y0; y < y1; y++)
	{
		float py = y + 0.5f;
		float xl = -1e30f, xr = 1e30f;
		bool empty = false;
		for (int i = 0; i < 3; i++)
		{
			float k = eb[i] * py + ec[i];
			if (ea[i] > 1e-9f) xl = std::max(xl, -k / ea[i]);
			else if (ea[i] < -1e-9f) xr = std::min(xr, -k / ea[i]);
			else if (k < 0) { empty = true; break; }
		}
		if (empty) continue;
		int x0 = std::max((int)ceilf(xl - 0.5f), xlim0), x1 = std::min((int)ceilf(xr - 0.5f), xlim1);
		if (x0 >= x1) continue;
		float fx = x0 + 0.5f - a.x, fy = py - a.y;
		float u = a.u + dudx * fx + dudy * fy, v = a.v + dvdx * fx + dvdy * fy;
		uint32_t *row = pixels + (size_t)y * pitch;
		if (flatColor)
		{
			for (int x = x0; x < x1; x++, u += dudx, v += dvdx)
				ShadePixel(row + x, u, v, a.r, a.g, a.b, a.a, s);
		}
		else
		{
			float r = a.r + drdx * fx + drdy * fy, g = a.g + dgdx * fx + dgdy * fy;
			float bb = a.b + dbdx * fx + dbdy * fy, al = a.a + dadx * fx + dady * fy;
			for (int x = x0; x < x1; x++, u += dudx, v += dvdx, r += drdx, g += dgdx, bb += dbdx, al += dadx)
				ShadePixel(row + x, u, v, (int)r, (int)g, (int)bb, (int)al, s);
		}
	}
}

void ApexFrameBuffer::DrawLine(const Vtx &a, const Vtx &b, const Shade &s)
{
	int x0 = (int)floorf(a.x), y0 = (int)floorf(a.y), x1 = (int)floorf(b.x), y1 = (int)floorf(b.y);
	int dx = abs(x1 - x0), dy = -abs(y1 - y0), sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, err = dx + dy;
	uint32_t *pixels = (uint32_t *)Canvas->GetPixels();
	int pitch = Canvas->GetPitch();
	for (int n = 0; n < 100000; n++)
	{
		if (x0 >= s.clipx0 && x0 < s.clipx1 && y0 >= s.clipy0 && y0 < s.clipy1)
			ShadePixel(pixels + (size_t)y0 * pitch + x0, 0.5f, 0.5f, a.r, a.g, a.b, a.a, s);
		if (x0 == x1 && y0 == y1) break;
		int e2 = 2 * err;
		if (e2 >= dy) { err += dy; x0 += sx; }
		if (e2 <= dx) { err += dx; y0 += sy; }
	}
}

void ApexFrameBuffer::Draw2D()
{
	F2DDrawer *drawer = twod;
	auto &vertices = drawer->mVertices;
	auto &indices = drawer->mIndices;
	auto &commands = drawer->mData;
	if (commands.Size() == 0) return;
	if (Canvas->GetWidth() != GetWidth() || Canvas->GetHeight() != GetHeight())
		Canvas->Resize(GetWidth(), GetHeight(), false);
	int cw = Canvas->GetWidth(), ch = Canvas->GetHeight();

	for (auto &cmd : commands)
	{
		if (cmd.isSpecial != SpecialDrawCommand::NotSpecial) continue;   // no stencil
		if (cmd.mRenderStyle.BlendOp == STYLEOP_None) continue;

		Shade s = {};
		s.mode = cmd.mDrawMode;
		s.wrap = (cmd.mFlags & F2DDrawer::DTF_Wrap) != 0;
		s.desat = cmd.mDesaturate > 0 ? std::min(cmd.mDesaturate, 255) + 1 : 0;
		s.ovr = cmd.mColor1.r; s.ovg = cmd.mColor1.g; s.ovb = cmd.mColor1.b;
		s.light = (cmd.mFlags & F2DDrawer::DTF_Indexed) ? cmd.mLightLevel : 255;
		s.op = cmd.mRenderStyle.BlendOp & 15;
		s.src = cmd.mRenderStyle.SrcAlpha % STYLEALPHA_MAX;
		s.dst = cmd.mRenderStyle.DestAlpha % STYLEALPHA_MAX;
		if (s.op > STYLEOP_RevSub) { s.op = STYLEOP_Add; s.src = STYLEALPHA_DstCol; s.dst = STYLEALPHA_InvSrc; }
		if (cmd.mSpecialColormap[0].a != 0)
		{
			s.fixedcm = true;
			PalEntry st = cmd.mSpecialColormap[0], en = cmd.mSpecialColormap[1];
			s.cmStart[0] = st.r * 2; s.cmStart[1] = st.g * 2; s.cmStart[2] = st.b * 2;
			s.cmEnd[0] = en.r * 2; s.cmEnd[1] = en.g * 2; s.cmEnd[2] = en.b * 2;
			s.ovr = s.ovg = s.ovb = 0;
		}
		s.clipx0 = 0; s.clipy0 = 0; s.clipx1 = cw; s.clipy1 = ch;
		if (cmd.mFlags & F2DDrawer::DTF_Scissor)
		{
			s.clipx0 = std::max(s.clipx0, cmd.mScissor[0]);
			s.clipy0 = std::max(s.clipy0, cmd.mScissor[1]);
			s.clipx1 = std::min(s.clipx1, cmd.mScissor[2]);
			s.clipy1 = std::min(s.clipy1, cmd.mScissor[3]);
			if (s.clipx0 >= s.clipx1 || s.clipy0 >= s.clipy1) goto done;
		}

		if (cmd.mTexture != nullptr && cmd.mTexture->isValid())
		{
			FTexture *t = cmd.mTexture->GetTexture();
			if (cmd.mTexture->GetUseType() == ETextureType::SWCanvas)
			{
				auto sys = static_cast<ApexHWTexture *>(static_cast<FWrapperTexture *>(t)->GetSystemTexture());
				if (!sys || !sys->Ready || sys->W <= 0) goto done;
				s.tex = sys;
			}
			else if (t->isHardwareCanvas())
			{
				goto done;   // camera textures aren't drawn in 2D here
			}
			else
			{
				int tr = cmd.mTranslationId.index();
				auto hw = static_cast<ApexHWTexture *>(t->GetHardwareTexture(tr, 0));
				if (!hw->Ready)
				{
					FTextureBuffer tb = t->CreateTexBuffer(tr, 0);
					if (tb.mBuffer && tb.mWidth > 0 && tb.mHeight > 0)
						hw->CreateTexture(tb.mBuffer, tb.mWidth, tb.mHeight, 0, false, "2d");
					else
						hw->Ready = true;
				}
				if (hw->W <= 0) goto done;
				s.tex = hw;
			}
		}

		{
			const F2DDrawer::TwoDVertex *vb = vertices.Size() ? &vertices[0] : nullptr;
			const int *ib = indices.Size() ? &indices[0] : nullptr;
			int vcount = vertices.Size(), first = cmd.mIndexIndex, count = cmd.mIndexCount;
			if (cmd.shape2DBufInfo != nullptr)
			{
				auto objs = cmd.shape2DBufInfo->buffers[cmd.shape2DBufIndex].GetBufferObjects();
				auto vbuf = static_cast<ApexBuffer *>(objs.first);
				auto ibuf = static_cast<ApexBuffer *>(objs.second);
				vb = (const F2DDrawer::TwoDVertex *)vbuf->Data();
				ib = (const int *)ibuf->Data();
				vcount = (int)(vbuf->Bytes() / sizeof(F2DDrawer::TwoDVertex));
				first = 0;
				count = cmd.shape2DIndexCount;
			}
			auto get = [&](int i) -> Vtx
			{
				const F2DDrawer::TwoDVertex &tv = vb[i];
				Vtx o;
				o.x = tv.x; o.y = tv.y;
				if (cmd.useTransform)
				{
					auto &m = cmd.transform;
					o.x = (float)(m.Cells[0][0] * tv.x + m.Cells[0][1] * tv.y + m.Cells[0][2]);
					o.y = (float)(m.Cells[1][0] * tv.x + m.Cells[1][1] * tv.y + m.Cells[1][2]);
				}
				o.u = tv.u; o.v = tv.v;
				o.r = tv.color0.r; o.g = tv.color0.g; o.b = tv.color0.b; o.a = tv.color0.a;
				return o;
			};
			if (vb)
			{
				if (cmd.shape2DBufInfo != nullptr || cmd.mType == F2DDrawer::DrawTypeTriangles)
				{
					for (int i = 0; i + 2 < count && ib; i += 3)
					{
						int i0 = ib[first + i], i1 = ib[first + i + 1], i2 = ib[first + i + 2];
						if (i0 < 0 || i1 < 0 || i2 < 0 || i0 >= vcount || i1 >= vcount || i2 >= vcount) continue;
						DrawTriangle(get(i0), get(i1), get(i2), s);
					}
				}
				else if (cmd.mType == F2DDrawer::DrawTypeLines)
				{
					for (int i = 0; i + 1 < cmd.mVertCount; i += 2)
						DrawLine(get(cmd.mVertIndex + i), get(cmd.mVertIndex + i + 1), s);
				}
				else if (cmd.mType == F2DDrawer::DrawTypePoints)
				{
					for (int i = 0; i < cmd.mVertCount; i++)
					{
						Vtx v = get(cmd.mVertIndex + i);
						DrawLine(v, v, s);
					}
				}
			}
		}
	done:
		if (cmd.shape2DBufInfo != nullptr)
		{
			if (cmd.shape2DCommandCounter == cmd.shape2DBufInfo->lastCommand)
			{
				cmd.shape2DBufInfo->lastCommand = -1;
				if (cmd.shape2DBufInfo->bufIndex > 0)
				{
					cmd.shape2DBufInfo->needsVertexUpload = true;
					cmd.shape2DBufInfo->buffers.Clear();
					cmd.shape2DBufInfo->bufIndex = -1;
				}
			}
			cmd.shape2DBufInfo->uploadedOnce = false;
		}
	}
	drawer->mIsFirstPass = false;
}

// ============================================================================
// the video system
// ============================================================================

class ApexVideo : public IVideo
{
public:
	DFrameBuffer *CreateFrameBuffer() override
	{
		return new ApexFrameBuffer(vid_fullscreen);
	}
	void DumpAdapters() override
	{
		int w = 0, h = 0;
		ApexScreenGetSize(&w, &h);
		Printf("0. ApexOS display [%dx%d]\n", w, h);
	}
};

void I_InitGraphics()
{
	Video = new ApexVideo;
}

void I_ShutdownGraphics()
{
	if (screen)
	{
		DFrameBuffer *s = screen;
		screen = nullptr;
		delete s;
	}
	delete Video;
	Video = nullptr;
}
