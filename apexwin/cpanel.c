/*
 * cpanel.c - Control Panel: one place for every settings applet, like
 * control.exe. Each applet is a window of its own; this is just the list.
 */
#include "shell.h"
#include "asp.h"

#define TILE_W  290
#define TILE_H  66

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

static const CPL_APPLET Applets[] = {
    { "Personalization", "Themes: pictures, colours and sounds together", &ShIcons.CPanel, &PersonalizeWindow, NULL, -1 },
    { "Desktop Background", "A picture or a colour for your desktop", &ShIcons.Picture, &BackgroundWindow, NULL, -1 },
    { "Window Color", "The colour of windows, Start menu and taskbar", &ShIcons.Palette, &WindowColorWindow, NULL, -1 },
    { "Display", "Screen resolution", &ShIcons.Display, &DisplayWindow, NULL, -1 },
    { "Screen Saver", "Pick a screen saver and when it starts", &ShIcons.ScrSave, &ScreenSaverWindow, NULL, -1 },
    { "Sound", "Sound schemes, event sounds and volume", &ShIcons.Speaker, &SoundsWindow, NULL, -1 },
    { "Taskbar and Start Menu", "Auto-hide, button size, location and clock", &ShIcons.Taskbar, &TaskbarPropsWindow, NULL, -1 },
    { "User Accounts", "Accounts, passwords and pictures", &ShIcons.Users, &UserAccountsWindow, NULL, -1 },
    { "Login Screen", "The Welcome screen, or the classic Log On box", &ShIcons.Users, &LogonStyleWindow, NULL, -1 },
    { "Programs and Features", "Uninstall programs you've installed", &ShIcons.Setup, &AppWizWindow, NULL, -1 },
    { "Network", "Your connection, IP address and adapter", &ShIcons.Network, &NetworkWindow, NULL, -1 },
    { "System", "Your computer's hardware and status", &ShIcons.Pc, NULL, OpenSystem, -1 },
    { "Administrative Tools", "Disk Management, Event Viewer, network tests, maintenance", &ShIcons.Admin, &AdminToolsWindow, NULL, FEAT_ADMIN_TOOLS },
    { "Apex Security", "Antivirus: scans, real-time protection and quarantine", &ShIcons.Security, &SecurityWindow, NULL, -1 },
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

enum { EL_APPLET = EL_FIRST };

static RECT TileRect(RECT c, int i)
{
    LONG gx = c.left + 20, gy = c.top + 80;
    return MakeRect(gx + (i % 2) * (TILE_W + 12), gy + (i / 2) * (TILE_H + 8), TILE_W, TILE_H);
}

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    /* a soft gradient band at the top, like the Windows 7 control panel */
    GdiGradientRect(s, MakeRect(c.left, c.top, c.right - c.left, 64), RGB(255, 255, 255), RGB(236, 244, 252));
    GdiFillRect(s, MakeRect(c.left, c.top + 63, c.right - c.left, 1), RGB(214, 226, 240));
    GdiDrawImageScaled(s, ShIcons.CPanel, MakeRect(c.left + 18, c.top + 14, 36, 36), 255);
    FontDraw(s, Apxw.FontUiBold, c.left + 66, c.top + 30, "Adjust your computer's settings", ShColors.Heading);
    FontDraw(s, Apxw.FontUi, c.left + 66, c.top + 49, "Click an item to change it. Changes are saved on drive C:.", RGB(96, 110, 126));
    for (int i = 0; i < APPLET_COUNT; i++) {
        RECT r = TileRect(c, i);
        ShDrawSelection(s, r, FALSE, w->Hot == EL_APPLET + i);
        const CPL_APPLET *a = &Applets[Vis[i]];
        if (*a->Icon) GdiDrawImage(s, *a->Icon, r.left + 8, r.top + 9, 255);
        FontDraw(s, Apxw.FontUiBold, r.left + 66, r.top + 27, a->Name, RGB(20, 70, 150));
        FontDrawFit(s, Apxw.FontSmall, r.left + 66, r.top + 46, a->Description, RGB(96, 110, 126), r.right - r.left - 72);
    }
}

static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    for (int i = 0; i < APPLET_COUNT; i++) { RECT r = TileRect(c, i); if (PtInRect(&r, x, y)) return EL_APPLET + i; }
    return 0;
}

static VOID OpenApplet(int i)
{
    if (i < 0 || i >= APPLET_COUNT) return;
    const CPL_APPLET *a = &Applets[Vis[i]];
    if (a->Window) ShOpenWindow(a->Window);
    else if (a->Open) a->Open();
}

static int Focus = -1;

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl);
    if (id >= EL_APPLET && id < EL_APPLET + APPLET_COUNT) { Focus = id - EL_APPLET; OpenApplet(Focus); }   /* one click, like links */
    ShInvalidateWindow(w);
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->E0 && (k->Code == 0x48 || k->Code == 0x50 || k->Code == 0x4B || k->Code == 0x4D)) {
        int d = k->Code == 0x48 ? -2 : k->Code == 0x50 ? 2 : k->Code == 0x4B ? -1 : 1;
        Focus = CLAMP(Focus < 0 ? 0 : Focus + d, 0, APPLET_COUNT - 1);
        w->Hot = EL_APPLET + Focus;
        ShInvalidateWindow(w);
    } else if (k->Code == 0x1C && Focus >= 0) OpenApplet(Focus);
}

VOID ControlPanelInitialize(VOID)
{
    SHWINDOW *w = &ControlPanelWindow;
    w->Title = "Control Panel";
    w->Icon = ShIcons.CPanel16;
    LONG rows = ((LONG)ARRAYSIZE(Applets) + 1) / 2 - 1;
    w->Rect = MakeRect(170, 70, 2 * TILE_W + 52 + 2 * FRAME, 80 + rows * (TILE_H + 8) + 24 + TITLE_H + FRAME);
    w->MinW = w->Rect.right - w->Rect.left;
    w->MinH = 220;
    w->Paint = Paint;
    w->HitTest = HitTest;
    w->Click = Click;
    w->Key = Key;
}
