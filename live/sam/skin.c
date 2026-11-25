/*
 * skin.c - Sam Assistant's skins: painting their brushes, keeping text readable, the controls in
 * each skin's style (the Windows version used WPF's Luna, Aero, Aero2 and Classic themes) and the
 * title banner's animations (View > Animated skins). The skins themselves are in skindata.c.
 */
#include "sam.h"

ULONG SkinIndex;
BOOLEAN SkinDark, SkinAnimated = TRUE;

const SAM_SKIN *Skin(VOID) { return &SamSkins[SkinIndex < SamSkinCount ? SkinIndex : 0]; }

int SkinFind(PCSTR Name)
{
    if (!Name) return -1;
    for (ULONG i = 0; i < SamSkinCount; i++) if (!_stricmp(SamSkins[i].Name, Name)) return (int)i;
    return -1;
}

static ULONG A(ULONG c) { return c >> 24; }
static ULONG R(ULONG c) { return (c >> 16) & 255; }
static ULONG Gc(ULONG c) { return (c >> 8) & 255; }
static ULONG Bc(ULONG c) { return c & 255; }

ULONG SkinMix(ULONG a, ULONG b, int t)
{
    t = CLAMP(t, 0, 256);
#define M(f) ((f(a) * (256 - t) + f(b) * t) >> 8)
    return (M(A) << 24) | (M(R) << 16) | (M(Gc) << 8) | M(Bc);
#undef M
}

ULONG SkinColor(const SAM_BRUSH *b)
{
    if (!b->Count) return 0;
    if (b->Kind == SB_RADIAL && b->Count > 1) return b->S[b->Count / 2].Argb;
    if (b->Kind == SB_LINEAR && b->Count > 1) return SkinMix(b->S[0].Argb, b->S[b->Count - 1].Argb, 128);
    return b->S[0].Argb;
}

static LONG Luma(ULONG c) { return (LONG)(R(c) * 299 + Gc(c) * 587 + Bc(c) * 114) / 1000; }

ULONG SkinReadable(ULONG Text, ULONG Back)
{
    LONG d = Luma(Text) - Luma(Back);
    if (d < 0) d = -d;
    if (d >= 90) return Text | 0xFF000000;
    return Luma(Back) > 140 ? 0xFF000000 : 0xFFFFFFFF;
}

/* dark mode: the body goes dark, and what's written on it light */
ULONG SkinC(int Which)
{
    const SAM_SKIN *k = Skin();
    ULONG c = SkinColor(&k->B[Which]);
    if (SkinDark) {
        if (Which == B_BODY) return SkinMix(0xFF1E1F24, c, 30) | 0xFF000000;
        if (Which == B_TEXT) return 0xFFECECEC;
        if (Which == B_SHELL) return SkinMix(c, 0xFF101014, 150);
    }
    if (Which == B_TEXT) return SkinReadable(c, SkinC(B_BODY));
    return c;
}

/* ------------------------------------------------------------ brushes */
VOID SkinFill(PSURFACE s, RECT r, LONG Radius, const SAM_BRUSH *b)
{
    if (RectEmpty(&r) || b->Kind == SB_NONE || !b->Count) return;
    if (b->Kind == SB_PINSTRIPES) {
        LONG w = MAX(1, (LONG)b->S[0].Off);
        GdiRoundRect(s, r, Radius, b->S[1].Argb, b->S[1].Argb);
        RECT clip = s->Clip, in;
        if (IntersectRect(&in, &clip, &r)) {
            GdiSetClip(s, &in);
            for (LONG x = r.left; x < r.right; x += 2 * w) GdiFillRect(s, MakeRect(x, r.top, w, r.bottom - r.top), b->S[0].Argb);
            GdiSetClip(s, &clip);
        }
        return;
    }
    GDI_GRADIENT g;
    memset(&g, 0, sizeof(g));
    if (b->Kind == SB_SOLID || b->Count == 1) {
        g.Count = 2;
        g.Color[0] = g.Color[1] = b->S[0].Argb;
        g.Pos[0] = 0; g.Pos[1] = 1000;
        g.Angle = 180;
    } else {
        g.Radial = b->Kind == SB_RADIAL ? 1 : 0;
        g.Angle = b->Vertical ? 180 : 90;
        g.Count = b->Count;
        for (int i = 0; i < b->Count; i++) { g.Color[i] = b->S[i].Argb; g.Pos[i] = (SHORT)b->S[i].Off; }
    }
    GdiGradient(s, r, Radius, &g);
}

/* a solid filled triangle, row by row */
static VOID Tri(PSURFACE s, LONG x0, LONG y0, LONG x1, LONG y1, LONG x2, LONG y2, ULONG c)
{
    LONG top = MIN(y0, MIN(y1, y2)), bot = MAX(y0, MAX(y1, y2));
    for (LONG y = top; y <= bot; y++) {
        LONG lo = 0x7FFFFFFF, hi = -0x7FFFFFFF;
        LONG px[3] = { x0, x1, x2 }, py[3] = { y0, y1, y2 };
        for (int e = 0; e < 3; e++) {
            LONG ax = px[e], ay = py[e], bx = px[(e + 1) % 3], by = py[(e + 1) % 3];
            if ((y < ay && y < by) || (y > ay && y > by) || ay == by) { if (ay == by && y == ay) { lo = MIN(lo, MIN(ax, bx)); hi = MAX(hi, MAX(ax, bx)); } continue; }
            LONG x = ax + (bx - ax) * (y - ay) / (by - ay);
            lo = MIN(lo, x); hi = MAX(hi, x);
        }
        if (hi >= lo) GdiFillRect(s, MakeRect(lo, y, hi - lo + 1, 1), c);
    }
}

static VOID Dot(PSURFACE s, LONG cx, LONG cy, LONG r, ULONG c)
{
    if (r < 1) r = 1;
    GdiRoundRect(s, MakeRect(cx - r, cy - r, 2 * r, 2 * r), r, c, c);
}

static VOID DrawShape(PSURFACE s, int Shape, LONG x, LONG y, LONG r, ULONG c, ULONG t)
{
    switch (Shape) {
    case SH_RING: GdiRoundFrame(s, MakeRect(x - r, y - r, 2 * r, 2 * r), r, c); break;
    case SH_SQUARE: GdiFillRect(s, MakeRect(x - r, y - r, 2 * r, 2 * r), c); break;
    case SH_DIAMOND: Tri(s, x, y - r, x + r, y, x - r, y, c); Tri(s, x - r, y, x + r, y, x, y + r, c); break;
    case SH_TRIANGLE: Tri(s, x, y - r, x + r, y + r, x - r, y + r, c); break;
    case SH_STAR:
        GdiFillRect(s, MakeRect(x - r, y, 2 * r + 1, 1), c); GdiFillRect(s, MakeRect(x, y - r, 1, 2 * r + 1), c);
        GdiLine(s, x - r / 2, y - r / 2, x + r / 2, y + r / 2, c); GdiLine(s, x - r / 2, y + r / 2, x + r / 2, y - r / 2, c);
        Dot(s, x, y, MAX(1, r / 3), c);
        break;
    case SH_CROSS: GdiFillRect(s, MakeRect(x - r, y - 1, 2 * r, 2), c); GdiFillRect(s, MakeRect(x - 1, y - r, 2, 2 * r), c); break;
    case SH_LINE: GdiFillRect(s, MakeRect(x - r * 2, y, r * 4, 2), c); break;
    case SH_HEART: Dot(s, x - r / 2, y - r / 3, r / 2 + 1, c); Dot(s, x + r / 2, y - r / 3, r / 2 + 1, c); Tri(s, x - r, y - r / 4, x + r, y - r / 4, x, y + r, c); break;
    case SH_LEAF: GdiRoundRect(s, MakeRect(x - r, y - r / 2, 2 * r, r), r / 2, c, c); break;
    case SH_CLOUD: Dot(s, x - r, y, r * 2 / 3, c); Dot(s, x, y - r / 3, r, c); Dot(s, x + r, y, r * 2 / 3, c); break;
    case SH_MIXED: DrawShape(s, (int)(t % 3 == 0 ? SH_CIRCLE : t % 3 == 1 ? SH_SQUARE : SH_TRIANGLE), x, y, r, c, 0); break;
    default: Dot(s, x, y, r, c); break;
    }
}

/* ------------------------------------------------------------ the banner and its animations */
static ULONG Hash(ULONG x) { x ^= x >> 16; x *= 0x7FEB352D; x ^= x >> 15; x *= 0x846CA68B; x ^= x >> 16; return x; }

static VOID PlayFx(PSURFACE s, RECT r, const SAM_FX *f, ULONG Tick, ULONG Seed)
{
    LONG w = r.right - r.left, h = r.bottom - r.top;
    ULONG period = MAX(1u, (ULONG)f->Tenths * 100);       /* ms */
    ULONG ph = (Tick % period) * 1000 / period;           /* 0..999 through the cycle */
    ULONG c = f->Color[0];
    switch (f->Kind) {
    case FX_SHEEN: {
        LONG band = f->Shape == SH_NARROW ? w / 12 : f->Shape == SH_WIDE ? w / 3 : w / 6;
        LONG slope = f->Shape == SH_STEEP ? h * 2 : h / 2;
        LONG x0 = -band - slope + (LONG)((w + 2 * band + 2 * slope) * ph / 1000);
        for (LONG y = 0; y < h; y++) {
            LONG x = x0 + (h - y) * slope / MAX(h, 1);
            for (LONG k = 0; k < band; k++) {
                LONG fall = 256 - ABS(k - band / 2) * 512 / MAX(band, 1);
                if (fall > 0) GdiFillRect(s, MakeRect(r.left + x + k, r.top + y, 1, 1), (((A(c) * (ULONG)fall) >> 8) << 24) | (c & 0xFFFFFF));
            }
        }
        break;
    }
    case FX_FLOW: {          /* a soft light drifting slowly along */
        LONG cx = r.left + (LONG)(w * ph / 1000);
        GdiSoftGlow(s, cx, r.top + h / 2, h * 2, 0x30FFFFFF);
        break;
    }
    case FX_TINT: {
        ULONG n = MAX(1, f->Colors), i = (Tick / period) % n, j = (i + 1) % n;
        GdiFillRect(s, r, SkinMix(f->Color[i], f->Color[j], (int)(ph * 256 / 1000)));
        break;
    }
    case FX_SCAN:
        for (LONG y = (LONG)(ph * 4 / 1000); y < h; y += 4) GdiFillRect(s, MakeRect(r.left, r.top + y, w, 1), c);
        GdiFillRect(s, MakeRect(r.left, r.top + (LONG)(h * ph / 1000), w, 2), c | 0x30000000);
        break;
    case FX_EDGE: {
        LONG x = r.left + (LONG)((w + 80) * ph / 1000) - 40;
        for (LONG k = 0; k < 80; k++) {
            ULONG a = 255 - ABS(k - 40) * 6;
            GdiFillRect(s, MakeRect(x + k - 40, r.bottom - 2, 1, 2), ((a & 255) << 24) | (c & 0xFFFFFF));
        }
        break;
    }
    case FX_MARQUEE:
        for (LONG x = -20 + (LONG)(20 * ph / 1000); x < w; x += 20) GdiFillRect(s, MakeRect(r.left + x, r.top, 8, h), c);
        break;
    case FX_FLICKER:
        if (Hash(Tick / 90 + Seed) % 9 == 0) GdiFillRect(s, r, (Hash(Tick / 90) & 1) ? 0x22FFFFFF : 0x22000000);
        break;
    case FX_RIPPLE: {
        LONG cx = r.left + w * (LONG)(Hash(Tick / period + Seed) % 1000) / 1000, rad = (LONG)(w / 4 * ph / 1000) + 2;
        ULONG a = A(c) * (1000 - ph) / 1000;
        GdiRoundFrame(s, MakeRect(cx - rad, r.top + h / 2 - rad / 3, rad * 2, rad * 2 / 3), rad / 3, (a << 24) | (c & 0xFFFFFF));
        break;
    }
    case FX_LIGHTS: {
        ULONG n = MAX(1, f->Colors);
        LONG k = 0;
        for (LONG x = r.left + w - 150; x < r.right - 110; x += 10, k++) {
            BOOLEAN on = ((Tick / MAX(1u, period / 2)) + (ULONG)k) % 2 == 0;
            Dot(s, x, r.bottom - 6, 2, on ? (f->Color[(ULONG)k % n] | 0xFF000000) : 0x40000000);
        }
        break;
    }
    case FX_WAVE:
        for (LONG x = 0; x < w; x += 2) {
            LONG y = h / 2 + (GdiSin((LONG)((x * 1024 / 120) + (LONG)(ph * 1024 / 1000))) * (h / 4) >> 12);
            GdiFillRect(s, MakeRect(r.left + x, r.top + y, 2, 2), c);
        }
        break;
    case FX_BOUNCE: {
        LONG x = r.left + 20 + (LONG)((w - 200) * ((Tick / 16) % 1000) / 1000), up = GdiSin((LONG)(ph * 512 / 1000));
        Dot(s, x, r.bottom - 6 - (up * (h - 12) >> 12), 4, c | 0xFF000000);
        break;
    }
    case FX_SWIRL: {
        LONG ang = (LONG)(ph * 1024 / 1000);
        for (int k = 0; k < 3; k++) {
            LONG a = ang + k * 341, cx = r.left + w / 2 + (GdiCos(a) * (w / 3) >> 12), cy = r.top + h / 2 + (GdiSin(a) * (h / 3) >> 12);
            GdiSoftGlow(s, cx, cy, h, c);
        }
        break;
    }
    case FX_PULSE: break;    /* the online badge (SkinBanner) */
    default: {               /* rise, fall, drift and twinkle: particles */
        ULONG n = f->Count ? f->Count : 6;
        for (ULONG i = 0; i < n; i++) {
            ULONG hh = Hash(i * 7919 + Seed), off = hh % 1000, p = (ph + off) % 1000;
            LONG x = r.left + (LONG)(hh % (ULONG)MAX(w, 1)), y = r.top + h / 2, size = 2 + (LONG)(hh >> 8) % 3;
            ULONG col = f->Color[i % MAX(1, f->Colors)];
            if (f->Kind == FX_RISE) y = r.bottom - (LONG)((h + 10) * p / 1000);
            else if (f->Kind == FX_FALL) y = r.top - 5 + (LONG)((h + 10) * p / 1000);
            else if (f->Kind == FX_DRIFT) { x = r.left - 10 + (LONG)((w + 20) * p / 1000); y = r.top + 4 + (LONG)((hh >> 4) % (ULONG)MAX(h - 8, 1)); }
            else { if (p > 300) continue; col = (((A(col) * (300 - p) / 300) & 255) << 24) | (col & 0xFFFFFF); y = r.top + 3 + (LONG)((hh >> 4) % (ULONG)MAX(h - 6, 1)); }
            DrawShape(s, f->Shape, x, y, size, col, i);
        }
        break;
    }
    }
}

VOID SkinBanner(PSURFACE s, RECT r, ULONG Tick)
{
    const SAM_SKIN *k = Skin();
    LONG rad = k->CapR;
    SkinFill(s, r, rad, &k->B[B_CAPSULE]);
    if (SkinAnimated) {
        RECT clip = s->Clip, in;
        if (IntersectRect(&in, &clip, &r)) {
            GdiSetClip(s, &in);
            for (int i = 0; i < k->FxCount; i++) PlayFx(s, r, &k->Fx[i], Tick, (ULONG)i * 131 + SkinIndex);
            GdiSetClip(s, &clip);
        }
    }
    if (k->B[B_GLOSS].Kind) SkinFill(s, MakeRect(r.left + 1, r.top + 1, r.right - r.left - 2, (r.bottom - r.top) / 2), MAX(rad - 1, 0), &k->B[B_GLOSS]);
    GdiRoundFrame(s, r, rad, SkinColor(&k->B[B_CAPEDGE]));
}

/* ------------------------------------------------------------ the controls, in the skin's style */
VOID SkinButton(PSURFACE s, RECT r, PCSTR Text, BOOLEAN Hot, BOOLEAN Pressed, BOOLEAN Disabled)
{
    const SAM_SKIN *k = Skin();
    ULONG accent = SkinColor(&k->B[B_ACCENT]), body = SkinC(B_BODY), ink;
    switch (k->Theme) {
    case THEME_CLASSIC: {
        ULONG face = SkinDark ? 0xFF3A3B40 : SkinMix(body, 0xFFC0C0C0, 128);
        GdiFillRect(s, r, face);
        ULONG lt = Pressed ? 0xFF404040 : 0xFFFFFFFF, dk = Pressed ? 0xFFFFFFFF : 0xFF404040;
        GdiFillRect(s, MakeRect(r.left, r.top, r.right - r.left, 1), lt);
        GdiFillRect(s, MakeRect(r.left, r.top, 1, r.bottom - r.top), lt);
        GdiFillRect(s, MakeRect(r.left, r.bottom - 1, r.right - r.left, 1), dk);
        GdiFillRect(s, MakeRect(r.right - 1, r.top, 1, r.bottom - r.top), dk);
        ink = SkinReadable(0xFF000000, face);
        break;
    }
    case THEME_AERO2: {
        ULONG face = Pressed ? SkinMix(accent, 0xFFFFFFFF, 120) : Hot ? SkinMix(accent, 0xFFFFFFFF, 200) : (SkinDark ? 0xFF3A3B40 : 0xFFE5E5E5);
        GdiFillRect(s, r, face);
        GdiRoundFrame(s, r, 0, Hot ? accent | 0xFF000000 : (SkinDark ? 0xFF606068 : 0xFFADADAD));
        ink = SkinReadable(0xFF000000, face);
        break;
    }
    case THEME_AERO: {
        ULONG top = Hot ? SkinMix(accent, 0xFFFFFFFF, 190) : 0xFFF6F6F6, bot = Hot ? SkinMix(accent, 0xFFFFFFFF, 120) : 0xFFDDDDDD;
        if (Pressed) { ULONG t = top; top = bot; bot = t; }
        if (SkinDark) { top = SkinMix(top, 0xFF2A2B30, 180); bot = SkinMix(bot, 0xFF2A2B30, 180); }
        GdiRoundRect(s, r, 3, top, bot);
        GdiFillRect(s, MakeRect(r.left + 2, r.top + (r.bottom - r.top) / 2, r.right - r.left - 4, 1), 0x18000000);
        GdiRoundFrame(s, r, 3, Hot ? 0xFF3C7FB1 : 0xFF707070);
        ink = SkinReadable(0xFF000000, SkinMix(top, bot, 128));
        break;
    }
    default: {               /* Luna: rounded, with a warm glow when hot */
        ULONG top = 0xFFFFFFFF, bot = 0xFFD6D0C5;
        if (Pressed) { top = 0xFFE3E2DA; bot = 0xFFF2F2F0; }
        if (SkinDark) { top = 0xFF4A4B50; bot = 0xFF34353A; }
        GdiRoundRect(s, r, 3, top, bot);
        GdiRoundFrame(s, r, 3, 0xFF003C74);
        if (Hot && !Pressed) GdiRoundFrame(s, InflateRectR(r, -1), 2, 0xFFF8B330);
        ink = SkinReadable(0xFF000000, SkinMix(top, bot, 128));
        break;
    }
    }
    if (Disabled) ink = SkinMix(ink, 0xFF888888, 170);
    LONG tw = FontMeasure(Apxw.FontUi, Text);
    FontDraw(s, Apxw.FontUi, (r.left + r.right - tw) / 2 + (Pressed ? 1 : 0), (r.top + r.bottom) / 2 + 5 + (Pressed ? 1 : 0), Text, ink);
}

VOID SkinOrb(PSURFACE s, RECT r, int Glyph, BOOLEAN Hot, BOOLEAN Pressed)
{
    const SAM_SKIN *k = Skin();
    LONG rad = MIN(k->BtnR, (r.bottom - r.top) / 2);
    if (k->B[B_BUTTON].Kind) SkinFill(s, r, rad, &k->B[B_BUTTON]);
    else GdiRoundRect(s, r, rad, 0x30FFFFFF, 0x10FFFFFF);
    if (Hot) GdiRoundRect(s, r, rad, Pressed ? 0x50000000 : 0x40FFFFFF, Pressed ? 0x50000000 : 0x20FFFFFF);
    GdiRoundFrame(s, r, rad, SkinColor(&k->B[B_BTNEDGE]));
    ULONG ink = Hot ? (SkinColor(&k->B[B_HOVER]) | 0xFF000000) : (SkinColor(&k->B[B_TITLE]) | 0xFF000000);
    LONG cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    if (Glyph == 0) GdiFillRect(s, MakeRect(cx - 4, cy + 2, 8, 2), ink);
    else if (Glyph == 1) { GdiRoundFrame(s, MakeRect(cx - 4, cy - 4, 9, 8), 0, ink); GdiFillRect(s, MakeRect(cx - 4, cy - 4, 9, 2), ink); }
    else for (int d = -4; d <= 4; d++) {
        GdiFillRect(s, MakeRect(cx + d, cy + d, 2, 1), ink);
        GdiFillRect(s, MakeRect(cx + d, cy - d, 2, 1), ink);
    }
}

VOID SkinSlider(PSURFACE s, RECT r, LONG Value, LONG Min, LONG Max, BOOLEAN Hot)
{
    const SAM_SKIN *k = Skin();
    ULONG accent = SkinColor(&k->B[B_ACCENT]) | 0xFF000000;
    LONG y = (r.top + r.bottom) / 2, x = r.left + (r.right - r.left - 10) * (Value - Min) / MAX(Max - Min, 1);
    GdiFillRect(s, MakeRect(r.left, y - 1, r.right - r.left, 3), SkinDark ? 0xFF55565C : 0xFFA0A0A0);
    GdiFillRect(s, MakeRect(r.left, y - 1, x - r.left + 5, 3), accent);
    RECT t = MakeRect(x, r.top + 1, 10, r.bottom - r.top - 2);
    if (k->Theme == THEME_CLASSIC) SkinButton(s, t, "", Hot, FALSE, FALSE);
    else {
        GdiRoundRect(s, t, 3, Hot ? 0xFFFFFFFF : 0xFFF0F0F0, Hot ? SkinMix(accent, 0xFFFFFFFF, 160) : 0xFFC8C8C8);
        GdiRoundFrame(s, t, 3, SkinDark ? 0xFF808088 : 0xFF707070);
    }
}

VOID SkinCheck(PSURFACE s, LONG x, LONG y, BOOLEAN On, BOOLEAN Hot)
{
    ULONG accent = SkinColor(&Skin()->B[B_ACCENT]) | 0xFF000000;
    RECT b = MakeRect(x, y, 13, 13);
    GdiFillRect(s, b, SkinDark ? 0xFF2A2B30 : 0xFFFFFFFF);
    GdiRoundFrame(s, b, 0, Hot ? accent : (SkinDark ? 0xFF808088 : 0xFF707070));
    if (On) for (int i = 0; i < 3; i++) {
        GdiLine(s, x + 3, y + 6 + i - 1, x + 5, y + 8 + i - 1, SkinDark ? 0xFFFFFFFF : 0xFF202020);
        GdiLine(s, x + 5, y + 8 + i - 1, x + 10, y + 3 + i - 1, SkinDark ? 0xFFFFFFFF : 0xFF202020);
    }
}

VOID SkinDrop(PSURFACE s, RECT r, PCSTR Text, BOOLEAN Hot)
{
    ULONG back = SkinDark ? 0xFF2A2B30 : 0xFFFFFFFF, ink = SkinDark ? 0xFFECECEC : 0xFF000000;
    GdiFillRect(s, r, back);
    GdiRoundFrame(s, r, Skin()->Theme == THEME_LUNA ? 2 : 0, Hot ? (SkinColor(&Skin()->B[B_ACCENT]) | 0xFF000000) : (SkinDark ? 0xFF707078 : 0xFF7F9DB9));
    FontDrawFit(s, Apxw.FontUi, r.left + 5, (r.top + r.bottom) / 2 + 5, Text, ink, r.right - r.left - 24);
    LONG ax = r.right - 13, ay = (r.top + r.bottom) / 2 - 1;
    for (int i = 0; i < 4; i++) GdiFillRect(s, MakeRect(ax - 3 + i, ay + i, 7 - 2 * i, 1), ink);
}

VOID SkinSwatch(PSURFACE s, RECT r, ULONG Index)
{
    const SAM_SKIN *k = &SamSkins[Index];
    SkinFill(s, r, MIN(k->ShellR / 2, 6), &k->B[B_SHELL]);
    RECT in = InflateRectR(r, -3);
    SkinFill(s, in, 3, &k->B[B_BODY]);
    RECT cap = MakeRect(in.left + 2, in.top + 2, in.right - in.left - 4, (in.bottom - in.top) / 2);
    SkinFill(s, cap, MIN(k->CapR / 2, 5), &k->B[B_CAPSULE]);
    if (k->B[B_GLOSS].Kind) SkinFill(s, MakeRect(cap.left, cap.top, cap.right - cap.left, (cap.bottom - cap.top) / 2), 3, &k->B[B_GLOSS]);
    ULONG acc = SkinColor(&k->B[B_ACCENT]) | 0xFF000000;
    Dot(s, cap.right - 8, (cap.top + cap.bottom) / 2, 3, acc);
}
