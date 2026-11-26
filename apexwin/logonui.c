/*
 * logonui.c - Control Panel's "Login Screen": how ApexOS asks you to log on.
 *
 *   Login Screen   the Welcome screen: account pictures on ApexOS's own background (Windows XP/7)
 *   Login Box      a plain background and a "Log On to ApexOS" box where you type your user
 *                  name and password (Windows 95 to 2000, and XP with the Welcome screen off)
 *
 * A preview shows the choice as it will look. The setting is the computer's (C:\ApexOS\logon.ini),
 * so changing it takes an administrator.
 */
#include "shell.h"

SHWINDOW LogonStyleWindow;

enum { LS_SCREEN = EL_FIRST, LS_BOX, LS_OK, LS_CANCEL, LS_APPLY };

static BOOLEAN PendBox, Dirty;
static PSURFACE Preview;            /* the preview at its size in the window */
static BOOLEAN PreviewBox, PreviewValid;

#define PV_W 384
#define PV_H 240

static RECT Radio(RECT c, int Id) { return MakeRect(c.left + 24, c.top + 74 + (Id - LS_SCREEN) * 52, 330, 46); }
static RECT PreviewRect(RECT c) { return MakeRect(c.left + (c.right - c.left - PV_W) / 2, c.top + 196, PV_W, PV_H); }
static RECT Button(RECT c, int Id) { return MakeRect(c.right - 12 - (LS_APPLY - Id + 1) * 88 + 4, c.bottom - 38, 80, 26); }

/* the logon screen drawn at the screen's size, then made small (an average of each block of pixels) */
static VOID BuildPreview(VOID)
{
    if (PreviewValid && PreviewBox == PendBox) return;
    LONG W = MAX(Apxw.Width, PV_W), H = MAX(Apxw.Height, PV_H);
    PSURFACE big = GdiCreateSurface(W, H);
    if (!big) return;
    if (!Preview) Preview = GdiCreateSurface(PV_W, PV_H);
    if (!Preview) { GdiFreeSurface(big); return; }
    LogonPaintPreview(big, W, H, PendBox, ShLoginScreenStyle());
    for (LONG y = 0; y < PV_H; y++) {
        LONG y0 = y * H / PV_H, y1 = MAX((y + 1) * H / PV_H, y0 + 1);
        for (LONG x = 0; x < PV_W; x++) {
            LONG x0 = x * W / PV_W, x1 = MAX((x + 1) * W / PV_W, x0 + 1);
            ULONG r = 0, g = 0, b = 0, n = 0;
            for (LONG yy = y0; yy < y1; yy++)
                for (LONG xx = x0; xx < x1; xx++) {
                    ULONG c = big->Bits[yy * big->Stride + xx];
                    r += GetR(c); g += GetG(c); b += GetB(c); n++;
                }
            Preview->Bits[y * Preview->Stride + x] = RGB(r / n, g / n, b / n);
        }
    }
    GdiFreeSurface(big);
    PreviewBox = PendBox;
    PreviewValid = TRUE;
}

static VOID RadioDot(PSURFACE s, LONG x, LONG y, BOOLEAN On, BOOLEAN Hot)
{
    RECT r = MakeRect(x, y, 14, 14);
    GdiRoundRect(s, r, 7, Hot ? RGB(232, 244, 255) : RGB(255, 255, 255), Hot ? RGB(214, 234, 252) : RGB(244, 244, 244));
    GdiRoundFrame(s, r, 7, Hot ? ShColors.SelBorder : RGB(120, 128, 138));
    if (On) GdiRoundRect(s, MakeRect(x + 4, y + 4, 6, 6), 3, ShColors.Accent, ShColors.Accent);
}

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    GdiFillRect(s, c, RGB(255, 255, 255));
    FontDraw(s, Apxw.FontUiBold, c.left + 24, c.top + 30, "Choose how ApexOS asks you to log on", ShColors.Heading);
    FontDrawFit(s, Apxw.FontUi, c.left + 24, c.top + 52, "This is for everyone who uses this computer.", RGB(96, 110, 126), c.right - c.left - 48);
    static PCSTR const name[2] = { "Login Screen", "Login Box" };
    static PCSTR const desc[2] = { "The Welcome screen: click your picture, then type your password",
                                   "A plain screen and a box where you type your user name and password, like Windows 2000" };
    BOOLEAN server = ShEditionHas(FEAT_PLAIN_SCREENS);
    for (int i = 0; i < 2; i++) {
        RECT r = Radio(c, LS_SCREEN + i);
        BOOLEAN on = PendBox == (i == 1), hot = w->Hot == LS_SCREEN + i;
        if (server && i == 0) {                     /* Server has only the box */
            RadioDot(s, r.left, r.top + 4, FALSE, FALSE);
            FontDraw(s, Apxw.FontUi, r.left + 24, r.top + 16, name[i], RGB(150, 156, 166));
            CHAR t[96];
            _snprintf(t, sizeof(t), "Not part of %s: it always uses the Login Box.", ShEditionName());
            FontDrawFit(s, Apxw.FontSmall, r.left + 24, r.top + 34, t, RGB(150, 156, 166), c.right - r.left - 48);
            continue;
        }
        RadioDot(s, r.left, r.top + 4, on, hot);
        FontDraw(s, on ? Apxw.FontUiBold : Apxw.FontUi, r.left + 24, r.top + 16, name[i], RGB(20, 20, 20));
        FontDrawFit(s, Apxw.FontSmall, r.left + 24, r.top + 34, desc[i], RGB(100, 110, 122), c.right - r.left - 48);
    }
    BuildPreview();
    RECT p = PreviewRect(c);
    /* the preview on a little monitor */
    GdiRoundRect(s, InflateRectR(p, 8), 6, RGB(60, 64, 72), RGB(30, 32, 38));
    if (Preview) GdiBlit(s, p.left, p.top, Preview);
    GdiFillRect(s, MakeRect((p.left + p.right) / 2 - 30, p.bottom + 8, 60, 10), RGB(70, 74, 82));
    GdiFillRect(s, MakeRect((p.left + p.right) / 2 - 50, p.bottom + 18, 100, 4), RGB(90, 94, 102));
    RECT f = { c.left, c.bottom - 50, c.right, c.bottom };
    GdiFillRect(s, f, RGB(240, 240, 240));
    GdiFillRect(s, MakeRect(f.left, f.top, f.right - f.left, 1), RGB(223, 223, 223));
    ShDrawButton(s, Button(c, LS_OK), "OK", w->Hot == LS_OK, w->Pressed == LS_OK);
    ShDrawButton(s, Button(c, LS_CANCEL), "Cancel", w->Hot == LS_CANCEL, w->Pressed == LS_CANCEL);
    ShDrawFlatButton(s, Button(c, LS_APPLY), "Apply", w->Hot == LS_APPLY, w->Pressed == LS_APPLY, Dirty);
}

static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    for (int id = ShEditionHas(FEAT_PLAIN_SCREENS) ? LS_BOX : LS_SCREEN; id <= LS_BOX; id++) { RECT r = Radio(c, id); if (PtInRect(&r, x, y)) return id; }
    for (int id = LS_OK; id <= LS_APPLY; id++) { RECT r = Button(c, id); if (PtInRect(&r, x, y)) return id; }
    return 0;
}

static BOOLEAN Save(VOID)
{
    if (!ShIsAdmin()) {
        ShErrorBox(&LogonStyleWindow, "Login Screen", "Only an administrator can change how ApexOS asks you to log on.");
        return FALSE;
    }
    NTSTATUS st = ShSetLogonBoxStyle(PendBox);
    if (!NT_SUCCESS(st)) {
        ShErrorBox(&LogonStyleWindow, "Login Screen", "The setting couldn't be saved: drive C: isn't available.");
        return FALSE;
    }
    Dirty = FALSE;
    return TRUE;
}

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl);
    if (id == LS_SCREEN || id == LS_BOX) {
        BOOLEAN box = id == LS_BOX;
        if (box != PendBox) { PendBox = box; Dirty = TRUE; }
    } else if (id == LS_OK) {
        if (!Dirty || Save()) { ShCloseWindow(w); return; }
    } else if (id == LS_CANCEL) {
        ShCloseWindow(w);
        return;
    } else if (id == LS_APPLY && Dirty) Save();
    ShInvalidateWindow(w);
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Code == 0x01 && !k->E0) { ShCloseWindow(w); return; }
    if (k->E0 && (k->Code == 0x48 || k->Code == 0x50)) { BOOLEAN box = k->Code == 0x50 || ShEditionHas(FEAT_PLAIN_SCREENS); if (box != PendBox) { PendBox = box; Dirty = TRUE; } }
    else if (k->Code == 0x1C) { Click(w, LS_OK, 0, 0, FALSE); return; }
    else return;
    ShInvalidateWindow(w);
}

static VOID Opened(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    PendBox = ShLogonBoxStyle();
    Dirty = FALSE;
    PreviewValid = FALSE;                       /* the accounts or the screen may have changed */
}

VOID LogonStyleInitialize(VOID)
{
    SHWINDOW *w = &LogonStyleWindow;
    w->Title = "Login Screen";
    w->Icon = ShIcons.Users;
    w->Rect = MakeRect(220, 40, 480 + 2 * FRAME, 196 + PV_H + 40 + 50 + TITLE_H + FRAME);
    w->FixedSize = TRUE;
    w->Paint = Paint;
    w->HitTest = HitTest;
    w->Click = Click;
    w->Key = Key;
    w->Opened = Opened;
}
