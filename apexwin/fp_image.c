/*
 * fp_image.c - reading PNG, JPEG, GIF (with animation) and BMP pictures, and
 * writing PNG and JPEG, with Sean Barrett's public-domain stb_image and
 * stb_image_write (apexwin/ext). This file is built with the x87 FPU allowed;
 * only the Desktop thread calls it (see fp_math.c).
 */
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_NO_SIMD
#define STBI_NO_THREAD_LOCALS
#define STBI_NO_PSD
#define STBI_NO_TGA
#define STBI_NO_PIC
#define STBI_NO_PNM
#define STBI_ASSERT(x) ((void)0)
#define STBI_MALLOC(n) ShCodecAlloc(n)
#define STBI_FREE(p) ShCodecFree(p)
#define STBI_REALLOC_SIZED(p, o, n) ShCodecRealloc(p, o, n)
#define STB_IMAGE_IMPLEMENTATION
#include "ext/stb_image.h"

#define STBI_WRITE_NO_STDIO
#define STBIW_ASSERT(x) ((void)0)
#define STBIW_MALLOC(n) ShCodecAlloc(n)
#define STBIW_FREE(p) ShCodecFree(p)
#define STBIW_REALLOC_SIZED(p, o, n) ShCodecRealloc(p, o, n)
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "ext/stb_image_write.h"

#include "fp_codec.h"

/* RGBA bytes -> 0xAARRGGBB, in place */
static void ToArgb(unsigned char *p, int n)
{
    unsigned int *o = (unsigned int *)p;
    for (int i = 0; i < n; i++) {
        unsigned char r = p[i * 4], g = p[i * 4 + 1], b = p[i * 4 + 2], a = p[i * 4 + 3];
        o[i] = ((unsigned int)a << 24) | ((unsigned int)r << 16) | ((unsigned int)g << 8) | b;
    }
}

int ApxDecodeImage(const unsigned char *Data, int Size, ApxImageInfo *Out)
{
    Out->Pixels = 0; Out->Delays = 0; Out->Frames = 0;
    int w, h, comp;
    if (ApxIsWebp(Data, Size)) return ApxDecodeWebp(Data, Size, Out);
    if (Size > 6 && !memcmp(Data, "GIF", 3)) {
        int *delays = 0, z = 0;
        stbi_uc *px = stbi_load_gif_from_memory(Data, Size, &delays, &w, &h, &z, &comp, 4);
        if (!px) return 0;
        ToArgb(px, w * h * z);
        Out->Width = w; Out->Height = h; Out->Frames = z;
        Out->Pixels = (unsigned int *)px;
        Out->Delays = delays;
        return 1;
    }
    stbi_uc *px = stbi_load_from_memory(Data, Size, &w, &h, &comp, 4);
    if (!px) return ApxIsSvg(Data, Size) ? ApxDecodeSvg(Data, Size, 0, 0, Out) : 0;
    ToArgb(px, w * h);
    Out->Width = w; Out->Height = h; Out->Frames = 1;
    Out->Pixels = (unsigned int *)px;
    return 1;
}

const char *ApxImageError(void) { return stbi_failure_reason(); }

void ApxFreeImage(ApxImageInfo *I)
{
    if (I->Pixels) stbi_image_free(I->Pixels);
    if (I->Delays) stbi_image_free(I->Delays);
    I->Pixels = 0; I->Delays = 0;
}

static unsigned char *ToRgb(const unsigned int *Argb, int W, int H)
{
    unsigned char *b = ShCodecAlloc((size_t)W * H * 3);
    if (!b) return 0;
    for (int i = 0; i < W * H; i++) { b[i * 3] = (unsigned char)(Argb[i] >> 16); b[i * 3 + 1] = (unsigned char)(Argb[i] >> 8); b[i * 3 + 2] = (unsigned char)Argb[i]; }
    return b;
}

unsigned char *ApxEncodePng(const unsigned int *Argb, int W, int H, int *Len)
{
    unsigned char *rgb = ToRgb(Argb, W, H);
    if (!rgb) return 0;
    unsigned char *out = stbi_write_png_to_mem(rgb, W * 3, W, H, 3, Len);
    ShCodecFree(rgb);
    return out;
}

typedef struct { unsigned char *Buf; int Len, Cap; } MEMOUT;
static void Collect(void *Ctx, void *Data, int Size)
{
    MEMOUT *m = Ctx;
    if (!m->Buf) return;
    if (m->Len + Size > m->Cap) {
        int nc = (m->Len + Size) * 2;
        unsigned char *n = ShCodecRealloc(m->Buf, m->Cap, nc);
        if (!n) { ShCodecFree(m->Buf); m->Buf = 0; return; }
        m->Buf = n; m->Cap = nc;
    }
    memcpy(m->Buf + m->Len, Data, Size);
    m->Len += Size;
}

unsigned char *ApxEncodeJpg(const unsigned int *Argb, int W, int H, int Quality, int *Len)
{
    unsigned char *rgb = ToRgb(Argb, W, H);
    if (!rgb) return 0;
    MEMOUT m = { ShCodecAlloc(65536), 0, 65536 };
    int ok = stbi_write_jpg_to_func(Collect, &m, W, H, 3, rgb, Quality);
    ShCodecFree(rgb);
    if (!ok || !m.Buf) { if (m.Buf) ShCodecFree(m.Buf); return 0; }
    *Len = m.Len;
    return m.Buf;
}
