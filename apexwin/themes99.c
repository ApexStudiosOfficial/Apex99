/*
 * themes99.c - Desktop Themes, as Apex Plus 97 had it in Apex97: pick a theme from the list and see
 * it - its wallpaper, its windows in its colours, a message box and the taskbar - then OK or Apply.
 * Clear a setting below to keep your own: the wallpaper, the colours or the sounds.
 *
 * The themes are Classic Y2K and the Desktop Themes from Apex Plus 97 (redrawn for Apex99), and any
 * .apxtheme installed since.
 */
#include "shell.h"

SHWINDOW DesktopThemesWindow;

#define FACE   ShY2kFace
#define BLACK  RGB(0, 0, 0)
#define WHITE  RGB(255, 255, 255)
#define SHADOW RGB(128, 128, 128)

enum { DT_THEME = EL_FIRST, DT_WALL, DT_COLORS, DT_SOUNDS, DT_SAVER, DT_OK, DT_CANCEL, DT_APPLY, CMD_THEME = 100 };

static ULONG Pick;                          /* the theme in the list */
static BOOLEAN UseWall = TRUE, UseColors = TRUE, UseSounds = TRUE;
static PSURFACE Prev;                       /* the picked theme's wallpaper, the preview's size */
static ULONG PrevTheme = (ULONG)-1;

static RECT ThemeRect(RECT c) { return MakeRect(c.left + 62, c.top + 10, 250, 21); }
static RECT PreviewRect(RECT c) { return MakeRect(c.left + 10, c.top + 42, c.right - c.left - 150, 268); }
static RECT SideRect(RECT c) { RECT p = PreviewRect(c); return MakeRect(p.right + 10, p.top, c.right - 10 - p.right - 10, p.bottom - p.top); }
static RECT SaverBtn(RECT c) { RECT r = SideRect(c); return MakeRect(r.left + 8, r.top + 22, r.right - r.left - 16, 23); }
static RECT SettingsRect(RECT c) { return MakeRect(c.left + 10, c.top + 326, c.right - c.left - 20, 46); }
static RECT OptRect(RECT c, int i) { RECT g = SettingsRect(c); return MakeRect(g.left + 14 + i * 150, g.top + 20, 140, 16); }
static RECT Button(RECT c, int Id) { return MakeRect(c.right - 10 - (DT_APPLY - Id + 1) * 81 + 6, c.bottom - 33, 75, 23); }
static PCSTR const OptNames[3] = { "Desktop wallpaper", "Colors", "Sound events" };

static ULONG Rgb3(const UCHAR *c) { return RGB(c[0], c[1], c[2]); }

static VOID LoadPreview(RECT r)
{
    if (PrevTheme == Pick && Prev) return;
    if (Prev) { GdiFreeSurface(Prev); Prev = NULL; }
    PrevTheme = Pick;
    const APX_THEME *t = &ShThemes[Pick];
    PVOID data = NULL;
    ULONG size = 0;
    LONG w = r.right - r.left, h = r.bottom - r.top;
    if (t->Wallpaper && NT_SUCCESS(IoReadWholeFile(t->Wallpaper, &data, &size))) {
        Prev = ImgDecodeBitmapScaled(data, size, w, h);
        ExFreePool(data);
    } else if (t->Custom && ShCustomThemePicture(Pick, &data, &size)) {
        Prev = ImgDecodeBitmapScaled(data, size, w, h);
        ExFreePool(data);
    }
}

/* the theme as it would look: wallpaper, an icon, two windows, a message box, the taskbar */
static VOID DrawPreview(PSURFACE s, RECT box)
{
    const APX_THEME *t = &ShThemes[Pick];
    ULONG title = Rgb3(t->Tint), face = Rgb3(t->Taskbar), hot = Rgb3(t->Accent);
    ULONG title2 = t->Title2[0] | t->Title2[1] | t->Title2[2] ? Rgb3(t->Title2) : RGB(166, 202, 240);
    ULONG desk = t->Background ? t->Background | 0xFF000000 : RGB(58, 110, 165);
    Cl99Sunken(s, box, desk);
    RECT r = InflateRectR(box, -2), clip = s->Clip, rc;
    if (!IntersectRect(&rc, &clip, &r)) return;
    GdiSetClip(s, &rc);
    LoadPreview(r);
    if (Prev) GdiBlit(s, r.left + (r.right - r.left - Prev->Width) / 2, r.top + (r.bottom - r.top - Prev->Height) / 2, Prev);
    /* My Computer on the desktop */
    if (ShIcons.Pc) GdiDrawImageScaled(s, ShIcons.Pc, MakeRect(r.left + 26, r.top + 10, 32, 32), 255);
    LONG lw = FontMeasure(Apxw.FontUi, "My Computer");
    FontDrawGlow(s, Apxw.FontUi, MAX(r.left + 2, r.left + 42 - lw / 2), r.top + 56, "My Computer", WHITE, ARGB(160, 0, 0, 0));
    /* the inactive window and the active one */
    RECT a = MakeRect(r.left + 90, r.top + 18, 180, 70);
    GdiFillRect(s, a, face); Cl99Raised(s, a);
    Cl99Fade(s, MakeRect(a.left + 3, a.top + 3, a.right - a.left - 6, 18), RGB(128, 128, 128), RGB(192, 192, 192));
    FontDraw(s, Apxw.FontUiBold, a.left + 7, a.top + 16, "Inactive Window", RGB(212, 208, 200));
    RECT b = MakeRect(r.left + 112, r.top + 48, MIN(230, r.right - r.left - 124), 120);
    GdiFillRect(s, b, face); Cl99Raised(s, b);
    Cl99Fade(s, MakeRect(b.left + 3, b.top + 3, b.right - b.left - 6, 18), title, title2);
    FontDraw(s, Apxw.FontUiBold, b.left + 7, b.top + 16, "Active Window", WHITE);
    LONG my = b.top + 23;
    FontDraw(s, Apxw.FontUi, b.left + 8, my + 13, "Normal", BLACK);
    FontDraw(s, Apxw.FontUi, b.left + 59, my + 14, "Disabled", WHITE);
    FontDraw(s, Apxw.FontUi, b.left + 58, my + 13, "Disabled", SHADOW);
    LONG sx = b.left + 112, sw = FontMeasure(Apxw.FontUi, "Selected") + 10;
    GdiFillRect(s, MakeRect(sx, my, sw, 18), hot);
    FontDraw(s, Apxw.FontUi, sx + 5, my + 13, "Selected", WHITE);
    RECT wt = MakeRect(b.left + 6, my + 21, b.right - b.left - 12, b.bottom - my - 27);
    Cl99Sunken(s, wt, WHITE);
    FontDraw(s, Apxw.FontUi, wt.left + 6, wt.top + 16, "Window Text", BLACK);
    /* a message box */
    RECT m = MakeRect(r.left + 140, r.top + 150, 170, 58);
    GdiFillRect(s, m, face); Cl99Raised(s, m);
    Cl99Fade(s, MakeRect(m.left + 3, m.top + 3, m.right - m.left - 6, 16), title, title2);
    FontDraw(s, Apxw.FontUiBold, m.left + 7, m.top + 15, "Message Box", WHITE);
    FontDraw(s, Apxw.FontUi, m.left + 10, m.top + 38, "Message Text", BLACK);
    RECT ok = MakeRect(m.right - 54, m.top + 27, 44, 22);
    GdiFillRect(s, ok, face);
    Cl99Edge(s, ok, BLACK, BLACK);
    Cl99Edge(s, InflateRectR(ok, -1), WHITE, SHADOW);
    FontDraw(s, Apxw.FontUi, ok.left + 15, ok.top + 15, "OK", BLACK);
    /* the taskbar, with Start */
    RECT tb = MakeRect(r.left, r.bottom - 24, r.right - r.left, 24);
    GdiFillRect(s, tb, face);
    GdiFillRect(s, MakeRect(tb.left, tb.top, tb.right - tb.left, 1), face);
    GdiFillRect(s, MakeRect(tb.left, tb.top + 1, tb.right - tb.left, 1), WHITE);
    RECT st = MakeRect(tb.left + 2, tb.top + 4, 52, 18);
    Cl99Edge(s, st, WHITE, BLACK);
    Cl99Edge(s, InflateRectR(st, -1), face, SHADOW);
    if (Apxw.Orb) GdiDrawImageScaled(s, Apxw.Orb, MakeRect(st.left + 4, st.top + 2, 14, 14), 255);
    FontDraw(s, Apxw.FontUiBold, st.left + 20, st.top + 13, "Start", BLACK);
    RECT tray = MakeRect(tb.right - 58, tb.top + 4, 56, 18);
    Cl99Edge(s, tray, SHADOW, WHITE);
    FontDraw(s, Apxw.FontUi, tray.left + 8, tray.top + 13, "4:20 PM", BLACK);
    GdiSetClip(s, &clip);
}

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    GdiFillRect(s, c, FACE);
    FontDraw(s, Apxw.FontUi, c.left + 12, c.top + 25, "Theme:", BLACK);
    Cl99Combo(s, ThemeRect(c), ShThemes[Pick].Name ? ShThemes[Pick].Name : "", TRUE);
    DrawPreview(s, PreviewRect(c));
    RECT side = SideRect(c);
    Cl99Group(s, MakeRect(side.left, side.top, side.right - side.left, 56), "Previews");
    Cl99Button(s, SaverBtn(c), "Screen Saver", w->Pressed == DT_SAVER, FALSE, ShSaverKind != SS_NONE);
    if (ShThemes[Pick].Description)
        ShDrawWrapped(s, Apxw.FontUi, side.left + 2, side.top + 80, side.right - side.left - 4, ShThemes[Pick].Description, BLACK, 8);
    ShDrawWrapped(s, Apxw.FontUi, side.left + 2, side.top + 200, side.right - side.left - 4,
                  "Clear a setting below to keep your own.", SHADOW, 3);
    Cl99Group(s, SettingsRect(c), "Settings");
    BOOLEAN on[3] = { UseWall, UseColors, UseSounds };
    for (int i = 0; i < 3; i++) { RECT o = OptRect(c, i); Cl99CheckLabel(s, o.left, o.top, OptNames[i], on[i], TRUE); }
    BOOLEAN changed = Pick != ShSettings.Theme;
    Cl99Button(s, Button(c, DT_OK), "OK", w->Pressed == DT_OK, TRUE, TRUE);
    Cl99Button(s, Button(c, DT_CANCEL), "Cancel", w->Pressed == DT_CANCEL, FALSE, TRUE);
    Cl99Button(s, Button(c, DT_APPLY), "Apply", w->Pressed == DT_APPLY, FALSE, changed);
}

static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    RECT r = ThemeRect(c);
    if (PtInRect(&r, x, y)) return DT_THEME;
    r = SaverBtn(c); if (PtInRect(&r, x, y)) return DT_SAVER;
    for (int i = 0; i < 3; i++) {
        RECT o = OptRect(c, i);
        r = Cl99CheckLabel(NULL, o.left, o.top, OptNames[i], FALSE, TRUE);
        if (PtInRect(&r, x, y)) return DT_WALL + i;
    }
    for (int id = DT_OK; id <= DT_APPLY; id++) { r = Button(c, id); if (PtInRect(&r, x, y)) return id; }
    return 0;
}

/* use the picked theme, keeping whatever's unticked */
static VOID ApplyPick(VOID)
{
    SH_APPEARANCE *a = &ShAppearance;
    ULONG old = ShSettings.Theme;
    ULONG keepTitle = ShY2kTitle & 0xFFFFFF, keepTitle2 = ShY2kTitle2 & 0xFFFFFF, keepFace = ShY2kFace & 0xFFFFFF, keepHot = ShY2kHot & 0xFFFFFF;
    if (UseWall) a->WallSource = WS_THEME;
    else if (a->WallSource == WS_THEME) {       /* the old theme's picture stays, now as a picture of its own */
        if (ShThemes[old].Wallpaper) { a->WallSource = WS_BUILTIN; a->WallIndex = old; }
        else { a->WallSource = WS_COLOR; a->WallColor = (ShThemes[old].Background ? ShThemes[old].Background : RGB(58, 110, 165)) & 0xFFFFFF; }
    }
    a->CustomColor = FALSE;
    a->StartCustom = FALSE;
    if (UseColors) a->SchemeCustom = FALSE;
    else {
        a->SchemeCustom = TRUE;
        a->SchemeTitle = keepTitle; a->SchemeTitle2 = keepTitle2; a->SchemeFace = keepFace; a->SchemeHot = keepHot;
    }
    ShSettings.Theme = Pick;
    ShApplyAppearance(TRUE);
    ShApplyTaskbar();
    if (UseSounds) ShSoundsForTheme(Pick);
    ShThemesChanged();
    ShSaveSettings();
}

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl);
    RECT c = ShClientRect(w);
    if (id == DT_THEME) {
        static SH_MENU_ITEM m[SH_THEME_COUNT];
        ULONG n = 0;
        for (ULONG i = 0; i < SH_THEME_COUNT; i++)
            if (ShThemes[i].Name && ShThemeAllowed(i)) m[n++] = (SH_MENU_ITEM){ ShThemes[i].Name, CMD_THEME + (int)i, FALSE, Pick == i, .Radio = TRUE };
        RECT r = ThemeRect(c);
        ShShowPopupMenu(w, m, n, r.left, r.bottom + 1);
    } else if (id == DT_WALL) UseWall = !UseWall;
    else if (id == DT_COLORS) UseColors = !UseColors;
    else if (id == DT_SOUNDS) UseSounds = !UseSounds;
    else if (id == DT_SAVER && ShSaverKind != SS_NONE) ShStartScreenSaver(ShSaverKind);
    else if (id == DT_OK) { if (Pick != ShSettings.Theme) ApplyPick(); ShCloseWindow(w); return; }
    else if (id == DT_CANCEL) { ShCloseWindow(w); return; }
    else if (id == DT_APPLY && Pick != ShSettings.Theme) ApplyPick();
    ShInvalidateWindow(w);
}

static VOID Menu(PSHWINDOW w, int Cmd)
{
    if (Cmd >= CMD_THEME && Cmd < CMD_THEME + SH_THEME_COUNT) Pick = (ULONG)(Cmd - CMD_THEME);
    ShInvalidateWindow(w);
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Code == 0x1C) { if (Pick != ShSettings.Theme) ApplyPick(); ShCloseWindow(w); }
    else if (k->Code == 0x01 && !k->E0) ShCloseWindow(w);
    else if (k->E0 && (k->Code == 0x48 || k->Code == 0x50)) {       /* up and down go through the themes */
        ULONG p = Pick;
        do p = (p + (k->Code == 0x50 ? 1 : SH_THEME_COUNT - 1)) % SH_THEME_COUNT; while ((!ShThemes[p].Name || !ShThemeAllowed(p)) && p != Pick);
        Pick = p;
        ShInvalidateWindow(w);
    }
}

static BOOLEAN QueryClose(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    if (Prev) { GdiFreeSurface(Prev); Prev = NULL; }
    PrevTheme = (ULONG)-1;
    return TRUE;
}

static VOID Opened(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    Pick = ShSettings.Theme;
    UseWall = UseColors = UseSounds = TRUE;
    PrevTheme = (ULONG)-1;
}

VOID DesktopThemesInitialize(VOID)
{
    SHWINDOW *w = &DesktopThemesWindow;
    w->Title = "Desktop Themes";
    w->Icon = ShIcons.Palette16;
    w->Rect = MakeRect(180, 70, 560 + 2 * FRAME, 420 + TITLE_H + FRAME);
    w->FixedSize = TRUE;
    w->Paint = Paint;
    w->HitTest = HitTest;
    w->Click = Click;
    w->Key = Key;
    w->MenuCommand = Menu;
    w->Opened = Opened;
    w->QueryClose = QueryClose;
    ShRegisterWindow(w);
}
