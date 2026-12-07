/*
 * fp_otf.c - Apex99's OpenType and TrueType fonts (.otf with PostScript/CFF outlines, .ttf with
 * TrueType ones), through stb_truetype (public domain, apexwin/ext). Floating point: built like the
 * other fp_ codecs. The Font Viewer (fontview.c) and anything else that wants a font file's glyphs.
 */
#include "fp_codec.h"
#include <string.h>
#include <math.h>
#define STBTT_malloc(x, u) ((void)(u), ShCodecAlloc(x))
#define STBTT_free(x, u)   ((void)(u), ShCodecFree(x))
#define STBTT_assert(x)    ((void)0)
#define STBTT_ifloor(x)    ((int)floor(x))
#define STBTT_iceil(x)     ((int)ceil(x))
#define STBTT_sqrt(x)      sqrt(x)
#define STBTT_pow(x, y)    pow(x, y)
#define STBTT_fabs(x)      fabs(x)
#define STBTT_cos(x)       cos(x)
#define STBTT_acos(x)      (1.5707963267948966 - (x) - (x) * (x) * (x) / 6)    /* (only the SDF code, which isn't used) */
#define STBTT_fmod(x, y)   ((x) - (y) * floor((x) / (y)))
#define STBTT_strlen(x)    strlen(x)
#define STBTT_memcpy       memcpy
#define STBTT_memset       memset
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "ext/stb_truetype.h"

struct ApxOtf { stbtt_fontinfo Info; unsigned char *Data; };

ApxOtf *ApxOtfOpen(const unsigned char *Data, int Size)
{
    ShFpuEnable();
    if (Size < 12) return 0;
    ApxOtf *f = ShCodecAlloc(sizeof(*f));
    if (!f) return 0;
    memset(f, 0, sizeof(*f));
    f->Data = ShCodecAlloc((size_t)Size);
    if (!f->Data) { ShCodecFree(f); return 0; }
    memcpy(f->Data, Data, (size_t)Size);
    int off = stbtt_GetFontOffsetForIndex(f->Data, 0);
    if (off < 0 || !stbtt_InitFont(&f->Info, f->Data, off)) { ShCodecFree(f->Data); ShCodecFree(f); return 0; }
    return f;
}

void ApxOtfClose(ApxOtf *F) { if (F) { ShCodecFree(F->Data); ShCodecFree(F); } }

int ApxOtfIsCff(ApxOtf *F) { return F && F->Info.cff.size > 0; }

/* a name from the font's name table (1 family, 2 style, 4 full name, 5 version), as plain ASCII */
void ApxOtfName(ApxOtf *F, int Id, char *Out, int Size)
{
    Out[0] = 0;
    if (!F || Size < 2) return;
    static const int plats[][3] = { { 3, 1, 0x409 }, { 3, 0, 0x409 }, { 1, 0, 0 }, { 0, 3, 0 } };
    for (int k = 0; k < 4; k++) {
        int len = 0;
        const char *s = stbtt_GetFontNameString(&F->Info, &len, plats[k][0], plats[k][1], plats[k][2], Id);
        if (!s || !len) continue;
        int n = 0;
        if (plats[k][0] == 1) for (int i = 0; i < len && n + 1 < Size; i++) Out[n++] = s[i];
        else for (int i = 0; i + 1 < len && n + 1 < Size; i += 2) Out[n++] = s[i] ? '?' : (s[i + 1] >= 32 && s[i + 1] < 127 ? s[i + 1] : '?');
        Out[n] = 0;
        return;
    }
}

/* the font's line at PixelHeight: ascent and descent (descent negative), in pixels */
void ApxOtfMetrics(ApxOtf *F, int PixelHeight, int *Ascent, int *Descent)
{
    ShFpuEnable();
    int a, d, g;
    stbtt_GetFontVMetrics(&F->Info, &a, &d, &g);
    float s = stbtt_ScaleForMappingEmToPixels(&F->Info, (float)PixelHeight);
    *Ascent = (int)ceil(a * s);
    *Descent = (int)floor(d * s);
}

/* one character: its coverage (0..255, W x H, free with ShCodecFree), where it sits from the pen
   (XOff, YOff from the baseline) and how far the pen moves, in 1/64 pixel (with the kerning to Next) */
unsigned char *ApxOtfGlyph(ApxOtf *F, int Codepoint, int Next, int PixelHeight, int *W, int *H, int *XOff, int *YOff, int *Advance64)
{
    ShFpuEnable();
    float s = stbtt_ScaleForMappingEmToPixels(&F->Info, (float)PixelHeight);
    int adv, lsb;
    stbtt_GetCodepointHMetrics(&F->Info, Codepoint, &adv, &lsb);
    float a = adv * s;
    if (Next) a += stbtt_GetCodepointKernAdvance(&F->Info, Codepoint, Next) * s;
    *Advance64 = (int)(a * 64.0f + 0.5f);
    return stbtt_GetCodepointBitmap(&F->Info, 0, s, Codepoint, W, H, XOff, YOff);
}
