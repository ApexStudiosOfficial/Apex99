/*
 * actioncenter.c - notifications, quick settings and the calendar (Milestone 27)
 *
 *   Fluent (Windows 11)   Win+A or the volume icon: Quick Settings, a rounded panel of toggles
 *                         and the volume slider. Win+N or the clock: the notifications with a
 *                         calendar under them.
 *   Metro (Windows 10)    Win+A or the clock: the Action Center, a panel down the right of the
 *                         screen, notifications above, quick actions at the bottom.
 *   Aero, Kid's Toy, Classic  the clock opens a calendar (Windows 7's), Win+A the notifications.
 *
 * The toggles do real things: Wi-Fi opens the network chooser, Airplane mode turns the Wi-Fi off,
 * Night light warms the screen, Focus keeps notifications quiet (they still collect here), Dark
 * mode turns on dark apps (style.c's filter), and Settings opens Control Panel.
 */
#include "shell.h"

enum { AC_NONE, AC_QUICK, AC_NOTIFY, AC_CENTER, AC_CALENDAR };
enum { T_WIFI, T_AIRPLANE, T_NIGHT, T_FOCUS, T_DARK, T_SETTINGS, T_COUNT };
static PCSTR const TileNames[T_COUNT] = { "Wi-Fi", "Airplane mode", "Night light", "Focus", "Dark mode", "All settings" };

#define MAX_NOTES 12
typedef struct { CHAR Title[64]; CHAR Text[160]; CHAR When[16]; } NOTE;
static NOTE Notes[MAX_NOTES];
static ULONG NoteCount;

static ULONG Kind;
static RECT Panel;
static int HotEl;
BOOLEAN ShNightLight, ShFocusAssist, ShAirplane;

enum { EL_TILE = 1, EL_SLIDER = 20, EL_CLEAR = 21, EL_NOTE = 30 };

/* ------------------------------------------------------------ the history */
VOID ShAcAddNote(PCSTR Title, PCSTR Text)
{
    if (NoteCount == MAX_NOTES) { memmove(&Notes[0], &Notes[1], sizeof(NOTE) * (MAX_NOTES - 1)); NoteCount--; }
    NOTE *n = &Notes[NoteCount++];
    memset(n, 0, sizeof(*n));
    strncpy(n->Title, Title ? Title : "", sizeof(n->Title) - 1);
    strncpy(n->Text, Text ? Text : "", sizeof(n->Text) - 1);
    TIME_FIELDS t;
    if (HalQueryRealTimeClock(&t)) _snprintf(n->When, sizeof(n->When), "%u:%02u %s", t.Hour % 12 ? t.Hour % 12 : 12, t.Minute, t.Hour < 12 ? "AM" : "PM");
    if (Kind) ShInvalidate(InflateRectR(Panel, 12));
}

/* ------------------------------------------------------------ layout */
static RECT TaskbarArea(VOID)
{
    RECT wa = ShWorkArea();
    return wa;
}

static RECT TileRect(int i)
{
    LONG tw = (Panel.right - Panel.left - 16 * 2 - 8 * 2) / 3;
    LONG top = Kind == AC_CENTER ? Panel.bottom - 16 - 2 * 60 - 8 - 46 : Panel.top + 16;
    return MakeRect(Panel.left + 16 + (i % 3) * (tw + 8), top + (i / 3) * 68, tw, 60);
}
static RECT SliderRect(VOID)
{
    RECT t = TileRect(T_COUNT - 1);
    return MakeRect(Panel.left + 48, t.bottom + 22, Panel.right - Panel.left - 96, 20);
}
static RECT NoteRect(int i)
{
    LONG top = Panel.top + 44;
    return MakeRect(Panel.left + 12, top + i * 74, Panel.right - Panel.left - 24, 68);
}
static RECT CalRect(VOID)
{
    if (Kind == AC_CALENDAR) return InflateRectR(Panel, -12);
    return MakeRect(Panel.left + 12, Panel.bottom - 250, Panel.right - Panel.left - 24, 238);
}
static RECT ClearRect(VOID) { return MakeRect(Panel.right - 110, Panel.top + 10, 98, 24); }

static VOID Layout(VOID)
{
    RECT wa = TaskbarArea();
    LONG W = Apxw.Width;
    switch (Kind) {
    case AC_QUICK:    Panel = MakeRect(W - 372, wa.bottom - 230, 360, 218); break;
    case AC_NOTIFY:   Panel = MakeRect(W - 372, wa.top + 12, 360, wa.bottom - wa.top - 24); break;
    case AC_CENTER:   Panel = MakeRect(W - 380, wa.top, 380, wa.bottom - wa.top); break;
    case AC_CALENDAR: Panel = MakeRect(W - 300, wa.bottom - 280, 290, 270); break;
    }
}

/* ------------------------------------------------------------ painting */
static BOOLEAN DarkPanel(VOID) { return Kind == AC_CENTER || ShDark || ShStyle == STYLE_AERO; }
static ULONG Ink(VOID) { return DarkPanel() ? RGB(255, 255, 255) : RGB(20, 20, 24); }
static ULONG Dim(VOID) { return DarkPanel() ? RGB(190, 190, 196) : RGB(96, 96, 104); }

static BOOLEAN TileOn(int i)
{
    switch (i) {
    case T_WIFI:     { WLAN_STATUS w; WlanQueryStatus(&w); return !ShAirplane && w.State == WLAN_CONNECTED; }
    case T_AIRPLANE: return ShAirplane;
    case T_NIGHT:    return ShNightLight;
    case T_FOCUS:    return ShFocusAssist;
    case T_DARK:     return ShDarkApps;
    default:         return FALSE;
    }
}

static VOID Background(PSURFACE s)
{
    RECT r = Panel;
    switch (Kind == AC_CENTER ? STYLE_METRO : ShStyle) {
    case STYLE_FLUENT:
        StyDrawShadow(s, r, FALSE, TRUE);
        if (ShSettings.Transparency && Apxw.WallBlur) GdiAcrylic(s, Apxw.WallBlur, r, 8, ShDark ? ARGB(215, 36, 36, 40) : ARGB(215, 243, 243, 246));
        else GdiRoundRect(s, r, 8, ShDark ? RGB(36, 36, 40) : RGB(243, 243, 246), ShDark ? RGB(36, 36, 40) : RGB(243, 243, 246));
        GdiRoundFrame(s, r, 8, ShDark ? RGB(70, 70, 74) : RGB(205, 205, 210));
        break;
    case STYLE_METRO:
        if (ShSettings.Transparency && Apxw.WallBlur) GdiAcrylic(s, Apxw.WallBlur, r, 0, ARGB(225, 31, 31, 31));
        else GdiFillRect(s, r, RGB(31, 31, 31));
        GdiFillRect(s, MakeRect(r.left, r.top, 1, r.bottom - r.top), RGB(70, 70, 70));
        break;
    case STYLE_AERO:
        StyDrawShadow(s, r, FALSE, TRUE);
        if (Apxw.WallBlur) GdiGlass(s, Apxw.WallBlur, r, 6, ARGB(150, 30, 50, 80), 80);
        else GdiRoundRect(s, r, 6, RGB(50, 70, 100), RGB(30, 45, 70));
        break;
    default:
        StyDrawPopup(s, r);
        break;
    }
}

static VOID Glyph(PSURFACE s, int i, LONG cx, LONG cy, ULONG c)
{
    switch (i) {
    case T_WIFI:                                     /* three arcs and a dot */
        for (int k = 1; k <= 3; k++)
            for (LONG a = 896 - 120; a <= 896 + 120; a += 10)
                GdiFillRect(s, MakeRect(cx + k * 4 * GdiCos(a) / 4096, cy + 5 + k * 4 * GdiSin(a) / 4096, 2, 2), c);
        GdiFillRect(s, MakeRect(cx - 1, cy + 4, 3, 3), c);
        break;
    case T_AIRPLANE:
        GdiFillRect(s, MakeRect(cx - 1, cy - 8, 3, 16), c);
        GdiFillRect(s, MakeRect(cx - 8, cy - 1, 17, 3), c);
        GdiFillRect(s, MakeRect(cx - 4, cy + 6, 9, 2), c);
        break;
    case T_NIGHT:                                    /* a crescent */
        GdiRoundRect(s, MakeRect(cx - 7, cy - 7, 14, 14), 7, c, c);
        break;
    case T_FOCUS:
        GdiRoundFrame(s, MakeRect(cx - 7, cy - 7, 14, 14), 7, c);
        GdiFillRect(s, MakeRect(cx - 1, cy - 4, 2, 5), c);
        GdiFillRect(s, MakeRect(cx - 1, cy, 4, 2), c);
        break;
    case T_DARK:
        GdiRoundFrame(s, MakeRect(cx - 7, cy - 7, 14, 14), 7, c);
        for (LONG y = -6; y <= 6; y++) GdiFillRect(s, MakeRect(cx, cy + y, 6 - (y < 0 ? -y : y) / 2, 1), c);
        break;
    default:                                         /* a gear: a ring and teeth */
        GdiRoundFrame(s, MakeRect(cx - 5, cy - 5, 10, 10), 5, c);
        for (LONG a = 0; a < 1024; a += 128) GdiFillRect(s, MakeRect(cx + 7 * GdiCos(a) / 4096 - 1, cy + 7 * GdiSin(a) / 4096 - 1, 3, 3), c);
        break;
    }
}

static VOID PaintTiles(PSURFACE s)
{
    BOOLEAN fluent = Kind == AC_QUICK;
    for (int i = 0; i < T_COUNT; i++) {
        RECT t = TileRect(i);
        BOOLEAN on = TileOn(i), hot = HotEl == EL_TILE + i;
        ULONG bg = on ? ShColors.Accent : DarkPanel() ? (hot ? RGB(72, 72, 76) : RGB(58, 58, 62)) : (hot ? RGB(232, 232, 236) : RGB(251, 251, 253));
        if (fluent) {
            RECT b = MakeRect(t.left, t.top, t.right - t.left, 40);
            GdiRoundRect(s, b, 5, bg | 0xFF000000, bg | 0xFF000000);
            if (!on) GdiRoundFrame(s, b, 5, DarkPanel() ? RGB(80, 80, 84) : RGB(210, 210, 214));
            Glyph(s, i, (b.left + b.right) / 2, (b.top + b.bottom) / 2, on ? RGB(255, 255, 255) : Ink());
            LONG tw = FontMeasure(Apxw.FontSmall, TileNames[i]);
            FontDraw(s, Apxw.FontSmall, (t.left + t.right) / 2 - tw / 2, t.bottom - 4, TileNames[i], Ink());
        } else {                                                       /* Windows 10's square tiles */
            GdiFillRect(s, t, bg | 0xFF000000);
            Glyph(s, i, t.left + 18, t.top + 18, RGB(255, 255, 255));
            FontDrawFit(s, Apxw.FontSmall, t.left + 8, t.bottom - 8, TileNames[i], RGB(255, 255, 255), t.right - t.left - 12);
        }
    }
}

static VOID PaintSlider(PSURFACE s)
{
    RECT r = SliderRect();
    LONG y = (r.top + r.bottom) / 2, v = (LONG)ShGetVolume();
    LONG kx = r.left + (r.right - r.left) * v / 100;
    /* a speaker */
    LONG sx = Panel.left + 22;
    GdiFillRect(s, MakeRect(sx, y - 3, 4, 7), Ink());
    for (LONG k = 0; k < 6; k++) GdiFillRect(s, MakeRect(sx + 4 + k, y - 3 - k, 1, 7 + 2 * k), Ink());
    GdiRoundRect(s, MakeRect(r.left, y - 2, r.right - r.left, 4), 2, DarkPanel() ? RGB(110, 110, 114) : RGB(150, 150, 154), DarkPanel() ? RGB(110, 110, 114) : RGB(150, 150, 154));
    GdiRoundRect(s, MakeRect(r.left, y - 2, kx - r.left, 4), 2, ShColors.Accent, ShColors.Accent);
    GdiRoundRect(s, MakeRect(kx - 9, y - 9, 18, 18), 9, DarkPanel() ? RGB(70, 70, 74) : RGB(255, 255, 255), DarkPanel() ? RGB(70, 70, 74) : RGB(255, 255, 255));
    GdiRoundRect(s, MakeRect(kx - 5, y - 5, 10, 10), 5, ShColors.Accent, ShColors.Accent);
    CHAR b[8];
    _snprintf(b, sizeof(b), "%u", (ULONG)v);
    FontDraw(s, Apxw.FontUi, r.right + 12, y + 5, b, Ink());
}

static int Weekday(int y, int m, int d)
{
    static const int t[] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    if (m < 3) y--;
    return (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7;
}

static VOID PaintCalendar(PSURFACE s, RECT r)
{
    TIME_FIELDS t;
    if (!HalQueryRealTimeClock(&t)) return;
    static PCSTR const months[12] = { "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December" };
    static PCSTR const days[7] = { "Su", "Mo", "Tu", "We", "Th", "Fr", "Sa" };
    BOOLEAN light = Kind == AC_CALENDAR && ShStyle != STYLE_AERO;
    ULONG ink = light ? RGB(20, 20, 24) : Ink(), dim = light ? RGB(110, 110, 118) : Dim();
    CHAR head[40];
    _snprintf(head, sizeof(head), "%s %u", months[(t.Month - 1) % 12], t.Year);
    FontDraw(s, Apxw.FontUiBold, r.left + 8, r.top + 22, head, ink);
    LONG cw = (r.right - r.left - 16) / 7, top = r.top + 40;
    for (int i = 0; i < 7; i++) FontDraw(s, Apxw.FontSmall, r.left + 8 + i * cw + cw / 2 - 6, top + 12, days[i], dim);
    static const UCHAR mdays[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    int n = mdays[(t.Month - 1) % 12] + (t.Month == 2 && t.Year % 4 == 0 && (t.Year % 100 || t.Year % 400 == 0));
    int first = Weekday(t.Year, t.Month, 1);
    for (int d = 1; d <= n; d++) {
        int cell = first + d - 1;
        LONG x = r.left + 8 + (cell % 7) * cw, y = top + 22 + (cell / 7) * 28;
        CHAR b[4];
        _snprintf(b, sizeof(b), "%d", d);
        if (d == t.Day) {
            LONG cx = x + cw / 2;
            GdiRoundRect(s, MakeRect(cx - 13, y + 1, 26, 26), ShStyle == STYLE_CLASSIC || ShStyle == STYLE_METRO ? 0 : 13, ShColors.Accent, ShColors.Accent);
        }
        LONG tw = FontMeasure(Apxw.FontUi, b);
        FontDraw(s, Apxw.FontUi, x + cw / 2 - tw / 2, y + 19, b, d == t.Day ? RGB(255, 255, 255) : ink);
    }
}

static VOID PaintNotes(PSURFACE s, LONG Bottom)
{
    FontDraw(s, Apxw.FontUiBold, Panel.left + 16, Panel.top + 28, "Notifications", Ink());
    if (NoteCount) {
        RECT c = ClearRect();
        if (HotEl == EL_CLEAR) GdiRoundRect(s, c, 4, ARGB(40, 128, 128, 128), ARGB(40, 128, 128, 128));
        FontDraw(s, Apxw.FontSmall, c.left + 18, c.top + 16, "Clear all", Ink());
    }
    if (!NoteCount) { FontDraw(s, Apxw.FontUi, Panel.left + 16, Panel.top + 70, "No new notifications", Dim()); return; }
    for (ULONG k = 0; k < NoteCount; k++) {
        RECT r = NoteRect((int)k);
        if (r.bottom > Bottom) break;
        const NOTE *n = &Notes[NoteCount - 1 - k];
        GdiRoundRect(s, r, Kind == AC_CENTER ? 0 : 6, DarkPanel() ? ARGB(60, 255, 255, 255) : ARGB(200, 255, 255, 255), DarkPanel() ? ARGB(50, 255, 255, 255) : ARGB(190, 255, 255, 255));
        FontDrawFit(s, Apxw.FontUiBold, r.left + 12, r.top + 20, n->Title, Ink(), r.right - r.left - 90);
        FontDraw(s, Apxw.FontSmall, r.right - 12 - FontMeasure(Apxw.FontSmall, n->When), r.top + 18, n->When, Dim());
        FontDrawFit(s, Apxw.FontSmall, r.left + 12, r.top + 40, n->Text, Dim(), r.right - r.left - 24);
        if (strlen(n->Text) > 60) FontDrawFit(s, Apxw.FontSmall, r.left + 12, r.top + 56, n->Text + 60, Dim(), r.right - r.left - 24);
    }
}

VOID ShAcPaint(PSURFACE s)
{
    if (!Kind) return;
    Background(s);
    switch (Kind) {
    case AC_QUICK: PaintTiles(s); PaintSlider(s); break;
    case AC_NOTIFY: PaintNotes(s, CalRect().top - 8); GdiFillRect(s, MakeRect(Panel.left + 12, CalRect().top - 4, Panel.right - Panel.left - 24, 1), ARGB(60, 128, 128, 128)); PaintCalendar(s, CalRect()); break;
    case AC_CENTER: PaintNotes(s, TileRect(0).top - 12); PaintTiles(s); PaintSlider(s); break;
    case AC_CALENDAR: PaintCalendar(s, CalRect()); break;
    }
}

/* ------------------------------------------------------------ input */
BOOLEAN ShAcOpen(VOID) { return Kind != AC_NONE; }
RECT ShAcBounds(VOID) { return Kind ? InflateRectR(Panel, 12) : MakeRect(0, 0, 0, 0); }

VOID ShAcClose(VOID)
{
    if (!Kind) return;
    ShInvalidate(InflateRectR(Panel, 12));
    Kind = AC_NONE;
    HotEl = 0;
}

static VOID Open(ULONG K)
{
    if (Kind == K) { ShAcClose(); return; }
    ShAcClose();
    Kind = K;
    Layout();
    ShInvalidate(InflateRectR(Panel, 12));
}

/* Win+A, Win+N and the clock, by family */
VOID ShAcShow(int Which)                    /* 0: Win+A, 1: Win+N, 2: the clock, 3: the volume icon (Fluent) */
{
    if (ShStyle == STYLE_FLUENT) Open(Which == 0 || Which == 3 ? AC_QUICK : AC_NOTIFY);
    else if (ShStyle == STYLE_METRO) Open(AC_CENTER);
    else Open(Which == 2 ? AC_CALENDAR : AC_NOTIFY);
}

int ShAcHitTest(LONG x, LONG y)
{
    if (!Kind || !PtInRect(&Panel, x, y)) return -1;
    if (Kind == AC_QUICK || Kind == AC_CENTER) {
        for (int i = 0; i < T_COUNT; i++) { RECT t = TileRect(i); if (PtInRect(&t, x, y)) return EL_TILE + i; }
        RECT sl = InflateRectR(SliderRect(), 6);
        if (PtInRect(&sl, x, y)) return EL_SLIDER;
    }
    if (Kind != AC_CALENDAR && Kind != AC_QUICK && NoteCount) { RECT c = ClearRect(); if (PtInRect(&c, x, y)) return EL_CLEAR; }
    return 0;
}

VOID ShAcHover(int El) { if (El != HotEl) { HotEl = El; if (Kind) ShInvalidate(Panel); } }

static VOID Toggle(int i)
{
    switch (i) {
    case T_WIFI: ShAcClose(); ShShowNetworkChooser(); return;
    case T_AIRPLANE:
        ShAirplane = !ShAirplane;
        if (ShAirplane) WlanDisconnect();
        DbgPrint("Shell: airplane mode %s\n", ShAirplane ? "on" : "off");
        break;
    case T_NIGHT: ShNightLight = !ShNightLight; ShInvalidate(MakeRect(0, 0, Apxw.Width, Apxw.Height)); break;
    case T_FOCUS: ShFocusAssist = !ShFocusAssist; break;
    case T_DARK: ShSetDarkApps(!ShDarkApps); break;
    default: ShAcClose(); ShOpenWindow(&ControlPanelWindow); return;
    }
    ShSaveSettings();
    ShInvalidate(Panel);
}

VOID ShAcSlide(LONG x)
{
    RECT r = SliderRect();
    ShSetVolume((ULONG)CLAMP((x - r.left) * 100 / MAX(r.right - r.left, 1), 0, 100));
    ShVolumeChanged();
    ShInvalidate(Panel);
}

VOID ShAcClick(int El, LONG x)
{
    if (El >= EL_TILE && El < EL_TILE + T_COUNT) Toggle(El - EL_TILE);
    else if (El == EL_SLIDER) ShAcSlide(x);
    else if (El == EL_CLEAR) { NoteCount = 0; ShInvalidate(Panel); }
}
