/*
 * cpanel.c - Control Panel, as Apex97 had it: a plain white window with every applet as a large icon
 * and its name underneath, in rows. Click one to pick it (its description shows in the status bar),
 * double-click it or press Enter to open it; the arrow keys move between them, and typing a letter
 * jumps to the next applet starting with it. Each applet is a window of its own.
 */
#include "shell.h"
#include "asp.h"

#define CELL_W  92
#define CELL_H  80
#define STATUS_H 22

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

static VOID OpenDisplay(VOID) { DisplayOpenAt(0); }

/* Apex99: in alphabetical order, as Windows 2000's; the looks are in Display and Desktop Themes (Apex97's) */
static const CPL_APPLET Applets[] = {
    { "Add/Remove Hardware", "Add, remove and troubleshoot hardware", &ShIcons.Hardware, &AddHardwareWindow, NULL, -1 },
    { "Add/Remove Programs", "Change or remove the programs you've installed", &ShIcons.Setup, &AppWizWindow, NULL, -1 },
    { "Administrative Tools", "Disk Management, Event Viewer, network tests, maintenance", &ShIcons.Admin, &AdminToolsWindow, NULL, FEAT_ADMIN_TOOLS },
    { "Apex Security", "Antivirus: scans, real-time protection and quarantine", &ShIcons.Security, &SecurityWindow, NULL, -1 },
    { "Date/Time", "The date, the time and the time zone", &ShIcons.Clock, &DateTimeWindow, NULL, -1 },
    { "Desktop Themes", "Wallpaper, colors and sounds that go together", &ShIcons.Themes, &DesktopThemesWindow, NULL, -1 },
    { "Display", "Wallpaper, screen saver, colors and screen area", &ShIcons.Display, NULL, OpenDisplay, -1 },
    { "Folder Options", "Hidden files, protected system files and the title bar's path", &ShIcons.FolderOpt, NULL, OpenFolderOptions, -1 },
    { "Fonts", "The fonts on this computer: OpenType, TrueType and the desktop's own", &ShIcons.Fonts, NULL, OpenFonts, -1 },
    { "Game Controllers", "Joysticks and gamepads, and testing them", &ShIcons.GameCtl, &GameCtlWindow, NULL, -1 },
    { "Keyboard", "Character repeat and the cursor blink rate", &ShIcons.Keyboard, &KeyboardPropsWindow, NULL, -1 },
    { "Log On Screen", "The Welcome screen or the Log On box", &ShIcons.Users, &LogonStyleWindow, NULL, -1 },
    { "Mouse", "Pointer speed, precision, buttons and double-click", &ShIcons.Mouse, &MousePropsWindow, NULL, -1 },
    { "Network and Dial-up Connections", "Your connection, IP address and adapter", &ShIcons.Network, &NetworkWindow, NULL, -1 },
    { "Printers", "Printers, the PDF printer and network printers", &ShIcons.Printer, &PrintersWindow, NULL, -1 },
    { "Server Manager", "Roles: file sharing, the web server and remote administration", &ShIcons.Server, &ServerManagerWindow, NULL, FEAT_SERVER },
    { "Sounds and Multimedia", "Sound schemes, event sounds and volume", &ShIcons.Speaker, &SoundsWindow, NULL, -1 },
    { "System", "Your computer's hardware and status", &ShIcons.System, NULL, OpenSystem, -1 },
    { "System Restore", "Undo system changes with a restore point", &ShIcons.CPanel, &SystemRestoreWindow, NULL, -1 },
    { "Taskbar and Start Menu", "Auto-hide, location, the clock and the Start menu", &ShIcons.Taskbar, &TaskbarPropsWindow, NULL, -1 },
    { "Users and Passwords", "Accounts, passwords and pictures", &ShIcons.Users, &UserAccountsWindow, NULL, -1 },
};

/* the applets this edition has (Home has no Administrative Tools; only Server has Server Manager) */
static int Vis[ARRAYSIZE(Applets)];
static int VisCount(VOID)
{
    int n = 0;
    for (int i = 0; i < (int)ARRAYSIZE(Applets); i++) if (Applets[i].Feature < 0 || ShEditionHas((ULONG)Applets[i].Feature)) Vis[n++] = i;
    return n;
}

enum { EL_BLANK = EL_FIRST, EL_APPLET };
static int Sel = -1;                        /* into Vis */
static LONG ScrollY;

#define FACE   ShY2kFace
#define BLACK  RGB(0, 0, 0)
#define WHITE  RGB(255, 255, 255)

static RECT Area(RECT c) { return (RECT){ c.left, c.top, c.right, c.bottom - STATUS_H }; }
static int Columns(RECT c) { return (int)MAX(1, (c.right - c.left - 12) / CELL_W); }
static RECT CellRect(RECT c, int i)
{
    int cols = Columns(c);
    return MakeRect(c.left + 6 + (i % cols) * CELL_W, c.top + 6 + (i / cols) * CELL_H - ScrollY, CELL_W, CELL_H);
}
static LONG ContentH(RECT c) { int cols = Columns(c), n = VisCount(); return 12 + ((n + cols - 1) / cols) * CELL_H; }
static VOID ClampScroll(RECT c)
{
    RECT a = Area(c);
    ScrollY = CLAMP(ScrollY, 0, MAX(0, ContentH(c) - (a.bottom - a.top)));
}

/* a name in up to three centred lines, broken between words; the lines' rectangle */
static int SplitName(PCSTR Name, LONG Width, ULONG *Start, ULONG *Len)
{
    int n = 0;
    ULONG pos = 0, total = (ULONG)strlen(Name);
    while (pos < total && n < 3) {
        while (Name[pos] == ' ') pos++;
        ULONG best = 0, k = pos;
        while (k <= total) {
            if (k == total || Name[k] == ' ') {
                if (FontMeasureN(Apxw.FontUi, Name + pos, k - pos) <= Width || !best) best = k - pos; else break;
            }
            k++;
        }
        if (n == 2 && pos + best < total) best = total - pos;      /* the last line takes the rest */
        Start[n] = pos; Len[n] = best; n++;
        pos += best;
    }
    return n;
}

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    ClampScroll(c);
    RECT a = Area(c), clip = s->Clip, ac, in = InflateRectR(a, -2);
    Cl99Sunken(s, a, WHITE);
    if (IntersectRect(&ac, &clip, &in)) {
        GdiSetClip(s, &ac);
        int n = VisCount();
        LONG lh = 13;
        for (int i = 0; i < n; i++) {
            RECT r = CellRect(a, i);
            if (r.bottom < a.top || r.top > a.bottom) continue;
            const CPL_APPLET *ap = &Applets[Vis[i]];
            BOOLEAN sel = i == Sel;
            if (*ap->Icon) GdiDrawImageScaled(s, *ap->Icon, MakeRect(r.left + (CELL_W - 32) / 2, r.top + 4, 32, 32), 255);
            if (sel && *ap->Icon) GdiFillRect(s, MakeRect(r.left + (CELL_W - 32) / 2, r.top + 4, 32, 32), (ShY2kHot & 0xFFFFFF) | 0x60000000);
            ULONG st[3], ln[3];
            int lines = SplitName(ap->Name, CELL_W - 6, st, ln);
            LONG mw = 0;
            for (int k = 0; k < lines; k++) mw = MAX(mw, FontMeasureN(Apxw.FontUi, ap->Name + st[k], ln[k]));
            RECT lab = MakeRect(r.left + (CELL_W - mw) / 2 - 2, r.top + 40, mw + 4, lines * lh + 3);
            if (sel) {
                GdiFillRect(s, lab, ShY2kHot);
                for (LONG x = lab.left; x < lab.right; x += 2) { GdiFillRect(s, MakeRect(x, lab.top, 1, 1), WHITE); GdiFillRect(s, MakeRect(x, lab.bottom - 1, 1, 1), WHITE); }
            }
            for (int k = 0; k < lines; k++) {
                LONG tw = FontMeasureN(Apxw.FontUi, ap->Name + st[k], ln[k]);
                FontDrawN(s, Apxw.FontUi, r.left + (CELL_W - tw) / 2, lab.top + 11 + k * lh, ap->Name + st[k], ln[k], sel ? WHITE : BLACK);
            }
        }
        GdiSetClip(s, &clip);
    }
    /* the status bar: how many, or what the picked one does */
    RECT sb = MakeRect(c.left, c.bottom - STATUS_H, c.right - c.left, STATUS_H);
    GdiFillRect(s, sb, FACE);
    RECT pane = MakeRect(sb.left + 2, sb.top + 3, sb.right - sb.left - 4, sb.bottom - sb.top - 4);
    Cl99Edge(s, pane, RGB(128, 128, 128), WHITE);
    CHAR b[160];
    if (Sel >= 0 && Sel < VisCount()) _snprintf(b, sizeof(b), "%s", Applets[Vis[Sel]].Description);
    else _snprintf(b, sizeof(b), "%d object(s)", VisCount());
    FontDrawFit(s, Apxw.FontUi, pane.left + 4, pane.top + 13, b, BLACK, pane.right - pane.left - 8);
}

static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    RECT a = Area(c);
    if (!PtInRect(&a, x, y)) return 0;
    int n = VisCount();
    for (int i = 0; i < n; i++) {
        RECT r = CellRect(a, i);
        RECT hit = MakeRect(r.left + 4, r.top + 2, CELL_W - 8, CELL_H - 6);
        if (PtInRect(&hit, x, y)) return EL_APPLET + i;
    }
    return EL_BLANK;                            /* the white: picks nothing */
}

static VOID OpenApplet(int i)
{
    if (i < 0 || i >= VisCount()) return;
    const CPL_APPLET *a = &Applets[Vis[i]];
    if (a->Window) ShOpenWindow(a->Window);
    else if (a->Open) a->Open();
}

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y);
    if (id >= EL_APPLET && id < EL_APPLET + VisCount()) {
        Sel = id - EL_APPLET;
        if (Dbl) OpenApplet(Sel);
    } else if (id == EL_BLANK) Sel = -1;
    ShInvalidateWindow(w);
}

static VOID Wheel(PSHWINDOW w, LONG Delta)
{
    LONG old = ScrollY;
    ScrollY -= Delta / 120 * CELL_H / 2;
    ClampScroll(ShClientRect(w));
    if (old != ScrollY) ShInvalidateWindow(w);
}

/* keep the picked one on screen */
static VOID ShowSel(PSHWINDOW w)
{
    RECT c = ShClientRect(w), a = Area(c);
    if (Sel < 0) return;
    LONG save = ScrollY;
    ScrollY = 0;
    RECT r = CellRect(a, Sel);
    ScrollY = save;
    LONG top = r.top - a.top, h = a.bottom - a.top;
    if (top - 6 < ScrollY) ScrollY = top - 6;
    if (top + CELL_H > ScrollY + h) ScrollY = top + CELL_H - h;
    ClampScroll(c);
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    int n = VisCount(), cols = Columns(Area(ShClientRect(w)));
    if (k->E0 && (k->Code == 0x48 || k->Code == 0x50 || k->Code == 0x4B || k->Code == 0x4D)) {
        int d = k->Code == 0x48 ? -cols : k->Code == 0x50 ? cols : k->Code == 0x4B ? -1 : 1;
        Sel = Sel < 0 ? 0 : CLAMP(Sel + d, 0, n - 1);
    } else if (k->E0 && k->Code == 0x47) Sel = 0;
    else if (k->E0 && k->Code == 0x4F) Sel = n - 1;
    else if (k->Code == 0x1C) { OpenApplet(Sel); return; }
    else if (k->Code == 0x01 && !k->E0) { ShCloseWindow(w); return; }
    else if (k->Ch > ' ') {                     /* the next one starting with that letter */
        CHAR ch = k->Ch >= 'a' && k->Ch <= 'z' ? (CHAR)(k->Ch - 32) : k->Ch;
        for (int step = 1; step <= n; step++) {
            int i = ((Sel < 0 ? -1 : Sel) + step) % n;
            CHAR f = Applets[Vis[i]].Name[0];
            if (f >= 'a' && f <= 'z') f -= 32;
            if (f == ch) { Sel = i; break; }
        }
    } else return;
    ShowSel(w);
    ShInvalidateWindow(w);
}

static VOID Opened(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    ScrollY = 0;
    Sel = -1;
}

VOID ControlPanelInitialize(VOID)
{
    SHWINDOW *w = &ControlPanelWindow;
    w->Title = "Control Panel";
    w->Icon = ShIcons.CPanel16;
    w->Rect = MakeRect(150, 60, 6 * CELL_W + 16 + 2 * FRAME, 4 * CELL_H + 16 + STATUS_H + TITLE_H + FRAME);
    w->MinW = 260;
    w->MinH = 200;
    w->Paint = Paint;
    w->HitTest = HitTest;
    w->Click = Click;
    w->Key = Key;
    w->Wheel = Wheel;
    w->Opened = Opened;
}
