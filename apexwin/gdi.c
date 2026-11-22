/*
 * gdi.c - ApexWin GDI: 32-bit surfaces, alpha blending, anti-aliased rounded
 * rectangles, the glass material, image blits and blur.
 * Integer-only: the kernel is built without floating point.
 */
#include "apxwin.h"

BOOLEAN IntersectRect(RECT *Out, const RECT *A, const RECT *B)
{
    Out->left = MAX(A->left, B->left);
    Out->top = MAX(A->top, B->top);
    Out->right = MIN(A->right, B->right);
    Out->bottom = MIN(A->bottom, B->bottom);
    if (RectEmpty(Out)) { Out->left = Out->top = Out->right = Out->bottom = 0; return FALSE; }
    return TRUE;
}

VOID UnionRect(RECT *Io, const RECT *Add)
{
    if (RectEmpty(Add)) return;
    if (RectEmpty(Io)) { *Io = *Add; return; }
    Io->left = MIN(Io->left, Add->left);
    Io->top = MIN(Io->top, Add->top);
    Io->right = MAX(Io->right, Add->right);
    Io->bottom = MAX(Io->bottom, Add->bottom);
}

PSURFACE GdiCreateSurface(LONG Width, LONG Height)
{
    PSURFACE s = ExAllocatePoolZero(NonPagedPool, sizeof(SURFACE), 'frSG');
    if (!s) return NULL;
    s->Bits = ExAllocatePoolWithTag(NonPagedPool, Width * Height * 4, 'xpSG');
    if (!s->Bits) { ExFreePool(s); return NULL; }
    s->Width = Width;
    s->Height = Height;
    s->Stride = Width;
    GdiSetClip(s, NULL);
    return s;
}

VOID GdiFreeSurface(PSURFACE S)
{
    if (!S) return;
    ExFreePool(S->Bits);
    ExFreePool(S);
}

VOID GdiSetClip(PSURFACE S, const RECT *Clip)
{
    RECT full = { 0, 0, S->Width, S->Height };
    if (Clip) IntersectRect(&S->Clip, &full, Clip);
    else S->Clip = full;
}

/* ------------------------------------------------------------ blending */
static inline ULONG Blend(ULONG d, ULONG s, ULONG a)
{
    if (a == 0) return d;
    if (a >= 255) return s | 0xFF000000;
    ULONG ia = 255 - a;
    ULONG rb = (s & 0xFF00FF) * a + (d & 0xFF00FF) * ia + 0x800080;
    rb = ((rb + ((rb >> 8) & 0xFF00FF)) >> 8) & 0xFF00FF;
    ULONG g = (s & 0x00FF00) * a + (d & 0x00FF00) * ia + 0x008000;
    g = ((g + ((g >> 8) & 0x00FF00)) >> 8) & 0x00FF00;
    return 0xFF000000 | rb | g;
}

static inline ULONG Mul255(ULONG x, ULONG a) { x = x * a + 128; return (x + (x >> 8)) >> 8; }

/* premultiplied source over destination, with an extra global alpha */
static inline ULONG BlendPremul(ULONG d, ULONG s, ULONG Alpha)
{
    if (Alpha < 255) {
        ULONG rb = (s & 0xFF00FF) * Alpha + 0x800080;
        rb = ((rb + ((rb >> 8) & 0xFF00FF)) >> 8) & 0xFF00FF;
        ULONG ag = ((s >> 8) & 0xFF00FF) * Alpha + 0x800080;
        ag = ((ag + ((ag >> 8) & 0xFF00FF)) >> 8) & 0xFF00FF;
        s = (ag << 8) | rb;
    }
    ULONG a = s >> 24;
    if (a == 0) return d;
    ULONG ia = 255 - a;
    ULONG rb = (d & 0xFF00FF) * ia + 0x800080;
    rb = ((rb + ((rb >> 8) & 0xFF00FF)) >> 8) & 0xFF00FF;
    ULONG g = (d & 0x00FF00) * ia + 0x008000;
    g = ((g + ((g >> 8) & 0x00FF00)) >> 8) & 0x00FF00;
    ULONG orb = (s & 0xFF00FF) + rb;
    ULONG og = (s & 0x00FF00) + g;
    if (orb & 0x01000000) orb |= 0x00FF0000;          /* saturate (rounding slop) */
    if (orb & 0x00000100) orb |= 0x000000FF;
    if (og & 0x00010000) og |= 0x0000FF00;
    return 0xFF000000 | (orb & 0xFF00FF) | (og & 0xFF00);
}

static inline ULONG LerpColor(ULONG a, ULONG b, ULONG t /*0..255*/)
{
    ULONG A = Mul255(GetA(a), 255 - t) + Mul255(GetA(b), t);
    ULONG c = Blend(a, b, t) & 0xFFFFFF;
    return (A << 24) | c;
}

static BOOLEAN ClipRect(PSURFACE S, RECT *R)
{
    return IntersectRect(R, R, &S->Clip);
}

VOID GdiFillRect(PSURFACE S, RECT R, ULONG Color)
{
    RECT c = R;
    if (!ClipRect(S, &c)) return;
    ULONG a = GetA(Color);
    for (LONG y = c.top; y < c.bottom; y++) {
        PULONG row = S->Bits + y * S->Stride;
        if (a == 255)
            for (LONG x = c.left; x < c.right; x++) row[x] = Color;
        else
            for (LONG x = c.left; x < c.right; x++) row[x] = Blend(row[x], Color, a);
    }
}

VOID GdiGradientRect(PSURFACE S, RECT R, ULONG Top, ULONG Bottom)
{
    RECT c = R;
    if (!ClipRect(S, &c)) return;
    LONG h = R.bottom - R.top;
    for (LONG y = c.top; y < c.bottom; y++) {
        ULONG t = h > 1 ? (ULONG)((y - R.top) * 255 / (h - 1)) : 0;
        ULONG col = LerpColor(Top, Bottom, t);
        ULONG a = GetA(col);
        PULONG row = S->Bits + y * S->Stride;
        for (LONG x = c.left; x < c.right; x++) row[x] = Blend(row[x], col, a);
    }
}

/* coverage (0..255) of pixel (px,py) inside a rounded rectangle */
static inline ULONG RrCoverage(LONG px, LONG py, const RECT *R, LONG Rad)
{
    LONG cx, cy;
    if (px < R->left + Rad) cx = R->left + Rad;
    else if (px >= R->right - Rad) cx = R->right - Rad;
    else return 255;
    if (py < R->top + Rad) cy = R->top + Rad;
    else if (py >= R->bottom - Rad) cy = R->bottom - Rad;
    else return 255;
    LONG r8 = Rad * 8, n = 0;
    for (LONG sy = 0; sy < 4; sy++) {
        LONG dy = (py - cy) * 8 + sy * 2 + 1;
        for (LONG sx = 0; sx < 4; sx++) {
            LONG dx = (px - cx) * 8 + sx * 2 + 1;
            if (dx * dx + dy * dy <= r8 * r8) n++;
        }
    }
    return n >= 16 ? 255 : (ULONG)(n * 16);
}

VOID GdiRoundRect(PSURFACE S, RECT R, LONG Radius, ULONG Top, ULONG Bottom)
{
    RECT c = R;
    if (!ClipRect(S, &c)) return;
    LONG h = R.bottom - R.top;
    for (LONG y = c.top; y < c.bottom; y++) {
        ULONG t = h > 1 ? (ULONG)((y - R.top) * 255 / (h - 1)) : 0;
        ULONG col = (Top == Bottom) ? Top : LerpColor(Top, Bottom, t);
        ULONG a = GetA(col);
        PULONG row = S->Bits + y * S->Stride;
        BOOLEAN cornerRow = y < R.top + Radius || y >= R.bottom - Radius;
        for (LONG x = c.left; x < c.right; x++) {
            ULONG cov = cornerRow ? RrCoverage(x, y, &R, Radius) : 255;
            if (cov) row[x] = Blend(row[x], col, Mul255(a, cov));
        }
    }
}

VOID GdiRoundFrame(PSURFACE S, RECT R, LONG Radius, ULONG Color)
{
    RECT c = R;
    if (!ClipRect(S, &c)) return;
    RECT in = { R.left + 1, R.top + 1, R.right - 1, R.bottom - 1 };
    LONG rin = Radius > 1 ? Radius - 1 : 0;
    ULONG a = GetA(Color);
    for (LONG y = c.top; y < c.bottom; y++) {
        PULONG row = S->Bits + y * S->Stride;
        BOOLEAN edgeRow = y <= R.top + Radius || y >= R.bottom - Radius - 1;
        for (LONG x = c.left; x < c.right; x++) {
            if (!edgeRow && x > R.left && x < R.right - 1) { x = R.right - 2; continue; }
            ULONG outer = RrCoverage(x, y, &R, Radius);
            ULONG inner = PtInRect(&in, x, y) ? RrCoverage(x, y, &in, rin) : 0;
            ULONG cov = outer > inner ? outer - inner : 0;
            if (cov) row[x] = Blend(row[x], Color, Mul255(a, cov));
        }
    }
}

/*
 * The glass material: blurred backdrop, tinted, with a soft gloss on the
 * upper half and a bright inner edge. Gloss is the gloss strength (0..255).
 */
VOID GdiGlass(PSURFACE S, PSURFACE Blur, RECT R, LONG Radius, ULONG Tint, ULONG Gloss)
{
    RECT c = R;
    if (!ClipRect(S, &c)) return;
    LONG h = R.bottom - R.top;
    ULONG ta = GetA(Tint);
    for (LONG y = c.top; y < c.bottom; y++) {
        PULONG row = S->Bits + y * S->Stride;
        PULONG brow = Blur->Bits + y * Blur->Stride;
        LONG ry = y - R.top;
        /* gloss: strong at the very top, fading out by mid-height, then a faint lift near the bottom */
        ULONG gl = 0;
        if (ry < h / 2) gl = Gloss * (ULONG)(h / 2 - ry) / (ULONG)(h / 2 ? h / 2 : 1) / 3 + Gloss / 10;
        else gl = Gloss * (ULONG)(ry - h / 2) / (ULONG)(h ? h : 1) / 8;
        BOOLEAN cornerRow = y < R.top + Radius || y >= R.bottom - Radius;
        for (LONG x = c.left; x < c.right; x++) {
            ULONG cov = cornerRow ? RrCoverage(x, y, &R, Radius) : 255;
            if (!cov) continue;
            ULONG g = Blend(brow[x], Tint, ta);
            g = Blend(g, 0xFFFFFFFF, gl);
            row[x] = Blend(row[x], g, cov);
        }
    }
    GdiRoundFrame(S, R, Radius, ARGB(170, 8, 20, 36));
    RECT inner = { R.left + 1, R.top + 1, R.right - 1, R.bottom - 1 };
    GdiRoundFrame(S, inner, Radius > 1 ? Radius - 1 : 0, ARGB(110, 255, 255, 255));
}

VOID GdiCopySurface(PSURFACE Dst, PSURFACE Src, RECT R)
{
    RECT c = R;
    if (!ClipRect(Dst, &c)) return;
    for (LONG y = c.top; y < c.bottom; y++)
        memcpy(Dst->Bits + y * Dst->Stride + c.left, Src->Bits + y * Src->Stride + c.left,
               (c.right - c.left) * 4);
}

/* copy all of Src to Dst at (X, Y), clipped to Dst's clip rectangle */
VOID GdiBlit(PSURFACE Dst, LONG X, LONG Y, PSURFACE Src)
{
    RECT c = MakeRect(X, Y, Src->Width, Src->Height);
    if (!ClipRect(Dst, &c)) return;
    for (LONG y = c.top; y < c.bottom; y++)
        memcpy(Dst->Bits + y * Dst->Stride + c.left, Src->Bits + (y - Y) * Src->Stride + (c.left - X),
               (c.right - c.left) * 4);
}

VOID GdiCrossfade(PSURFACE Dst, PSURFACE A, PSURFACE B, ULONG T)
{
    ULONG t = T >= 256 ? 255 : T;
    LONG n = Dst->Width * Dst->Height;
    for (LONG i = 0; i < n; i++)
        Dst->Bits[i] = Blend(A->Bits[i], B->Bits[i], t);
}

VOID GdiDrawImage(PSURFACE S, PAPXIMAGE Img, LONG X, LONG Y, ULONG Alpha)
{
    if (!Img) return;
    RECT c = MakeRect(X, Y, Img->Width, Img->Height);
    if (!ClipRect(S, &c)) return;
    for (LONG y = c.top; y < c.bottom; y++) {
        PULONG row = S->Bits + y * S->Stride;
        PULONG src = Img->Bits + (y - Y) * Img->Width - X;
        for (LONG x = c.left; x < c.right; x++)
            row[x] = BlendPremul(row[x], src[x], Alpha);
    }
}

/* bilinear scaling of a premultiplied image */
VOID GdiDrawImageScaled(PSURFACE S, PAPXIMAGE Img, RECT D, ULONG Alpha)
{
    if (!Img) return;
    LONG dw = D.right - D.left, dh = D.bottom - D.top;
    if (dw <= 0 || dh <= 0) return;
    RECT c = D;
    if (!ClipRect(S, &c)) return;
    for (LONG y = c.top; y < c.bottom; y++) {
        LONG sy = ((y - D.top) * 2 + 1) * Img->Height * 128 / dh - 128;   /* 8.8 fixed */
        if (sy < 0) sy = 0;
        LONG y0 = sy >> 8, fy = sy & 0xFF;
        LONG y1 = MIN(y0 + 1, Img->Height - 1);
        PULONG row = S->Bits + y * S->Stride;
        for (LONG x = c.left; x < c.right; x++) {
            LONG sx = ((x - D.left) * 2 + 1) * Img->Width * 128 / dw - 128;
            if (sx < 0) sx = 0;
            LONG x0 = sx >> 8, fx = sx & 0xFF;
            LONG x1 = MIN(x0 + 1, Img->Width - 1);
            ULONG p00 = Img->Bits[y0 * Img->Width + x0], p01 = Img->Bits[y0 * Img->Width + x1];
            ULONG p10 = Img->Bits[y1 * Img->Width + x0], p11 = Img->Bits[y1 * Img->Width + x1];
            ULONG out = 0;
            for (int sh = 0; sh < 32; sh += 8) {
                ULONG a = (p00 >> sh) & 0xFF, b = (p01 >> sh) & 0xFF;
                ULONG c0 = (p10 >> sh) & 0xFF, d = (p11 >> sh) & 0xFF;
                ULONG top = a * (256 - fx) + b * fx;
                ULONG bot = c0 * (256 - fx) + d * fx;
                ULONG v = (top * (256 - fy) + bot * fy) >> 16;
                out |= MIN(v, 255u) << sh;
            }
            row[x] = BlendPremul(row[x], out, Alpha);
        }
    }
}

/* anti-aliased line (Wu-style, 8-bit coverage) */
VOID GdiLine(PSURFACE S, LONG X0, LONG Y0, LONG X1, LONG Y1, ULONG Color)
{
    LONG dx = X1 - X0, dy = Y1 - Y0;
    LONG adx = dx < 0 ? -dx : dx, ady = dy < 0 ? -dy : dy;
    LONG steps = MAX(adx, ady);
    ULONG a = GetA(Color);
    if (steps == 0) steps = 1;
    for (LONG i = 0; i <= steps; i++) {
        LONG fx = X0 * 256 + dx * 256 * i / steps;
        LONG fy = Y0 * 256 + dy * 256 * i / steps;
        LONG ix = fx >> 8, iy = fy >> 8;
        LONG f = (adx >= ady) ? (fy & 0xFF) : (fx & 0xFF);
        for (int k = 0; k < 2; k++) {
            LONG px = ix + ((adx < ady) ? k : 0);
            LONG py = iy + ((adx >= ady) ? k : 0);
            ULONG cov = k ? (ULONG)f : (ULONG)(255 - f);
            if (px >= S->Clip.left && px < S->Clip.right && py >= S->Clip.top && py < S->Clip.bottom) {
                PULONG p = &S->Bits[py * S->Stride + px];
                *p = Blend(*p, Color, Mul255(a, cov));
            }
        }
    }
}

/* separable box blur, repeated: approximates a gaussian */
/* Milestone 27: split into bands handed to every processor (KeParallelFor); each band has
   its own scratch line, picked by the processor it runs on */
typedef struct { PSURFACE S; LONG Radius, Bands; PULONG Tmp; LONG TmpLen; BOOLEAN Vertical; } BLUR_JOB;

static VOID BlurBand(PVOID Ctx, ULONG Band)
{
    BLUR_JOB *j = Ctx;
    PSURFACE d = j->S;
    LONG w = d->Width, h = d->Height, r = j->Radius, n = r * 2 + 1;
    PULONG tmp = j->Tmp + KeCurrentProcessorSlot() * j->TmpLen;
    if (!j->Vertical) {
        LONG y0 = h * (LONG)Band / j->Bands, y1 = h * ((LONG)Band + 1) / j->Bands;
        for (LONG y = y0; y < y1; y++) {
            PULONG row = d->Bits + y * d->Stride;
            ULONG sr = 0, sg = 0, sb = 0;
            for (LONG i = -r; i <= r; i++) {
                ULONG p = row[CLAMP(i, 0, w - 1)];
                sr += GetR(p); sg += GetG(p); sb += GetB(p);
            }
            for (LONG x = 0; x < w; x++) {
                tmp[x] = RGB(sr / n, sg / n, sb / n);
                ULONG pa = row[CLAMP(x - r, 0, w - 1)], pb = row[CLAMP(x + r + 1, 0, w - 1)];
                sr += GetR(pb) - GetR(pa); sg += GetG(pb) - GetG(pa); sb += GetB(pb) - GetB(pa);
            }
            memcpy(row, tmp, w * 4);
        }
    } else {
        LONG x0 = w * (LONG)Band / j->Bands, x1 = w * ((LONG)Band + 1) / j->Bands;
        for (LONG x = x0; x < x1; x++) {
            ULONG sr = 0, sg = 0, sb = 0;
            for (LONG i = -r; i <= r; i++) {
                ULONG p = d->Bits[CLAMP(i, 0, h - 1) * d->Stride + x];
                sr += GetR(p); sg += GetG(p); sb += GetB(p);
            }
            for (LONG y = 0; y < h; y++) {
                tmp[y] = RGB(sr / n, sg / n, sb / n);
                ULONG pa = d->Bits[CLAMP(y - r, 0, h - 1) * d->Stride + x];
                ULONG pb = d->Bits[CLAMP(y + r + 1, 0, h - 1) * d->Stride + x];
                sr += GetR(pb) - GetR(pa); sg += GetG(pb) - GetG(pa); sb += GetB(pb) - GetB(pa);
            }
            for (LONG y = 0; y < h; y++) d->Bits[y * d->Stride + x] = tmp[y];
        }
    }
}

VOID GdiBoxBlur(PSURFACE Dst, PSURFACE Src, LONG Radius, LONG Passes)
{
    LONG w = Src->Width, h = Src->Height;
    BLUR_JOB j = { Dst, Radius, 16, NULL, MAX(w, h), FALSE };
    ULONG slots = KeParallelSlots();
    j.Tmp = ExAllocatePoolWithTag(NonPagedPool, (SIZE_T)j.TmpLen * 4 * slots, 'rlBG');
    if (!j.Tmp) return;
    if (Dst != Src) for (LONG y = 0; y < h; y++) memcpy(Dst->Bits + y * Dst->Stride, Src->Bits + y * Src->Stride, w * 4);
    ULONGLONG t0 = KeQueryTickCount();
    for (LONG pass = 0; pass < Passes; pass++) {
        j.Vertical = FALSE;
        KeParallelFor((ULONG)j.Bands, BlurBand, &j);
        j.Vertical = TRUE;
        KeParallelFor((ULONG)j.Bands, BlurBand, &j);
    }
    ExFreePool(j.Tmp);
    if ((ULONGLONG)w * h >= 500000)
        DbgPrint("Gdi: blurred %dx%d in %u ms on %u processor%s (helpers: %u pieces so far)\n", w, h, (ULONG)(KeQueryTickCount() - t0),
                 KeProcessorInfo.ProcessorsOnline, KeProcessorInfo.ProcessorsOnline == 1 ? "" : "s", KeHelperPieces);
}

/* Milestone 27: a part of one surface drawn smaller (or larger) into another, each pixel the average
   of the source pixels it covers, so thumbnails stay smooth; Radius rounds the corners */
VOID GdiStretchSurface(PSURFACE Dst, RECT D, PSURFACE Src, RECT S, LONG Radius)
{
    LONG dw = D.right - D.left, dh = D.bottom - D.top, sw = S.right - S.left, sh = S.bottom - S.top;
    if (dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0) return;
    RECT c = D;
    if (!ClipRect(Dst, &c)) return;
    for (LONG y = c.top; y < c.bottom; y++) {
        LONG sy0 = S.top + (y - D.top) * sh / dh, sy1 = MAX(sy0 + 1, S.top + (y - D.top + 1) * sh / dh);
        sy0 = CLAMP(sy0, 0, Src->Height - 1); sy1 = CLAMP(sy1, sy0 + 1, Src->Height);
        PULONG row = Dst->Bits + y * Dst->Stride;
        BOOLEAN cornerRow = Radius && (y < D.top + Radius || y >= D.bottom - Radius);
        for (LONG x = c.left; x < c.right; x++) {
            LONG sx0 = S.left + (x - D.left) * sw / dw, sx1 = MAX(sx0 + 1, S.left + (x - D.left + 1) * sw / dw);
            sx0 = CLAMP(sx0, 0, Src->Width - 1); sx1 = CLAMP(sx1, sx0 + 1, Src->Width);
            ULONG r = 0, g = 0, b = 0, n = 0;
            LONG stepY = MAX(1, (sy1 - sy0) / 4), stepX = MAX(1, (sx1 - sx0) / 4);   /* at most 16 samples a pixel */
            for (LONG yy = sy0; yy < sy1; yy += stepY)
                for (LONG xx = sx0; xx < sx1; xx += stepX) {
                    ULONG p = Src->Bits[yy * Src->Stride + xx];
                    r += GetR(p); g += GetG(p); b += GetB(p); n++;
                }
            ULONG px = RGB(r / n, g / n, b / n);
            ULONG cov = cornerRow ? RrCoverage(x, y, &D, Radius) : 255;
            row[x] = cov >= 255 ? px : Blend(row[x], px, cov);
        }
    }
}

/* Milestone 27: Windows 11's materials.
   Mica: the wallpaper blurred much more and mostly covered by the window's base colour, so only a
   hint of its colours comes through (made once per wallpaper, as Windows does).
   Acrylic: what's behind, blurred, under a translucent tint, with a fine grain of noise. */
PSURFACE GdiMakeMica(PSURFACE Blur, BOOLEAN Dark)
{
    if (!Blur) return NULL;
    LONG w = Blur->Width, h = Blur->Height, sw = MAX(w / 8, 1), sh = MAX(h / 8, 1);
    PSURFACE small = GdiCreateSurface(sw, sh), out = GdiCreateSurface(w, h);
    if (!small || !out) { if (small) GdiFreeSurface(small); if (out) GdiFreeSurface(out); return NULL; }
    GdiStretchSurface(small, MakeRect(0, 0, sw, sh), Blur, MakeRect(0, 0, w, h), 0);
    GdiBoxBlur(small, small, 6, 3);
    ULONG base = Dark ? RGB(32, 32, 34) : RGB(243, 243, 245);
    for (LONG y = 0; y < h; y++) {                        /* back up, smoothly, mixed into the base */
        LONG fy = y * 256 / 8 - 128, y0 = CLAMP(fy >> 8, 0, sh - 1), y1 = MIN(y0 + 1, sh - 1), ty = fy & 255;
        if (fy < 0) { y0 = y1 = 0; ty = 0; }
        PULONG row = out->Bits + y * out->Stride;
        for (LONG x = 0; x < w; x++) {
            LONG fx = x * 256 / 8 - 128, x0 = CLAMP(fx >> 8, 0, sw - 1), x1 = MIN(x0 + 1, sw - 1), tx = fx & 255;
            if (fx < 0) { x0 = x1 = 0; tx = 0; }
            ULONG a = Blend(small->Bits[y0 * small->Stride + x0], small->Bits[y0 * small->Stride + x1], (ULONG)tx);
            ULONG b = Blend(small->Bits[y1 * small->Stride + x0], small->Bits[y1 * small->Stride + x1], (ULONG)tx);
            row[x] = 0xFF000000 | Blend(Blend(a, b, (ULONG)ty), base, Dark ? 205 : 215);
        }
    }
    GdiFreeSurface(small);
    return out;
}

/* Liquid Glass (Apex Plus, Milestone 28): clear glass that bends what's behind it near its edges,
   like a lens, with a bright rim where the light catches it. Sharp is the wallpaper, Blur its
   blurred copy; Band is how far in from the edge the bending reaches */
static LONG ISqrt(LONG v) { LONG r = 0, b = 1L << 20; if (v <= 0) return 0; while (b > v) b >>= 2; while (b) { if (v >= r + b) { v -= r + b; r = (r >> 1) + b; } else r >>= 1; b >>= 2; } return r; }
VOID GdiLiquidGlass(PSURFACE S, PSURFACE Sharp, PSURFACE Blur, RECT R, LONG Radius, ULONG Tint, LONG Band)
{
    RECT c = R;
    if (!ClipRect(S, &c) || !Blur) return;
    if (!Sharp) Sharp = Blur;
    if (Band < 2) Band = 2;
    ULONG ta = GetA(Tint);
    LONG maxX = MIN(Sharp->Width, Blur->Width) - 1, maxY = MIN(Sharp->Height, Blur->Height) - 1;
    for (LONG y = c.top; y < c.bottom; y++) {
        PULONG row = S->Bits + y * S->Stride;
        for (LONG x = c.left; x < c.right; x++) {
            ULONG cov = RrCoverage(x, y, &R, Radius);
            if (!cov) continue;
            /* how far in from the edge (in 1/16 px), and which way is inwards (nx, ny in 1/256) */
            LONG d, nx = 0, ny = 0;
            LONG dl = x - R.left, dr = R.right - 1 - x, dt = y - R.top, db = R.bottom - 1 - y;
            BOOLEAN corner = (dl < Radius || dr < Radius) && (dt < Radius || db < Radius);
            if (corner) {
                LONG cx = dl < Radius ? R.left + Radius : R.right - 1 - Radius, cy = dt < Radius ? R.top + Radius : R.bottom - 1 - Radius;
                LONG vx = cx - x, vy = cy - y, len = ISqrt((vx * vx + vy * vy) * 256);   /* in 1/16 px */
                d = Radius * 16 - len;
                if (len) { nx = vx * 4096 / len; ny = vy * 4096 / len; }
            } else {
                LONG m = MIN(MIN(dl, dr), MIN(dt, db));
                d = m * 16;
                if (m == dl) nx = 256; else if (m == dr) nx = -256; else if (m == dt) ny = 256; else ny = -256;
            }
            if (d < 0) d = 0;
            LONG b16 = Band * 16, k = d < b16 ? b16 - d : 0;            /* 0 inside, up to Band*16 at the edge */
            LONG push = k * k / b16 * 2;                                 /* in 1/16 px: the lens */
            LONG sx = x + (nx * push) / (256 * 16), sy = y + (ny * push) / (256 * 16);
            sx = MAX(0, MIN(sx, maxX));
            sy = MAX(0, MIN(sy, maxY));
            ULONG g = Blend(Sharp->Bits[sy * Sharp->Stride + sx], Blur->Bits[sy * Blur->Stride + sx], 110);
            g = Blend(g, Tint, ta);
            /* the rim: brightest along the top and left, where the light comes from */
            if (k) {                                                      /* a thin bright edge, sharpest at the rim */
                ULONG f = (ULONG)(k * 256 / b16);                           /* 0..256 */
                f = f * f / 256 * f / 256 * f / 256;
                if (ny > 0 || nx > 0) g = Blend(g, 0xFFFFFFFF, f * 210 / 256);
                else g = Blend(g, 0xFF101828, f * 70 / 256);              /* the far edges: a touch of shade */
            }
            row[x] = Blend(row[x], g | 0xFF000000, cov);
        }
    }
    GdiRoundFrame(S, R, Radius, ARGB(90, 0, 10, 30));
    GdiRoundFrame(S, (RECT){ R.left + 1, R.top + 1, R.right - 1, R.bottom - 1 }, Radius > 1 ? Radius - 1 : 0, ARGB(150, 255, 255, 255));
}

VOID GdiAcrylic(PSURFACE S, PSURFACE Blur, RECT R, LONG Radius, ULONG Tint)
{
    RECT c = R;
    if (!Blur || !ClipRect(S, &c)) return;
    ULONG ta = GetA(Tint);
    for (LONG y = c.top; y < c.bottom; y++) {
        PULONG row = S->Bits + y * S->Stride;
        PULONG brow = Blur->Bits + MIN(y, Blur->Height - 1) * Blur->Stride;
        BOOLEAN cornerRow = Radius && (y < R.top + Radius || y >= R.bottom - Radius);
        for (LONG x = c.left; x < c.right; x++) {
            ULONG cov = cornerRow ? RrCoverage(x, y, &R, Radius) : 255;
            if (!cov) continue;
            ULONG g = Blend(brow[MIN(x, Blur->Width - 1)], Tint, ta);
            ULONG n = ((ULONG)x * 73856093u ^ (ULONG)y * 19349663u) >> 28;      /* 0..15: the grain */
            LONG d = (LONG)n / 4 - 2;
            ULONG r = (ULONG)CLAMP((LONG)GetR(g) + d, 0, 255), gg = (ULONG)CLAMP((LONG)GetG(g) + d, 0, 255), b = (ULONG)CLAMP((LONG)GetB(g) + d, 0, 255);
            row[x] = Blend(row[x], RGB(r, gg, b), cov);
        }
    }
}

/* radial soft glow (additive-looking screen blend), used by the splash */
VOID GdiSoftGlow(PSURFACE S, LONG Cx, LONG Cy, LONG Radius, ULONG Color)
{
    RECT c = MakeRect(Cx - Radius, Cy - Radius, Radius * 2, Radius * 2);
    if (!ClipRect(S, &c)) return;
    ULONG a = GetA(Color);
    LONG r2 = Radius * Radius;
    for (LONG y = c.top; y < c.bottom; y++) {
        PULONG row = S->Bits + y * S->Stride;
        LONG dy = y - Cy;
        for (LONG x = c.left; x < c.right; x++) {
            LONG dx = x - Cx;
            LONG d2 = dx * dx + dy * dy;
            if (d2 >= r2) continue;
            ULONG t = (ULONG)(255 - d2 * 255 / r2);       /* 1 - d^2/r^2 */
            t = t * t / 255;                               /* soften the falloff */
            row[x] = Blend(row[x], Color, Mul255(a, t));
        }
    }
}

/* sine of Angle (1024 = a full turn) in 4.12 fixed point, interpolated from a 64-step table */
LONG GdiSin(LONG Angle)
{
    static const SHORT t[64] = {
        0, 401, 799, 1189, 1567, 1931, 2276, 2598, 2896, 3166, 3406, 3612, 3784, 3920, 4017, 4076,
        4096, 4076, 4017, 3920, 3784, 3612, 3406, 3166, 2896, 2598, 2276, 1931, 1567, 1189, 799, 401,
        0, -401, -799, -1189, -1567, -1931, -2276, -2598, -2896, -3166, -3406, -3612, -3784, -3920, -4017, -4076,
        -4096, -4076, -4017, -3920, -3784, -3612, -3406, -3166, -2896, -2598, -2276, -1931, -1567, -1189, -799, -401 };
    Angle &= 1023;
    LONG i = Angle >> 4, f = Angle & 15;
    return t[i] + ((t[(i + 1) & 63] - t[i]) * f) / 16;
}

LONG GdiCos(LONG Angle) { return GdiSin(Angle + 256); }

/* ------------------------------------------------------------ gradients (Milestone 31) */
static const USHORT GradSin[91] = {
    0, 71, 143, 214, 286, 357, 428, 499, 570, 641, 711, 782, 852, 921, 991, 1060, 1129, 1198, 1266, 1334,
    1401, 1468, 1534, 1600, 1666, 1731, 1796, 1860, 1923, 1986, 2048, 2110, 2171, 2231, 2290, 2349, 2408,
    2465, 2522, 2578, 2633, 2687, 2741, 2793, 2845, 2896, 2946, 2996, 3044, 3091, 3138, 3183, 3228, 3271,
    3314, 3355, 3396, 3435, 3474, 3511, 3547, 3582, 3617, 3650, 3681, 3712, 3742, 3770, 3798, 3824, 3849,
    3873, 3896, 3917, 3937, 3956, 3974, 3991, 4006, 4021, 4034, 4046, 4056, 4065, 4074, 4080, 4086, 4090,
    4094, 4095, 4096 };

static LONG GradSine(LONG d)
{
    d %= 360;
    if (d < 0) d += 360;
    if (d <= 90) return GradSin[d];
    if (d <= 180) return GradSin[180 - d];
    if (d <= 270) return -(LONG)GradSin[d - 180];
    return -(LONG)GradSin[360 - d];
}

static ULONG GradSqrt(ULONGLONG v)
{
    ULONGLONG r = 0, bit = 1ULL << 62;
    while (bit > v) bit >>= 2;
    while (bit) {
        if (v >= r + bit) { v -= r + bit; r = (r >> 1) + bit; } else r >>= 1;
        bit >>= 2;
    }
    return (ULONG)r;
}

/* colour at t (in 1/4096ths of the gradient line), from resolved stop positions */
static ULONG GradAt(const GDI_GRADIENT *G, const LONG *P, LONG t)
{
    ULONG n = G->Count;
    if (t <= P[0]) return G->Color[0];
    for (ULONG i = 1; i < n; i++) {
        if (t <= P[i]) {
            LONG span = P[i] - P[i - 1];
            if (span <= 0) return G->Color[i];
            ULONG f = (ULONG)((t - P[i - 1]) * 255 / span);
            return LerpColor(G->Color[i - 1], G->Color[i], f);
        }
    }
    return G->Color[n - 1];
}

VOID GdiGradient(PSURFACE S, RECT R, LONG Radius, const GDI_GRADIENT *G)
{
    RECT c = R;
    if (!G || !G->Count || !ClipRect(S, &c)) return;
    LONG W = R.right - R.left, H = R.bottom - R.top;
    if (W <= 0 || H <= 0) return;
    if (G->Count == 1) { GdiRoundRect(S, R, Radius, G->Color[0], G->Color[0]); return; }
    LONG sn = GradSine(G->Angle), cs = GradSine(G->Angle + 90);
    /* the gradient line's length in pixels */
    LONG len;
    LONG rx = W / 2, ry = H / 2;
    if (!G->Radial) {
        len = (LONG)(((LONGLONG)W * (sn < 0 ? -sn : sn) + (LONGLONG)H * (cs < 0 ? -cs : cs)) / 4096);
    } else {
        /* farthest-corner ellipse: the corner sits at radius sqrt(2) times the half sizes */
        if (G->Radial == 2) rx = ry = (LONG)GradSqrt((ULONGLONG)rx * rx + (ULONGLONG)ry * ry);
        else { rx = rx * 1448 / 1024; ry = ry * 1448 / 1024; }
        if (rx < 1) rx = 1;
        if (ry < 1) ry = 1;
        len = rx;
    }
    if (len < 1) len = 1;

    /* stop positions, in 1/4096ths of the line; automatic ones are spread evenly */
    LONG P[GDI_GRAD_STOPS];
    ULONG n = G->Count;
    for (ULONG i = 0; i < n; i++) {
        if (G->Pos[i] < 0) P[i] = i == 0 ? 0 : i == n - 1 ? 4096 : -100000;
        else if (G->PosPx & (1u << i)) P[i] = (LONG)G->Pos[i] * 4096 / len;
        else P[i] = (LONG)G->Pos[i] * 4096 / 1000;
    }
    for (ULONG i = 1; i < n - 1; i++) {
        if (P[i] != -100000) continue;
        ULONG j = i;
        while (j < n && P[j] == -100000) j++;
        for (ULONG k = i; k < j; k++) P[k] = P[i - 1] + (P[j] - P[i - 1]) * (LONG)(k - i + 1) / (LONG)(j - i + 1);
    }
    for (ULONG i = 1; i < n; i++) if (P[i] < P[i - 1]) P[i] = P[i - 1];
    LONG first = P[0], period = P[n - 1] - P[0];
    BOOLEAN rep = G->Repeat && period > 8;

    /* a table of 512 colours over the line (or one period of it) */
    ULONG lut[513];
    LONG lo = rep ? first : MIN(P[0], 0), hi = rep ? P[n - 1] : MAX(P[n - 1], 4096);
    LONG range = MAX(hi - lo, 1);
    for (int k = 0; k <= 512; k++) lut[k] = GradAt(G, P, lo + (LONG)((LONGLONG)range * k / 512));

    for (LONG y = c.top; y < c.bottom; y++) {
        PULONG row = S->Bits + y * S->Stride;
        BOOLEAN cornerRow = Radius && (y < R.top + Radius || y >= R.bottom - Radius);
        LONG dy2 = 2 * (y - R.top) + 1 - H;              /* half pixels from the centre */
        for (LONG x = c.left; x < c.right; x++) {
            LONG dx2 = 2 * (x - R.left) + 1 - W;
            LONG t;
            if (!G->Radial) {
                LONGLONG proj = (LONGLONG)dx2 * sn - (LONGLONG)dy2 * cs;   /* half px x 4096 */
                t = 2048 + (LONG)(proj / (2 * len));
            } else {
                LONGLONG ex = (LONGLONG)dx2 * 2048 / rx, ey = (LONGLONG)dy2 * 2048 / ry;
                t = (LONG)GradSqrt((ULONGLONG)(ex * ex + ey * ey));
            }
            if (rep) {
                LONG m = (t - first) % period;
                if (m < 0) m += period;
                t = first + m;
            }
            LONG k = (LONG)((LONGLONG)(t - lo) * 512 / range);
            ULONG col = lut[k < 0 ? 0 : k > 512 ? 512 : k];
            ULONG a = GetA(col);
            if (cornerRow) a = Mul255(a, RrCoverage(x, y, &R, Radius));
            if (a) row[x] = Blend(row[x], col, a);
        }
    }
}
