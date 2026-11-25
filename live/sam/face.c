/*
 * face.c - Sam's face: a little screen with two eyes and a mouth. The mouth flaps while he talks,
 * he blinks every four seconds or so, and after 30 quiet seconds he does something small (looks
 * about, yawns, blinks twice, raises his brows, nods off, whistles). Easter eggs change his
 * expression, and he dresses up for the holidays and your birthday. Drawn at any size: the shapes
 * are in the Windows version's units (a 60 x 48 screen) and scaled.
 */
#include "sam.h"

CHAR FaceExpression[16], FaceHoliday[16];
static int HoldTicks;                       /* after he goes quiet, the expression stays this long */
static ULONG Tick;
static LONG EyeL = 8, EyeR = 8, MouthH = 3, MouthW = 22;   /* in tenths? no: in face units */
static LONG ShiftX10, ShiftY10;             /* tenths of a unit */
static LONG BrowTiltL, BrowTiltR, BrowLift10;
static BOOLEAN BrowsShown;
static ULONG ColorOverride;                 /* 0 = the skin's accent */
static LONG SmileScale100 = 100, PumpkinScale100 = 100, RotorW = 44;

/* idle animations */
static const PCSTR IdleNames[] = { "look", "yawn", "blink", "brows", "nod", "whistle" };
static int Idle = -1, LastIdle = -1, IdleTick;
static ULONG NextIdle;                      /* tick count */
#define IDLE_EVERY 30000
#define IDLE_TICKS 30

static BOOLEAN Is(PCSTR a) { PCSTR look = FaceExpression[0] ? FaceExpression : FaceHoliday; return !strcmp(look, a); }

static ULONG Now(VOID) { return (ULONG)KeQueryTickCount(); }

VOID FaceSet(PCSTR Expression)
{
    if (!Expression || !strcmp(Expression, "none")) Expression = "";
    strncpy(FaceExpression, Expression, sizeof(FaceExpression) - 1);
    FaceExpression[sizeof(FaceExpression) - 1] = 0;
    HoldTicks = 0;
    Idle = -1;
    NextIdle = Now() + IDLE_EVERY;
    ShiftX10 = ShiftY10 = 0;
    BrowLift10 = 0;
    BrowsShown = Is("angry") || Is("confused") || Is("crazy") || Is("nostalgic");
    BrowTiltL = Is("angry") ? 25 : Is("confused") ? -8 : Is("nostalgic") ? -12 : 0;
    BrowTiltR = Is("angry") ? -25 : Is("confused") ? -28 : Is("nostalgic") ? 12 : 0;
    ColorOverride = Is("angry") ? 0xFFFF4500 : Is("nostalgic") ? 0xFFDADAD2 : Is("halloween") ? 0xFFFF8C1A :
                    Is("thanksgiving") ? 0xFFE8A33D : Is("christmas") ? 0xFF3DDC84 : Is("newyears") ? 0xFFFFD34D :
                    Is("birthday") ? 0xFFFF7AC8 : 0;
    SmileScale100 = 100;
}

VOID FaceHold(PCSTR Expression) { FaceSet(Expression); HoldTicks = -30; }

static BOOLEAN BirthdayToday(VOID)
{
    TIME_FIELDS t;
    if (!Set.Birthday[0] || !HalQueryRealTimeClock(&t)) return FALSE;
    CHAR d[8];
    _snprintf(d, sizeof(d), "%02u-%02u", t.Month, t.Day);
    if (!strcmp(d, Set.Birthday)) return TRUE;
    /* Feb 29 outside leap years: the 28th */
    return !strcmp(Set.Birthday, "02-29") && t.Month == 2 && t.Day == 28 && (t.Year % 4 != 0);
}

VOID FaceRefreshHoliday(VOID)
{
    TIME_FIELDS t;
    PCSTR look = "";
    if (Set.HolidayFaces && HalQueryRealTimeClock(&t)) {
        if (BirthdayToday()) look = "birthday";
        else if ((t.Month == 12 && t.Day == 31) || (t.Month == 1 && t.Day == 1)) look = "newyears";
        else if ((t.Month == 7 && t.Day == 4) || (t.Month == 11 && t.Day == 11)) look = "america";
        else if (t.Month == 10) look = "halloween";
        else if (t.Month == 11) look = "thanksgiving";
        else if (t.Month == 12) look = "christmas";
    }
    if (!strcmp(look, FaceHoliday)) return;
    strcpy(FaceHoliday, look);
    if (look[0]) Unlock("dressed_up");
    if (!FaceExpression[0]) FaceSet("");
}

static ULONG Rainbow(ULONG Hue)
{
    ULONG sector = Hue / 60, rising = (Hue % 60) * 255 / 60, falling = 255 - rising;
    switch (sector) {
    case 0: return 0xFF000000 | (255 << 16) | (rising << 8);
    case 1: return 0xFF000000 | (falling << 16) | (255 << 8);
    case 2: return 0xFF000000 | (255 << 8) | rising;
    case 3: return 0xFF000000 | (falling << 8) | 255;
    case 4: return 0xFF000000 | (rising << 16) | 255;
    default: return 0xFF000000 | (255 << 16) | falling;
    }
}

static LONG Sin10(LONG Angle1024, LONG Amp10) { return GdiSin(Angle1024) * Amp10 >> 12; }

VOID FaceTick(BOOLEAN Speaking)
{
    Tick++;
    if (Tick % 300 == 1) FaceRefreshHoliday();
    /* an expression wears off a second and a half after he goes quiet */
    if (FaceExpression[0]) {
        if (Speaking) HoldTicks = 0;
        else if (++HoldTicks > 15) FaceSet("");
    }
    LONG h = 3, w = 22;
    if (Speaking) { h = 4 + (LONG)SamRandom(14); w = 16 + (LONG)SamRandom(11); }
    LONG el = Tick % 45 == 0 ? 2 : 8, er = el;
    PCSTR look = FaceExpression[0] ? FaceExpression : FaceHoliday;
    if (!strcmp(look, "halloween")) PumpkinScale100 = 60 + (h - 3) * 100 / 15;
    else if (!strcmp(look, "america")) ColorOverride = (Tick / 10) % 3 == 0 ? 0xFFE0303A : (Tick / 10) % 3 == 1 ? 0xFFFFFFFF : 0xFF4A6CF0;
    else if (!strcmp(look, "angry")) { el = er = 4; w = 26; h = MIN(h, 7); }
    else if (!strcmp(look, "confused")) { el = 11; er = 5; w = MIN(w, 10); h = MAX(h, 6); }
    else if (!strcmp(look, "wink")) { el = 2; w += 8; }
    else if (!strcmp(look, "pilot")) { ShiftY10 = Sin10((LONG)(Tick * 1024 / 16), 30); ShiftX10 = Sin10((LONG)(Tick * 1024 / 25) + 256, 20); RotorW = Tick % 2 ? 12 : 46; }
    else if (!strcmp(look, "happy")) { SmileScale100 = 80 + (h - 3) * 100 / 15; ShiftY10 = Sin10((LONG)(Tick * 1024 / 19), 12); }
    else if (!strcmp(look, "nostalgic")) { el = er = MIN(el, 4); w = MIN(w, 16); ShiftY10 = Sin10((LONG)(Tick * 1024 / 75), 15); }
    else if (!strcmp(look, "trippy")) {
        ColorOverride = Rainbow(Tick * 9 % 360);
        el = er = 3; w = 28; h = MAX(3, h / 2);
        ShiftX10 = Sin10((LONG)(Tick * 1024 / 57), 40); ShiftY10 = Sin10((LONG)(Tick * 1024 / 82) + 256, 20);
    } else if (!strcmp(look, "crazy")) {
        el = 3 + (LONG)SamRandom(11); er = 3 + (LONG)SamRandom(11);
        h = 3 + (LONG)SamRandom(16); w = 8 + (LONG)SamRandom(24);
        ShiftX10 = (LONG)SamRandom(80) - 40; ShiftY10 = (LONG)SamRandom(80) - 40;
        BrowTiltL = (LONG)SamRandom(90) - 45; BrowTiltR = (LONG)SamRandom(90) - 45;
        if (Tick % 2 == 0) ColorOverride = 0xFF000000 | ((110 + SamRandom(146)) << 16) | ((110 + SamRandom(146)) << 8) | (110 + SamRandom(146));
    }

    /* idle animations: only on his everyday face, while he's quiet */
    if (Speaking) {
        if (Idle >= 0) { Idle = -1; ShiftX10 = ShiftY10 = 0; BrowLift10 = 0; BrowsShown = Is("angry") || Is("confused") || Is("crazy") || Is("nostalgic"); }
        NextIdle = Now() + IDLE_EVERY;
    } else if (!FaceExpression[0]) {
        if (Idle < 0 && (LONG)(Now() - NextIdle) >= 0) {
            int pick;
            do pick = (int)SamRandom(ARRAYSIZE(IdleNames)); while (pick == LastIdle);
            Idle = LastIdle = pick;
            IdleTick = 0;
        }
        if (Idle >= 0) {
            IdleTick++;
            LONG t = IdleTick * 1000 / IDLE_TICKS;                  /* 0..1000 */
            LONG arc = GdiSin((LONG)(t * 512 / 1000)) * 1000 >> 12;  /* swells to 1000 in the middle */
            switch (Idle) {
            case 0: ShiftX10 = Sin10((LONG)(t * 1024 / 1000), 70); break;
            case 1: h = 3 + 16 * arc / 1000; w = 14 + 4 * arc / 1000; el = er = MAX(2, 8 - 7 * arc / 1000); break;
            case 2: { BOOLEAN shut = (t > 150 && t < 300) || (t > 500 && t < 650); el = er = shut ? 2 : 8; break; }
            case 3: BrowsShown = TRUE; BrowLift10 = 50 * arc / 1000; el = er = 8 + 2 * arc / 1000; break;
            case 4: ShiftY10 = 60 * arc / 1000; el = er = MAX(2, 8 - 7 * arc / 1000); break;
            case 5: w = 6; h = 6; ShiftY10 = Sin10((LONG)(t * 3 * 1024 / 1000), 15); break;
            }
            if (IdleTick >= IDLE_TICKS) FaceSet("");
        }
    }
    MouthH = h; MouthW = w; EyeL = el; EyeR = er;
}

/* ------------------------------------------------------------ drawing */
static LONG S100;                           /* scale: pixels per 100 face units */
static LONG OX, OY;                         /* the face's origin on the surface */
#define X(u) (OX + (LONG)(u) * S100 / 100)
#define Y(u) (OY + (LONG)(u) * S100 / 100)
#define L(u) ((LONG)(u) * S100 / 100)

static VOID Ellipse(PSURFACE s, LONG x, LONG y, LONG w, LONG h, ULONG c)   /* face units x10 */
{
    RECT r = MakeRect(OX + x * S100 / 1000, OY + y * S100 / 1000, MAX(1, w * S100 / 1000), MAX(1, h * S100 / 1000));
    GdiRoundRect(s, r, MIN(r.right - r.left, r.bottom - r.top) / 2, c, c);
}
static VOID Box(PSURFACE s, LONG x, LONG y, LONG w, LONG h, ULONG c)       /* face units x10 */
{
    GdiFillRect(s, MakeRect(OX + x * S100 / 1000, OY + y * S100 / 1000, MAX(1, w * S100 / 1000), MAX(1, h * S100 / 1000)), c);
}
/* a thick stroke through a quadratic curve (face units x10) */
static VOID Quad(PSURFACE s, LONG x0, LONG y0, LONG cx, LONG cy, LONG x1, LONG y1, LONG Thick10, ULONG c)
{
    LONG r = MAX(1, Thick10 * S100 / 2000);
    for (int i = 0; i <= 24; i++) {
        LONG t = i * 1000 / 24, u = 1000 - t;
        LONG x = (u * u / 1000 * x0 + 2 * u * t / 1000 * cx + t * t / 1000 * x1) / 1000;
        LONG y = (u * u / 1000 * y0 + 2 * u * t / 1000 * cy + t * t / 1000 * y1) / 1000;
        LONG px = OX + x * S100 / 1000, py = OY + y * S100 / 1000;
        GdiRoundRect(s, MakeRect(px - r, py - r, 2 * r, 2 * r), r, c, c);
    }
}
static VOID Tri10(PSURFACE s, LONG ax, LONG ay, LONG bx, LONG by, LONG cx, LONG cy, ULONG c)
{
    LONG px[3] = { OX + ax * S100 / 1000, OX + bx * S100 / 1000, OX + cx * S100 / 1000 };
    LONG py[3] = { OY + ay * S100 / 1000, OY + by * S100 / 1000, OY + cy * S100 / 1000 };
    LONG top = MIN(py[0], MIN(py[1], py[2])), bot = MAX(py[0], MAX(py[1], py[2]));
    for (LONG y = top; y <= bot; y++) {
        LONG lo = 0x7FFFFFFF, hi = -0x7FFFFFFF;
        for (int e = 0; e < 3; e++) {
            LONG x0 = px[e], y0 = py[e], x1 = px[(e + 1) % 3], y1 = py[(e + 1) % 3];
            if (y0 == y1) { if (y == y0) { lo = MIN(lo, MIN(x0, x1)); hi = MAX(hi, MAX(x0, x1)); } continue; }
            if ((y < y0 && y < y1) || (y > y0 && y > y1)) continue;
            LONG x = x0 + (x1 - x0) * (y - y0) / (y1 - y0);
            lo = MIN(lo, x); hi = MAX(hi, x);
        }
        if (hi >= lo) GdiFillRect(s, MakeRect(lo, y, hi - lo + 1, 1), c);
    }
}
/* a rotated bar (the brows): centre, length and angle in degrees */
static VOID Bar(PSURFACE s, LONG cx10, LONG cy10, LONG len10, LONG thick10, LONG Deg, ULONG c)
{
    LONG a = Deg * 1024 / 360, dx = GdiCos(a) * len10 / 2 >> 12, dy = GdiSin(a) * len10 / 2 >> 12;
    for (LONG k = -thick10 / 2; k <= thick10 / 2; k += 5) {
        LONG ox = -(GdiSin(a) * k >> 12), oy = GdiCos(a) * k >> 12;
        GdiLine(s, OX + (cx10 - dx + ox) * S100 / 1000, OY + (cy10 - dy + oy) * S100 / 1000,
                OX + (cx10 + dx + ox) * S100 / 1000, OY + (cy10 + dy + oy) * S100 / 1000, c);
    }
}

VOID FacePaint(PSURFACE s, RECT r, ULONG Accent, ULONG Screen, ULONG Edge)
{
    LONG w = r.right - r.left;
    LONG rad = MAX(4, w / 8);
    GdiRoundRect(s, r, rad, Screen, Screen);
    GdiRoundFrame(s, r, rad, Edge);
    GdiRoundFrame(s, InflateRectR(r, -1), rad - 1, Edge);
    RECT in = InflateRectR(r, -2), clip = s->Clip, cl;
    if (!IntersectRect(&cl, &clip, &in)) return;
    GdiSetClip(s, &cl);
    S100 = MIN((in.right - in.left) * 100 / 60, (in.bottom - in.top) * 100 / 48);
    OX = in.left + ((in.right - in.left) - L(60)) / 2 + ShiftX10 * S100 / 1000;
    OY = in.top + ((in.bottom - in.top) - L(48)) / 2 + ShiftY10 * S100 / 1000;
    ULONG c = ColorOverride ? ColorOverride : (Accent | 0xFF000000);
    BOOLEAN happy = Is("happy"), halloween = Is("halloween"), old = Is("nostalgic"), pilot = Is("pilot");

    if (!happy && !halloween) {
        LONG wl = MAX(EyeL, 8), wr = MAX(EyeR, 8);
        Ellipse(s, 130 + (80 - wl * 10) / 2, 140, wl * 10, EyeL * 10, c);
        Ellipse(s, 600 - 130 - 80 + (80 - wr * 10) / 2, 140, wr * 10, EyeR * 10, c);
        Ellipse(s, 300 - MouthW * 5, 480 - 100 - MouthH * 10, MouthW * 10, MouthH * 10, c);
    }
    if (happy) {
        Quad(s, 110, 180, 160, 90, 210, 180, 25, c);
        Quad(s, 390, 180, 440, 90, 490, 180, 25, c);
        LONG sy = 480 - 80 - 55;
        Quad(s, 180, sy, 300, sy + 110 * SmileScale100 / 100, 420, sy, 25, c);
    }
    if (BrowsShown) {
        LONG lift = BrowLift10;
        Bar(s, 170, 100 - lift, 120, old ? 40 : 20, BrowTiltL, c);
        Bar(s, 430, (Is("confused") ? 60 : 100) - lift, 120, old ? 40 : 20, BrowTiltR, c);
    }
    if (pilot || old) {
        LONG gr = 80 * S100 / 1000;
        GdiRoundFrame(s, MakeRect(X(9), Y(10), 2 * gr, 2 * gr), gr, c);
        GdiRoundFrame(s, MakeRect(X(9) + 1, Y(10) + 1, 2 * gr - 2, 2 * gr - 2), gr - 1, c);
        GdiRoundFrame(s, MakeRect(X(60 - 9 - 16), Y(10), 2 * gr, 2 * gr), gr, c);
        GdiRoundFrame(s, MakeRect(X(60 - 9 - 16) + 1, Y(10) + 1, 2 * gr - 2, 2 * gr - 2), gr - 1, c);
    }
    if (pilot) Box(s, 300 - RotorW * 5, 40, RotorW * 10, 20, c);
    if (old) {
        Box(s, 260, 170, 80, 15, c);
        LONG my = 480 - 160 - 50;
        Quad(s, 160, my + 50, 230, my - 30, 300, my + 30, 30, c);
        Quad(s, 300, my + 30, 370, my - 30, 440, my + 50, 30, c);
    }
    if (Is("confused")) FontDraw(s, Apxw.FontUiBold, X(52), Y(13), "?", c);
    if (halloween) {
        Tri10(s, 110, 200, 160, 110, 210, 200, c);
        Tri10(s, 390, 200, 440, 110, 490, 200, c);
        LONG top = 480 - 70 - 80, sc = PumpkinScale100;
        LONG pts[][2] = { {0,0},{40,50},{80,0},{120,50},{160,0},{200,50},{240,0} };
        for (int i = 0; i + 1 < 7; i++)
            Tri10(s, 180 + pts[i][0], top + pts[i][1] * sc / 100, 180 + pts[i + 1][0], top + pts[i + 1][1] * sc / 100, 180 + (pts[i][0] + pts[i + 1][0]) / 2, top + 80 * sc / 100, c);
        Box(s, 220, top + 40 * sc / 100, 160, 40 * sc / 100, c);
    }
    /* hats */
    if (Is("thanksgiving")) {
        Box(s, 220, -10, 160, 90, 0xFF2B2118); Box(s, 170, 80, 260, 30, 0xFF2B2118);
        GdiRoundFrame(s, MakeRect(X(27), Y(2), L(6), L(5)), 0, 0xFFE8C547);
    }
    if (Is("christmas")) {
        Tri10(s, 200, 90, 380, -20, 480, 90, 0xFFD62828);
        GdiRoundRect(s, MakeRect(X(18), Y(8), L(32), L(4)), L(2), 0xFFFFFFFF, 0xFFFFFFFF);
        Ellipse(s, 410, -50, 60, 60, 0xFFFFFFFF);
    }
    if (Is("newyears") || Is("birthday")) {
        Tri10(s, 220, 100, 300, -30, 380, 100, 0xFFFF4FA3);
        Box(s, 250, 60, 100, 15, 0xFFFFD34D); Box(s, 270, 20, 60, 15, 0xFFFFD34D);
        Ellipse(s, 270, -60, 60, 60, 0xFFFFD34D);
    }
    if (Is("america")) {
        Box(s, 230, -20, 140, 100, 0xFF3C3B6E); Box(s, 230, 40, 140, 20, 0xFFB22234); Box(s, 190, 80, 220, 30, 0xFF3C3B6E);
        Tri10(s, 285, -10, 300, -40, 315, -10, 0xFFFFFFFF);
    }
    GdiSetClip(s, &clip);
}
