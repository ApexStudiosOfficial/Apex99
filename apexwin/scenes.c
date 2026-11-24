/*
 * scenes.c - the looks of the boot, login and shutdown screens (Milestone 39)
 *
 * Each family has a scene of its own, drawn by ApexOS's own hand rather than after any one
 * Windows screen, only in the spirit of its era:
 *
 *   Aero        "Glasswater": deep blue water and teal light, ribbons of aurora and drifting
 *               bubbles; the mark inside a glass sphere, a comet gliding along a glass capsule
 *   Fluent      "Bloom": soft blooms of colour on graphite; a light tracing round a rounded square
 *   Metro       "Stripes": one flat colour cut by diagonal bands; a row of squares lighting in turn
 *   Metro 2015  "Panes": a deep blue room crossed by slanted panes of light; a beam on a line
 *   Classic     "Pixel": a dithered slate desktop, chunky pixel art, bevelled grey panels, an
 *               hourglass and a bar of blocks; a striped band of the four ApexOS colours
 *   Classic Y2K (Apex Plus, boot only)  a navy banner with a chrome swoosh over a grey band
 *   Classic 80s (Apex Plus, boot only)  four colours on black, big pixel letters, a block cursor
 *
 * The backgrounds take a while to draw, so each is drawn once for a size and kept (SceneBack);
 * the moving parts are drawn over a copy of it, frame by frame. The boot screens use these
 * before any disk can be read, so nothing here loads a file.
 */
#include "apxwin.h"

static ULONG Mixc(ULONG A, ULONG B, ULONG T)             /* T 0..255 of B */
{
    return RGB((GetR(A) * (255 - T) + GetR(B) * T) / 255, (GetG(A) * (255 - T) + GetG(B) * T) / 255, (GetB(A) * (255 - T) + GetB(B) * T) / 255);
}

/* a small, steady pseudo-random number (the same picture every time) */
static ULONG Rnd(ULONG *Seed) { *Seed = *Seed * 1103515245u + 12345u; return (*Seed >> 16) & 0x7FFF; }

static VOID Circle(PSURFACE s, LONG cx, LONG cy, LONG r, ULONG Top, ULONG Bottom)
{
    GdiRoundRect(s, MakeRect(cx - r, cy - r, 2 * r, 2 * r), r, Top, Bottom);
}

/* ================================================================ Aero: Glasswater */
static VOID AeroBack(PSURFACE s, LONG W, LONG H)
{
    GDI_GRADIENT g = { 0 };
    g.Count = 3; g.Angle = 180;
    g.Color[0] = RGB(4, 14, 36); g.Color[1] = RGB(6, 48, 86); g.Color[2] = RGB(2, 32, 50);
    g.Pos[0] = 0; g.Pos[1] = 620; g.Pos[2] = 1000;
    GdiGradient(s, MakeRect(0, 0, W, H), 0, &g);
    /* the ribbons: three bands of soft light, each a slow wave across the screen */
    static const ULONG col[3] = { RGB(40, 220, 190), RGB(70, 150, 255), RGB(120, 235, 150) };
    LONG rad = MAX(H / 14, 30);
    for (int k = 0; k < 3; k++) {
        LONG base = H * (38 + k * 9) / 100, amp = H * (7 - k * 2) / 100;
        for (LONG x = -rad; x < W + rad; x += MAX(rad / 6, 4)) {
            LONG ang = (LONG)((LONGLONG)x * (900 + k * 350) / MAX(W, 1)) + k * 300;
            LONG y = base + amp * GdiSin(ang) / 4096 + (amp / 3) * GdiSin(ang * 3 + 100) / 4096;
            GdiSoftGlow(s, x, y, rad, (ULONG)((k == 0 ? 26 : 18) << 24) | (col[k] & 0xFFFFFF));
        }
    }
    /* the light from below, and a haze across the top */
    GdiSoftGlow(s, W / 2, H + H / 6, W * 2 / 3, ARGB(70, 30, 160, 200));
    GdiGradientRect(s, MakeRect(0, 0, W, H / 4), ARGB(90, 0, 4, 16), ARGB(0, 0, 4, 16));
    /* bubbles, drifting up through it */
    ULONG seed = 0xA3E0;
    for (int i = 0; i < 26; i++) {
        LONG x = (LONG)(Rnd(&seed) % (ULONG)MAX(W, 1)), y = (LONG)(Rnd(&seed) % (ULONG)MAX(H, 1));
        LONG r = 4 + (LONG)(Rnd(&seed) % 18);
        ULONG a = 20 + Rnd(&seed) % 40;
        GdiSoftGlow(s, x, y, r * 2, (a / 2) << 24 | 0x80E0FF);
        GdiRoundFrame(s, MakeRect(x - r, y - r, 2 * r, 2 * r), r, (a << 24) | 0xC8F0FF);
        GdiRoundRect(s, MakeRect(x - r / 2, y - r * 3 / 4, r, r / 2 + 1), r / 4 + 1, (a * 2) << 24 | 0xFFFFFF, 0x00FFFFFF);
    }
}

/* the mark in a glass sphere; Pulse 0..255 (the halo breathing) */
VOID SceneAeroSphere(PSURFACE s, LONG cx, LONG cy, LONG r, PAPXIMAGE Mark, ULONG Alpha, ULONG Pulse)
{
    if (!Alpha) return;
    GdiSoftGlow(s, cx, cy, r * 2 + (LONG)Pulse * r / 512, ARGB((40 + Pulse / 4) * Alpha / 255, 60, 190, 255));
    Circle(s, cx, cy + 3, r + 2, ARGB(60 * Alpha / 255, 0, 0, 0), ARGB(10, 0, 0, 0));
    Circle(s, cx, cy, r, ARGB(170 * Alpha / 255, 30, 120, 180), ARGB(220 * Alpha / 255, 4, 26, 56));
    GdiSoftGlow(s, cx, cy + r / 2, r * 3 / 4, ARGB(90 * Alpha / 255, 40, 230, 210));     /* light caught in the bottom */
    if (Mark) GdiDrawImageScaled(s, Mark, MakeRect(cx - r * 11 / 20, cy - r * 11 / 20, r * 11 / 10, r * 11 / 10), Alpha);
    GdiRoundRect(s, MakeRect(cx - r * 7 / 10, cy - r * 9 / 10, r * 14 / 10, r * 8 / 10), r * 4 / 10,
                 ARGB(150 * Alpha / 255, 255, 255, 255), ARGB(8 * Alpha / 255, 255, 255, 255));            /* the gloss */
    GdiRoundFrame(s, MakeRect(cx - r, cy - r, 2 * r, 2 * r), r, ARGB(160 * Alpha / 255, 190, 235, 255));
}

/* a glass capsule with a comet gliding along it */
VOID SceneAeroComet(PSURFACE s, RECT Track, ULONG Ms)
{
    LONG w = Track.right - Track.left, h = Track.bottom - Track.top;
    GdiRoundRect(s, Track, h / 2, ARGB(130, 0, 8, 24), ARGB(90, 0, 20, 40));
    GdiRoundFrame(s, Track, h / 2, ARGB(110, 150, 215, 255));
    RECT old = s->Clip, c;
    if (!IntersectRect(&c, &old, &Track)) return;
    GdiSetClip(s, &c);
    LONG tail = w / 3, period = 1700;
    LONG head = Track.left - 20 + (LONG)((LONGLONG)(Ms % (ULONG)period) * (w + tail + 40) / period);
    for (LONG k = 0; k < tail; k += 3) {
        ULONG a = (ULONG)(120 * (tail - k) / tail);
        GdiFillRect(s, MakeRect(head - k - 3, Track.top + 2, 3, h - 4), ARGB(a, 90, 230, 255));
    }
    GdiSoftGlow(s, head, (Track.top + Track.bottom) / 2, h * 2, ARGB(230, 220, 250, 255));
    GdiRoundRect(s, MakeRect(Track.left + 2, Track.top + 1, w - 4, h / 2), h / 4, ARGB(70, 255, 255, 255), ARGB(0, 255, 255, 255));
    GdiSetClip(s, &old);
}

/* ================================================================ Fluent: Bloom */
static VOID FluentBack(PSURFACE s, LONG W, LONG H, ULONG Accent)
{
    GdiGradientRect(s, MakeRect(0, 0, W, H), RGB(22, 24, 34), RGB(12, 13, 20));
    LONG m = MAX(W, H);
    GdiSoftGlow(s, W / 4, H * 3 / 10, m * 45 / 100, (Accent & 0xFFFFFF) | 0x78000000);
    GdiSoftGlow(s, W * 4 / 5, H / 4, m * 38 / 100, ARGB(90, 160, 96, 240));
    GdiSoftGlow(s, W * 3 / 5, H + H / 10, m / 2, ARGB(80, 40, 200, 196));
    GdiSoftGlow(s, W / 10, H, m / 3, ARGB(60, 255, 140, 120));
    /* a fine grain, so the blooms don't band */
    ULONG seed = 0xF1F1;
    for (LONG y = 0; y < H; y += 2)
        for (LONG x = (LONG)(Rnd(&seed) % 5); x < W; x += 5 + (LONG)(Rnd(&seed) % 5))
            GdiFillRect(s, MakeRect(x, y, 1, 1), (Rnd(&seed) & 1) ? ARGB(10, 255, 255, 255) : ARGB(12, 0, 0, 0));
}

/* a point on the outline of a rounded square of side Size (corner radius Size/4), T 0..4095 round it */
static VOID SquirclePoint(LONG cx, LONG cy, LONG Size, LONG T, PLONG X, PLONG Y)
{
    LONG half = Size / 2, rr = Size / 4, straight = Size - 2 * rr;
    LONG arc = rr * 1608 / 1024;                                /* a quarter circle: pi/2 * r */
    LONG side = straight + arc, total = 4 * side;
    LONG d = (LONG)((LONGLONG)(T & 4095) * total / 4096), k = d / side, o = d % side;
    LONG px, py;
    if (o < straight) {                                          /* along a side (clockwise from the top) */
        LONG a = -half + rr + o;
        switch (k) { case 0: px = a; py = -half; break; case 1: px = half; py = a; break; case 2: px = -a; py = half; break; default: px = -half; py = -a; }
    } else {                                                     /* round a corner */
        LONG ang = (o - straight) * 256 / MAX(arc, 1) + k * 256 - 256;
        LONG ccx = (k == 0 || k == 1) ? half - rr : -(half - rr), ccy = (k == 1 || k == 2) ? half - rr : -(half - rr);
        px = ccx + rr * GdiCos(ang) / 4096;
        py = ccy + rr * GdiSin(ang) / 4096;
    }
    *X = cx + px; *Y = cy + py;
}

/* a light running round a rounded square, stretching and shrinking as it goes */
VOID SceneFluentTracer(PSURFACE s, LONG cx, LONG cy, LONG Size, ULONG Ms, ULONG Color, BOOLEAN Track)
{
    LONG dot = Size >= 120 ? 3 : 2;
    if (Track)
        for (LONG t = 0; t < 4096; t += 4096 / MAX(Size, 32)) {
            LONG x, y;
            SquirclePoint(cx, cy, Size, t, &x, &y);
            GdiFillRect(s, MakeRect(x - dot / 2, y - dot / 2, dot, dot), (Color & 0xFFFFFF) | 0x26000000);
        }
    LONG head = (LONG)(Ms % 1400) * 4096 / 1400;
    LONG len = 500 + (LONG)(900 * (GdiSin((LONG)(Ms % 2600) * 1024 / 2600) + 4096) / 8192);
    for (LONG k = 0; k <= len; k += 4096 / MAX(Size * 2, 64)) {
        LONG x, y;
        SquirclePoint(cx, cy, Size, head - k, &x, &y);
        ULONG a = (ULONG)(255 - 200 * k / len);
        GdiRoundRect(s, MakeRect(x - dot, y - dot, dot * 2, dot * 2), dot, (a << 24) | (Color & 0xFFFFFF), (a << 24) | (Color & 0xFFFFFF));
    }
}

/* ================================================================ Metro: Stripes */
static VOID Band(PSURFACE s, LONG W, LONG H, LONG At, LONG Width, ULONG Color)   /* x + y in [At, At+Width) */
{
    for (LONG y = 0; y < H; y++) {
        LONG x0 = At - y, x1 = x0 + Width;
        if (x1 <= 0 || x0 >= W) continue;
        GdiFillRect(s, MakeRect(MAX(x0, 0), y, MIN(x1, W) - MAX(x0, 0), 1), Color);
    }
}
static VOID MetroBack(PSURFACE s, LONG W, LONG H, ULONG Color)
{
    GdiFillRect(s, MakeRect(0, 0, W, H), Color | 0xFF000000);
    LONG d = W + H;
    Band(s, W, H, d * 62 / 100, d * 9 / 100, ARGB(22, 255, 255, 255));
    Band(s, W, H, d * 74 / 100, d * 3 / 100, ARGB(30, 255, 255, 255));
    Band(s, W, H, d * 80 / 100, d * 14 / 100, ARGB(14, 255, 255, 255));
    Band(s, W, H, d * 98 / 100, d * 4 / 100, ARGB(26, 255, 255, 255));
    Band(s, W, H, d * 8 / 100, d * 12 / 100, ARGB(30, 0, 0, 0));
    Band(s, W, H, d * 23 / 100, d * 2 / 100, ARGB(22, 0, 0, 0));
}

/* five squares, lit one after another with a short trail; the lit one hops */
VOID SceneMetroMarquee(PSURFACE s, LONG cx, LONG cy, ULONG Ms, ULONG Color)
{
    LONG sq = 8, gap = 8, n = 5, x0 = cx - (n * sq + (n - 1) * gap) / 2;
    LONG step = (LONG)(Ms / 130) % (n + 3);
    for (LONG i = 0; i < n; i++) {
        LONG age = step - i;
        ULONG a = age == 0 ? 255 : age == 1 ? 150 : age == 2 ? 90 : 45;
        if (age < 0) a = 45;
        LONG up = age == 0 ? 4 : age == 1 ? 1 : 0;
        GdiFillRect(s, MakeRect(x0 + i * (sq + gap), cy - sq / 2 - up, sq, sq), (a << 24) | (Color & 0xFFFFFF));
    }
}

/* ================================================================ Metro 2015: Panes */
static VOID Pane(PSURFACE s, LONG H, LONG X0, LONG X1, LONG Skew, LONG Top, LONG Bottom, ULONG Fill, ULONG Edge)
{
    for (LONG y = MAX(Top, 0); y < MIN(Bottom, H); y++) {
        LONG off = (LONG)((LONGLONG)(y - Top) * Skew / MAX(Bottom - Top, 1));
        GdiFillRect(s, MakeRect(X0 + off, y, X1 - X0, 1), Fill);
        GdiFillRect(s, MakeRect(X0 + off, y, 2, 1), Edge);
    }
}
static VOID Metro10Back(PSURFACE s, LONG W, LONG H)
{
    GdiGradientRect(s, MakeRect(0, 0, W, H), RGB(0, 34, 86), RGB(0, 10, 34));
    GdiSoftGlow(s, W * 3 / 10, H * 45 / 100, MAX(W, H) / 2, ARGB(80, 30, 120, 230));
    Pane(s, H, W * 18 / 100, W * 40 / 100, -W * 10 / 100, H * 8 / 100, H * 92 / 100, ARGB(22, 140, 200, 255), ARGB(60, 170, 220, 255));
    Pane(s, H, W * 44 / 100, W * 58 / 100, -W * 12 / 100, H * 4 / 100, H, ARGB(16, 140, 200, 255), ARGB(50, 170, 220, 255));
    Pane(s, H, W * 62 / 100, W * 70 / 100, -W * 14 / 100, 0, H * 96 / 100, ARGB(12, 140, 200, 255), ARGB(44, 170, 220, 255));
    Pane(s, H, W * 74 / 100, W * 92 / 100, -W * 16 / 100, H * 12 / 100, H, ARGB(10, 140, 200, 255), ARGB(36, 170, 220, 255));
    GdiGradientRect(s, MakeRect(0, H * 2 / 3, W, H / 3), ARGB(0, 0, 0, 0), ARGB(110, 0, 4, 16));
}

/* a thin line with a beam of light running along it, longer in the middle of its run */
VOID SceneMetro10Beam(PSURFACE s, LONG cx, LONG cy, LONG Width, ULONG Ms)
{
    RECT line = MakeRect(cx - Width / 2, cy, Width, 2);
    GdiFillRect(s, line, ARGB(50, 255, 255, 255));
    LONG t = (LONG)(Ms % 1500), u = t * 1024 / 1500;                       /* 0..1024 */
    LONG eased = 512 - 512 * GdiCos(u / 2) / 4096;                           /* slow, quick, slow */
    LONG head = line.left + (LONG)((LONGLONG)eased * (Width + Width / 3) / 1024);
    LONG len = 20 + (Width / 3) * GdiSin(u / 2) / 4096;
    RECT old = s->Clip, c, area = MakeRect(line.left, cy - 8, Width, 18);
    if (!IntersectRect(&c, &old, &area)) return;
    GdiSetClip(s, &c);
    for (LONG k = 0; k < len; k += 2) GdiFillRect(s, MakeRect(head - k, cy, 2, 2), ARGB(255 - 200 * k / MAX(len, 1), 255, 255, 255));
    GdiSoftGlow(s, head, cy + 1, 8, ARGB(200, 160, 220, 255));
    GdiSetClip(s, &old);
}

/* ================================================================ Classic: Pixel */
static VOID ClassicBack(PSURFACE s, LONG W, LONG H)
{
    GdiFillRect(s, MakeRect(0, 0, W, H), RGB(40, 84, 128));
    for (LONG y = 0; y < H; y++)                                /* the dither: every other pixel a shade lighter */
        for (LONG x = y & 1; x < W; x += 2) s->Bits[y * s->Stride + x] = 0xFF000000 | RGB(46, 92, 138);
}

VOID SceneBevel(PSURFACE s, RECT r, BOOLEAN Raised)
{
    ULONG hi = Raised ? RGB(255, 255, 255) : RGB(128, 128, 128), lo = Raised ? RGB(64, 64, 64) : RGB(255, 255, 255);
    ULONG hi2 = Raised ? RGB(223, 223, 223) : RGB(64, 64, 64), lo2 = Raised ? RGB(128, 128, 128) : RGB(223, 223, 223);
    GdiFillRect(s, MakeRect(r.left, r.top, r.right - r.left, 1), hi);
    GdiFillRect(s, MakeRect(r.left, r.top, 1, r.bottom - r.top), hi);
    GdiFillRect(s, MakeRect(r.left, r.bottom - 1, r.right - r.left, 1), lo);
    GdiFillRect(s, MakeRect(r.right - 1, r.top, 1, r.bottom - r.top), lo);
    GdiFillRect(s, MakeRect(r.left + 1, r.top + 1, r.right - r.left - 2, 1), hi2);
    GdiFillRect(s, MakeRect(r.left + 1, r.top + 1, 1, r.bottom - r.top - 2), hi2);
    GdiFillRect(s, MakeRect(r.left + 1, r.bottom - 2, r.right - r.left - 2, 1), lo2);
    GdiFillRect(s, MakeRect(r.right - 2, r.top + 1, 1, r.bottom - r.top - 2), lo2);
}

/* a grey panel with a title bar (slate into teal, left to right); returns the area under the bar */
RECT SceneClassicPanel(PSURFACE s, RECT r, PCSTR Title)
{
    GdiFillRect(s, MakeRect(r.left + 6, r.top + 6, r.right - r.left, r.bottom - r.top), ARGB(90, 0, 0, 0));
    GdiFillRect(s, r, RGB(192, 192, 192));
    SceneBevel(s, r, TRUE);
    RECT t = MakeRect(r.left + 3, r.top + 3, r.right - r.left - 6, 20);
    for (LONG x = 0; x < t.right - t.left; x++)
        GdiFillRect(s, MakeRect(t.left + x, t.top, 1, 20), Mixc(RGB(16, 40, 96), RGB(20, 150, 160), (ULONG)(x * 255 / MAX(t.right - t.left, 1))));
    if (Apxw.Orb) GdiDrawImageScaled(s, Apxw.Orb, MakeRect(t.left + 3, t.top + 2, 16, 16), 255);
    FontDraw(s, Apxw.FontUiBold, t.left + 24, t.top + 15, Title, RGB(255, 255, 255));
    return MakeRect(r.left + 3, t.bottom, r.right - r.left - 6, r.bottom - t.bottom - 3);
}

/* the hourglass, in fat pixels (P each); its sand runs down, then it turns over */
VOID SceneHourglass(PSURFACE s, LONG x, LONG y, LONG P, ULONG Ms)
{
    static const char *const shape[12] = {
        "XXXXXXXXXX", " X......X ", " X......X ", "  X....X  ", "   X..X   ", "    XX    ",
        "    XX    ", "   X..X   ", "  X....X  ", " X......X ", " X......X ", "XXXXXXXXXX" };
    ULONG phase = Ms % 2400;
    if (phase >= 2100) {                                         /* turning over: drawn on its side */
        for (int r = 0; r < 12; r++)
            for (int c = 0; c < 10; c++)
                if (shape[r][c] == 'X') GdiFillRect(s, MakeRect(x + (11 - r) * P - P, y + c * P + P, P, P), RGB(0, 0, 0));
        return;
    }
    LONG fall = (LONG)(phase * 5 / 2100);                        /* rows of sand that have run down */
    for (int r = 0; r < 12; r++)
        for (int c = 0; c < 10; c++) {
            CHAR ch = shape[r][c];
            ULONG col;
            if (ch == 'X') col = RGB(0, 0, 0);
            else if (ch == '.') {
                BOOLEAN sand = (r >= 1 && r <= 4 && r - 1 >= fall) || (r >= 7 && r <= 10 && 10 - r < fall);
                col = sand ? RGB(232, 190, 60) : RGB(255, 255, 255);
            } else if ((r == 5 || r == 6) && fall < 5 && (c == 4 || c == 5)) col = RGB(232, 190, 60);
            else continue;
            GdiFillRect(s, MakeRect(x + c * P, y + r * P, P, P), col);
        }
}

/* a sunken bar with a run of four blocks going across it */
VOID SceneClassicBlocks(PSURFACE s, RECT Bar, ULONG Ms, ULONG Color)
{
    GdiFillRect(s, Bar, RGB(255, 255, 255));
    SceneBevel(s, Bar, FALSE);
    RECT in = InflateRectR(Bar, -3);
    LONG blk = 10, gap = 2, slots = (in.right - in.left) / (blk + gap);
    LONG pos = (LONG)(Ms / 90) % (slots + 4) - 4;
    for (LONG k = 0; k < 4; k++) {
        LONG i = pos + k;
        if (i < 0 || i >= slots) continue;
        GdiFillRect(s, MakeRect(in.left + i * (blk + gap), in.top, blk, in.bottom - in.top), Color);
    }
}

/* text in fat pixels: drawn small, then each pixel made a block (Scale), with a hard shadow */
VOID ScenePixelText(PSURFACE s, PAPXFONT F, LONG x, LONG y, PCSTR Text, LONG Scale, ULONG Color, ULONG Shadow)
{
    static PSURFACE tmp;
    LONG w = FontMeasure(F, Text) + 4, h = F->LineHeight + 4;
    if (!tmp || tmp->Width < w || tmp->Height < h) {
        if (tmp) GdiFreeSurface(tmp);
        tmp = GdiCreateSurface(MAX(w, 512), MAX(h, 64));
        if (!tmp) return;
    }
    GdiSetClip(tmp, NULL);
    GdiFillRect(tmp, MakeRect(0, 0, w, h), RGB(0, 0, 0));
    FontDraw(tmp, F, 2, 2 + F->Ascent, Text, RGB(255, 255, 255));
    for (int pass = Shadow ? 0 : 1; pass < 2; pass++) {
        LONG o = pass ? 0 : MAX(Scale / 2, 1);
        for (LONG py = 0; py < h; py++)
            for (LONG px = 0; px < w; px++)
                if (GetG(tmp->Bits[py * tmp->Stride + px]) > 110)
                    GdiFillRect(s, MakeRect(x + px * Scale + o, y + py * Scale + o, Scale, Scale), pass ? Color : Shadow);
    }
}
LONG ScenePixelWidth(PAPXFONT F, PCSTR Text, LONG Scale) { return (FontMeasure(F, Text) + 4) * Scale; }

/* an image in fat pixels: sampled at Cells x Cells, each cell a block */
VOID ScenePixelImage(PSURFACE s, PAPXIMAGE Img, LONG x, LONG y, LONG Cells, LONG Block)
{
    static PSURFACE tmp;
    if (!Img) return;
    if (!tmp || tmp->Width < Cells || tmp->Height < Cells) {
        if (tmp) GdiFreeSurface(tmp);
        tmp = GdiCreateSurface(MAX(Cells, 64), MAX(Cells, 64));
        if (!tmp) return;
    }
    GdiSetClip(tmp, NULL);
    GdiFillRect(tmp, MakeRect(0, 0, Cells, Cells), 0xFFFF00FF);           /* magenta = nothing there */
    GdiDrawImageScaled(tmp, Img, MakeRect(0, 0, Cells, Cells), 255);
    for (LONG py = 0; py < Cells; py++)
        for (LONG px = 0; px < Cells; px++) {
            ULONG c = tmp->Bits[py * tmp->Stride + px] & 0xFFFFFF;
            if (GetR(c) > 140 && GetB(c) > 140 && GetG(c) < 110) continue;       /* magenta, or mostly: the edge */
            /* a few colours, as a 16-colour screen would have it */
            c = RGB((GetR(c) & 0xC0) | ((GetR(c) >> 2) & 0x30), (GetG(c) & 0xC0) | ((GetG(c) >> 2) & 0x30), (GetB(c) & 0xC0) | ((GetB(c) >> 2) & 0x30));
            GdiFillRect(s, MakeRect(x + px * Block, y + py * Block, Block, Block), c);
        }
}

/* the band of the four ApexOS colours, slanting, moving along by Ms */
VOID SceneClassicStripe(PSURFACE s, RECT R, ULONG Ms)
{
    static const ULONG cols[4] = { RGB(30, 110, 220), RGB(60, 170, 70), RGB(240, 190, 40), RGB(220, 60, 50) };
    LONG h = R.bottom - R.top, period = 4 * 24, off = (LONG)(Ms / 20) % period;
    for (LONG y = R.top; y < R.bottom; y++)
        for (LONG x = R.left; x < R.right; x += 8) {
            LONG k = ((x + (y - R.top) + off) % period) / 24;
            GdiFillRect(s, MakeRect(x, y, MIN(8, R.right - x), 1), cols[k & 3]);
        }
    GdiFillRect(s, MakeRect(R.left, R.top, R.right - R.left, 1), ARGB(90, 255, 255, 255));
    GdiFillRect(s, MakeRect(R.left, R.bottom - 1, R.right - R.left, 1), ARGB(90, 0, 0, 0));
    UNREFERENCED_PARAMETER(h);
}

/* ================================================================ the backgrounds, kept */
static PSURFACE Kept;
static ULONG KeptKind, KeptKey;

PSURFACE SceneBack(ULONG Kind, LONG W, LONG H, ULONG Key)
{
    if (Kept && Kept->Width == W && Kept->Height == H && KeptKind == Kind && KeptKey == Key) return Kept;
    if (Kept) { GdiFreeSurface(Kept); Kept = NULL; }
    Kept = GdiCreateSurface(W, H);
    if (!Kept) return NULL;
    GdiSetClip(Kept, NULL);
    switch (Kind) {
    case SCENE_AERO: AeroBack(Kept, W, H); break;
    case SCENE_FLUENT: FluentBack(Kept, W, H, Key ? Key : RGB(70, 110, 255)); break;
    case SCENE_METRO: MetroBack(Kept, W, H, Key ? Key : RGB(0, 110, 130)); break;
    case SCENE_METRO10: Metro10Back(Kept, W, H); break;
    default: ClassicBack(Kept, W, H); break;
    }
    KeptKind = Kind;
    KeptKey = Key;
    return Kept;
}

/* the background into s (only within its clip) */
VOID SceneDrawBack(PSURFACE s, ULONG Kind, LONG W, LONG H, ULONG Key)
{
    PSURFACE b = SceneBack(Kind, W, H, Key);
    RECT c = s->Clip;
    if (b) GdiCopySurface(s, b, c);
    else GdiFillRect(s, c, RGB(10, 20, 40));
}
