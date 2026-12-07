/*
 * cpanel.c - Control Panel: one place for every settings applet, like
 * control.exe. Each applet is a window of its own; this is the way to them.
 *
 * "View by", like Windows 7's:
 *   Category     six groups (System and Security, Network and Internet, ...), each with a
 *                title that opens its main applet and links to the others
 *   Large icons  every applet with its description
 *   Small icons  every applet, compact
 * Whatever the size of the window, the items stay centred in it (a maximized Control Panel
 * doesn't leave them in a corner), and typing searches them.
 */
#include "shell.h"
#include "asp.h"

#define TILE_W  290
#define TILE_H  66
#define SMALL_W 210
#define SMALL_H 30
#define CAT_W   330
#define CAT_H   124
#define HEAD_H  64
#define GAP     12

SHWINDOW ControlPanelWindow;

typedef struct _CPL_APPLET {
    PCSTR Name;
    PCSTR Description;
    PAPXIMAGE *Icon;
    PSHWINDOW Window;           /* opened with ShOpenWindow, or ... */
    VOID (*Open)(VOID);         /* ... this */
    int Feature;                /* FEAT_* this edition needs, or -1 */
} CPL_APPLET;

static VOID OpenSystem(VOID) { ShOpenWindow(&SysCheckWindow); }
static VOID OpenFolderOptions(VOID) { ExplorerFolderOptions(); }
static VOID OpenFonts(VOID) { FontsFolderOpen(); }

static const CPL_APPLET Applets[] = {
    { "Personalization", "Themes: pictures, colours and sounds together", &ShIcons.CPanel, &PersonalizeWindow, NULL, -1 },
    { "Desktop Background", "A picture or a colour for your desktop", &ShIcons.Picture, &BackgroundWindow, NULL, -1 },
    { "Window Color", "The colour of windows, Start menu and taskbar", &ShIcons.Palette, &WindowColorWindow, NULL, -1 },
    { "Display", "Screen resolution", &ShIcons.Display, &DisplayWindow, NULL, -1 },
    { "Screen Saver", "Pick a screen saver and when it starts", &ShIcons.ScrSave, &ScreenSaverWindow, NULL, -1 },
    { "Sound", "Sound schemes, event sounds and volume", &ShIcons.Speaker, &SoundsWindow, NULL, -1 },
    { "Taskbar and Start Menu", "Auto-hide, button size, location and clock", &ShIcons.Taskbar, &TaskbarPropsWindow, NULL, -1 },
    { "Users and Passwords", "Accounts, passwords and pictures", &ShIcons.Users, &UserAccountsWindow, NULL, -1 },
    { "Login Screen", "The Welcome screen or the Log On box, and the login screen's background", &ShIcons.Users, &LogonStyleWindow, NULL, -1 },
    { "Mouse", "Pointer speed, precision, buttons and double-click", &ShIcons.Mouse, &MousePropsWindow, NULL, -1 },
    { "Keyboard", "Character repeat and the cursor blink rate", &ShIcons.Mouse, &KeyboardPropsWindow, NULL, -1 },
    { "Add/Remove Hardware", "Add, remove and troubleshoot hardware", &ShIcons.Pc, &AddHardwareWindow, NULL, -1 },
    { "Fonts", "The fonts on this computer: OpenType, TrueType and the desktop's own", &ShIcons.Txt, NULL, OpenFonts, -1 },
    { "Folder Options", "Hidden files, protected system files and the title bar's path", &ShIcons.Folder, NULL, OpenFolderOptions, -1 },
    { "Devices and Printers", "Printers, the PDF printer and network printers", &ShIcons.Pc, &PrintersWindow, NULL, -1 },
    { "Game Controllers", "Joysticks and gamepads, and testing them", &ShIcons.Mouse, &GameCtlWindow, NULL, -1 },
    { "Add/Remove Programs", "Change or remove the programs you've installed", &ShIcons.Setup, &AppWizWindow, NULL, -1 },
    { "Network and Dial-up Connections", "Your connection, IP address and adapter", &ShIcons.Network, &NetworkWindow, NULL, -1 },
    { "Date and Time", "The time zone, daylight saving time and internet time", &ShIcons.Clock, &DateTimeWindow, NULL, -1 },
    { "System", "Your computer's hardware and status", &ShIcons.Pc, NULL, OpenSystem, -1 },
    { "Administrative Tools", "Disk Management, Event Viewer, network tests, maintenance", &ShIcons.Admin, &AdminToolsWindow, NULL, FEAT_ADMIN_TOOLS },
    { "Apex Security", "Antivirus: scans, real-time protection and quarantine", &ShIcons.Security, &SecurityWindow, NULL, -1 },
    { "System Restore", "Undo system changes with a restore point", &ShIcons.CPanel, &SystemRestoreWindow, NULL, -1 },
    { "Server Manager", "Roles: file sharing, the web server and remote administration", &ShIcons.Server, &ServerManagerWindow, NULL, FEAT_SERVER },
};
/* the applets this edition has (Home has no Administrative Tools; only Server has Server Manager) */
static int Vis[ARRAYSIZE(Applets)];
static int VisCount(VOID)
{
    int n = 0;
    for (int i = 0; i < (int)ARRAYSIZE(Applets); i++) if (Applets[i].Feature < 0 || ShEditionHas((ULONG)Applets[i].Feature)) Vis[n++] = i;
    return n;
}
#define APPLET_COUNT VisCount()


enum { EL_APPLET = EL_FIRST, EL_VIEW = EL_FIRST + 60, EL_SEARCH, EL_CAT = EL_FIRST + 100, CMD_VIEW = 300 };
enum { VIEW_CATEGORY, VIEW_LARGE, VIEW_SMALL };

static int View = VIEW_LARGE;                 /* Apex99: Windows 2000 had no categories */
static SH_EDIT Search;
static LONG ScrollY;
static int Focus = -1;

/* ------------------------------------------------------------ the categories */
typedef struct { PCSTR Title; PAPXIMAGE *Icon; PCSTR Applets[6]; } CPL_CATEGORY;
static const CPL_CATEGORY Categories[] = {
    { "System and Security", &ShIcons.Security, { "System", "Apex Security", "System Restore", "Administrative Tools", "Server Manager" } },
    { "Network and Internet", &ShIcons.Network, { "Network and Dial-up Connections" } },
    { "Hardware and Sound", &ShIcons.Speaker, { "Devices and Printers", "Sound", "Display", "Mouse", "Game Controllers" } },
    { "Programs", &ShIcons.Setup, { "Add/Remove Programs" } },
    { "User Accounts", &ShIcons.Users, { "Users and Passwords", "Login Screen" } },
    { "Clock and Region", &ShIcons.Clock, { "Date and Time" } },
    { "Ease of Access", &ShIcons.Ease, { "Ease of Access Center" } },
    { "Appearance and Personalization", &ShIcons.CPanel,
      { "Personalization", "Desktop Background", "Window Color", "Screen Saver", "Taskbar and Start Menu" } },
};
#define CAT_COUNT ((int)ARRAYSIZE(Categories))

/* the shown applet (index into Vis) with that name, or -1 */
static int AppletByName(PCSTR Name)
{
    int n = APPLET_COUNT;
    for (int i = 0; i < n; i++) if (!strcmp(Applets[Vis[i]].Name, Name)) return i;
    return -1;
}

/* the applets a category shows here (the edition may lack some) */
static int CategoryLinks(int c, int *Out)
{
    int n = 0;
    for (int k = 0; k < 6 && Categories[c].Applets[k]; k++) {
        int a = AppletByName(Categories[c].Applets[k]);
        if (a >= 0) Out[n++] = a;
    }
    return n;
}

/* ------------------------------------------------------------ search */
static BOOLEAN Has(PCSTR Hay, PCSTR Needle)
{
    SIZE_T nl = strlen(Needle);
    for (; *Hay; Hay++) {
        SIZE_T i = 0;
        while (i < nl && Hay[i]) {
            CHAR a = Hay[i], b = Needle[i];
            if (a >= 'A' && a <= 'Z') a += 32;
            if (b >= 'A' && b <= 'Z') b += 32;
            if (a != b) break;
            i++;
        }
        if (i == nl) return TRUE;
    }
    return !nl;
}

/* the applets shown in the icon views, in order (a search shows its matches as large icons) */
static int Shown[ARRAYSIZE(Applets)];
static int ShownCount(VOID)
{
    int n = 0, total = APPLET_COUNT;
    for (int i = 0; i < total; i++) {
        const CPL_APPLET *a = &Applets[Vis[i]];
        if (Search.Len && !Has(a->Name, Search.Text) && !Has(a->Description, Search.Text)) continue;
        Shown[n++] = i;
    }
    return n;
}

static int EffectiveView(VOID) { return Search.Len ? VIEW_LARGE : View; }

/* ------------------------------------------------------------ layout: a grid, centred */
static RECT Area(RECT c) { return (RECT){ c.left, c.top + HEAD_H, c.right, c.bottom }; }

static VOID Cell(int v, LONG *W, LONG *H)
{
    if (v == VIEW_CATEGORY) { *W = CAT_W; *H = CAT_H; }
    else if (v == VIEW_SMALL) { *W = SMALL_W; *H = SMALL_H; }
    else { *W = TILE_W; *H = TILE_H; }
}

static int Items(int v) { return v == VIEW_CATEGORY ? CAT_COUNT : ShownCount(); }

static int Columns(RECT c, int v)
{
    LONG cw, ch;
    Cell(v, &cw, &ch);
    int cols = (int)MAX(1, (c.right - c.left - 40 + GAP) / (cw + GAP));
    if (v == VIEW_CATEGORY) cols = MIN(cols, 3);          /* Windows 7 has two; three when there's room */
    return MIN(cols, MAX(Items(v), 1));
}

static LONG ContentHeight(RECT c, int v)
{
    LONG cw, ch;
    Cell(v, &cw, &ch);
    int cols = Columns(c, v), rows = (Items(v) + cols - 1) / cols;
    return rows * ch + (rows - 1) * GAP + 40;
}

static RECT ItemRect(RECT c, int v, int i)
{
    LONG cw, ch;
    Cell(v, &cw, &ch);
    RECT a = Area(c);
    int cols = Columns(c, v);
    LONG gridW = cols * cw + (cols - 1) * GAP, gridH = ContentHeight(c, v) - 40;
    LONG x0 = a.left + (a.right - a.left - gridW) / 2;
    LONG spare = (a.bottom - a.top) - (gridH + 40);
    LONG y0 = a.top + 20 + (spare > 0 ? spare / 2 : 0) - ScrollY;   /* centred, or scrolled when it doesn't fit */
    return MakeRect(x0 + (i % cols) * (cw + GAP), y0 + (i / cols) * (ch + GAP), cw, ch);
}

static VOID ClampScroll(RECT c)
{
    LONG over = ContentHeight(c, EffectiveView()) - (Area(c).bottom - Area(c).top);
    ScrollY = CLAMP(ScrollY, 0, MAX(over, 0));
}

static RECT SearchRect(RECT c) { return MakeRect(c.right - 16 - 220, c.top + 18, 220, 28); }
static RECT ViewRect(RECT c) { RECT s = SearchRect(c); return MakeRect(s.left - 16 - 150, s.top + 1, 150, 26); }
static BOOLEAN HeaderRoom(RECT c) { return c.right - c.left >= 640; }   /* else the title gives way */

/* a category's links: the title, then one per applet */
static RECT LinkRect(RECT r, int k, PCSTR Text, PAPXFONT f)
{
    LONG w = FontMeasure(f, Text) + 4;
    if (k == 0) return MakeRect(r.left + 76, r.top + 14, MIN(w, r.right - r.left - 84), 22);
    return MakeRect(r.left + 76, r.top + 18 + k * 19, MIN(w, r.right - r.left - 84), 18);
}

/* ------------------------------------------------------------ painting */
static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    ClampScroll(c);
    int v = EffectiveView();
    GdiFillRect(s, c, RGB(255, 255, 255));

    RECT a = Area(c), clip = s->Clip, ac;
    if (IntersectRect(&ac, &clip, &a)) {
        GdiSetClip(s, &ac);
        /* Windows 7's soft blue wash behind the items */
        GdiGradientRect(s, a, RGB(255, 255, 255), RGB(242, 247, 253));
        int n = Items(v);
        if (!n) FontDraw(s, Apxw.FontUi, a.left + (a.right - a.left - 300) / 2, a.top + 60, "No items match your search.", RGB(110, 120, 132));
        for (int i = 0; i < n; i++) {
            RECT r = ItemRect(c, v, i);
            if (r.bottom < a.top || r.top > a.bottom) continue;
            if (v == VIEW_CATEGORY) {
                const CPL_CATEGORY *cat = &Categories[i];
                int links[6], nl = CategoryLinks(i, links);
                BOOLEAN hotCard = w->Hot >= EL_CAT + i * 16 && w->Hot < EL_CAT + i * 16 + 16;
                if (hotCard) GdiRoundRect(s, r, 4, RGB(246, 250, 255), RGB(234, 243, 252));
                if (*cat->Icon) GdiDrawImageScaled(s, *cat->Icon, MakeRect(r.left + 12, r.top + 14, 52, 52), nl ? 255 : 110);
                RECT t = LinkRect(r, 0, cat->Title, Apxw.FontUiBold);
                ULONG tc = w->Hot == EL_CAT + i * 16 ? RGB(51, 153, 255) : RGB(0, 102, 204);
                FontDrawFit(s, Apxw.FontUiBold, t.left, t.top + 16, cat->Title, tc, r.right - t.left - 8);
                if (w->Hot == EL_CAT + i * 16) GdiFillRect(s, MakeRect(t.left, t.top + 19, t.right - t.left - 4, 1), tc);
                for (int k = 0; k < nl && k < 5; k++) {
                    PCSTR name = Applets[Vis[links[k]]].Name;
                    RECT lr = LinkRect(r, k + 1, name, Apxw.FontUi);
                    BOOLEAN hot = w->Hot == EL_CAT + i * 16 + 1 + k;
                    ULONG lc = hot ? RGB(51, 153, 255) : RGB(0, 102, 204);
                    FontDrawFit(s, Apxw.FontUi, lr.left, lr.top + 13, name, lc, r.right - lr.left - 8);
                    if (hot) GdiFillRect(s, MakeRect(lr.left, lr.top + 15, lr.right - lr.left - 4, 1), lc);
                }
                continue;
            }
            int ai = Shown[i];
            const CPL_APPLET *ap = &Applets[Vis[ai]];
            BOOLEAN hot = w->Hot == EL_APPLET + ai || (Focus == ai && w->Hot == 0);
            ShDrawSelection(s, r, FALSE, hot);
            if (v == VIEW_SMALL) {
                if (*ap->Icon) GdiDrawImageScaled(s, *ap->Icon, MakeRect(r.left + 6, r.top + 5, 20, 20), 255);
                FontDrawFit(s, Apxw.FontUi, r.left + 34, r.top + 20, ap->Name, RGB(0, 82, 170), r.right - r.left - 40);
            } else {
                if (*ap->Icon) GdiDrawImage(s, *ap->Icon, r.left + 8, r.top + 9, 255);
                FontDraw(s, Apxw.FontUiBold, r.left + 66, r.top + 27, ap->Name, RGB(20, 70, 150));
                FontDrawFit(s, Apxw.FontSmall, r.left + 66, r.top + 46, ap->Description, RGB(96, 110, 126), r.right - r.left - 72);
            }
        }
        /* a slim scroll bar when it doesn't all fit */
        LONG total = ContentHeight(c, v), view = a.bottom - a.top;
        if (total > view) {
            LONG th = MAX(30, view * view / total), y = a.top + (view - th) * ScrollY / MAX(total - view, 1);
            GdiRoundRect(s, MakeRect(a.right - 9, y + 2, 6, th - 4), 3, ARGB(110, 60, 70, 90), ARGB(110, 60, 70, 90));
        }
        GdiSetClip(s, &clip);
    }

    /* the header: title, View by, and the search box */
    GdiGradientRect(s, MakeRect(c.left, c.top, c.right - c.left, HEAD_H), RGB(255, 255, 255), RGB(236, 244, 252));
    GdiFillRect(s, MakeRect(c.left, c.top + HEAD_H - 1, c.right - c.left, 1), RGB(214, 226, 240));
    GdiDrawImageScaled(s, ShIcons.CPanel, MakeRect(c.left + 18, c.top + 14, 36, 36), 255);
    LONG titleW = (HeaderRoom(c) ? ViewRect(c).left : SearchRect(c).left) - (c.left + 66) - 12;
    FontDrawFit(s, Apxw.FontUiBold, c.left + 66, c.top + 30, Search.Len ? "Search results" : "Adjust your computer's settings", ShColors.Heading, titleW);
    FontDrawFit(s, Apxw.FontUi, c.left + 66, c.top + 49, "Click an item to change it. Changes are saved on drive C:.", RGB(96, 110, 126), titleW);
    if (HeaderRoom(c)) {
        static const PCSTR views[] = { "Category", "Large icons", "Small icons" };
        RECT vr = ViewRect(c);
        FontDraw(s, Apxw.FontUi, vr.left - 52, vr.top + 18, "View by:", RGB(60, 70, 84));
        ShDrawCombo(s, vr, views[View], w->Hot == EL_VIEW, !Search.Len);
    }
    RECT sr = SearchRect(c);
    ShEditPaint(s, sr, &Search, TRUE, TRUE);
    if (!Search.Len) FontDraw(s, Apxw.FontUi, sr.left + 8, sr.top + 19, "Search Control Panel", RGB(128, 132, 140));
    LONG gx = sr.right - 20, gy = sr.top + 8;
    GdiRoundFrame(s, MakeRect(gx, gy, 9, 9), 4, RGB(90, 100, 115));
    for (LONG i = 0; i < 4; i++) GdiFillRect(s, MakeRect(gx + 8 + i, gy + 8 + i, 2, 2), RGB(90, 100, 115));
}

static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    RECT r = SearchRect(c);
    if (PtInRect(&r, x, y)) return EL_SEARCH;
    if (HeaderRoom(c)) { r = ViewRect(c); if (PtInRect(&r, x, y)) return EL_VIEW; }
    RECT a = Area(c);
    if (!PtInRect(&a, x, y)) return 0;
    int v = EffectiveView(), n = Items(v);
    for (int i = 0; i < n; i++) {
        RECT ir = ItemRect(c, v, i);
        if (!PtInRect(&ir, x, y)) continue;
        if (v != VIEW_CATEGORY) return EL_APPLET + Shown[i];
        int links[6], nl = CategoryLinks(i, links);
        RECT t = LinkRect(ir, 0, Categories[i].Title, Apxw.FontUiBold);
        RECT ic = MakeRect(ir.left + 12, ir.top + 14, 52, 52);
        if (PtInRect(&t, x, y) || PtInRect(&ic, x, y)) return EL_CAT + i * 16;
        for (int k = 0; k < nl && k < 5; k++) {
            RECT lr = LinkRect(ir, k + 1, Applets[Vis[links[k]]].Name, Apxw.FontUi);
            if (PtInRect(&lr, x, y)) return EL_CAT + i * 16 + 1 + k;
        }
        return 0;
    }
    return 0;
}

static VOID OpenApplet(int i)
{
    if (i < 0 || i >= APPLET_COUNT) return;
    const CPL_APPLET *a = &Applets[Vis[i]];
    if (a->Window) ShOpenWindow(a->Window);
    else if (a->Open) a->Open();
}

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl);
    RECT c = ShClientRect(w);
    if (id == EL_SEARCH) ShEditClick(&Search, SearchRect(c), x);
    else if (id == EL_VIEW && !Search.Len) {
        static SH_MENU_ITEM m[3];
        m[0] = (SH_MENU_ITEM){ "Category", CMD_VIEW + VIEW_CATEGORY, FALSE, View == VIEW_CATEGORY, .Radio = TRUE };
        m[1] = (SH_MENU_ITEM){ "Large icons", CMD_VIEW + VIEW_LARGE, FALSE, View == VIEW_LARGE, .Radio = TRUE };
        m[2] = (SH_MENU_ITEM){ "Small icons", CMD_VIEW + VIEW_SMALL, FALSE, View == VIEW_SMALL, .Radio = TRUE };
        RECT r = ViewRect(c);
        ShShowPopupMenu(w, m, 3, r.left, r.bottom + 1);
    } else if (id >= EL_CAT) {
        int cat = (id - EL_CAT) / 16, k = (id - EL_CAT) % 16, links[6];
        int nl = cat < CAT_COUNT ? CategoryLinks(cat, links) : 0;
        if (nl) OpenApplet(links[k == 0 ? 0 : MIN(k - 1, nl - 1)]);   /* the title opens the main one */
    } else if (id >= EL_APPLET && id < EL_APPLET + APPLET_COUNT) { Focus = id - EL_APPLET; OpenApplet(Focus); }   /* one click, like links */
    ShInvalidateWindow(w);
}

static VOID MenuCommand(PSHWINDOW w, int Cmd)
{
    if (Cmd >= CMD_VIEW && Cmd <= CMD_VIEW + VIEW_SMALL) { View = Cmd - CMD_VIEW; ScrollY = 0; Focus = -1; }
    ShInvalidateWindow(w);
}

static VOID Wheel(PSHWINDOW w, LONG Delta)
{
    RECT c = ShClientRect(w);
    LONG old = ScrollY;
    ScrollY -= Delta / 120 * 60;
    ClampScroll(c);
    if (old != ScrollY) ShInvalidateWindow(w);
}

/* arrows move through the items, Enter opens; anything typed searches */
static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    RECT c = ShClientRect(w);
    int v = EffectiveView();
    if (k->E0 && (k->Code == 0x48 || k->Code == 0x50 || k->Code == 0x4B || k->Code == 0x4D) && v != VIEW_CATEGORY) {
        int n = ShownCount(), cols = Columns(c, v), pos = -1;
        for (int i = 0; i < n; i++) if (Shown[i] == Focus) pos = i;
        int d = k->Code == 0x48 ? -cols : k->Code == 0x50 ? cols : k->Code == 0x4B ? -1 : 1;
        pos = n ? CLAMP(pos < 0 ? 0 : pos + d, 0, n - 1) : -1;
        Focus = pos >= 0 ? Shown[pos] : -1;
        w->Hot = 0;
        ShInvalidateWindow(w);
        return;
    }
    if (k->Code == 0x1C) {
        if (Focus < 0 && Search.Len && ShownCount()) Focus = Shown[0];
        if (Focus >= 0) OpenApplet(Focus);
        return;
    }
    if (k->Code == 0x01 && !k->E0 && Search.Len) { ShEditSet(&Search, "", FALSE); Focus = -1; ScrollY = 0; ShInvalidateWindow(w); return; }
    if (ShEditKey(&Search, k)) { Focus = -1; ScrollY = 0; ShInvalidateWindow(w); }
}

static VOID Opened(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    ShEditSet(&Search, "", FALSE);
    ScrollY = 0;
    Focus = -1;
}

VOID ControlPanelInitialize(VOID)
{
    SHWINDOW *w = &ControlPanelWindow;
    w->Title = "Control Panel";
    w->Icon = ShIcons.CPanel16;
    w->Rect = MakeRect(150, 60, 2 * CAT_W + GAP + 60 + 2 * FRAME, HEAD_H + 3 * CAT_H + 2 * GAP + 44 + TITLE_H + FRAME);
    w->MinW = 420;
    w->MinH = 260;
    w->Paint = Paint;
    w->HitTest = HitTest;
    w->Click = Click;
    w->Key = Key;
    w->Wheel = Wheel;
    w->MenuCommand = MenuCommand;
    w->Opened = Opened;
}
