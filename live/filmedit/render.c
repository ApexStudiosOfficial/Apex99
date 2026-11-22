/*
 * render.c - Apex Film Editor's pictures and sound: the film at any moment.
 *
 * A clip is drawn into the frame (a video fitted, a photo panned and zoomed across, a title card
 * with its words), graded (lift, gamma and gain per channel, exposure, contrast, saturation,
 * temperature and tint, through a table made once a frame), captioned, and - where it begins
 * with a transition - blended with the end of the clip before it. All in whole numbers: Apex
 * programs don't use the FPU outside the codecs.
 */
#include "fe.h"

PROJECT Pj;
PCSTR const TransNames[TR_COUNT] = { "None", "Crossfade", "Fade Through Black", "Fade Through White", "Wipe", "Slide", "Zoom", "Iris" };
PCSTR const MotionNames[MO_COUNT] = { "None", "Zoom In", "Zoom Out", "Pan Left", "Pan Right", "Pan Up", "Pan Down" };
PCSTR const TitleNames[TS_COUNT] = { "Classic", "Lower Third", "Typewriter", "Slide In", "Rolling Credits" };
PCSTR const LookNames[LK_COUNT] = { "Natural", "Vivid", "Film", "Teal and Orange", "Bleach Bypass", "Noir", "Sepia", "Cold", "Warm", "Faded" };

/* ------------------------------------------------------------ the timeline */
LONG ClipLen(const CLIP *c)
{
    LONG l = c->Out - c->In;
    if (c->Media >= 0 && (ULONG)c->Media < MediaCount && Media[c->Media].Kind == MK_VIDEO) l = l * 100 / MAX(c->Speed, 25);
    return MAX(l, 100);
}

static LONG TransLen(ULONG i)
{
    if (!i || i >= Pj.ClipCount || Pj.Clips[i].Trans == TR_NONE) return 0;
    return MIN(Pj.Clips[i].TransMs, MIN(ClipLen(&Pj.Clips[i - 1]), ClipLen(&Pj.Clips[i])) / 2);
}

LONG ClipStart(ULONG i)
{
    LONG t = 0;
    for (ULONG k = 1; k <= i && k < Pj.ClipCount; k++) t += ClipLen(&Pj.Clips[k - 1]) - TransLen(k);
    return t;
}

LONG FilmLen(VOID) { return Pj.ClipCount ? ClipStart(Pj.ClipCount - 1) + ClipLen(&Pj.Clips[Pj.ClipCount - 1]) : 0; }

int ClipAt(LONG Ms)
{
    int found = -1;
    LONG t = 0;
    for (ULONG i = 0; i < Pj.ClipCount; i++) {
        if (i) t += ClipLen(&Pj.Clips[i - 1]) - TransLen(i);
        if (Ms >= t) found = (int)i; else break;
    }
    if (found >= 0 && Ms >= ClipStart((ULONG)found) + ClipLen(&Pj.Clips[found])) return -1;
    return found;
}

/* ------------------------------------------------------------ grading */
BOOLEAN GradeIsPlain(const GRADE *g)
{
    for (int i = 0; i < 4; i++) if (g->Lift[i] || g->Gamma[i] || g->Gain[i]) return FALSE;
    return !g->Exposure && !g->Contrast && !g->Sat && !g->Temp && !g->Tint;
}

VOID GradeLook(GRADE *g, int Look)
{
    memset(g, 0, sizeof(*g));
    g->Look = (UCHAR)Look;
    switch (Look) {
    case LK_VIVID: g->Sat = 35; g->Contrast = 14; break;
    case LK_FILM: g->Contrast = 10; g->Lift[3] = 8; g->Gain[0] = 6; g->Gain[2] = -6; g->Sat = -10; g->Gamma[3] = -6; break;
    case LK_TEAL: g->Lift[0] = -10; g->Lift[1] = 4; g->Lift[2] = 14; g->Gain[0] = 14; g->Gain[1] = 2; g->Gain[2] = -12; g->Sat = 12; g->Contrast = 14; break;
    case LK_BLEACH: g->Sat = -50; g->Contrast = 32; g->Gamma[3] = -8; break;
    case LK_NOIR: g->Sat = -100; g->Contrast = 38; g->Lift[3] = -6; break;
    case LK_SEPIA: g->Sat = -100; g->Gain[0] = 14; g->Gain[1] = 4; g->Gain[2] = -16; g->Lift[0] = 8; g->Lift[2] = -4; break;
    case LK_COLD: g->Temp = -30; g->Sat = -6; break;
    case LK_WARM: g->Temp = 30; g->Sat = 6; break;
    case LK_FADED: g->Lift[3] = 22; g->Gain[3] = -12; g->Sat = -28; g->Contrast = -8; break;
    }
}

/* one channel's table: in and out 0..255; the sums in 1/4096 */
static VOID BuildLut(const GRADE *g, int c, PUCHAR Lut)
{
    LONG lift = (g->Lift[c] + g->Lift[3]) * 2048 / 100 / 2;           /* -0.5 .. 0.5 */
    LONG gain = 4096 + (g->Gain[c] + g->Gain[3]) * 4096 / 200;
    if (c == 0) gain += g->Temp * 4096 / 300;
    if (c == 2) gain -= g->Temp * 4096 / 300;
    if (c == 1) gain -= g->Tint * 4096 / 300;
    LONG gam = (g->Gamma[c] + g->Gamma[3]) * 4096 / 100;              /* -1 .. 1 */
    for (LONG x = 0; x < 256; x++) {
        LONG v = x * 4096 / 255;
        v = v * (100 + g->Exposure) / 100;
        v = v + (LONG)((LONGLONG)lift * (4096 - v) / 4096);
        v = (LONG)((LONGLONG)v * gain / 4096);
        LONG vc = CLAMP(v, 0, 4096);
        v = v + (LONG)((LONGLONG)gam * vc / 4096 * (4096 - vc) / 4096);
        v = (v - 2048) * (100 + g->Contrast) / 100 + 2048;
        Lut[x] = (UCHAR)CLAMP(v * 255 / 4096, 0, 255);
    }
}

VOID GradeSurface(PSURFACE s, const GRADE *g)
{
    if (!s || GradeIsPlain(g)) return;
    UCHAR lut[3][256];
    for (int c = 0; c < 3; c++) BuildLut(g, c, lut[c]);
    LONG sat = 100 + g->Sat;
    for (LONG y = 0; y < s->Height; y++) {
        PULONG row = s->Bits + y * s->Stride;
        for (LONG x = 0; x < s->Width; x++) {
            ULONG p = row[x];
            LONG r = lut[0][(p >> 16) & 255], gg = lut[1][(p >> 8) & 255], b = lut[2][p & 255];
            if (sat != 100) {
                LONG l = (r * 77 + gg * 150 + b * 29) >> 8;
                r = CLAMP(l + (r - l) * sat / 100, 0, 255);
                gg = CLAMP(l + (gg - l) * sat / 100, 0, 255);
                b = CLAMP(l + (b - l) * sat / 100, 0, 255);
            }
            row[x] = 0xFF000000u | (r << 16) | (gg << 8) | b;
        }
    }
}

/* Auto Color: each channel stretched to the full range (which also takes out a colour cast) */
VOID AutoColor(PSURFACE s, GRADE *g)
{
    if (!s) return;
    ULONG h[3][256];
    memset(h, 0, sizeof(h));
    ULONG n = 0;
    for (LONG y = 0; y < s->Height; y += 2)
        for (LONG x = 0; x < s->Width; x += 2) {
            ULONG p = s->Bits[y * s->Stride + x];
            h[0][(p >> 16) & 255]++; h[1][(p >> 8) & 255]++; h[2][p & 255]++;
            n++;
        }
    if (!n) return;
    for (int c = 0; c < 3; c++) {
        ULONG acc = 0;
        LONG lo = 0, hi = 255;
        for (int i = 0; i < 256; i++) { acc += h[c][i]; if (acc > n / 200) { lo = i; break; } }
        acc = 0;
        for (int i = 255; i >= 0; i--) { acc += h[c][i]; if (acc > n / 200) { hi = i; break; } }
        if (hi - lo < 24) continue;
        /* lift L = -lo / (1 - lo); gain G = 1 / (hi + L (1 - hi)), in the sliders' units */
        LONG lo4 = lo * 4096 / 255, hi4 = hi * 4096 / 255;
        LONG L = -(LONG)((LONGLONG)lo4 * 4096 / MAX(4096 - lo4, 1));
        LONG at = hi4 + (LONG)((LONGLONG)L * (4096 - hi4) / 4096);
        LONG G = at > 0 ? (LONG)((LONGLONG)4096 * 4096 / at) : 4096;
        g->Lift[c] = (SHORT)CLAMP(L * 200 / 4096, -100, 100);
        g->Gain[c] = (SHORT)CLAMP((G - 4096) * 200 / 4096, -100, 100);
    }
}

/* ------------------------------------------------------------ drawing pictures into the frame */
/* Src (Sw x Sh) from the rectangle R (in 1/256 pixels) to the whole of Out's rectangle D */
static VOID Sample(PSURFACE Out, RECT D, const ULONG *Src, LONG Sw, LONG Sh, RECT R, BOOLEAN Fast)
{
    LONG dw = D.right - D.left, dh = D.bottom - D.top;
    if (dw <= 0 || dh <= 0) return;
    LONG rw = R.right - R.left, rh = R.bottom - R.top;
    BOOLEAN smooth = !Fast && (rw / 256 > dw * 3 / 2);
    for (LONG y = 0; y < dh; y++) {
        LONG oy = D.top + y;
        if (oy < 0 || oy >= Out->Height) continue;
        LONG sy = R.top + (LONG)((LONGLONG)rh * (2 * y + 1) / (2 * dh));
        LONG py = CLAMP(sy >> 8, 0, Sh - 1);
        LONG py2 = CLAMP((sy + rh / dh / 2) >> 8, 0, Sh - 1);
        PULONG row = Out->Bits + oy * Out->Stride;
        for (LONG x = 0; x < dw; x++) {
            LONG ox = D.left + x;
            if (ox < 0 || ox >= Out->Width) continue;
            LONG sx = R.left + (LONG)((LONGLONG)rw * (2 * x + 1) / (2 * dw));
            LONG px = CLAMP(sx >> 8, 0, Sw - 1);
            if (!smooth) { row[ox] = Src[py * Sw + px] | 0xFF000000u; continue; }
            LONG px2 = CLAMP((sx + rw / dw / 2) >> 8, 0, Sw - 1);
            ULONG a = Src[py * Sw + px], b = Src[py * Sw + px2], c = Src[py2 * Sw + px], d = Src[py2 * Sw + px2];
            ULONG r = (((a >> 16) & 255) + ((b >> 16) & 255) + ((c >> 16) & 255) + ((d >> 16) & 255)) >> 2;
            ULONG g = (((a >> 8) & 255) + ((b >> 8) & 255) + ((c >> 8) & 255) + ((d >> 8) & 255)) >> 2;
            ULONG bl = ((a & 255) + (b & 255) + (c & 255) + (d & 255)) >> 2;
            row[ox] = 0xFF000000u | (r << 16) | (g << 8) | bl;
        }
    }
}

/* the largest rectangle of the frame's shape in the picture (centred), in 1/256 pixels */
static RECT Cover(LONG Sw, LONG Sh, LONG Ow, LONG Oh)
{
    LONG w = Sw, h = (LONG)((LONGLONG)Sw * Oh / Ow);
    if (h > Sh) { h = Sh; w = (LONG)((LONGLONG)Sh * Ow / Oh); }
    LONG x = (Sw - w) / 2, y = (Sh - h) / 2;
    return (RECT){ x * 256, y * 256, (x + w) * 256, (y + h) * 256 };
}

static RECT Lerp(RECT a, RECT b, LONG p)       /* p 0..1024 */
{
    return (RECT){ a.left + (b.left - a.left) * p / 1024, a.top + (b.top - a.top) * p / 1024, a.right + (b.right - a.right) * p / 1024, a.bottom + (b.bottom - a.bottom) * p / 1024 };
}
static RECT Part(RECT r, LONG Pct, LONG Fx, LONG Fy)   /* Pct of r, placed at Fx, Fy (0..1024 across the room left) */
{
    LONG w = (r.right - r.left) * Pct / 100, h = (r.bottom - r.top) * Pct / 100;
    LONG x = r.left + (r.right - r.left - w) * Fx / 1024, y = r.top + (r.bottom - r.top - h) * Fy / 1024;
    return (RECT){ x, y, x + w, y + h };
}

/* ------------------------------------------------------------ words on the picture */
PAPXFONT TitleFont(LONG OutH, BOOLEAN Big)
{
    LONG pts = Big ? OutH * 36 / 720 : OutH * 20 / 720;
    return OfcFont(DF_HEADINGS, (UCHAR)CLAMP(pts, 8, 72), Big, FALSE);
}

static VOID Shadowed(PSURFACE s, PAPXFONT f, LONG x, LONG y, PCSTR t, ULONG n, ULONG Color)
{
    LONG d = MAX(1, f->LineHeight / 24);
    FontDrawN(s, f, x + d, y + d, t, n, RGB(0, 0, 0));
    FontDrawN(s, f, x, y, t, n, Color);
}

static VOID Words(PSURFACE s, const CLIP *c, LONG Local, LONG Len, BOOLEAN Card)
{
    if (!c->Text[0]) return;
    LONG W = s->Width, H = s->Height;
    PAPXFONT f = TitleFont(H, Card || c->TextStyle == TS_CLASSIC);
    ULONG ink = c->TextColor ? c->TextColor : RGB(255, 255, 255);
    /* the lines */
    PCSTR lines[12];
    ULONG lens[12], count = 0, total = 0;
    for (PCSTR p = c->Text; *p && count < 12; ) {
        PCSTR e = strchr(p, '\n');
        ULONG n = e ? (ULONG)(e - p) : (ULONG)strlen(p);
        lines[count] = p; lens[count++] = n; total += n;
        p = e ? e + 1 : p + n;
    }
    LONG lh = f->LineHeight + f->LineHeight / 6, block = (LONG)count * lh;
    ULONG show = total;                                             /* the typewriter's letters so far */
    if (c->TextStyle == TS_TYPE) show = (ULONG)MIN((LONGLONG)total, (LONGLONG)total * Local / MAX(Len * 6 / 10, 1));
    LONG slide = 0;
    if (c->TextStyle == TS_FADE && Local < 600) slide = -(W / 2) * (600 - Local) / 600;
    LONG y0;
    switch (c->TextStyle) {
    case TS_LOWER: y0 = H - block - H / 9; break;
    case TS_CREDITS: y0 = H - (LONG)((LONGLONG)(H + block) * Local / MAX(Len, 1)); break;
    default: y0 = Card ? (H - block) / 2 : H - block - H / 12; break;
    }
    if (c->TextStyle == TS_LOWER) {
        LONG wmax = 0;
        for (ULONG i = 0; i < count; i++) wmax = MAX(wmax, FontMeasureN(f, lines[i], lens[i]));
        LONG bx = W / 16, appear = MIN(Local * 1024 / 400, 1024L);
        GdiFillRect(s, MakeRect(bx - 16, y0 - lh / 3, (wmax + 40) * appear / 1024, block + lh / 2), ARGB(170, 0, 0, 0));
        GdiFillRect(s, MakeRect(bx - 16, y0 - lh / 3, MAX(3, H / 120), block + lh / 2), RGB(255, 196, 0));
        if (appear < 1024) return;
        for (ULONG i = 0; i < count; i++) Shadowed(s, f, bx, y0 + (LONG)i * lh + f->Ascent, lines[i], lens[i], ink);
        return;
    }
    ULONG left = show;
    for (ULONG i = 0; i < count; i++) {
        ULONG n = MIN(lens[i], left);
        left -= n;
        LONG w = FontMeasureN(f, lines[i], lens[i]);
        LONG y = y0 + (LONG)i * lh + f->Ascent;
        if (y < -lh || y > H + lh) continue;
        if (!Card && c->TextStyle != TS_CREDITS) {
            /* a caption: a soft band behind it, to read over any picture */
            GdiFillRect(s, MakeRect((W - w) / 2 - 14 + slide, y - f->Ascent - 4, w + 28, f->LineHeight + 8), ARGB(110, 0, 0, 0));
        }
        if (n) Shadowed(s, f, (W - w) / 2 + slide, y, lines[i], n, ink);
    }
}

/* ------------------------------------------------------------ one clip at a moment of it */
VOID RenderClip(DECODERS *Ds, PSURFACE Out, ULONG Index, LONG Local, BOOLEAN Fast, BOOLEAN Overlay)
{
    const CLIP *c = &Pj.Clips[Index];
    LONG W = Out->Width, H = Out->Height, len = ClipLen(c);
    RECT all = MakeRect(0, 0, W, H);
    GdiSetClip(Out, NULL);
    if (c->Media < 0 || (ULONG)c->Media >= MediaCount) {                 /* a title card */
        GdiFillRect(Out, all, c->Back ? c->Back : RGB(0, 0, 0));
        GradeSurface(Out, &c->G);
        Words(Out, c, Local, len, TRUE);
        return;
    }
    MEDIA *m = &Media[c->Media];
    GdiFillRect(Out, all, RGB(0, 0, 0));
    if (m->Kind == MK_PHOTO && m->Photo) {
        RECT full = Cover(m->W, m->H, W, H), a = full, b = full;
        switch (c->Motion) {
        case MO_ZOOMIN: b = Part(full, 78, 600, 420); break;
        case MO_ZOOMOUT: a = Part(full, 78, 420, 560); break;
        case MO_LEFT: a = Part(full, 84, 1024, 512); b = Part(full, 84, 0, 512); break;
        case MO_RIGHT: a = Part(full, 84, 0, 512); b = Part(full, 84, 1024, 512); break;
        case MO_UP: a = Part(full, 84, 512, 1024); b = Part(full, 84, 512, 0); break;
        case MO_DOWN: a = Part(full, 84, 512, 0); b = Part(full, 84, 512, 1024); break;
        }
        if (c->Motion == MO_NONE) {
            /* a still photo fits the frame rather than filling it */
            LONG w = W, h = (LONG)((LONGLONG)m->H * W / m->W);
            if (h > H) { h = H; w = (LONG)((LONGLONG)m->W * H / m->H); }
            Sample(Out, MakeRect((W - w) / 2, (H - h) / 2, w, h), m->Photo, m->W, m->H, (RECT){ 0, 0, m->W * 256, m->H * 256 }, Fast);
        } else {
            /* eased: slow in, slow out */
            LONG p = (LONG)MIN((LONGLONG)Local * 1024 / MAX(len, 1), 1024LL);
            p = p * p / 1024 * (3072 - 2 * p) / 1024;
            Sample(Out, all, m->Photo, m->W, m->H, Lerp(a, b, p), Fast);
        }
    } else if (m->Kind == MK_VIDEO) {
        LONG src = c->In + (LONG)((LONGLONG)Local * c->Speed / 100);
        PULONG f = VideoFrame(Ds, c->Media, src);
        if (f) {
            LONG w = W, h = (LONG)((LONGLONG)m->H * W / m->W);
            if (h > H) { h = H; w = (LONG)((LONGLONG)m->W * H / m->H); }
            Sample(Out, MakeRect((W - w) / 2, (H - h) / 2, w, h), f, m->W, m->H, (RECT){ 0, 0, m->W * 256, m->H * 256 }, Fast);
        }
    }
    GradeSurface(Out, &c->G);
    if (Overlay) Words(Out, c, Local, len, FALSE);
}

/* ------------------------------------------------------------ the film at a moment */
static VOID Blend(PSURFACE Out, PSURFACE A, int Kind, LONG k)      /* Out has the incoming clip; A the outgoing; k 0..256 */
{
    LONG W = Out->Width, H = Out->Height;
    switch (Kind) {
    case TR_FADE: GdiCrossfade(Out, A, Out, (ULONG)k); return;
    case TR_BLACK: case TR_WHITE: {
        ULONG col = Kind == TR_BLACK ? 0 : 255;
        PSURFACE src = k < 128 ? A : Out;
        LONG amt = k < 128 ? k * 2 : (256 - k) * 2;                 /* how much of the colour */
        for (LONG y = 0; y < H; y++) {
            PULONG o = Out->Bits + y * Out->Stride, s = src->Bits + y * src->Stride;
            for (LONG x = 0; x < W; x++) {
                ULONG p = s[x];
                LONG r = ((p >> 16) & 255), g = ((p >> 8) & 255), b = p & 255;
                r += ((LONG)col - r) * amt / 256; g += ((LONG)col - g) * amt / 256; b += ((LONG)col - b) * amt / 256;
                o[x] = 0xFF000000u | (r << 16) | (g << 8) | b;
            }
        }
        return;
    }
    case TR_WIPE: {                                                  /* a soft edge moving left to right */
        LONG edge = (W + 64) * k / 256 - 32;
        for (LONG y = 0; y < H; y++) {
            PULONG o = Out->Bits + y * Out->Stride, a = A->Bits + y * A->Stride;
            for (LONG x = 0; x < W; x++) {
                LONG t = CLAMP((edge - x + 32) * 4, 0, 256);
                if (t >= 256) continue;
                if (t <= 0) { o[x] = a[x]; continue; }
                ULONG p = a[x], q = o[x];
                LONG r = ((p >> 16) & 255) + ((((q >> 16) & 255) - (LONG)((p >> 16) & 255)) * t >> 8);
                LONG g = ((p >> 8) & 255) + ((((q >> 8) & 255) - (LONG)((p >> 8) & 255)) * t >> 8);
                LONG b = (p & 255) + (((q & 255) - (LONG)(p & 255)) * t >> 8);
                o[x] = 0xFF000000u | (r << 16) | (g << 8) | b;
            }
        }
        return;
    }
    case TR_SLIDE: {                                                 /* the new one pushes the old one out */
        LONG e = 256 - (256 - k) * (256 - k) / 256;
        LONG off = W * e / 256;
        for (LONG y = 0; y < H; y++) {
            PULONG o = Out->Bits + y * Out->Stride, a = A->Bits + y * A->Stride;
            /* move the incoming picture right by W - off, the outgoing left by off */
            for (LONG x = W - 1; x >= 0; x--) {
                LONG si = x - (W - off);
                o[x] = si >= 0 ? o[si] : a[MIN(x + off, W - 1)];
            }
        }
        return;
    }
    case TR_ZOOM: {                                                  /* the old one grows and fades */
        LONG z = 256 + k / 2;
        for (LONG y = 0; y < H; y++) {
            PULONG o = Out->Bits + y * Out->Stride;
            LONG sy = H / 2 + (y - H / 2) * 256 / z;
            for (LONG x = 0; x < W; x++) {
                LONG sx = W / 2 + (x - W / 2) * 256 / z;
                ULONG p = A->Bits[CLAMP(sy, 0, H - 1) * A->Stride + CLAMP(sx, 0, W - 1)], q = o[x];
                LONG r = ((p >> 16) & 255) + ((((q >> 16) & 255) - (LONG)((p >> 16) & 255)) * k >> 8);
                LONG g = ((p >> 8) & 255) + ((((q >> 8) & 255) - (LONG)((p >> 8) & 255)) * k >> 8);
                LONG b = (p & 255) + (((q & 255) - (LONG)(p & 255)) * k >> 8);
                o[x] = 0xFF000000u | (r << 16) | (g << 8) | b;
            }
        }
        return;
    }
    case TR_IRIS: {                                                  /* a circle opening from the middle */
        LONG maxr = (W * W + H * H) / 4, rr = maxr * k / 256 * k / 256;
        for (LONG y = 0; y < H; y++) {
            PULONG o = Out->Bits + y * Out->Stride, a = A->Bits + y * A->Stride;
            LONG dy = y - H / 2;
            for (LONG x = 0; x < W; x++) { LONG dx = x - W / 2; if (dx * dx + dy * dy > rr) o[x] = a[x]; }
        }
        return;
    }
    }
}

VOID RenderFrame(DECODERS *Ds, PSURFACE Out, LONG Ms, BOOLEAN Fast)
{
    GdiSetClip(Out, NULL);
    int i = ClipAt(Ms);
    if (i < 0) { GdiFillRect(Out, MakeRect(0, 0, Out->Width, Out->Height), RGB(0, 0, 0)); return; }
    LONG start = ClipStart((ULONG)i), local = Ms - start, tr = TransLen((ULONG)i);
    RenderClip(Ds, Out, (ULONG)i, local, Fast, TRUE);
    if (tr && local < tr) {
        if (!Ds->Scratch || Ds->Scratch->Width != Out->Width || Ds->Scratch->Height != Out->Height) {
            if (Ds->Scratch) GdiFreeSurface(Ds->Scratch);
            Ds->Scratch = GdiCreateSurface(Out->Width, Out->Height);
        }
        if (!Ds->Scratch) return;
        RenderClip(Ds, Ds->Scratch, (ULONG)i - 1, Ms - ClipStart((ULONG)i - 1), Fast, TRUE);
        Blend(Out, Ds->Scratch, Pj.Clips[i].Trans, local * 256 / tr);
    }
}

/* ------------------------------------------------------------ the scopes */
VOID DrawScope(PSURFACE s, RECT r, PSURFACE F, int Kind)
{
    GdiFillRect(s, r, RGB(12, 14, 18));
    LONG w = r.right - r.left, h = r.bottom - r.top;
    if (!F || w < 32 || h < 32) return;
    PUSHORT acc = OfcAlloc((ULONG)(w * h * 2 * (Kind == SC_PARADE ? 3 : 1)));
    if (!acc) return;
    ULONG most = 1;
    LONG step = MAX(1, F->Width * F->Height / 60000);
    /* graticule */
    for (int k = 1; k < 4; k++) GdiFillRect(s, MakeRect(r.left, r.top + h * k / 4, w, 1), RGB(40, 46, 56));
    if (Kind == SC_WAVE || Kind == SC_PARADE) {
        int parts = Kind == SC_PARADE ? 3 : 1;
        LONG pw = w / parts;
        /* a column of the scope for each column of it (the picture's columns sampled to fit) */
        LONG ystep = MAX(1, F->Height / 120);
        for (LONG y = 0; y < F->Height; y += ystep)
            for (LONG sx = 0; sx < pw; sx++) {
                LONG x = sx * F->Width / pw;
                ULONG p = F->Bits[y * F->Stride + x];
                LONG v[3] = { (LONG)((p >> 16) & 255), (LONG)((p >> 8) & 255), (LONG)(p & 255) };
                for (int c = 0; c < parts; c++) {
                    LONG val = parts == 1 ? (v[0] * 77 + v[1] * 150 + v[2] * 29) >> 8 : v[c];
                    LONG cx = c * pw + sx, cy = h - 1 - val * (h - 1) / 255;
                    USHORT *a = &acc[(c * h + cy) * w + cx];
                    if (*a < 65000) (*a)++;
                    if (*a > most) most = *a;
                }
            }
        for (int c = 0; c < parts; c++)
            for (LONG y = 0; y < h; y++)
                for (LONG x = c * pw; x < (c + 1) * pw; x++) {
                    ULONG n = acc[(c * h + y) * w + x];
                    if (!n) continue;
                    ULONG i = MIN(255u, 60 + n * 600 / most);
                    ULONG col = parts == 1 ? RGB(i / 3, i, i / 2) : c == 0 ? RGB(i, i / 5, i / 5) : c == 1 ? RGB(i / 5, i, i / 5) : RGB(i / 4, i / 3, i);
                    s->Bits[(r.top + y) * s->Stride + r.left + x] = col;
                }
        if (parts == 3) for (int c = 1; c < 3; c++) GdiFillRect(s, MakeRect(r.left + c * pw, r.top, 1, h), RGB(60, 66, 80));
    } else if (Kind == SC_VECTOR) {
        LONG side = MIN(w, h), ox = r.left + (w - side) / 2, oy = r.top + (h - side) / 2;
        for (LONG y = 0; y < F->Height; y += 2)
            for (LONG x = 0; x < F->Width; x += step) {
                ULONG p = F->Bits[y * F->Stride + x];
                LONG R = (p >> 16) & 255, G = (p >> 8) & 255, B = p & 255;
                LONG cb = (-43 * R - 85 * G + 128 * B) >> 8, cr = (128 * R - 107 * G - 21 * B) >> 8;     /* -128..127 */
                LONG px = side / 2 + cb * side / 256, py = side / 2 - cr * side / 256;
                if (px < 0 || py < 0 || px >= side || py >= side) continue;
                USHORT *a = &acc[py * w + px];
                if (*a < 65000) (*a)++;
                if (*a > most) most = *a;
            }
        /* the circle, the axes, and the line skin falls on */
        for (int a = 0; a < 256; a++) {
            LONG cx = GdiCos(a * 4) * (side / 2 - 2) / 4096, cy = GdiSin(a * 4) * (side / 2 - 2) / 4096;
            GdiFillRect(s, MakeRect(ox + side / 2 + cx, oy + side / 2 + cy, 1, 1), RGB(60, 66, 80));
        }
        GdiFillRect(s, MakeRect(ox + side / 2, oy, 1, side), RGB(40, 46, 56));
        GdiFillRect(s, MakeRect(ox, oy + side / 2, side, 1), RGB(40, 46, 56));
        GdiLine(s, ox + side / 2, oy + side / 2, ox + side / 2 - side * 22 / 100, oy + side / 2 - side * 38 / 100, RGB(130, 90, 60));
        for (LONG y = 0; y < side; y++)
            for (LONG x = 0; x < side; x++) {
                ULONG n = acc[y * w + x];
                if (!n) continue;
                ULONG i = MIN(255u, 80 + n * 700 / most);
                s->Bits[(oy + y) * s->Stride + ox + x] = RGB(i * 3 / 4, i, i * 3 / 4);
            }
    } else {
        ULONG hist[4][256];
        memset(hist, 0, sizeof(hist));
        for (LONG y = 0; y < F->Height; y += 2)
            for (LONG x = 0; x < F->Width; x += step) {
                ULONG p = F->Bits[y * F->Stride + x];
                LONG R = (p >> 16) & 255, G = (p >> 8) & 255, B = p & 255;
                hist[0][R]++; hist[1][G]++; hist[2][B]++; hist[3][(R * 77 + G * 150 + B * 29) >> 8]++;
            }
        ULONG top = 1;
        for (int c = 0; c < 4; c++) for (int i = 2; i < 254; i++) top = MAX(top, hist[c][i]);
        static const ULONG cols[4] = { ARGB(140, 255, 70, 70), ARGB(140, 70, 255, 70), ARGB(140, 80, 120, 255), ARGB(90, 230, 230, 230) };
        for (int c = 0; c < 4; c++)
            for (LONG x = 0; x < w; x++) {
                ULONG v = hist[c][x * 255 / MAX(w - 1, 1)];
                LONG bh = (LONG)MIN((ULONGLONG)h, (ULONGLONG)v * h / top);
                GdiFillRect(s, MakeRect(r.left + x, r.bottom - bh, 1, bh), cols[c]);
            }
    }
    ExFreePool(acc);
}

/* ------------------------------------------------------------ the sound */
ULONG MixAudio(LONG From, PSHORT Out, ULONG Frames)
{
    PLONG acc = OfcAlloc(Frames * 2 * sizeof(LONG));
    if (!acc) { memset(Out, 0, Frames * 4); return Frames; }
    LONG to = From + (LONG)Frames;
    /* the clips' own sound (played at normal speed only) */
    for (ULONG i = 0; i < Pj.ClipCount; i++) {
        CLIP *c = &Pj.Clips[i];
        if (c->Mute || c->Media < 0 || (ULONG)c->Media >= MediaCount || c->Speed != 100) continue;
        MEDIA *m = &Media[c->Media];
        if (m->Kind != MK_VIDEO || !m->Pcm) continue;
        LONG s0 = (LONG)((LONGLONG)ClipStart(i) * 441 / 10), len = (LONG)((LONGLONG)ClipLen(c) * 441 / 10);
        if (s0 >= to || s0 + len <= From) continue;
        LONG fadeIn = (LONG)((LONGLONG)TransLen(i) * 441 / 10), fadeOut = (LONG)((LONGLONG)TransLen(i + 1) * 441 / 10);
        LONG vol = c->Volume * Pj.VideoVolume / 100;
        LONG src0 = (LONG)((LONGLONG)c->In * 441 / 10);
        for (LONG n = MAX(From, s0); n < MIN(to, s0 + len); n++) {
            LONG k = n - s0, si = src0 + k;
            if (si < 0 || (ULONG)si >= m->PcmFrames) continue;
            LONG g = vol * 256 / 100;
            if (fadeIn && k < fadeIn) g = g * k / fadeIn;
            if (fadeOut && k > len - fadeOut) g = g * (len - k) / fadeOut;
            acc[(n - From) * 2] += m->Pcm[si * 2] * g >> 8;
            acc[(n - From) * 2 + 1] += m->Pcm[si * 2 + 1] * g >> 8;
        }
    }
    /* the music */
    for (ULONG i = 0; i < Pj.MusicCount; i++) {
        MUSIC *mu = &Pj.Music[i];
        if (mu->Media < 0 || (ULONG)mu->Media >= MediaCount) continue;
        MEDIA *m = &Media[mu->Media];
        if (!m->Pcm) continue;
        LONG s0 = (LONG)((LONGLONG)mu->Start * 441 / 10), len = (LONG)((LONGLONG)mu->Len * 441 / 10);
        if (s0 >= to || s0 + len <= From) continue;
        LONG fi = (LONG)((LONGLONG)mu->FadeIn * 441 / 10), fo = (LONG)((LONGLONG)mu->FadeOut * 441 / 10), src0 = (LONG)((LONGLONG)mu->In * 441 / 10);
        LONG vol = mu->Volume * Pj.MusicVolume / 100;
        for (LONG n = MAX(From, s0); n < MIN(to, s0 + len); n++) {
            LONG k = n - s0, si = src0 + k;
            if (si < 0 || (ULONG)si >= m->PcmFrames) continue;
            LONG g = vol * 256 / 100;
            if (fi && k < fi) g = g * k / fi;
            if (fo && k > len - fo) g = g * (len - k) / fo;
            acc[(n - From) * 2] += m->Pcm[si * 2] * g >> 8;
            acc[(n - From) * 2 + 1] += m->Pcm[si * 2 + 1] * g >> 8;
        }
    }
    for (ULONG i = 0; i < Frames * 2; i++) Out[i] = (SHORT)CLAMP(acc[i], -32768, 32767);
    ExFreePool(acc);
    return Frames;
}
