/*
 * access.c - Ease of Access (Milestone 37)
 *
 * Magnifier: Win+Plus enlarges the whole screen around the pointer (200%, 300% ... up to 1600%),
 *   Win+Minus makes it smaller again, Win+Esc turns it off. The enlarged view follows the pointer.
 * Colour filters: High contrast (Left Alt+Left Shift+PrtScn) turns every light page dark with bright
 *   text, programs included; also inverted, greyscale, and filters for red-green and blue-yellow
 *   colour blindness. Win+Ctrl+C turns the chosen filter on and off.
 * On-Screen Keyboard (Win+Ctrl+O): a keyboard to click; it types into the window you were using
 *   and never takes the keyboard from it.
 * The Ease of Access Center (Control Panel) has all of them, and Narrator.
 */
#include "shell.h"

SHWINDOW OskWindow, EaseWindow;
static ULONG ChosenFilter = APXW_FILTER_GRAY;     /* what Win+Ctrl+C turns on */
static ULONG MagStep = 200;                       /* the zoom Magnifier starts at */

/* ------------------------------------------------------------ Magnifier */
BOOLEAN ShMagnifierFollow(LONG x, LONG y)
{
    if (Apxw.Zoom <= 100) return FALSE;
    LONG vw = Apxw.Width * 100 / (LONG)Apxw.Zoom, vh = Apxw.Height * 100 / (LONG)Apxw.Zoom;
    LONG vx = CLAMP(x - vw / 2, 0, Apxw.Width - vw), vy = CLAMP(y - vh / 2, 0, Apxw.Height - vh);
    if (vx == Apxw.ViewX && vy == Apxw.ViewY) return FALSE;
    Apxw.ViewX = vx;
    Apxw.ViewY = vy;
    return TRUE;
}

VOID ShSetMagnifier(ULONG Zoom)
{
    Zoom = CLAMP(Zoom, 100u, 1600u);
    if (Zoom == Apxw.Zoom) return;
    if (Apxw.Video.BitsPerPixel != 32 && Zoom > 100) { ShDing(); return; }
    BOOLEAN was = Apxw.Zoom > 100;
    Apxw.Zoom = Zoom;
    Apxw.ViewX = Apxw.ViewY = -1;
    ShMagnifierFollow(ShMouseX, ShMouseY);
    ShInvalidate(MakeRect(0, 0, Apxw.Width, Apxw.Height));
    CHAR t[32];
    if (Zoom > 100) { _snprintf(t, sizeof(t), "Magnifier %u%%", Zoom); ShShowOsd(t); MagStep = Zoom; }
    else if (was) ShShowOsd("Magnifier off");
    ShSpeak(Zoom > 100 ? t : "Magnifier off");
    if (EaseWindow.Open) ShInvalidateWindow(&EaseWindow);
}

/* ------------------------------------------------------------ colour filters */
static PCSTR const FilterNames[APXW_FILTER_COUNT] = { "None", "High contrast", "Inverted", "Greyscale", "Greyscale inverted",
                                                      "Red-green (green weak, deuteranopia)", "Red-green (red weak, protanopia)",
                                                      "Blue-yellow (tritanopia)" };

VOID ShSetFilter(ULONG Filter)
{
    if (Filter >= APXW_FILTER_COUNT || Filter == Apxw.Filter) return;
    Apxw.Filter = Filter;
    if (Filter) ChosenFilter = Filter;
    ShInvalidate(MakeRect(0, 0, Apxw.Width, Apxw.Height));
    ShShowOsd(Filter ? FilterNames[Filter] : "Colour filter off");
    ShSpeak(Filter ? FilterNames[Filter] : "Colour filter off");
    ShSaveSettings();
    if (EaseWindow.Open) ShInvalidateWindow(&EaseWindow);
}

VOID ShToggleHighContrast(VOID) { ShSetFilter(Apxw.Filter == APXW_FILTER_HIGHCONTRAST ? APXW_FILTER_NONE : APXW_FILTER_HIGHCONTRAST); }

BOOLEAN ShAccessKey(USHORT Code, BOOLEAN E0, BOOLEAN Ctrl, BOOLEAN Shift)
{
    UNREFERENCED_PARAMETER(Shift);
    if (!Ctrl && (Code == 0x0D || Code == 0x4E) && !E0) {                  /* Win+Plus */
        ShSetMagnifier(Apxw.Zoom > 100 ? Apxw.Zoom + 100 : MAX(MagStep, 200u));
        return TRUE;
    }
    if (!Ctrl && (Code == 0x0C || Code == 0x4A) && !E0 && Apxw.Zoom > 100) { ShSetMagnifier(Apxw.Zoom - 100); return TRUE; }   /* Win+Minus */
    if (!Ctrl && Code == 0x01 && Apxw.Zoom > 100) { ShSetMagnifier(100); return TRUE; }                                        /* Win+Esc */
    if (Ctrl && Code == 0x2E && !E0) { ShSetFilter(Apxw.Filter ? APXW_FILTER_NONE : ChosenFilter); return TRUE; }               /* Win+Ctrl+C */
    if (Ctrl && Code == 0x18 && !E0) {                                                                                         /* Win+Ctrl+O */
        if (OskWindow.Open) ShCloseWindow(&OskWindow); else ShOpenWindow(&OskWindow);
        return TRUE;
    }
    if (Code == 0x16 && !E0 && !Ctrl) { ShOpenWindow(&EaseWindow); return TRUE; }                                             /* Win+U */
    return FALSE;
}

/* settings.ini */
BOOLEAN ShAccessSetting(PCSTR Key, PCSTR Value)
{
    ULONG v = 0;
    for (PCSTR p = Value; *p >= '0' && *p <= '9'; p++) v = v * 10 + (ULONG)(*p - '0');
    if (!_stricmp(Key, "ColorFilter")) { Apxw.Filter = v < APXW_FILTER_COUNT ? v : 0; return TRUE; }
    if (!_stricmp(Key, "ChosenFilter")) { if (v && v < APXW_FILTER_COUNT) ChosenFilter = v; return TRUE; }
    if (!_stricmp(Key, "MagnifierZoom")) { if (v >= 150 && v <= 1600) MagStep = v; return TRUE; }
    if (!_stricmp(Key, "NarratorSpeed")) { if (v >= 50 && v <= 200) ShNarratorRate = v; return TRUE; }
    if (!_stricmp(Key, "Narrator")) { if (v) ShSetNarrator(TRUE); return TRUE; }
    return FALSE;
}

ULONG ShAccessWriteSettings(PCHAR Out, ULONG Size)
{
    return (ULONG)_snprintf(Out, Size, "[Accessibility]\r\nColorFilter=%u\r\nChosenFilter=%u\r\nMagnifierZoom=%u\r\nNarratorSpeed=%u\r\nNarrator=%u\r\n",
                            Apxw.Filter, ChosenFilter, MagStep, ShNarratorRate, ShNarratorOn ? 1 : 0);
}

/* ------------------------------------------------------------ the On-Screen Keyboard */
typedef struct { PCSTR Label, Shifted; USHORT Code; BOOLEAN E0; UCHAR Width; } OSK_KEY;   /* width in quarter keys */
enum { MOD_NONE, MOD_SHIFT, MOD_CTRL, MOD_ALT, MOD_WIN };
static const OSK_KEY Row0[] = { {"Esc",0,0x01,0,4}, {"`","~",0x29,0,4}, {"1","!",0x02,0,4}, {"2","@",0x03,0,4}, {"3","#",0x04,0,4}, {"4","$",0x05,0,4},
    {"5","%",0x06,0,4}, {"6","^",0x07,0,4}, {"7","&",0x08,0,4}, {"8","*",0x09,0,4}, {"9","(",0x0A,0,4}, {"0",")",0x0B,0,4}, {"-","_",0x0C,0,4},
    {"=","+",0x0D,0,4}, {"Backspace",0,0x0E,0,8} };
static const OSK_KEY Row1[] = { {"Tab",0,0x0F,0,6}, {"q",0,0x10,0,4}, {"w",0,0x11,0,4}, {"e",0,0x12,0,4}, {"r",0,0x13,0,4}, {"t",0,0x14,0,4},
    {"y",0,0x15,0,4}, {"u",0,0x16,0,4}, {"i",0,0x17,0,4}, {"o",0,0x18,0,4}, {"p",0,0x19,0,4}, {"[","{",0x1A,0,4}, {"]","}",0x1B,0,4},
    {"\\","|",0x2B,0,6}, {"Del",0,0x53,1,4} };
static const OSK_KEY Row2[] = { {"Caps",0,0x3A,0,7}, {"a",0,0x1E,0,4}, {"s",0,0x1F,0,4}, {"d",0,0x20,0,4}, {"f",0,0x21,0,4}, {"g",0,0x22,0,4},
    {"h",0,0x23,0,4}, {"j",0,0x24,0,4}, {"k",0,0x25,0,4}, {"l",0,0x26,0,4}, {";",":",0x27,0,4}, {"'","\"",0x28,0,4}, {"Enter",0,0x1C,0,9} };
static const OSK_KEY Row3[] = { {"Shift",0,0x2A,0,9}, {"z",0,0x2C,0,4}, {"x",0,0x2D,0,4}, {"c",0,0x2E,0,4}, {"v",0,0x2F,0,4}, {"b",0,0x30,0,4},
    {"n",0,0x31,0,4}, {"m",0,0x32,0,4}, {",","<",0x33,0,4}, {".",">",0x34,0,4}, {"/","?",0x35,0,4}, {"Shift",0,0x36,0,7}, {"Up",0,0x48,1,4} };
static const OSK_KEY Row4[] = { {"Ctrl",0,0x1D,0,6}, {"Win",0,0x5B,1,5}, {"Alt",0,0x38,0,5}, {"",0,0x39,0,26}, {"Alt",0,0x38,1,5},
    {"Ctrl",0,0x1D,1,5}, {"Left",0,0x4B,1,4}, {"Down",0,0x50,1,4}, {"Right",0,0x4D,1,4} };
static const OSK_KEY *const Rows[5] = { Row0, Row1, Row2, Row3, Row4 };
static const int RowLen[5] = { ARRAYSIZE(Row0), ARRAYSIZE(Row1), ARRAYSIZE(Row2), ARRAYSIZE(Row3), ARRAYSIZE(Row4) };
static BOOLEAN Held[5];                 /* a modifier clicked: held for the next key */
static BOOLEAN CapsOn;
#define OSK_U 13                        /* a quarter key, in pixels */
#define OSK_ROWH 46

static int ModOf(const OSK_KEY *k)
{
    switch (k->Code) { case 0x2A: case 0x36: return MOD_SHIFT; case 0x1D: return MOD_CTRL; case 0x38: return MOD_ALT; case 0x5B: return MOD_WIN; }
    return MOD_NONE;
}

static RECT KeyRect(RECT c, int r, int i)
{
    LONG x = c.left + 8;
    for (int k = 0; k < i; k++) x += Rows[r][k].Width * OSK_U;
    return MakeRect(x, c.top + 8 + r * OSK_ROWH, Rows[r][i].Width * OSK_U - 4, OSK_ROWH - 4);
}

static VOID OskPaint(PSHWINDOW w, PSURFACE s, RECT c)
{
    GdiFillRect(s, c, RGB(28, 30, 36));
    BOOLEAN shift = Held[MOD_SHIFT];
    for (int r = 0; r < 5; r++)
        for (int i = 0; i < RowLen[r]; i++) {
            const OSK_KEY *k = &Rows[r][i];
            RECT kr = KeyRect(c, r, i);
            int id = EL_FIRST + r * 20 + i, mod = ModOf(k);
            BOOLEAN on = (mod && Held[mod]) || (k->Code == 0x3A && CapsOn);
            ULONG bg = w->Pressed == id ? RGB(0, 120, 215) : on ? RGB(0, 95, 184) : w->Hot == id ? RGB(70, 74, 86) : RGB(52, 55, 64);
            GdiRoundRect(s, kr, 4, bg, bg);
            CHAR t[16];
            PCSTR label = k->Label;
            if (shift && k->Shifted) label = k->Shifted;
            else if (k->Label[0] >= 'a' && k->Label[0] <= 'z' && !k->Label[1] && (shift != CapsOn)) { t[0] = (CHAR)(k->Label[0] - 32); t[1] = 0; label = t; }
            LONG tw = FontMeasure(Apxw.FontUi, label);
            FontDraw(s, Apxw.FontUi, kr.left + (kr.right - kr.left - tw) / 2, kr.top + 27, label, RGB(240, 242, 246));
        }
}

static int OskHit(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    for (int r = 0; r < 5; r++)
        for (int i = 0; i < RowLen[r]; i++) { RECT kr = KeyRect(c, r, i); if (PtInRect(&kr, x, y)) return EL_FIRST + r * 20 + i; }
    return 0;
}

static VOID OskClick(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl);
    int r = (id - EL_FIRST) / 20, i = (id - EL_FIRST) % 20;
    if (r < 0 || r >= 5 || i >= RowLen[r]) return;
    const OSK_KEY *k = &Rows[r][i];
    int mod = ModOf(k);
    if (mod) { Held[mod] = !Held[mod]; ShInvalidateWindow(w); return; }
    if (k->Code == 0x3A) CapsOn = !CapsOn;
    /* the held modifiers go down, the key goes down and up, then they come up */
    static const USHORT modCode[5] = { 0, 0x2A, 0x1D, 0x38, 0x5B };
    for (int m = 1; m < 5; m++) if (Held[m]) ShInjectKey(modCode[m], m == MOD_WIN, FALSE);
    ShInjectKey(k->Code, k->E0, FALSE);
    ShInjectKey(k->Code, k->E0, TRUE);
    for (int m = 4; m >= 1; m--) if (Held[m]) { ShInjectKey(modCode[m], m == MOD_WIN, TRUE); Held[m] = FALSE; }
    ShInvalidateWindow(w);
}

static VOID OskOpened(PSHWINDOW w) { UNREFERENCED_PARAMETER(w); ShFloatingWindow = &OskWindow; }

/* ------------------------------------------------------------ the Ease of Access Center */
enum { EA_MAG = EL_FIRST, EA_MAGLESS, EA_MAGMORE, EA_NARR, EA_NSLOW, EA_NFAST, EA_HC, EA_FILTER, EA_OSK, EA_DISPLAY, EA_CLOSE, CMD_FILTER = 800 };
static RECT EaToggle(RECT c, int row) { return MakeRect(c.right - 24 - 92, c.top + 44 + row * 78, 92, 26); }
static RECT EaSmall(RECT c, int row, int k) { return MakeRect(c.left + 40 + k * 34, c.top + 76 + row * 78, 28, 22); }
static RECT EaCombo(RECT c) { return MakeRect(c.left + 40, c.top + 76 + 2 * 78, 300, 24); }
static RECT EaClose(RECT c) { return MakeRect(c.right - 96, c.bottom - 38, 84, 26); }

static VOID Row(PSURFACE s, RECT c, int row, PCSTR Title, PCSTR Text)
{
    FontDraw(s, Apxw.FontUiBold, c.left + 24, c.top + 50 + row * 78, Title, ShColors.Heading);
    FontDrawFit(s, Apxw.FontSmall, c.left + 24, c.top + 68 + row * 78, Text, RGB(96, 104, 116), c.right - c.left - 170);
}

static VOID EaPaint(PSHWINDOW w, PSURFACE s, RECT c)
{
    GdiFillRect(s, c, RGB(240, 240, 240));
    RECT p = { c.left + 10, c.top + 8, c.right - 10, c.bottom - 50 };
    GdiFillRect(s, p, RGB(255, 255, 255));
    GdiRoundFrame(s, p, 1, RGB(180, 184, 192));
    FontDraw(s, Apxw.FontUi, c.left + 24, c.top + 28, "Make the computer easier to see, hear and use.", RGB(60, 66, 76));
    CHAR t[96];
    BOOLEAN mag = Apxw.Zoom > 100;
    _snprintf(t, sizeof(t), "Win+Plus and Win+Minus zoom, Win+Esc stops.%s", mag ? "" : "");
    Row(s, c, 0, "Magnifier", t);
    ShDrawButton(s, EaToggle(c, 0), mag ? "Turn off" : "Turn on", w->Hot == EA_MAG, w->Pressed == EA_MAG);
    _snprintf(t, sizeof(t), "%u%%", mag ? Apxw.Zoom : MagStep);
    ShDrawButton(s, EaSmall(c, 0, 0), "-", w->Hot == EA_MAGLESS, w->Pressed == EA_MAGLESS);
    ShDrawButton(s, EaSmall(c, 0, 1), "+", w->Hot == EA_MAGMORE, w->Pressed == EA_MAGMORE);
    FontDraw(s, Apxw.FontUi, c.left + 112, c.top + 92, t, RGB(20, 20, 20));

    Row(s, c, 1, "Narrator", "Reads out windows, menus, messages and what you type. Win+Ctrl+Enter.");
    ShDrawButton(s, EaToggle(c, 1), ShNarratorOn ? "Turn off" : "Turn on", w->Hot == EA_NARR, w->Pressed == EA_NARR);
    ShDrawButton(s, EaSmall(c, 1, 0), "-", w->Hot == EA_NSLOW, w->Pressed == EA_NSLOW);
    ShDrawButton(s, EaSmall(c, 1, 1), "+", w->Hot == EA_NFAST, w->Pressed == EA_NFAST);
    _snprintf(t, sizeof(t), "Speed %u%%", ShNarratorRate);
    FontDraw(s, Apxw.FontUi, c.left + 112, c.top + 170, t, RGB(20, 20, 20));

    Row(s, c, 2, "High contrast and colour filters", "Left Alt+Left Shift+PrtScn: high contrast. Win+Ctrl+C: the filter.");
    ShDrawButton(s, EaToggle(c, 2), Apxw.Filter == APXW_FILTER_HIGHCONTRAST ? "Turn off" : "High contrast", w->Hot == EA_HC, w->Pressed == EA_HC);
    ShDrawCombo(s, EaCombo(c), FilterNames[Apxw.Filter], w->Hot == EA_FILTER, TRUE);

    Row(s, c, 3, "On-Screen Keyboard", "Type with the mouse. Win+Ctrl+O.");
    ShDrawButton(s, EaToggle(c, 3), OskWindow.Open ? "Close" : "Open", w->Hot == EA_OSK, w->Pressed == EA_OSK);

    _snprintf(t, sizeof(t), "Everything is %u%% of its size; text and pictures can be made bigger.", Apxw.Scale);
    Row(s, c, 4, "Make everything bigger", t);
    ShDrawButton(s, EaToggle(c, 4), "Display...", w->Hot == EA_DISPLAY, w->Pressed == EA_DISPLAY);
    ShDrawButton(s, EaClose(c), "Close", w->Hot == EA_CLOSE, w->Pressed == EA_CLOSE);
}

static int EaHit(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    static const int toggles[5] = { EA_MAG, EA_NARR, EA_HC, EA_OSK, EA_DISPLAY };
    for (int r = 0; r < 5; r++) { RECT b = EaToggle(c, r); if (PtInRect(&b, x, y)) return toggles[r]; }
    RECT b;
    b = EaSmall(c, 0, 0); if (PtInRect(&b, x, y)) return EA_MAGLESS;
    b = EaSmall(c, 0, 1); if (PtInRect(&b, x, y)) return EA_MAGMORE;
    b = EaSmall(c, 1, 0); if (PtInRect(&b, x, y)) return EA_NSLOW;
    b = EaSmall(c, 1, 1); if (PtInRect(&b, x, y)) return EA_NFAST;
    b = EaCombo(c); if (PtInRect(&b, x, y)) return EA_FILTER;
    b = EaClose(c); if (PtInRect(&b, x, y)) return EA_CLOSE;
    return 0;
}

static VOID EaClick(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl);
    RECT c = ShClientRect(w);
    switch (id) {
    case EA_MAG: ShSetMagnifier(Apxw.Zoom > 100 ? 100 : MAX(MagStep, 200u)); break;
    case EA_MAGLESS: if (Apxw.Zoom > 100) ShSetMagnifier(MAX(Apxw.Zoom - 50, 150u)); else MagStep = MAX(MagStep - 50, 150u); break;
    case EA_MAGMORE: if (Apxw.Zoom > 100) ShSetMagnifier(Apxw.Zoom + 50); else MagStep = MIN(MagStep + 50, 1600u); break;
    case EA_NARR: ShSetNarrator(!ShNarratorOn); break;
    case EA_NSLOW: ShNarratorRate = MAX(ShNarratorRate - 10, 50u); ShSpeak("Slower"); break;
    case EA_NFAST: ShNarratorRate = MIN(ShNarratorRate + 10, 200u); ShSpeak("Faster"); break;
    case EA_HC: ShToggleHighContrast(); break;
    case EA_FILTER: {
        static SH_MENU_ITEM m[APXW_FILTER_COUNT];
        for (int k = 0; k < APXW_FILTER_COUNT; k++) m[k] = (SH_MENU_ITEM){ FilterNames[k], CMD_FILTER + k, FALSE, Apxw.Filter == (ULONG)k, .Radio = TRUE };
        RECT r = EaCombo(c);
        ShShowPopupMenu(w, m, APXW_FILTER_COUNT, r.left, r.bottom + 1);
        return;
    }
    case EA_OSK: if (OskWindow.Open) ShCloseWindow(&OskWindow); else ShOpenWindow(&OskWindow); break;
    case EA_DISPLAY: ShLaunch("desk.cpl"); return;
    case EA_CLOSE: ShCloseWindow(w); return;
    }
    ShSaveSettings();
    ShInvalidateWindow(w);
}

static VOID EaMenu(PSHWINDOW w, int Cmd)
{
    if (Cmd >= CMD_FILTER && Cmd < CMD_FILTER + APXW_FILTER_COUNT) ShSetFilter((ULONG)(Cmd - CMD_FILTER));
    ShInvalidateWindow(w);
}

static VOID EaKey(PSHWINDOW w, PKEY_EVENT k) { if ((k->Code == 0x01 || k->Code == 0x1C) && !k->E0) ShCloseWindow(w); }

VOID AccessInitialize(VOID)
{
    SHWINDOW *w = &OskWindow;
    w->Title = "On-Screen Keyboard";
    w->Icon = ShIcons.Ease16 ? ShIcons.Ease16 : ShIcons.Taskbar16;
    w->FixedSize = TRUE;
    w->NoDarkFilter = TRUE;
    LONG kw = 0;
    for (int i = 0; i < RowLen[0]; i++) kw += Row0[i].Width * OSK_U;
    w->Rect = MakeRect(MAX(0, (Apxw.Width - kw - 16 - 2 * FRAME) / 2), MAX(0, Apxw.Height - 5 * OSK_ROWH - 16 - TITLE_H - FRAME - 60),
                       kw + 16 + 2 * FRAME, 5 * OSK_ROWH + 12 + TITLE_H + FRAME);
    w->Paint = OskPaint;
    w->HitTest = OskHit;
    w->Click = OskClick;
    w->Opened = OskOpened;
    ShFloatingWindow = &OskWindow;

    w = &EaseWindow;
    w->Title = "Ease of Access Center";
    w->Icon = ShIcons.Ease16 ? ShIcons.Ease16 : ShIcons.Taskbar16;
    w->Rect = MakeRect(300, 70, 480 + 2 * FRAME, 470 + TITLE_H + FRAME);
    w->FixedSize = TRUE;
    w->Paint = EaPaint;
    w->HitTest = EaHit;
    w->Click = EaClick;
    w->MenuCommand = EaMenu;
    w->Key = EaKey;
}
