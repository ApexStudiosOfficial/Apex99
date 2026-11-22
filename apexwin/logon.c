/*
 * logon.c - the Welcome screen: a tile for each account, a password box,
 * "Switch User", and Restart / Shut down in the corner. It also shows the
 * locked screen (Win+L) and the "Welcome" / "Logging off" moments between.
 *
 * shell.c paints it instead of the desktop while it's up and sends it the
 * keyboard and mouse.
 *
 * Milestone 26: five looks (Personalize > Login screen, bootstyle.c):
 *   Aero        Windows 7's: account tiles on the logon picture, the brand along the bottom
 *   Kid's Toy   Windows XP's: blue bands, the logo on the left, the accounts listed on the right
 *   Metro Classic  Windows 8's: a lock screen with a big clock, then a coloured sign-in screen
 *   Metro 2015  Windows 10's: the lock screen, then a blurred one with a round account picture
 *   Fluent      Windows 11's: the clock centred at the top, then the same, rounder
 * The lock screen goes up when you click or press a key, like Windows 8 to 11.
 */
#include "shell.h"
#include "fp_codec.h"

enum { LG_PW = 1, LG_GO, LG_SWITCH, LG_RESTART, LG_SHUTDOWN, LG_PIC, LG_TILE = 100,
       LB_USER = 200, LB_PW, LB_OK, LB_CANCEL, LB_SHUTDOWN };

#define TILE_W  150
#define TILE_H  176
#define TILE_GAP 20

static ULONG Mode;
static LONG SW, SH;
static int Chosen = -1;             /* the account whose password box is showing */
static int Hot, Focus = 0;          /* Focus: keyboard tile in the list */
static SH_EDIT Pw;
static CHAR Error[96];
static PCSTR Message;               /* "Welcome", "Logging off..." */
static BOOLEAN Busy;                /* a ring of dots spins beside the message, like Windows 7's */

static BOOLEAN ListView(VOID) { return Chosen < 0; }

/* ------------------------------------------------------------ the Log On box
   The Control Panel's "Login Screen" can swap the Welcome screen for the box Windows 95 to 2000
   used (and XP with the Welcome screen turned off): a plain background and a "Log On to ApexOS"
   dialog where you type your user name and password. C:\ApexOS\logon.ini: Style=Box. */
static BOOLEAN BoxMode;
static SH_EDIT BoxUser, BoxPw;
static int BoxFocus;                /* LB_USER or LB_PW */
#define BOX_BACK RGB(58, 110, 165)  /* Windows 2000's desktop */

static RECT BoxRect(VOID) { return MakeRect(SW / 2 - 210, SH / 2 - 150, 420, Mode == LOGON_LOCKED ? 290 : 262); }
static RECT BoxField(int Id) { RECT b = BoxRect(); return MakeRect(b.left + 130, b.top + (Mode == LOGON_LOCKED ? 150 : 122) + (Id == LB_PW ? 34 : 0), 250, 22); }
static RECT BoxButton(int Id)
{
    RECT b = BoxRect();
    static const LONG xs[] = { 0, 92, 184 };
    LONG w = Id == LB_SHUTDOWN ? 96 : 84;
    return MakeRect(b.right - 296 + xs[Id - LB_OK], b.bottom - 40, w, 24);
}

/* ------------------------------------------------------------ the five looks */
static ULONG LStyle = SCREEN_FLUENT;
static BOOLEAN Curtain;             /* Windows 8-11: the lock screen is down */
static ULONGLONG LiftStart;         /* ...and going up since then */
#define LIFT_MS 340
static BOOLEAN Modern(VOID) { return LStyle == SCREEN_METRO8 || LStyle == SCREEN_METRO10 || LStyle == SCREEN_FLUENT; }
static BOOLEAN Rounded(VOID) { return LStyle == SCREEN_METRO10 || LStyle == SCREEN_FLUENT; }  /* Windows 10 / 11's sign-in */
static BOOLEAN ListAlways(VOID) { return LStyle == SCREEN_XP || Rounded(); }                 /* the accounts stay listed */
static LONG XpBand(VOID) { return MIN(90, SH / 8); }

/* ------------------------------------------------------------ layout */
static RECT TileRect(int i)
{
    LONG n = (LONG)ShAccountCount;
    if (LStyle == SCREEN_XP) {                          /* the right half, one under another */
        LONG top = SH / 2 - n * 72 / 2;
        return MakeRect(SW / 2 + 24, top + i * 72, 330, 64);
    }
    if (Rounded()) return MakeRect(16, SH - 76 - (n - i) * 56, 260, 50);   /* the bottom-left corner */
    LONG total = n * TILE_W + (n - 1) * TILE_GAP;
    return MakeRect(SW / 2 - total / 2 + i * (TILE_W + TILE_GAP), SH / 2 - 120, TILE_W, TILE_H);
}
static RECT BigPicRect(VOID)
{
    switch (LStyle) {
    case SCREEN_XP: { RECT t = TileRect(Chosen); return MakeRect(t.left + 8, t.top + 8, 48, 48); }
    case SCREEN_METRO8: return MakeRect(SW / 2 - 236, SH / 2 - 96, 192, 192);
    case SCREEN_METRO10: case SCREEN_FLUENT: return MakeRect(SW / 2 - 96, SH / 2 - 220, 192, 192);
    default: return MakeRect(SW / 2 - 64, SH / 2 - 170, 128, 128);
    }
}
static RECT PwRect(VOID)
{
    switch (LStyle) {
    case SCREEN_XP: { RECT t = TileRect(Chosen); return MakeRect(t.left + 72, t.top + 32, 200, 24); }
    case SCREEN_METRO8: { RECT p = BigPicRect(); return MakeRect(p.right + 22, p.top + 104, 238, 32); }
    case SCREEN_METRO10: case SCREEN_FLUENT: return MakeRect(SW / 2 - 150, SH / 2 + 50, 264, 34);
    default: return MakeRect(SW / 2 - 116, SH / 2 + 44, 220, 30);
    }
}
static RECT GoRect(VOID)
{
    BOOLEAN pw = ShAccountHasPassword(Chosen);
    RECT p = PwRect();
    switch (LStyle) {
    case SCREEN_XP: return pw ? MakeRect(p.right + 6, p.top, 24, 24) : MakeRect(p.left, p.top, 24, 24);
    case SCREEN_METRO8: return pw ? MakeRect(p.right, p.top, 32, 32) : MakeRect(p.left, p.top, 110, 32);
    case SCREEN_METRO10: case SCREEN_FLUENT: return pw ? MakeRect(p.right, p.top, 36, 34) : MakeRect(SW / 2 - 60, p.top, 120, 34);
    default: return pw ? MakeRect(SW / 2 + 110, SH / 2 + 44, 30, 30) : MakeRect(SW / 2 - 15, SH / 2 + 44, 30, 30);
    }
}
static RECT SwitchRect(VOID)
{
    if (LStyle == SCREEN_METRO8) { RECT p = BigPicRect(); return MakeRect(p.left - 64, p.top + 76, 40, 40); }  /* the back arrow */
    return MakeRect(SW / 2 - 64, SH / 2 + 126, 128, 30);
}
static RECT RestartRect(VOID)
{
    if (LStyle == SCREEN_XP) return MakeRect(0, 0, 0, 0);
    if (Modern()) return MakeRect(SW - 112, SH - 64, 40, 40);
    return MakeRect(SW - 222, SH - 52, 100, 30);
}
static RECT ShutRect(VOID)
{
    if (LStyle == SCREEN_XP) return MakeRect(20, SH - XpBand() / 2 - 18, 170, 36);
    if (Modern()) return MakeRect(SW - 64, SH - 64, 40, 40);
    return MakeRect(SW - 116, SH - 52, 100, 30);
}
static BOOLEAN ShowSwitch(VOID)
{
    if (ListAlways() || ListView()) return FALSE;
    if (LStyle == SCREEN_METRO8) return ShAccountCount > 1;      /* the back arrow leads to the other accounts: none, no arrow */
    return ShAccountCount > 1 || Mode != LOGON_WELCOME;
}

/* ------------------------------------------------------------ painting */
/* The Welcome screen's own picture (\SystemRoot\WEB\LOGON.JPG, like Windows 7's logon background):
   made at 16:10, cropped to the screen's shape and scaled to its size, again when the size changes */
static PVOID PicData;
static ULONG PicSize;
static BOOLEAN PicTried;
static PSURFACE Pic;

static PSURFACE LogonPicture(VOID)
{
    if (Pic && Pic->Width == SW && Pic->Height == SH) return Pic;
    if (Pic) { GdiFreeSurface(Pic); Pic = NULL; }
    if (!PicTried) {
        PicTried = TRUE;
        NTSTATUS st = IoReadWholeFile(L"\\SystemRoot\\WEB\\LOGON.JPG", &PicData, &PicSize);
        if (!NT_SUCCESS(st)) { PicData = NULL; DbgPrint("Logon: no WEB\\LOGON.JPG (%x)\n", st); }
    }
    if (PicData) {
        Pic = ImgDecodePictureCover(PicData, PicSize, SW, SH);
        if (!Pic) DbgPrint("Logon: LOGON.JPG can't be read (%s)\n", ApxImageError());
    }
    return Pic;
}

static VOID Background(PSURFACE s)
{
    PSURFACE pic = LogonPicture();
    if (pic) GdiCopySurface(s, pic, MakeRect(0, 0, SW, SH));
    else {                                       /* no picture: the blurred desktop background, darkened */
        if (Apxw.WallBlur) GdiCopySurface(s, Apxw.WallBlur, MakeRect(0, 0, SW, SH));
        else GdiFillRect(s, MakeRect(0, 0, SW, SH), RGB(10, 40, 90));
        GdiGradientRect(s, MakeRect(0, 0, SW, SH), ARGB(150, 4, 24, 60), ARGB(190, 2, 10, 30));
        GdiSoftGlow(s, SW / 2, SH / 2 - 60, SW / 3, ARGB(50, 60, 150, 255));
    }
    /* the brand along the bottom, like Windows 7's: the orb and "ApexOS Ultimate" */
    PCSTR brand = ShEditionName();
    LONG bw = 40 + FontMeasure(Apxw.FontDisplay, brand);
    LONG bx = SW / 2 - bw / 2, by = SH - 58;
    GdiSoftGlow(s, SW / 2, by + 16, bw * 3 / 4, ARGB(40, 90, 170, 255));
    GdiDrawImageScaled(s, Apxw.Logo ? Apxw.Logo : Apxw.Orb, MakeRect(bx, by, 32, 32), 255);
    FontDrawGlow(s, Apxw.FontDisplay, bx + 40, by + 26, brand, RGB(240, 248, 255), ARGB(110, 0, 20, 60));
}

static VOID Picture(PSURFACE s, RECT r, int Account, BOOLEAN Hot)
{
    RECT f = InflateRectR(r, 6);
    GdiRoundRect(s, f, 8, ARGB(Hot ? 150 : 90, 255, 255, 255), ARGB(Hot ? 90 : 40, 255, 255, 255));
    GdiRoundFrame(s, f, 8, ARGB(Hot ? 230 : 140, 255, 255, 255));
    GdiDrawImageScaled(s, ShUserPicture(ShAccounts[Account].Picture), r, 255);
}

static VOID CenterText(PSURFACE s, PAPXFONT f, LONG y, PCSTR t, ULONG c)
{
    FontDraw(s, f, SW / 2 - FontMeasure(f, t) / 2, y, t, c);
}

static VOID GlassButton(PSURFACE s, RECT r, PCSTR Text, BOOLEAN Hot)
{
    GdiRoundRect(s, r, 4, ARGB(Hot ? 120 : 70, 255, 255, 255), ARGB(Hot ? 70 : 30, 255, 255, 255));
    GdiRoundFrame(s, r, 4, ARGB(Hot ? 220 : 140, 255, 255, 255));
    LONG w = FontMeasure(Apxw.FontUi, Text);
    FontDraw(s, Apxw.FontUi, (r.left + r.right) / 2 - w / 2, r.top + (r.bottom - r.top) / 2 + 5, Text, RGB(255, 255, 255));
}

static VOID ClassicButton(PSURFACE s, RECT r, PCSTR Text, BOOLEAN Default, BOOLEAN Hot)
{
    UNREFERENCED_PARAMETER(Hot);
    GdiFillRect(s, r, RGB(212, 208, 200));
    if (Default) { GdiRoundFrame(s, r, 0, RGB(0, 0, 0)); r = InflateRectR(r, -1); }
    StyBevel(s, r, TRUE);
    LONG w = FontMeasure(Apxw.FontUi, Text);
    FontDraw(s, Apxw.FontUi, (r.left + r.right) / 2 - w / 2, r.top + (r.bottom - r.top) / 2 + 5, Text, RGB(0, 0, 0));
}

/* large text, drawn at its real size so it stays sharp (Milestone 26): the clock face (120 px,
   digits and the colon) for "Scale4" 12 and over, the 48 px light face otherwise; both are read
   from \SystemRoot\FONTS the first time, the display font standing in if they can't be */
static PAPXFONT ClockFont, LargeFont;
static BOOLEAN BigFontsTried;
static PAPXFONT BigFont(LONG Scale4)
{
    if (!BigFontsTried) {
        BigFontsTried = TRUE;
        ClockFont = FontLoadFile(L"\\SystemRoot\\FONTS\\APXCLOCK.FNT");
        LargeFont = FontLoadFile(L"\\SystemRoot\\FONTS\\APXLARGE.FNT");
        if (!ClockFont || !LargeFont) DbgPrint("Logon: the large fonts are missing; using the display font\n");
    }
    PAPXFONT f = Scale4 >= 12 ? ClockFont : LargeFont;
    return f ? f : Apxw.FontDisplay;
}
static LONG BigTextWidth(PCSTR t, LONG Scale4) { return FontMeasure(BigFont(Scale4), t); }
static VOID BigText(PSURFACE s, LONG x, LONG y, PCSTR t, LONG Scale4, ULONG Color)
{
    PAPXFONT f = BigFont(Scale4);
    FontDraw(s, f, x, y + f->Ascent, t, Color);
}

/* an account picture in a circle, its edge smoothed (Windows 10 / 11) */
static PSURFACE RoundTmp;
static VOID RoundPicture(PSURFACE s, RECT r, int Account)
{
    LONG d = r.right - r.left;
    if (!RoundTmp || RoundTmp->Width < d || RoundTmp->Height < d) {
        if (RoundTmp) GdiFreeSurface(RoundTmp);
        RoundTmp = GdiCreateSurface(MAX(d, 200), MAX(d, 200));
        if (!RoundTmp) return;
    }
    GdiSetClip(RoundTmp, NULL);
    GdiFillRect(RoundTmp, MakeRect(0, 0, d, d), RGB(200, 200, 200));
    GdiDrawImageScaled(RoundTmp, ShUserPicture(ShAccounts[Account].Picture), MakeRect(0, 0, d, d), 255);
    RECT v;
    if (!IntersectRect(&v, &r, &s->Clip)) return;
    LONG rr = d * d, inner = (d - 3) * (d - 3);           /* in half-pixel units, squared */
    for (LONG py = v.top; py < v.bottom; py++)
        for (LONG px = v.left; px < v.right; px++) {
            LONG dx = 2 * (px - r.left) + 1 - d, dy = 2 * (py - r.top) + 1 - d, q = dx * dx + dy * dy;
            if (q >= rr) continue;
            ULONG a = q <= inner ? 255 : (ULONG)((rr - q) * 255 / MAX(rr - inner, 1));
            ULONG p = s->Bits[py * s->Stride + px], c = RoundTmp->Bits[(py - r.top) * RoundTmp->Stride + (px - r.left)];
            s->Bits[py * s->Stride + px] = 0xFF000000 | ShMix(p, c, a);
        }
}

/* the spinners: Windows 8 and 10's dots chasing round a ring, Windows 11's turning arc */
static VOID Dots(PSURFACE s, LONG cx, LONG cy, LONG R, ULONG Color)
{
    ULONG t = (ULONG)(ShTicks() % 2200);
    for (int i = 0; i < 5; i++) {
        LONG p = (LONG)t - i * 120;
        if (p < 0 || p > 1700) continue;
        LONG u = p * 1024 / 1700;                          /* 0..1024 of the trip */
        LONG ang = u + 768 - 150 * GdiSin(u) / 4096;     /* slow at the top, quick at the bottom */
        LONG x = cx + R * GdiCos(ang) / 4096, y = cy + R * GdiSin(ang) / 4096;
        ULONG a = p > 1500 ? (ULONG)(1700 - p) * 255 / 200 : 255;
        GdiRoundRect(s, MakeRect(x - 2, y - 2, 5, 5), 2, (a << 24) | (Color & 0xFFFFFF), (a << 24) | (Color & 0xFFFFFF));
    }
}
static VOID Arc(PSURFACE s, LONG cx, LONG cy, LONG R, ULONG Color)
{
    ULONG t = (ULONG)(ShTicks() % 1600);
    LONG start = (LONG)(ShTicks() % 1000) * 1024 / 1000;
    LONG len = 120 + (LONG)(380 * (GdiSin((LONG)t * 1024 / 1600) + 4096) / 8192);
    for (LONG k = 0; k <= len; k += 6) {
        LONG ang = start + k;
        LONG x = cx + R * GdiCos(ang) / 4096, y = cy + R * GdiSin(ang) / 4096;
        GdiRoundRect(s, MakeRect(x - 2, y - 2, 4, 4), 2, Color, Color);
    }
}

/* small white glyphs for the corner buttons */
static VOID Ring(PSURFACE s, LONG cx, LONG cy, LONG R, LONG From, LONG Len, ULONG Color)
{
    for (LONG k = 0; k <= Len; k += 8) {
        LONG ang = From + k;
        GdiFillRect(s, MakeRect(cx + R * GdiCos(ang) / 4096 - 1, cy + R * GdiSin(ang) / 4096 - 1, 2, 2), Color);
    }
}
static VOID PowerGlyph(PSURFACE s, RECT r, BOOLEAN Hot, BOOLEAN Restart)
{
    LONG cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    if (Hot) GdiRoundRect(s, r, Rounded() ? 4 : (r.right - r.left) / 2, ARGB(60, 255, 255, 255), ARGB(60, 255, 255, 255));
    if (Restart) {
        Ring(s, cx, cy, 8, 896 + 64, 860, RGB(255, 255, 255));
        LONG ax = cx + 8 * GdiCos(896 + 64) / 4096, ay = cy + 8 * GdiSin(896 + 64) / 4096;
        GdiFillRect(s, MakeRect(ax - 4, ay - 1, 5, 2), RGB(255, 255, 255));
        GdiFillRect(s, MakeRect(ax - 1, ay - 4, 2, 5), RGB(255, 255, 255));
    } else {
        Ring(s, cx, cy, 8, 768 + 90, 1024 - 180, RGB(255, 255, 255));
        GdiFillRect(s, MakeRect(cx - 1, cy - 11, 2, 10), RGB(255, 255, 255));
    }
}

/* the arrow on the go buttons */
static VOID Arrow(PSURFACE s, RECT g, ULONG Color)
{
    LONG cx = (g.left + g.right) / 2, cy = (g.top + g.bottom) / 2;
    GdiFillRect(s, MakeRect(cx - 7, cy - 1, 12, 2), Color);
    for (LONG i = 0; i < 5; i++) {
        GdiFillRect(s, MakeRect(cx + 1 + i, cy - 5 + i, 2, 1), Color);
        GdiFillRect(s, MakeRect(cx + 1 + i, cy + 4 - i, 2, 1), Color);
    }
}

static int Weekday(int y, int m, int d)             /* 0 = Sunday */
{
    static const int t[] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    if (m < 3) y--;
    return (y + y / 4 - y / 100 + y / 400 + t[(m - 1) % 12] + d) % 7;
}
static VOID ClockText(PCHAR Time, ULONG TSize, PCHAR Date, ULONG DSize)
{
    static PCSTR const days[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
    static PCSTR const months[] = { "January", "February", "March", "April", "May", "June", "July", "August",
                                    "September", "October", "November", "December" };
    TIME_FIELDS n;
    HalQueryRealTimeClock(&n);
    ULONG h12 = n.Hour % 12 ? n.Hour % 12 : 12;
    _snprintf(Time, TSize, "%u:%02u", h12, n.Minute);
    _snprintf(Date, DSize, "%s, %s %u", days[Weekday(n.Year, n.Month, n.Day)], months[(n.Month + 11) % 12], n.Day);
}

/* the lock screen of Windows 8 to 11: the wallpaper and the time, Off pixels up */
static VOID PaintCurtain(PSURFACE s, LONG Off)
{
    RECT v, full = MakeRect(0, 0, SW, SH - Off);
    if (!IntersectRect(&v, &full, &s->Clip)) return;
    PSURFACE wp = Apxw.Wallpaper;
    for (LONG y = v.top; y < v.bottom; y++) {
        LONG sy = y + Off;
        if (wp && sy < wp->Height) memcpy(s->Bits + y * s->Stride + v.left, wp->Bits + sy * wp->Stride + v.left, (SIZE_T)(v.right - v.left) * 4);
        else GdiFillRect(s, MakeRect(v.left, y, v.right - v.left, 1), RGB(10, 40, 90));
    }
    CHAR t[16], d[48];
    ClockText(t, sizeof(t), d, sizeof(d));
    RECT old = s->Clip;
    GdiSetClip(s, &v);
    if (LStyle == SCREEN_FLUENT) {                          /* centred near the top, the date under it */
        LONG tw = BigTextWidth(t, 16), y = SH / 7 - Off;
        GdiSoftGlow(s, SW / 2, y + 80, tw / 2 + 60, ARGB(40, 0, 0, 0));
        BigText(s, SW / 2 - tw / 2, y, t, 16, RGB(255, 255, 255));
        LONG dw = BigTextWidth(d, 5);
        BigText(s, SW / 2 - dw / 2, y + 168, d, 5, RGB(255, 255, 255));
    } else {                                                /* the bottom-left corner */
        LONG x = LStyle == SCREEN_METRO8 ? 60 : 44, y = SH - (LStyle == SCREEN_METRO8 ? 262 : 250) - Off;
        GdiSoftGlow(s, x + 160, y + 120, 260, ARGB(45, 0, 0, 0));
        BigText(s, x, y, t, 16, RGB(255, 255, 255));
        BigText(s, x + 6, y + 166, d, LStyle == SCREEN_METRO8 ? 6 : 7, RGB(255, 255, 255));
    }
    GdiSetClip(s, &old);
}

/* ---------------------------------------------------- Windows XP */
static VOID XpBackground(PSURFACE s)
{
    LONG band = XpBand();
    GdiGradientRect(s, MakeRect(0, band, SW, SH - 2 * band), RGB(92, 126, 220), RGB(86, 120, 214));
    GdiSoftGlow(s, SW / 5, band + 30, SW / 3, ARGB(70, 160, 190, 255));
    GdiFillRect(s, MakeRect(0, 0, SW, band), RGB(0, 50, 156));
    GdiFillRect(s, MakeRect(0, SH - band, SW, band), RGB(0, 50, 156));
    for (LONG x = 0; x < SW; x++) {                          /* the lines under the top band and over the bottom one */
        LONG mid = x < SW / 2 ? x : SW - x;
        ULONG a = (ULONG)(60 + mid * 195 / MAX(SW / 2, 1));
        GdiFillRect(s, MakeRect(x, band, 1, 2), ARGB(a, 200, 220, 255));
        GdiFillRect(s, MakeRect(x, SH - band - 2, 1, 2), ARGB(a, 240, 150, 50));
    }
    for (LONG y = band + 40; y < SH - band - 40; y++) {      /* the divider, fading at its ends */
        LONG mid = MIN(y - band - 40, SH - band - 40 - y);
        GdiFillRect(s, MakeRect(SW / 2, y, 1, 1), ARGB(MIN(200, mid * 3), 255, 255, 255));
    }
}
static VOID XpLeft(PSURFACE s, PCSTR Line)
{
    LONG right = SW / 2 - 30, y = SH / 2 - 70;
    PCSTR ed = ShEditionName() + 7;
    LONG nw = FontMeasure(Apxw.FontDisplay, "ApexOS"), ew = FontMeasure(Apxw.FontUiBold, ed);
    LONG lx = right - MAX(nw, ew) - 76;
    GdiDrawImageScaled(s, Apxw.Logo ? Apxw.Logo : Apxw.Orb, MakeRect(lx, y, 64, 64), 255);
    FontDraw(s, Apxw.FontDisplay, right - MAX(nw, ew), y + 34, "ApexOS", RGB(255, 255, 255));
    FontDraw(s, Apxw.FontUiBold, right - MAX(nw, ew), y + 54, ed, RGB(255, 190, 90));
    if (Line) FontDraw(s, Apxw.FontUi, right - FontMeasure(Apxw.FontUi, Line), y + 106, Line, RGB(255, 255, 255));
}
static VOID PaintXp(PSURFACE s)
{
    XpBackground(s);
    if (Message) {
        PCSTR m = !strcmp(Message, "Welcome") ? "welcome" : Message;
        LONG w = BigTextWidth(m, 8);
        BigText(s, SW / 2 - 30 - w, SH / 2 - 40, m, 8, RGB(255, 255, 255));
        return;
    }
    XpLeft(s, Mode == LOGON_LOCKED ? "This computer is locked." : "To begin, click your user name");
    for (ULONG i = 0; i < ShAccountCount; i++) {
        RECT t = TileRect((int)i);
        BOOLEAN chosen = Chosen == (int)i, hot = Hot == LG_TILE + (int)i || (ListView() && Focus == (int)i);
        if (chosen || hot) {                                  /* the dark blue band fading to the right */
            for (LONG x = 0; x < t.right - t.left; x++)
                GdiFillRect(s, MakeRect(t.left + x, t.top, 1, t.bottom - t.top),
                            ARGB((ULONG)(chosen ? 200 : 110) * (ULONG)(t.right - t.left - x) / (ULONG)(t.right - t.left), 0, 40, 140));
        }
        RECT p = MakeRect(t.left + 8, t.top + 8, 48, 48);
        GdiRoundRect(s, InflateRectR(p, 2), 3, chosen || hot ? RGB(255, 200, 60) : RGB(255, 255, 255), chosen || hot ? RGB(245, 170, 30) : RGB(225, 232, 245));
        GdiDrawImageScaled(s, ShUserPicture(ShAccounts[i].Picture), p, 255);
        FontDraw(s, Apxw.FontUiBold, t.left + 72, t.top + 22, ShAccounts[i].Name, RGB(255, 255, 255));
        if (chosen) {
            if (ShAccountHasPassword(Chosen)) {
                ShEditPaint(s, PwRect(), &Pw, TRUE, TRUE);
                if (!Pw.Len) FontDraw(s, Apxw.FontSmall, PwRect().left + 6, PwRect().top + 16, "Type your password", RGB(150, 150, 150));
            }
            RECT g = GoRect();
            GdiRoundRect(s, g, 3, Hot == LG_GO ? RGB(110, 210, 90) : RGB(80, 190, 60), RGB(40, 140, 30));
            GdiRoundFrame(s, g, 3, RGB(255, 255, 255));
            Arrow(s, g, RGB(255, 255, 255));
            if (Error[0]) FontDraw(s, Apxw.FontSmall, t.left + 72, t.bottom + 10, Error, RGB(255, 230, 150));
        } else if (Mode != LOGON_WELCOME && (int)i == ShCurrentAccount) FontDraw(s, Apxw.FontSmall, t.left + 72, t.top + 40, "Logged on", RGB(220, 230, 255));
    }
    if (Mode == LOGON_WELCOME) {
        RECT r = ShutRect(), b = MakeRect(r.left, r.top + 3, 30, 30);
        GdiRoundRect(s, b, 4, Hot == LG_SHUTDOWN ? RGB(250, 110, 70) : RGB(230, 80, 40), RGB(190, 40, 20));
        GdiRoundFrame(s, b, 4, RGB(255, 255, 255));
        PowerGlyph(s, InflateRectR(b, 2), FALSE, FALSE);
        FontDraw(s, Apxw.FontUi, b.right + 10, b.top + 20, "Turn off ApexOS", RGB(255, 255, 255));
    }
    PCSTR note = "After you log on, you can add or change accounts in Control Panel's User Accounts.";
    FontDrawFit(s, Apxw.FontSmall, SW / 2 + 24, SH - XpBand() / 2 + 4, note, RGB(220, 230, 255), SW / 2 - 40);
}

/* ---------------------------------------------------- Windows 8 */
static ULONG Metro8Color(VOID) { return ShMix(ShColors.Accent, RGB(20, 10, 40), 150); }
static VOID PaintMetro8(PSURFACE s)
{
    GdiFillRect(s, MakeRect(0, 0, SW, SH), Metro8Color());
    if (Message) {
        LONG w = FontMeasure(Apxw.FontDisplay, Message);
        Dots(s, SW / 2 - w / 2 - 30, SH / 2 - 8, 14, RGB(255, 255, 255));
        FontDraw(s, Apxw.FontDisplay, SW / 2 - w / 2 + 6, SH / 2 + 2, Message, RGB(255, 255, 255));
        return;
    }
    if (ListView()) {
        for (ULONG i = 0; i < ShAccountCount; i++) {
            RECT t = TileRect((int)i);
            BOOLEAN hot = Hot == LG_TILE + (int)i || Focus == (int)i;
            RECT p = MakeRect(t.left + 15, t.top + 4, 120, 120);
            GdiDrawImageScaled(s, ShUserPicture(ShAccounts[i].Picture), p, 255);
            if (hot) GdiRoundFrame(s, InflateRectR(p, 3), 0, RGB(255, 255, 255));
            LONG w = FontMeasure(Apxw.FontUi, ShAccounts[i].Name);
            FontDrawFit(s, Apxw.FontUi, t.left + MAX(4, (TILE_W - w) / 2), t.top + 146, ShAccounts[i].Name, RGB(255, 255, 255), TILE_W - 8);
        }
    } else {
        RECT p = BigPicRect();
        GdiDrawImageScaled(s, ShUserPicture(ShAccounts[Chosen].Picture), p, 255);
        BigText(s, p.right + 18, p.top + 14, ShAccounts[Chosen].Name, 7, RGB(255, 255, 255));
        if (Mode == LOGON_LOCKED) FontDraw(s, Apxw.FontUi, p.right + 22, p.top + 90, "Locked", RGB(220, 220, 235));
        RECT g = GoRect();
        if (ShAccountHasPassword(Chosen)) {
            RECT pw = PwRect();
            GdiFillRect(s, pw, RGB(255, 255, 255));
            GdiRoundFrame(s, pw, 0, RGB(255, 255, 255));
            ShEditPaintBare(s, InflateRectR(pw, -2), &Pw, TRUE, TRUE);
            if (!Pw.Len) FontDraw(s, Apxw.FontUi, pw.left + 8, pw.top + 21, "Password", RGB(130, 130, 130));
            GdiFillRect(s, g, Hot == LG_GO ? RGB(70, 70, 70) : RGB(40, 40, 40));
            Arrow(s, g, RGB(255, 255, 255));
        } else {
            GdiFillRect(s, g, Hot == LG_GO ? ARGB(90, 255, 255, 255) : ARGB(50, 255, 255, 255));
            GdiRoundFrame(s, g, 0, RGB(255, 255, 255));
            LONG w = FontMeasure(Apxw.FontUi, "Sign in");
            FontDraw(s, Apxw.FontUi, (g.left + g.right) / 2 - w / 2, g.top + 21, "Sign in", RGB(255, 255, 255));
        }
        if (Error[0]) FontDrawFit(s, Apxw.FontUi, p.right + 22, PwRect().bottom + 24, Error, RGB(255, 230, 200), 300);
        if (ShowSwitch()) {                                  /* the back arrow, in a circle */
            RECT b = SwitchRect();
            LONG cx = (b.left + b.right) / 2, cy = (b.top + b.bottom) / 2;
            if (Hot == LG_SWITCH) GdiRoundRect(s, b, 20, ARGB(60, 255, 255, 255), ARGB(60, 255, 255, 255));
            Ring(s, cx, cy, 18, 0, 1024, RGB(255, 255, 255));
            GdiFillRect(s, MakeRect(cx - 7, cy - 1, 14, 2), RGB(255, 255, 255));
            for (LONG i = 0; i < 6; i++) { GdiFillRect(s, MakeRect(cx - 7 + i, cy - 1 - i, 2, 1), RGB(255, 255, 255)); GdiFillRect(s, MakeRect(cx - 7 + i, cy + i, 2, 1), RGB(255, 255, 255)); }
        }
    }
}

/* ---------------------------------------------------- Windows 10 and 11 */
static VOID PaintRounded(PSURFACE s)
{
    BOOLEAN w11 = LStyle == SCREEN_FLUENT;
    if (Apxw.WallBlur) GdiCopySurface(s, Apxw.WallBlur, MakeRect(0, 0, SW, SH));
    else GdiFillRect(s, MakeRect(0, 0, SW, SH), RGB(16, 40, 80));
    GdiFillRect(s, MakeRect(0, 0, SW, SH), w11 ? ARGB(70, 0, 0, 0) : ARGB(100, 0, 10, 30));
    if (Message) {
        LONG w = FontMeasure(Apxw.FontDisplay, Message);
        if (w11) Arc(s, SW / 2, SH / 2 - 40, 16, RGB(255, 255, 255));
        else Dots(s, SW / 2, SH / 2 - 40, 16, RGB(255, 255, 255));
        FontDraw(s, Apxw.FontDisplay, SW / 2 - w / 2, SH / 2 + 22, Message, RGB(255, 255, 255));
        return;
    }
    if (Chosen >= 0) {
        RECT p = BigPicRect();
        RoundPicture(s, p, Chosen);
        CenterText(s, Apxw.FontDisplay, p.bottom + 40, ShAccounts[Chosen].Name, RGB(255, 255, 255));
        RECT g = GoRect();
        if (ShAccountHasPassword(Chosen)) {
            RECT pw = PwRect(), all = (RECT){ pw.left, pw.top, g.right, g.bottom };
            if (w11) {
                GdiRoundRect(s, all, 5, RGB(250, 250, 250), RGB(244, 244, 244));
                GdiFillRect(s, MakeRect(all.left + 4, all.bottom - 2, all.right - all.left - 8, 2), ShColors.Accent);
            } else GdiFillRect(s, all, RGB(255, 255, 255));
            ShEditPaintBare(s, InflateRectR(pw, -3), &Pw, TRUE, TRUE);
            if (!Pw.Len) FontDraw(s, Apxw.FontUi, pw.left + 10, pw.top + 22, w11 ? "PIN or password" : "Password", RGB(120, 120, 120));
            if (w11) {
                if (Hot == LG_GO) GdiRoundRect(s, InflateRectR(g, -4), 4, RGB(225, 225, 225), RGB(225, 225, 225));
                Arrow(s, g, RGB(40, 40, 40));
            } else {
                GdiFillRect(s, g, Hot == LG_GO ? RGB(110, 110, 110) : RGB(80, 80, 80));
                Arrow(s, g, RGB(255, 255, 255));
            }
        } else {
            GdiRoundRect(s, g, w11 ? 5 : 0, Hot == LG_GO ? ARGB(110, 255, 255, 255) : ARGB(70, 255, 255, 255), Hot == LG_GO ? ARGB(110, 255, 255, 255) : ARGB(70, 255, 255, 255));
            LONG w = FontMeasure(Apxw.FontUi, "Sign in");
            FontDraw(s, Apxw.FontUi, (g.left + g.right) / 2 - w / 2, g.top + 22, "Sign in", RGB(255, 255, 255));
        }
        if (Error[0]) CenterText(s, Apxw.FontUi, g.bottom + 30, Error, RGB(255, 225, 210));
        if (Mode == LOGON_LOCKED) CenterText(s, Apxw.FontUi, p.bottom + 64, "Locked", RGB(225, 230, 240));
    }
    if (ShAccountCount > 1)                                   /* the other accounts, bottom left */
        for (ULONG i = 0; i < ShAccountCount; i++) {
            RECT t = TileRect((int)i);
            BOOLEAN sel = Chosen == (int)i, hot = Hot == LG_TILE + (int)i;
            if (sel || hot) GdiRoundRect(s, t, w11 ? 5 : 0, ARGB(sel ? 70 : 45, 255, 255, 255), ARGB(sel ? 70 : 45, 255, 255, 255));
            RoundPicture(s, MakeRect(t.left + 6, t.top + 5, 40, 40), (int)i);
            FontDrawFit(s, Apxw.FontUi, t.left + 56, t.top + 30, ShAccounts[i].Name, RGB(255, 255, 255), t.right - t.left - 62);
        }
}

/* the dialog: a navy title bar, the ApexOS banner, then the fields (or a message) */

static VOID PaintBox(PSURFACE s)
{
    GdiFillRect(s, MakeRect(0, 0, SW, SH), BOX_BACK);
    RECT b = BoxRect();
    if (Message) b = MakeRect(SW / 2 - 170, SH / 2 - 60, 340, 120);
    GdiFillRect(s, MakeRect(b.left + 4, b.top + 4, b.right - b.left, b.bottom - b.top), ARGB(70, 0, 0, 0));
    GdiFillRect(s, b, RGB(212, 208, 200));
    StyBevel(s, b, TRUE);
    /* title bar: navy into blue, left to right, like Windows 2000 */
    RECT t = MakeRect(b.left + 3, b.top + 3, b.right - b.left - 6, 20);
    for (LONG x = 0; x < t.right - t.left; x++)
        GdiFillRect(s, MakeRect(t.left + x, t.top, 1, 20), ShMix(RGB(10, 36, 106), RGB(166, 202, 240), (ULONG)(x * 255 / (t.right - t.left))));
    PCSTR title = Message ? "ApexOS" : Mode == LOGON_LOCKED ? "Unlock Computer" : "Log On to ApexOS";
    FontDraw(s, Apxw.FontUiBold, t.left + 6, t.top + 15, title, RGB(255, 255, 255));
    if (Message) {
        /* Windows 2000's wording */
        PCSTR m = !strcmp(Message, "Welcome") ? "Applying your personal settings..." : !strcmp(Message, "Logging off...") ? "Saving your settings..." : Message;
        LONG w = FontMeasure(Apxw.FontUi, m);
        FontDraw(s, Apxw.FontUi, (b.left + b.right) / 2 - w / 2, b.top + 72, m, RGB(0, 0, 0));
        return;
    }
    /* the banner */
    RECT bn = MakeRect(b.left + 3, t.bottom, b.right - b.left - 6, 72);
    GdiGradientRect(s, bn, RGB(255, 255, 255), RGB(226, 232, 242));
    PAPXIMAGE logo = Apxw.Logo ? Apxw.Logo : Apxw.Orb;
    GdiDrawImageScaled(s, logo, MakeRect(bn.left + 22, bn.top + 10, 52, 52), 255);
    FontDraw(s, Apxw.FontDisplay, bn.left + 86, bn.top + 40, "ApexOS", RGB(10, 36, 106));
    PCSTR ed = ShEditionName() + 7;                       /* "Professional" */
    FontDraw(s, Apxw.FontUiBold, bn.left + 88, bn.top + 60, ed, RGB(70, 90, 140));
    GdiFillRect(s, MakeRect(bn.left, bn.bottom - 3, bn.right - bn.left, 3), RGB(10, 36, 106));
    LONG y = bn.bottom + 18;
    if (Mode == LOGON_LOCKED) {
        CHAR m[160];
        _snprintf(m, sizeof(m), "This computer is in use and has been locked. Only %s or an administrator can unlock it.",
                  ShCurrentAccount >= 0 ? ShAccounts[ShCurrentAccount].Name : "its user");
        FontDrawFit(s, Apxw.FontUi, b.left + 18, y + 4, m, RGB(0, 0, 0), b.right - b.left - 36);
        y += 28;
    }
    for (int id = LB_USER; id <= LB_PW; id++) {
        RECT f = BoxField(id);
        FontDraw(s, Apxw.FontUi, b.left + 24, f.top + 16, id == LB_USER ? "User name:" : "Password:", RGB(0, 0, 0));
        GdiFillRect(s, f, RGB(255, 255, 255));
        StyBevel(s, f, FALSE);
        RECT in = InflateRectR(f, -2);
        ShEditPaint(s, in, id == LB_USER ? &BoxUser : &BoxPw, BoxFocus == id, BoxFocus == id);
    }
    if (Error[0]) FontDrawFit(s, Apxw.FontUi, b.left + 24, BoxField(LB_PW).bottom + 22, Error, RGB(170, 0, 0), b.right - b.left - 48);
    ClassicButton(s, BoxButton(LB_OK), "OK", TRUE, Hot == LB_OK);
    ClassicButton(s, BoxButton(LB_CANCEL), "Cancel", FALSE, Hot == LB_CANCEL);
    ClassicButton(s, BoxButton(LB_SHUTDOWN), Mode == LOGON_LOCKED ? "Log Off..." : "Shut Down...", FALSE, Hot == LB_SHUTDOWN);
}

VOID LogonPaint(PSURFACE s, LONG W, LONG H)
{
    SW = W; SH = H;
    if (BoxMode) { PaintBox(s); return; }
    if (LStyle != SCREEN_AERO) {
        LONG off = 0;
        if (Curtain && LiftStart) {                         /* the lock screen going up, quick then settling */
            ULONG t = (ULONG)(ShTicks() - LiftStart);
            if (t >= LIFT_MS) { Curtain = FALSE; LiftStart = 0; }
            else { ULONG u = 256 - t * 256 / LIFT_MS; off = SH - (LONG)((ULONGLONG)SH * u * u * u / (256 * 256 * 256)); }
        }
        if (!Curtain || off) {
            if (LStyle == SCREEN_XP) PaintXp(s);
            else if (LStyle == SCREEN_METRO8) PaintMetro8(s);
            else PaintRounded(s);
            if (Modern() && Mode == LOGON_WELCOME && !Message) {
                PowerGlyph(s, RestartRect(), Hot == LG_RESTART, TRUE);
                PowerGlyph(s, ShutRect(), Hot == LG_SHUTDOWN, FALSE);
            }
        }
        if (Curtain) PaintCurtain(s, off);
        return;
    }
    Background(s);
    if (Message) {
        LONG tw = FontMeasure(Apxw.FontDisplay, Message), sp = Busy ? 40 : 0;
        LONG x = SW / 2 - (tw + sp) / 2;
        FontDrawGlow(s, Apxw.FontDisplay, x + sp, SH / 2 + 8, Message, RGB(255, 255, 255), ARGB(90, 0, 20, 60));
        if (Busy) {
            /* eight dots round a ring, the bright one going round, a trail fading behind it */
            LONG cx = x + 12, cy = SH / 2 - 2;
            ULONG lead = (ULONG)(ShTicks() / 90) % 8;
            for (ULONG i = 0; i < 8; i++) {
                ULONG age = (lead + 8 - i) % 8;
                ULONG a = age == 0 ? 255 : age < 4 ? 210 - age * 45 : 50;
                LONG px = cx + 10 * GdiCos((LONG)i * 128) / 4096, py = cy + 10 * GdiSin((LONG)i * 128) / 4096;
                GdiRoundRect(s, MakeRect(px - 2, py - 2, 5, 5), 2, ARGB(a, 255, 255, 255), ARGB(a, 200, 230, 255));
            }
        }
        return;
    }
    if (ListView()) {
        for (ULONG i = 0; i < ShAccountCount; i++) {
            RECT t = TileRect((int)i);
            BOOLEAN hot = Hot == LG_TILE + (int)i || Focus == (int)i;
            if (hot) GdiRoundRect(s, t, 6, ARGB(40, 255, 255, 255), ARGB(20, 255, 255, 255));
            Picture(s, MakeRect(t.left + 27, t.top + 12, 96, 96), (int)i, hot);
            LONG w = FontMeasure(Apxw.FontUiBold, ShAccounts[i].Name);
            FontDrawFit(s, Apxw.FontUiBold, t.left + MAX(4, (TILE_W - w) / 2), t.top + 138, ShAccounts[i].Name, RGB(255, 255, 255), TILE_W - 8);
            PCSTR sub = (int)i == ShCurrentAccount && Mode != LOGON_WELCOME ? "Signed in" : ShAccounts[i].Admin ? "Administrator" : "Standard user";
            w = FontMeasure(Apxw.FontSmall, sub);
            FontDraw(s, Apxw.FontSmall, t.left + (TILE_W - w) / 2, t.top + 158, sub, RGB(190, 210, 235));
        }
        CenterText(s, Apxw.FontUi, SH / 2 - 160, Mode == LOGON_SWITCH ? "Pick who wants to use the computer" : "Click your name to begin", RGB(220, 232, 248));
    } else {
        Picture(s, BigPicRect(), Chosen, Hot == LG_PIC);
        CenterText(s, Apxw.FontDisplay, SH / 2 + 2, ShAccounts[Chosen].Name, RGB(255, 255, 255));
        if (Mode == LOGON_LOCKED) CenterText(s, Apxw.FontUi, SH / 2 + 26, "Locked", RGB(190, 210, 235));
        if (ShAccountHasPassword(Chosen)) {
            RECT p = PwRect();
            ShEditPaint(s, p, &Pw, TRUE, TRUE);
            if (!Pw.Len) FontDraw(s, Apxw.FontUi, p.left + 8, p.top + 20, "Password", RGB(140, 144, 152));
        }
        RECT g = GoRect();
        BOOLEAN gh = Hot == LG_GO;
        GdiRoundRect(s, g, 15, gh ? RGB(80, 170, 255) : RGB(40, 130, 230), gh ? RGB(30, 110, 220) : RGB(16, 80, 180));
        GdiRoundFrame(s, g, 15, ARGB(200, 255, 255, 255));
        for (LONG i = 0; i < 6; i++) GdiFillRect(s, MakeRect(g.left + 12 + i, g.top + 9 + i, 2, 12 - 2 * i), RGB(255, 255, 255));
        GdiFillRect(s, MakeRect(g.left + 7, g.top + 14, 7, 2), RGB(255, 255, 255));
        if (Error[0]) CenterText(s, Apxw.FontUi, SH / 2 + 100, Error, RGB(255, 200, 190));
        if (ShowSwitch()) GlassButton(s, SwitchRect(), "Switch User", Hot == LG_SWITCH);
    }
    if (Mode == LOGON_WELCOME) {
        GlassButton(s, RestartRect(), "Restart", Hot == LG_RESTART);
        GlassButton(s, ShutRect(), "Shut down", Hot == LG_SHUTDOWN);
    }
}

/* ------------------------------------------------------------ input */
static int HitTest(LONG x, LONG y)
{
    RECT r;
    if (Message || Curtain) return 0;
    if (BoxMode) {
        for (int id = LB_USER; id <= LB_PW; id++) { r = BoxField(id); if (PtInRect(&r, x, y)) return id; }
        for (int id = LB_OK; id <= LB_SHUTDOWN; id++) { r = BoxButton(id); if (PtInRect(&r, x, y)) return id; }
        return 0;
    }
    if (Mode == LOGON_WELCOME) {
        r = RestartRect(); if (PtInRect(&r, x, y)) return LG_RESTART;
        r = ShutRect(); if (PtInRect(&r, x, y)) return LG_SHUTDOWN;
    }
    if (!ListView()) {
        r = BigPicRect(); if (PtInRect(&r, x, y)) return LG_PIC;
        r = GoRect(); if (PtInRect(&r, x, y)) return LG_GO;
        if (ShAccountHasPassword(Chosen)) { r = PwRect(); if (PtInRect(&r, x, y)) return LG_PW; }
        if (ShowSwitch()) { r = SwitchRect(); if (PtInRect(&r, x, y)) return LG_SWITCH; }
    }
    if (ListView() || (ListAlways() && (LStyle == SCREEN_XP || ShAccountCount > 1)))
        for (ULONG i = 0; i < ShAccountCount; i++) { r = TileRect((int)i); if (PtInRect(&r, x, y)) return LG_TILE + (int)i; }
    return 0;
}

static VOID Redraw(VOID) { ShInvalidate(MakeRect(0, 0, SW, SH)); }

static VOID Choose(int i)
{
    Chosen = i;
    Error[0] = 0;
    ShEditSet(&Pw, "", FALSE);
    Pw.Password = TRUE;
    Redraw();
}

static VOID Submit(VOID)
{
    if (Chosen < 0) return;
    if (!ShCheckPassword(Chosen, Pw.Text)) {
        strcpy(Error, "The password is incorrect. Try again.");
        ShEditSet(&Pw, "", FALSE);
        ShPlaySound(SND_CRITICAL);
        Redraw();
        return;
    }
    int who = Chosen;
    ShEditSet(&Pw, "", FALSE);
    ShLogonFinished(who);
}

/* the box: the account by its name, then its password, like Windows 2000 */
static VOID BoxSubmit(VOID)
{
    int who = -1;
    for (ULONG i = 0; i < ShAccountCount; i++) if (!_stricmp(ShAccounts[i].Name, BoxUser.Text)) who = (int)i;
    if (Mode == LOGON_LOCKED && who != ShCurrentAccount && (who < 0 || !ShAccounts[who].Admin)) who = -1;
    if (who < 0 || !ShCheckPassword(who, BoxPw.Text)) {
        strcpy(Error, "ApexOS couldn't log you on. Check your user name and password, and type them again.");
        ShEditSet(&BoxPw, "", FALSE);
        BoxPw.Password = TRUE;
        BoxFocus = who < 0 ? LB_USER : LB_PW;
        ShPlaySound(SND_CRITICAL);
        Redraw();
        return;
    }
    if (Mode == LOGON_LOCKED && who != ShCurrentAccount) who = ShCurrentAccount;     /* an administrator unlocks it */
    ShEditSet(&BoxPw, "", FALSE);
    BoxPw.Password = TRUE;
    Error[0] = 0;
    ShLogonFinished(who);
}

static VOID BackToList(VOID)
{
    Focus = Chosen >= 0 ? Chosen : 0;
    Chosen = -1;
    Error[0] = 0;
    Redraw();
}

VOID LogonBegin(ULONG M, LONG W, LONG H)
{
    Mode = M;
    SW = W; SH = H;
    Message = NULL;
    Hot = 0;
    Error[0] = 0;
    ShEditSet(&Pw, "", FALSE);
    Pw.Password = TRUE;
    Chosen = -1;
    Focus = ShCurrentAccount >= 0 ? ShCurrentAccount : 0;
    if (M == LOGON_LOCKED && ShCurrentAccount >= 0) Chosen = ShCurrentAccount;
    else if (ShAccountCount == 1) Chosen = 0;            /* one account: straight to its password */
    BoxMode = ShLogonBoxStyle();
    LStyle = ShLoginScreenStyle();
    if (Rounded() && Chosen < 0 && ShAccountCount) Chosen = Focus < (int)ShAccountCount ? Focus : 0;   /* Windows 10/11: the last user */
    Curtain = Modern() && !BoxMode && (M == LOGON_WELCOME || M == LOGON_LOCKED);
    LiftStart = 0;
    if (BoxMode) {
        /* the last user's name is filled in, like Windows 2000 */
        int last = ShCurrentAccount >= 0 ? ShCurrentAccount : 0;
        ShEditSet(&BoxUser, ShAccountCount ? ShAccounts[last].Name : "", FALSE);
        ShEditSet(&BoxPw, "", FALSE);
        BoxPw.Password = TRUE;
        BoxFocus = BoxUser.Len ? LB_PW : LB_USER;
    }
    Redraw();
}

VOID LogonSetMessage(PCSTR Text) { Message = Text; Redraw(); }

/* the Control Panel's preview: either style as it would look now, without touching the real screen's state */
VOID LogonPaintPreview(PSURFACE s, LONG W, LONG H, BOOLEAN Box, ULONG Style)
{
    ULONG style = LStyle;
    BOOLEAN curtain = Curtain;
    LStyle = MIN(Style, SCREEN_STYLES - 1u);
    Curtain = FALSE;
    LONG sw = SW, sh = SH;
    ULONG mode = Mode;
    int chosen = Chosen, hot = Hot, focus = BoxFocus;
    PCSTR msg = Message;
    BOOLEAN box = BoxMode;
    SH_EDIT user = BoxUser, pw = BoxPw;
    CHAR err[sizeof(Error)];
    strcpy(err, Error);
    Mode = LOGON_WELCOME;
    Chosen = ShAccountCount == 1 || (Rounded() && ShAccountCount) ? 0 : -1;
    Hot = 0;
    Message = NULL;
    Error[0] = 0;
    BoxMode = Box;
    ShEditSet(&BoxUser, ShAccountCount ? ShAccounts[ShCurrentAccount >= 0 ? ShCurrentAccount : 0].Name : "Administrator", FALSE);
    ShEditSet(&BoxPw, "", FALSE);
    BoxFocus = LB_PW;
    GdiSetClip(s, NULL);
    LogonPaint(s, W, H);
    SW = sw; SH = sh; Mode = mode; Chosen = chosen; Hot = hot; Message = msg; BoxMode = box;
    BoxUser = user; BoxPw = pw; BoxFocus = focus;
    LStyle = style; Curtain = curtain;
    strcpy(Error, err);
}

/* the lock screen's clock ticks over, or it's going up */
BOOLEAN LogonNeedsFrame(VOID)
{
    static ULONGLONG last;
    if (LiftStart) return TRUE;
    if (Curtain && ShTicks() - last >= 1000) { last = ShTicks(); return TRUE; }
    return FALSE;
}
VOID LogonSetBusy(BOOLEAN B) { Busy = B; Redraw(); }

RECT LogonSpinnerRect(VOID)
{
    if (LStyle == SCREEN_XP) return MakeRect(0, 0, 1, 1);
    if (LStyle == SCREEN_METRO8) { LONG w = Message ? FontMeasure(Apxw.FontDisplay, Message) : 0; return MakeRect(SW / 2 - w / 2 - 50, SH / 2 - 28, 42, 42); }
    if (Rounded()) return MakeRect(SW / 2 - 24, SH / 2 - 64, 48, 48);
    LONG tw = Message ? FontMeasure(Apxw.FontDisplay, Message) : 0;
    LONG x = SW / 2 - (tw + 40) / 2;
    return MakeRect(x - 4, SH / 2 - 18, 34, 34);
}

VOID LogonMouse(LONG x, LONG y, BOOLEAN Down)
{
    if (Curtain) {                                         /* a click sends the lock screen up */
        if (Down && !LiftStart && !Message) { LiftStart = ShTicks(); Redraw(); }
        return;
    }
    int h = HitTest(x, y);
    if (h != Hot) { Hot = h; Redraw(); }
    if (!Down) return;
    if (BoxMode) {
        switch (h) {
        case LB_USER: case LB_PW: BoxFocus = h; ShEditClick(h == LB_USER ? &BoxUser : &BoxPw, InflateRectR(BoxField(h), -2), x); Redraw(); break;
        case LB_OK: BoxSubmit(); break;
        case LB_CANCEL: ShEditSet(&BoxPw, "", FALSE); BoxPw.Password = TRUE; Error[0] = 0; BoxFocus = LB_PW; Redraw(); break;
        case LB_SHUTDOWN:
            if (Mode == LOGON_LOCKED) ShLogonPower(SM_CMD_LOGOFF);
            else ShLogonPower(SM_CMD_SHUTDOWN);
            break;
        }
        return;
    }
    if (h >= LG_TILE) {
        int i = h - LG_TILE;
        if (i == Chosen) return;
        if (!ShAccountHasPassword(i)) ShLogonFinished(i);
        else Choose(i);
        return;
    }
    switch (h) {
    case LG_PIC: case LG_GO:
        Submit();
        break;
    case LG_PW: ShEditClick(&Pw, PwRect(), x); Redraw(); break;
    case LG_SWITCH: if (Mode == LOGON_LOCKED) Mode = LOGON_SWITCH; BackToList(); break;
    case LG_RESTART: ShLogonPower(SM_CMD_RESTART); break;
    case LG_SHUTDOWN: ShLogonPower(SM_CMD_SHUTDOWN); break;
    }
}

VOID LogonKey(PKEY_EVENT k)
{
    if (Message) return;
    if (Curtain) { if (!LiftStart) { LiftStart = ShTicks(); Redraw(); } return; }
    if (BoxMode) {
        if (k->Code == 0x1C) { BoxSubmit(); return; }
        if (k->Code == 0x0F && !k->E0) { BoxFocus = BoxFocus == LB_USER ? LB_PW : LB_USER; Redraw(); return; }
        if (k->Code == 0x01 && !k->E0) { ShEditSet(&BoxPw, "", FALSE); BoxPw.Password = TRUE; Error[0] = 0; Redraw(); return; }
        if (Mode == LOGON_LOCKED && BoxFocus == LB_USER && k->Ch) return;
        if (ShEditKey(BoxFocus == LB_USER ? &BoxUser : &BoxPw, k)) { Error[0] = 0; Redraw(); }
        return;
    }
    if (ListView()) {
        int n = (int)ShAccountCount;
        if (k->E0 && (k->Code == 0x4B || k->Code == 0x4D || k->Code == 0x48 || k->Code == 0x50)) {
            Focus = (Focus + (k->Code == 0x4D || k->Code == 0x50 ? 1 : -1) + n) % n;
            Redraw();
        }
        else if (k->Code == 0x1C && Focus < n) {
            if (!ShAccountHasPassword(Focus)) ShLogonFinished(Focus);
            else Choose(Focus);
        }
        return;
    }
    if (k->Code == 0x1C) { Submit(); return; }
    if (k->Code == 0x01 && !k->E0) {
        if (ShowSwitch()) { if (Mode == LOGON_LOCKED) Mode = LOGON_SWITCH; BackToList(); }
        return;
    }
    if (ShAccountHasPassword(Chosen) && ShEditKey(&Pw, k)) { Error[0] = 0; Redraw(); }
}

/* ------------------------------------------------------------ the shutdown screens (Milestone 27)
   Each era's look, in ApexOS's words: Windows 11's blurred picture and turning arc, Windows 10's
   blue and Windows 8's colour with the chasing dots, Windows 7's Welcome picture and its ring,
   XP's two-tone blue, and the 9x screen with the logo on a sky. */
PCSTR const ShExitStyleNames[EXIT_STYLES + 1] = {
    "Fluent - Windows 11 style", "Metro Classic - Windows 8 style", "Metro 2015 - Windows 10 style",
    "Aero - Windows Vista/7 style", "Kid's Toy - Windows XP style", "Classic - Windows 9x style", "Match the theme",
};
ULONG ShExitStyle = EXIT_MATCH;

ULONG ShEffectiveExitStyle(VOID)
{
    if (ShEffectiveEdition() == ED_SERVER) return EXIT_CLASSIC;
    if (ShExitStyle < EXIT_STYLES) return ShExitStyle;
    switch (ShStyle) {
    case STYLE_FLUENT:  return EXIT_FLUENT;
    case STYLE_METRO:   return EXIT_METRO10;
    case STYLE_LUNA:    return EXIT_XP;
    case STYLE_CLASSIC: return EXIT_CLASSIC;
    default:            return EXIT_AERO;
    }
}

RECT LogonExitSpinnerRect(LONG W, LONG H, ULONG Style)
{
    switch (Style) {
    case EXIT_FLUENT: case EXIT_METRO8: case EXIT_METRO10: return MakeRect(W / 2 - 30, H / 2 - 70, 60, 60);
    case EXIT_AERO: return MakeRect(0, H / 2 - 30, W, 50);
    default: return MakeRect(0, 0, 0, 0);
    }
}

static VOID SevenRing(PSURFACE s, LONG cx, LONG cy)
{
    ULONG lead = (ULONG)(ShTicks() / 90) % 8;
    for (ULONG i = 0; i < 8; i++) {
        ULONG age = (lead + 8 - i) % 8;
        ULONG a = age == 0 ? 255 : age < 4 ? 210 - age * 45 : 50;
        LONG px = cx + 10 * GdiCos((LONG)i * 128) / 4096, py = cy + 10 * GdiSin((LONG)i * 128) / 4096;
        GdiRoundRect(s, MakeRect(px - 2, py - 2, 5, 5), 2, ARGB(a, 255, 255, 255), ARGB(a, 200, 230, 255));
    }
}

VOID LogonPaintExit(PSURFACE s, LONG W, LONG H, ULONG Style, BOOLEAN Restart)
{
    SW = W; SH = H;
    GdiSetClip(s, NULL);
    PCSTR modern = Restart ? "Restarting" : "Shutting down";
    switch (Style) {
    case EXIT_FLUENT:
        if (Apxw.WallBlur && Apxw.WallBlur->Width == W && Apxw.WallBlur->Height == H) GdiCopySurface(s, Apxw.WallBlur, MakeRect(0, 0, W, H));
        else GdiFillRect(s, MakeRect(0, 0, W, H), RGB(20, 30, 50));
        GdiFillRect(s, MakeRect(0, 0, W, H), ARGB(150, 0, 0, 0));
        Arc(s, W / 2, H / 2 - 40, 16, RGB(255, 255, 255));
        CenterText(s, Apxw.FontDisplay, H / 2 + 24, modern, RGB(255, 255, 255));
        break;
    case EXIT_METRO8:
    case EXIT_METRO10:
        GdiFillRect(s, MakeRect(0, 0, W, H), Style == EXIT_METRO8 ? Metro8Color() : RGB(0, 99, 177));
        Dots(s, W / 2, H / 2 - 40, 18, RGB(255, 255, 255));
        CenterText(s, Apxw.FontDisplay, H / 2 + 24, modern, RGB(255, 255, 255));
        break;
    case EXIT_AERO: {
        Background(s);
        PCSTR t = Restart ? "Restarting..." : "Shutting down...";
        LONG tw = FontMeasure(Apxw.FontDisplay, t), x = W / 2 - (tw + 40) / 2;
        FontDrawGlow(s, Apxw.FontDisplay, x + 40, H / 2 + 8, t, RGB(255, 255, 255), ARGB(90, 0, 20, 60));
        SevenRing(s, x + 12, H / 2 - 2);
        break;
    }
    case EXIT_XP:
        XpBackground(s);
        XpLeft(s, Restart ? "ApexOS is restarting..." : "ApexOS is shutting down...");
        break;
    default: {                                                /* the 9x screen: the logo on a sky */
        GdiGradientRect(s, MakeRect(0, 0, W, H), RGB(0, 40, 140), RGB(70, 150, 225));
        GdiSoftGlow(s, W / 5, H / 4, W / 4, ARGB(70, 255, 255, 255));
        GdiSoftGlow(s, W * 3 / 4, H / 3, W / 5, ARGB(60, 255, 255, 255));
        GdiSoftGlow(s, W / 2, H * 4 / 5, W / 3, ARGB(50, 255, 255, 255));
        LONG y = H / 2 - 110;
        GdiDrawImageScaled(s, Apxw.Logo ? Apxw.Logo : Apxw.Orb, MakeRect(W / 2 - 48, y, 96, 96), 255);
        CenterText(s, Apxw.FontDisplay, y + 140, "ApexOS", RGB(255, 255, 255));
        CenterText(s, Apxw.FontUi, y + 176, Restart ? "ApexOS is restarting. Please wait..." : "ApexOS is shutting down. Please wait...", RGB(255, 255, 255));
        break;
    }
    }
}
