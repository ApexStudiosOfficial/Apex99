/*
 * display.c - "Screen Resolution": pick a resolution, see it straight away,
 * and keep it or go back. If nobody answers within 15 seconds the old
 * resolution comes back, like Windows (the new one might not show at all).
 */
#include "shell.h"
extern BOOLEAN Svga3dDx11Only;   /* drivers/video/svga3d.c */

SHWINDOW DisplayWindow;
static SHWINDOW KeepWindow;

enum { DS_RES = EL_FIRST, DS_OK, DS_CANCEL, DS_APPLY, DS_ANIM, DS_FOLLOW, DS_3D, DS_SCALE, CMD_RES = 100, CMD_SCALE = 200 };
enum { KP_KEEP = EL_FIRST, KP_REVERT };

static VIDEO_MODE_LIST Modes;
static ULONG Pending;                       /* index into Modes */
static ULONG OldW, OldH;
static ULONGLONG KeepStarted;
static LONG KeepLeft;
static BOOLEAN CloseAfterKeep;
static CHAR KeepText[96];
static BOOLEAN Keep3d;                      /* the question is about the 3D desktop, not a resolution */

ULONG ShSavedResW, ShSavedResH;            /* [Display] in settings.ini */

static ULONG CurrentIndex(VOID)
{
    for (ULONG i = 0; i < Modes.Count; i++)
        if (Modes.Modes[i].Width == Apxw.Video.Width && Modes.Modes[i].Height == Apxw.Video.Height) return i;
    return 0;
}

static VOID ModeText(PCHAR Out, ULONG Size, ULONG i)
{
    BOOLEAN rec = Modes.NativeWidth ? Modes.Modes[i].Width == Modes.NativeWidth && Modes.Modes[i].Height == Modes.NativeHeight
                                    : Modes.Modes[i].Width == 1024 && Modes.Modes[i].Height == 768;
    _snprintf(Out, Size, "%u \xC3\x97 %u%s", Modes.Modes[i].Width, Modes.Modes[i].Height, rec ? "  (recommended)" : "");
}

/* ------------------------------------------------------------ the applet */
static RECT ResRect(RECT c) { return MakeRect(c.left + 130, c.top + 220, 220, 26); }
static RECT ScaleRect(RECT c) { return MakeRect(c.left + 130, c.top + 260, 220, 26); }
static RECT OptRect(RECT c, int i) { return MakeRect(c.left + 36, c.top + 344 + i * 26, c.right - c.left - 60, 22); }
static RECT Button(RECT c, int Id) { return MakeRect(c.right - 12 - (DS_APPLY - Id + 1) * 88 + 4, c.bottom - 38, 80, 26); }

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    CHAR b[64];
    FontDraw(s, Apxw.FontUiBold, c.left + 24, c.top + 28, "Change the appearance of your display", ShColors.Heading);
    /* the monitor, with the pending resolution drawn to scale */
    LONG mw = 150, mh = 100;
    if (Pending < Modes.Count) {
        LONG pw = Modes.Modes[Pending].Width, ph = Modes.Modes[Pending].Height;
        mh = mw * ph / MAX(pw, 1);
    }
    RECT m = MakeRect((c.left + c.right) / 2 - mw / 2, c.top + 44 + (110 - mh) / 2, mw, mh);
    GdiRoundRect(s, InflateRectR(m, 6), 5, RGB(84, 90, 100), RGB(30, 34, 40));
    GdiGradientRect(s, m, RGB(20, 90, 180), RGB(60, 200, 235));
    GdiFillRect(s, MakeRect(m.left, m.bottom - mh / 12, mw, mh / 12), ARGB(190, 8, 28, 52));
    LONG nw = FontMeasure(Apxw.FontDisplay, "1");
    FontDrawGlow(s, Apxw.FontDisplay, (m.left + m.right) / 2 - nw / 2, (m.top + m.bottom) / 2 + 12, "1", RGB(255, 255, 255), ARGB(120, 0, 0, 0));
    GdiFillRect(s, MakeRect((m.left + m.right) / 2 - 10, m.bottom + 6, 20, 8), RGB(100, 108, 120));

    LONG y = c.top + 210;
    FontDraw(s, Apxw.FontUi, c.left + 40, y - 20, "Display:", RGB(20, 20, 20));
    FontDrawFit(s, Apxw.FontUi, c.left + 130, y - 20, Apxw.Video.AdapterName, RGB(20, 20, 20), c.right - c.left - 150);
    FontDrawFit(s, Apxw.FontSmall, c.left + 130, y - 3, VidStatusText(), RGB(110, 120, 132), c.right - c.left - 150);
    FontDraw(s, Apxw.FontUi, c.left + 40, y + 28, "Resolution:", RGB(20, 20, 20));
    ModeText(b, sizeof(b), Pending < Modes.Count ? Pending : 0);
    ShDrawCombo(s, ResRect(c), b, w->Hot == DS_RES && (Modes.CanChange || Modes.AtStartup), Modes.CanChange || Modes.AtStartup);
    FontDraw(s, Apxw.FontUi, c.left + 40, y + 68, "Scale:", RGB(20, 20, 20));        /* display scaling (Milestone 27) */
    _snprintf(b, sizeof(b), "%u%%%s", Apxw.Scale, Apxw.Scale == (Apxw.Video.Width >= 3840 ? 200u : Apxw.Video.Width >= 2560 ? 150u : 100u) ? " (Recommended)" : "");
    ShDrawCombo(s, ScaleRect(c), b, w->Hot == DS_SCALE, Apxw.Video.BitsPerPixel == 32);
    if (Modes.AtStartup)
        FontDrawFit(s, Apxw.FontSmall, c.left + 40, y + 104, "This display changes resolution when ApexOS starts: pick one, then restart.",
                    RGB(96, 110, 126), c.right - c.left - 60);
    else if (!Modes.CanChange)
        FontDrawFit(s, Apxw.FontSmall, c.left + 40, y + 104, "This display adapter can't change resolution while ApexOS is running.",
                    RGB(170, 90, 20), c.right - c.left - 60);
    else
        FontDrawFit(s, Apxw.FontSmall, c.left + 40, y + 104, "Bigger resolutions make things smaller and fit more on the screen.",
                    RGB(96, 110, 126), c.right - c.left - 60);

    /* effects */
    FontDraw(s, Apxw.FontUiBold, c.left + 24, c.top + 336, "Effects", ShColors.Heading);
    CHAR follow[64];
    _snprintf(follow, sizeof(follow), "Follow the size of the %s window (Auto-resize)", VidHostName());
    PCSTR const opts[] = { "Animate windows when opening, closing and minimizing", follow,
                           "Use the graphics card for the desktop (3D, experimental)" };
    BOOLEAN ga = ShProductInstalled("Apex Guest Additions");
    if (!ga) _snprintf(follow, sizeof(follow), "Follow the %s window (needs Guest Additions)", VidHostName());
    BOOLEAN on[3] = { ShAnimations, ShAutoResize && ga, Vid3dDesktopActive() };
    for (int i = 0; i < 3; i++) {
        RECT o = OptRect(c, i);
        o.top += 12; o.bottom += 12;
        ShDrawCheckbox(s, o.left, o.top + 4, on[i], w->Hot == DS_ANIM + i);
        FontDrawFit(s, Apxw.FontUi, o.left + 22, o.top + 16, opts[i], RGB(20, 20, 20), o.right - o.left - 22);
    }
    FontDrawFit(s, Apxw.FontSmall, c.left + 58, c.top + 444, Vid3dStatus(), Vid3dDesktopActive() ? RGB(30, 120, 50) : RGB(110, 120, 132),
                c.right - c.left - 70);

    RECT f = { c.left, c.bottom - 50, c.right, c.bottom };
    GdiFillRect(s, f, RGB(240, 240, 240));
    GdiFillRect(s, MakeRect(f.left, f.top, f.right - f.left, 1), RGB(223, 223, 223));
    BOOLEAN changed = Pending != CurrentIndex();
    ShDrawButton(s, Button(c, DS_OK), "OK", w->Hot == DS_OK, w->Pressed == DS_OK);
    ShDrawButton(s, Button(c, DS_CANCEL), "Cancel", w->Hot == DS_CANCEL, w->Pressed == DS_CANCEL);
    ShDrawFlatButton(s, Button(c, DS_APPLY), "Apply", w->Hot == DS_APPLY, w->Pressed == DS_APPLY, changed);
    if (changed) GdiRoundFrame(s, Button(c, DS_APPLY), 2, RGB(172, 172, 172));
}

static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    RECT r = ResRect(c);
    if (PtInRect(&r, x, y)) return DS_RES;
    r = ScaleRect(c);
    if (PtInRect(&r, x, y)) return DS_SCALE;
    for (int i = 0; i < 3; i++) { r = OptRect(c, i); r.top += 12; r.bottom += 12; if (PtInRect(&r, x, y)) return DS_ANIM + i; }
    for (int id = DS_OK; id <= DS_APPLY; id++) { r = Button(c, id); if (PtInRect(&r, x, y)) return id; }
    return 0;
}

static VOID Center(PSHWINDOW w)
{
    RECT wa = ShWorkArea();
    ShInvalidate(MakeRect(0, 0, Apxw.Width, Apxw.Height));         /* the old spot must be repainted too */
    LONG ww = w->Rect.right - w->Rect.left, hh = w->Rect.bottom - w->Rect.top;
    w->Rect = MakeRect(wa.left + (wa.right - wa.left - ww) / 2, wa.top + (wa.bottom - wa.top - hh) / 2, ww, hh);
}

/* Milestone 35: on a real PC the resolution changes when ApexOS next starts */
static VOID RestartAnswer(PVOID Ctx, int Button)
{
    if (Ctx) ShCloseWindow(&DisplayWindow);           /* OK was pressed: the window goes either way */
    if (Button == 0) ShExitWindows(TRUE);
}

/* switch now, then ask */
static VOID ApplyMode(BOOLEAN Close)
{
    if (Pending >= Modes.Count || Pending == CurrentIndex()) { if (Close) ShCloseWindow(&DisplayWindow); return; }
    if (Modes.AtStartup) {
        ULONG w = Modes.Modes[Pending].Width, h = Modes.Modes[Pending].Height;
        BOOLEAN native = w == Modes.NativeWidth && h == Modes.NativeHeight;
        NTSTATUS st = ShSetBootResolution(native ? 0 : w, native ? 0 : h);
        if (!NT_SUCCESS(st)) {
            CHAR m[200], why[96];
            ShStatusText(st, why, sizeof(why));
            _snprintf(m, sizeof(m), "The resolution couldn't be saved for the next start.\n\n%s", why);
            ShErrorBox(&DisplayWindow, "Screen Resolution", m);
            return;
        }
        static PCSTR const b[] = { "Restart Now", "Restart Later" };
        CHAR m[260];
        _snprintf(m, sizeof(m), "This display switches resolution when the computer starts. ApexOS will start at %u \xC3\x97 %u "
                  "next time.\n\nRestart now?", w, h);
        ShMessageBox(&DisplayWindow, "Screen Resolution", m, MB_ICON_QUESTION, b, 2, 0, 1, RestartAnswer, Close ? (PVOID)1 : NULL);
        return;
    }
    OldW = Apxw.Video.Width;
    OldH = Apxw.Video.Height;
    NTSTATUS st = ShChangeResolution(Modes.Modes[Pending].Width, Modes.Modes[Pending].Height);
    if (!NT_SUCCESS(st)) {
        CHAR m[200], why[96];
        ShStatusText(st, why, sizeof(why));
        _snprintf(m, sizeof(m), "The display couldn't switch to %u \xC3\x97 %u.\n\n%s", Modes.Modes[Pending].Width,
                  Modes.Modes[Pending].Height, why);
        ShErrorBox(&DisplayWindow, "Screen Resolution", m);
        Pending = CurrentIndex();
        return;
    }
    CloseAfterKeep = Close;
    Keep3d = FALSE;
    Center(&DisplayWindow);
    KeepStarted = ShTicks();
    KeepLeft = 15;
    Center(&KeepWindow);
    KeepWindow.Owner = &DisplayWindow;
    DisplayWindow.ModalChild = &KeepWindow;
    ShOpenWindow(&KeepWindow);
    ShPlaySound(SND_QUESTION);
}

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl);
    RECT c = ShClientRect(w);
    if (id == DS_RES && (Modes.CanChange || Modes.AtStartup)) {
        static SH_MENU_ITEM m[24];
        static CHAR labels[24][40];
        for (ULONG i = 0; i < Modes.Count && i < 24; i++) {
            ModeText(labels[i], sizeof(labels[i]), i);
            m[i] = (SH_MENU_ITEM){ labels[i], CMD_RES + (int)i, FALSE, Pending == i, .Radio = TRUE };
        }
        RECT r = ResRect(c);
        ShShowPopupMenu(w, m, MIN(Modes.Count, 16u), r.left, r.bottom + 1);
    } else if (id == DS_SCALE && Apxw.Video.BitsPerPixel == 32) {
        /* the bigger sizes are for high-resolution screens (Milestone 37: 175% to 300%, for 4K) */
        static SH_MENU_ITEM m[8];
        static CHAR names[8][32];
        static const ULONG pct[8] = { 100, 125, 150, 175, 200, 225, 250, 300 };
        ULONG rec = Apxw.Video.Width >= 3840 ? 200 : Apxw.Video.Width >= 2560 ? 150 : 100;
        int k = 0;
        for (int i = 0; i < 8; i++)
            if (pct[i] == 100 || (Apxw.Video.Width * 100 / pct[i] >= 800 && Apxw.Video.Height * 100 / pct[i] >= 600)) {
                _snprintf(names[i], sizeof(names[i]), "%u%%%s", pct[i], pct[i] == rec ? " (Recommended)" : "");
                m[k++] = (SH_MENU_ITEM){ names[i], CMD_SCALE + (int)pct[i], FALSE, Apxw.Scale == pct[i], .Radio = TRUE };
            }
        RECT r = ScaleRect(c);
        ShShowPopupMenu(w, m, (ULONG)k, r.left, r.bottom + 1);
    } else if (id == DS_ANIM) { ShAnimations = !ShAnimations; ShSaveSettings(); }
    else if (id == DS_FOLLOW && ShProductInstalled("Apex Guest Additions")) { ShAutoResize = !ShAutoResize; ShSaveSettings(); }
    else if (id == DS_3D) {
        if (Vid3dDesktopActive()) {
            Vid3dEnableDesktop(FALSE, (ULONG)Apxw.Width, (ULONG)Apxw.Height);
            ShAccelerate3d = FALSE;
            ShSaveSettings();
            ShInvalidate(MakeRect(0, 0, Apxw.Width, Apxw.Height));
        } else if (!Vid3dEnableDesktop(TRUE, (ULONG)Apxw.Width, (ULONG)Apxw.Height)) {
            CHAR m[480];
            if (!strcmp(VidHostName(), "QEMU"))
                _snprintf(m, sizeof(m), "The desktop can't use 3D acceleration.\n\n%s.\n\nIn QEMU: start it with "
                          "-device virtio-vga-gl and -display sdl,gl=on (or gtk,gl=on), using a QEMU built with virglrenderer.",
                          Vid3dStatus() + 5);
            else if (Svga3dDx11Only)
                _snprintf(m, sizeof(m), "The desktop can't use 3D acceleration in this VirtualBox.\n\n%s (VirtualBox 7 on a Windows "
                          "host draws 3D only through its DirectX 11 back end).\n\nNothing is wrong: the desktop, window animations "
                          "and games work the same without it, drawn by ApexOS.", Vid3dStatus() + 5);
            else
                _snprintf(m, sizeof(m), "The desktop can't use 3D acceleration.\n\n%s.\n\nIn VirtualBox: Settings > Display > Screen, "
                          "Graphics Controller VMSVGA or VBoxSVGA, and tick Enable 3D Acceleration. In QEMU: -device virtio-vga-gl.",
                          Vid3dStatus() + 5);
            ShErrorBox(w, "Screen Resolution", m);
        } else {
            /* on: ask, and switch back by itself if nobody can see the question */
            ShInvalidate(MakeRect(0, 0, Apxw.Width, Apxw.Height));
            Keep3d = TRUE;
            CloseAfterKeep = FALSE;
            KeepStarted = ShTicks();
            KeepLeft = 15;
            Center(&KeepWindow);
            KeepWindow.Owner = &DisplayWindow;
            DisplayWindow.ModalChild = &KeepWindow;
            ShOpenWindow(&KeepWindow);
            ShPlaySound(SND_QUESTION);
        }
    }
    else if (id == DS_OK) ApplyMode(TRUE);
    else if (id == DS_APPLY) ApplyMode(FALSE);
    else if (id == DS_CANCEL) { ShCloseWindow(w); return; }
    ShInvalidateWindow(w);
}

static VOID Menu(PSHWINDOW w, int Cmd)
{
    if (Cmd >= CMD_RES && Cmd < CMD_RES + (int)Modes.Count) Pending = (ULONG)(Cmd - CMD_RES);
    else if (Cmd >= CMD_SCALE && Cmd <= CMD_SCALE + 300) {               /* applies at once, like Windows 10 */
        NTSTATUS st = ShSetDisplayScale((ULONG)(Cmd - CMD_SCALE));
        if (NT_SUCCESS(st)) { ShSaveSettings(); Center(w); }
        else ShErrorBox(w, "Display", "That scale needs a bigger screen: it would leave less than 800 x 600 to work in.");
    }
    ShInvalidateWindow(w);
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Code == 0x1C) ApplyMode(TRUE);
    else if (k->Code == 0x01 && !k->E0) ShCloseWindow(w);
}

static VOID Opened(PSHWINDOW w)
{
    if (!NT_SUCCESS(ApxwQueryModes(&Modes)) || !Modes.Count) {
        Modes.Count = 1;
        Modes.CanChange = FALSE;
        Modes.Modes[0].Width = (USHORT)Apxw.Video.Width;
        Modes.Modes[0].Height = (USHORT)Apxw.Video.Height;
    }
    Pending = CurrentIndex();
    /* on a small screen (800 x 600), keep the buttons on it */
    RECT wa = ShWorkArea();
    LONG hh = w->Rect.bottom - w->Rect.top;
    if (w->Rect.bottom > wa.bottom) { w->Rect.top = MAX(wa.top, wa.bottom - hh); w->Rect.bottom = w->Rect.top + hh; }
}

/* ------------------------------------------------------------ "Do you want to keep these display settings?" */
static RECT KeepButton(RECT c, int Id) { return MakeRect(c.right - 12 - (KP_REVERT - Id + 1) * 112 + 4, c.bottom - 38, 104, 26); }

static VOID PaintKeep(PSHWINDOW w, PSURFACE s, RECT c)
{
    if (ShIcons.MbQuestion) GdiDrawImage(s, ShIcons.MbQuestion, c.left + 18, c.top + 18, 255);
    FontDraw(s, Apxw.FontUiBold, c.left + 62, c.top + 32, "Do you want to keep these display settings?", ShColors.Heading);
    _snprintf(KeepText, sizeof(KeepText), Keep3d ? "Going back to the 2D desktop in %d second%s." :
              "Reverting to the previous resolution in %d second%s.", (int)KeepLeft, KeepLeft == 1 ? "" : "s");
    FontDraw(s, Apxw.FontUi, c.left + 62, c.top + 56, KeepText, RGB(30, 30, 30));
    RECT f = { c.left, c.bottom - 50, c.right, c.bottom };
    GdiFillRect(s, f, RGB(240, 240, 240));
    GdiFillRect(s, MakeRect(f.left, f.top, f.right - f.left, 1), RGB(223, 223, 223));
    ShDrawButton(s, KeepButton(c, KP_KEEP), "Keep changes", w->Hot == KP_KEEP, w->Pressed == KP_KEEP);
    ShDrawButton(s, KeepButton(c, KP_REVERT), "Revert", w->Hot == KP_REVERT || w->Hot == 0, w->Pressed == KP_REVERT);
}

static int HitKeep(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    for (int id = KP_KEEP; id <= KP_REVERT; id++) { RECT r = KeepButton(c, id); if (PtInRect(&r, x, y)) return id; }
    return 0;
}

static VOID FinishKeep(BOOLEAN Keep)
{
    ShCloseWindow(&KeepWindow);
    if (Keep3d) {
        if (Keep) ShAccelerate3d = TRUE;
        else Vid3dEnableDesktop(FALSE, (ULONG)Apxw.Width, (ULONG)Apxw.Height);
        ShSaveSettings();
        ShInvalidate(MakeRect(0, 0, Apxw.Width, Apxw.Height));
        ShInvalidateWindow(&DisplayWindow);
        return;
    }
    if (Keep) {
        ShSavedResW = Apxw.Video.Width;
        ShSavedResH = Apxw.Video.Height;
        ShSaveSettings();
        if (CloseAfterKeep) ShCloseWindow(&DisplayWindow);
    } else {
        ShChangeResolution(OldW, OldH);
        Center(&DisplayWindow);
        Pending = CurrentIndex();
        ShInvalidateWindow(&DisplayWindow);
    }
}

static VOID ClickKeep(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(w); UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl);
    if (id == KP_KEEP) FinishKeep(TRUE);
    else if (id == KP_REVERT) FinishKeep(FALSE);
}

static VOID KeyKeep(PSHWINDOW w, PKEY_EVENT k)
{
    UNREFERENCED_PARAMETER(w);
    if (k->Code == 0x01 && !k->E0) FinishKeep(FALSE);
    else if (k->Code == 0x1C) FinishKeep(FALSE);           /* Enter = the default, Revert, like Windows */
    else if (k->Ch == 'k' || k->Ch == 'K') FinishKeep(TRUE);
}

static BOOLEAN QueryCloseKeep(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    FinishKeep(FALSE);
    return FALSE;
}

static VOID TickKeep(PSHWINDOW w)
{
    LONG left = 15 - (LONG)((ShTicks() - KeepStarted) / 1000);
    if (left != KeepLeft) {
        KeepLeft = left;
        if (left <= 0) { FinishKeep(FALSE); return; }
        ShInvalidate(ShClientRect(w));
    }
}

VOID DisplayInitialize(VOID)
{
    SHWINDOW *w = &DisplayWindow;
    w->Title = "Screen Resolution";
    w->Icon = ShIcons.Display16;
    w->Rect = MakeRect(240, 60, 520 + 2 * FRAME, 520 + TITLE_H + FRAME);
    w->FixedSize = TRUE;
    w->Paint = Paint;
    w->HitTest = HitTest;
    w->Click = Click;
    w->Key = Key;
    w->MenuCommand = Menu;
    w->Opened = Opened;

    w = &KeepWindow;
    w->Title = "Display Settings";
    w->Rect = MakeRect(0, 0, 430 + 2 * FRAME, 140 + TITLE_H + FRAME);
    w->Dialog = TRUE;
    w->FixedSize = TRUE;
    w->Paint = PaintKeep;
    w->HitTest = HitKeep;
    w->Click = ClickKeep;
    w->Key = KeyKeep;
    w->Tick = TickKeep;
    w->QueryClose = QueryCloseKeep;
    ShRegisterWindow(w);
}
