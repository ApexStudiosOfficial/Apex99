/*
 * fp_vector.c - SVG pictures (Milestone 31): Mikko Mononen's NanoSVG parses them and its rasterizer
 * draws them (apexwin/ext/nanosvg.h and nanosvgrast.h, zlib licence; see docs/licenses). Paths,
 * shapes, strokes, solid and gradient fills; no text or filters. Built with the codecs' small libc,
 * plus the few extra pieces NanoSVG wants, here.
 */
#include <stddef.h>
#include <stdarg.h>
#include "fp_codec.h"

/* ------------------------------------------------------------ what NanoSVG needs */
char  *strstr(const char *h, const char *n);
char  *strchr(const char *s, int c);
char  *strncpy(char *d, const char *s, size_t n);
double atan2(double y, double x);
float  acosf(float x);
float  atan2f(float y, float x);
float  ceilf(float x);
float  fmodf(float x, float y);
float  roundf(float x);
static float tanf_(float x);

/* realloc without the old size: keep it in front of each block */
typedef union { size_t n; double align; long long l; } VHDR;
static void *VMalloc(size_t n)
{
    VHDR *h = ShCodecAlloc(n + sizeof(VHDR));
    if (!h) return 0;
    h->n = n;
    return h + 1;
}
static void VFree(void *p) { if (p) ShCodecFree((VHDR *)p - 1); }
static void *VRealloc(void *p, size_t n)
{
    if (!p) return VMalloc(n);
    VHDR *h = (VHDR *)p - 1;
    VHDR *g = ShCodecRealloc(h, h->n + sizeof(VHDR), n + sizeof(VHDR));
    if (!g) return 0;
    g->n = n;
    return g + 1;
}

static int IsSp(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }
static int HexV(int c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

static long long VStrtoll(const char *s, char **end, int base)
{
    const char *p = s;
    while (IsSp(*p)) p++;
    int neg = 0;
    if (*p == '+' || *p == '-') neg = *p++ == '-';
    if ((!base || base == 16) && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) { p += 2; base = 16; }
    if (!base) base = 10;
    long long v = 0;
    const char *d = p;
    for (;; p++) {
        int x = HexV(*p);
        if (x < 0 || x >= base) break;
        v = v * base + x;
    }
    if (end) *end = (char *)(p == d ? s : p);
    return neg ? -v : v;
}
static long VStrtol(const char *s, char **end, int base) { return (long)VStrtoll(s, end, base); }

/* the sscanf NanoSVG uses: "%2x", "%1x", "%u" and literal text, spaces matching any run of spaces */
static int VSscanf(const char *s, const char *f, ...)
{
    va_list ap;
    va_start(ap, f);
    int got = 0;
    while (*f) {
        if (IsSp(*f)) { while (IsSp(*f)) f++; while (IsSp(*s)) s++; continue; }
        if (*f != '%') { if (*s != *f) break; s++; f++; continue; }
        f++;
        int width = 0;
        while (*f >= '0' && *f <= '9') width = width * 10 + (*f++ - '0');
        if (!width) width = 64;
        char conv = *f++;
        if (conv == 'x') {
            unsigned v = 0;
            int n = 0;
            while (n < width && HexV(*s) >= 0) { v = v * 16 + (unsigned)HexV(*s); s++; n++; }
            if (!n) break;
            *va_arg(ap, unsigned *) = v;
            got++;
        } else if (conv == 'u' || conv == 'd') {
            while (IsSp(*s)) s++;
            int neg = 0;
            if (*s == '-' || *s == '+') neg = *s++ == '-';
            unsigned v = 0;
            int n = 0;
            while (n < width && *s >= '0' && *s <= '9') { v = v * 10 + (unsigned)(*s - '0'); s++; n++; }
            if (!n) break;
            if (conv == 'u') *va_arg(ap, unsigned *) = neg ? 0u - v : v;
            else *va_arg(ap, int *) = neg ? -(int)v : (int)v;
            got++;
        } else break;
    }
    va_end(ap);
    return got;
}

static void VSwap(char *a, char *b, size_t n) { while (n--) { char t = *a; *a++ = *b; *b++ = t; } }
static void VQsort(void *base, size_t n, size_t sz, int (*cmp)(const void *, const void *))
{
    /* insertion sort: NanoSVG sorts short edge and gradient-stop lists */
    char *b = base;
    for (size_t i = 1; i < n; i++)
        for (size_t j = i; j > 0 && cmp(b + (j - 1) * sz, b + j * sz) > 0; j--) VSwap(b + (j - 1) * sz, b + j * sz, sz);
}

typedef struct VFILE VFILE;
#define FILE VFILE
#define fopen(a, b) ((VFILE *)0)
#define fclose(f) 0
#define fread(p, a, b, f) 0
#define fseek(f, a, b) (-1)
#define ftell(f) 0L
#define fprintf(f, ...) 0
#define printf(...) 0
#define SEEK_END 2
#define SEEK_SET 0

#include <string.h>
#include <stdlib.h>
#include <math.h>
#undef malloc
#undef free
#define malloc VMalloc
#define free VFree
#define realloc VRealloc
#define sscanf VSscanf
#define strtoll VStrtoll
#define strtol VStrtol
#define qsort VQsort
#define tanf tanf_
#define isnan(x) ((x) != (x))
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define NANOSVG_IMPLEMENTATION
#define NANOSVG_ALL_COLOR_KEYWORDS
#include "ext/nanosvg.h"
#define NANOSVGRAST_IMPLEMENTATION
#include "ext/nanosvgrast.h"

static float tanf_(float x) { return sinf(x) / cosf(x); }

/* ------------------------------------------------------------ the codec */
int ApxIsSvg(const unsigned char *Data, int Size)
{
    int n = Size < 2048 ? Size : 2048;
    for (int i = 0; i + 4 <= n; i++)
        if (Data[i] == '<' && (Data[i + 1] == 's' || Data[i + 1] == 'S') && (Data[i + 2] == 'v' || Data[i + 2] == 'V') &&
            (Data[i + 3] == 'g' || Data[i + 3] == 'G')) return 1;
    return 0;
}

/* Width/Height: the size wanted (0 = the picture's own, at most MaxSide on a side) */
int ApxDecodeSvg(const unsigned char *Data, int Size, int Width, int Height, ApxImageInfo *Out)
{
    Out->Pixels = 0; Out->Delays = 0; Out->Frames = 0;
    char *text = VMalloc((size_t)Size + 1);
    if (!text) return 0;
    memcpy(text, Data, (size_t)Size);
    text[Size] = 0;
    NSVGimage *img = nsvgParse(text, "px", 96.0f);
    VFree(text);
    if (!img) return 0;
    float iw = img->width > 0 ? img->width : 300, ih = img->height > 0 ? img->height : 150;
    int w = Width, h = Height;
    if (w <= 0 && h <= 0) { w = (int)(iw + 0.5f); h = (int)(ih + 0.5f); }
    else if (w <= 0) w = (int)(ih > 0 ? h * iw / ih + 0.5f : h);
    else if (h <= 0) h = (int)(iw > 0 ? w * ih / iw + 0.5f : w);
    if (w > 2048) { h = h * 2048 / w; w = 2048; }
    if (h > 2048) { w = w * 2048 / h; h = 2048; }
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    float sx = w / iw, sy = h / ih, sc = sx < sy ? sx : sy;
    unsigned char *px = ShCodecAlloc((size_t)w * h * 4);
    NSVGrasterizer *r = nsvgCreateRasterizer();
    if (!px || !r) { if (px) ShCodecFree(px); if (r) nsvgDeleteRasterizer(r); nsvgDelete(img); return 0; }
    memset(px, 0, (size_t)w * h * 4);
    nsvgRasterize(r, img, (w - iw * sc) / 2, (h - ih * sc) / 2, sc, px, w, h, w * 4);
    nsvgDeleteRasterizer(r);
    nsvgDelete(img);
    unsigned int *o = (unsigned int *)px;
    for (int i = 0; i < w * h; i++) {
        unsigned char R = px[i * 4], G = px[i * 4 + 1], B = px[i * 4 + 2], A = px[i * 4 + 3];
        o[i] = ((unsigned int)A << 24) | ((unsigned int)R << 16) | ((unsigned int)G << 8) | B;
    }
    Out->Width = w; Out->Height = h; Out->Frames = 1;
    Out->Pixels = o;
    return 1;
}
