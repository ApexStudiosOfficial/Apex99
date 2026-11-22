/*
 * appwiz.c - Programs and Features (appwiz.cpl): the programs installed from
 * their own discs, with Uninstall. Like Windows, the built-in programs aren't
 * listed: they are part of ApexOS.
 */
#include "shell.h"

SHWINDOW AppWizWindow;

enum { AW_UNINSTALL = EL_FIRST, AW_ROW = 100 };
#define ROW_H 54
static int Sel = -1;
static CHAR Pending[48];

static RECT ListRect(RECT c) { return (RECT){ c.left + 16, c.top + 76, c.right - 16, c.bottom - 56 }; }
static RECT RowRect(RECT c, int i) { RECT l = ListRect(c); return MakeRect(l.left + 1, l.top + 1 + i * ROW_H, l.right - l.left - 2, ROW_H); }
static RECT BtnRect(RECT c) { return MakeRect(c.right - 146, c.bottom - 44, 130, 30); }

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    GdiFillRect(s, c, RGB(252, 252, 253));
    FontDraw(s, Apxw.FontDisplay, c.left + 16, c.top + 34, "Uninstall a program", ShColors.Heading);
    FontDraw(s, Apxw.FontUi, c.left + 16, c.top + 58, "To uninstall a program, select it in the list and click Uninstall.", RGB(80, 86, 96));
    RECT l = ListRect(c);
    GdiFillRect(s, l, RGB(255, 255, 255));
    GdiRoundFrame(s, l, 2, RGB(200, 205, 212));
    if (Sel >= (int)ShProductCount) Sel = -1;
    if (!ShProductCount) {
        FontDraw(s, Apxw.FontUi, l.left + 16, l.top + 30, "No programs are installed.", RGB(60, 64, 72));
        FontDrawFit(s, Apxw.FontSmall, l.left + 16, l.top + 52, "Programs like Apex Office come on their own discs: open the disc in Computer and run SETUP.EXE.",
                    RGB(110, 116, 126), l.right - l.left - 32);
    }
    for (ULONG i = 0; i < ShProductCount; i++) {
        RECT r = RowRect(c, (int)i);
        if (r.bottom > l.bottom) break;
        SH_PRODUCT *p = &ShProducts[i];
        ShDrawSelection(s, InflateRectR(r, -2), Sel == (int)i, w->Hot == AW_ROW + (int)i);
        if (p->Icon) GdiDrawImageScaled(s, p->Icon, MakeRect(r.left + 10, r.top + 11, 32, 32), 255);
        FontDraw(s, Apxw.FontUiBold, r.left + 54, r.top + 22, p->Name, RGB(20, 24, 32));
        CHAR t[160], sz[32];
        ShFormatSize(sz, sizeof(sz), (ULONGLONG)p->SizeKB * 1024);
        _snprintf(t, sizeof(t), "%s%s%s", p->Publisher, p->Version[0] ? "   Version " : "", p->Version);
        FontDraw(s, Apxw.FontSmall, r.left + 54, r.top + 40, t, RGB(100, 106, 116));
        _snprintf(t, sizeof(t), "%s   Installed %s", sz, p->Installed);
        LONG tw = FontMeasure(Apxw.FontSmall, t);
        FontDraw(s, Apxw.FontSmall, r.right - tw - 12, r.top + 22, t, RGB(100, 106, 116));
    }
    ShDrawFlatButton(s, BtnRect(c), "Uninstall", w->Hot == AW_UNINSTALL, w->Pressed == AW_UNINSTALL, Sel >= 0);
    if (Sel >= 0) {
        CHAR t[120];
        _snprintf(t, sizeof(t), "%s will be removed from this computer.", ShProducts[Sel].Name);
        FontDrawFit(s, Apxw.FontSmall, c.left + 16, c.bottom - 24, t, RGB(110, 116, 126), BtnRect(c).left - c.left - 30);
    }
}

static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    RECT b = BtnRect(c);
    if (PtInRect(&b, x, y)) return AW_UNINSTALL;
    for (ULONG i = 0; i < ShProductCount; i++) { RECT r = RowRect(c, (int)i); if (PtInRect(&r, x, y)) return AW_ROW + (int)i; }
    return 0;
}

static VOID Done(PVOID Ctx, BOOLEAN Allowed);

static VOID Answer(PVOID Ctx, int Button)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (Button != 0) return;
    /* changing Program Files needs an administrator */
    if (!ShIsAdmin()) { ShElevate("Programs and Features", ShIcons.Setup, Done, NULL); return; }
    Done(NULL, TRUE);
}

static VOID Done(PVOID Ctx, BOOLEAN Allowed)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (!Allowed) return;
    NTSTATUS st = ShUninstallProduct(Pending);
    Sel = -1;
    CHAR m[200];
    static PCSTR const ok[] = { "OK" };
    if (NT_SUCCESS(st)) {
        _snprintf(m, sizeof(m), "%s was uninstalled.\n\nIf one of its programs is still open, it stays open until you close it.", Pending);
        ShMessageBox(&AppWizWindow, "Programs and Features", m, MB_ICON_INFO, ok, 1, 0, 0, NULL, NULL);
    } else {
        CHAR why[96];
        ShStatusText(st, why, sizeof(why));
        _snprintf(m, sizeof(m), "%s couldn't be completely uninstalled.\n\n%s", Pending, why);
        ShErrorBox(&AppWizWindow, "Programs and Features", m);
    }
    ShInvalidateWindow(&AppWizWindow);
}

static VOID AskUninstall(VOID)
{
    if (Sel < 0 || Sel >= (int)ShProductCount) return;
    strcpy(Pending, ShProducts[Sel].Name);
    CHAR m[200];
    _snprintf(m, sizeof(m), "Are you sure you want to uninstall %s?", Pending);
    static PCSTR const b[] = { "Yes", "No" };
    ShMessageBox(&AppWizWindow, "Programs and Features", m, MB_ICON_QUESTION, b, 2, 0, 1, Answer, NULL);
}

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y);
    if (id >= AW_ROW) { Sel = id - AW_ROW; if (Dbl) AskUninstall(); }
    else if (id == AW_UNINSTALL) AskUninstall();
    ShInvalidateWindow(w);
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Up) return;
    if (k->Code == 0x48 && Sel > 0) Sel--;
    else if (k->Code == 0x50 && Sel + 1 < (int)ShProductCount) Sel++;
    else if (k->Code == 0x53 || k->Ch == '\n') AskUninstall();
    ShInvalidateWindow(w);
}

VOID AppWizInitialize(VOID)
{
    SHWINDOW *w = &AppWizWindow;
    w->Title = "Programs and Features";
    w->Icon = ShIcons.Setup16;
    w->Rect = MakeRect(180, 90, 640 + 2 * FRAME, 440 + TITLE_H + FRAME);
    w->MinW = 480;
    w->MinH = 320;
    w->Paint = Paint;
    w->HitTest = HitTest;
    w->Click = Click;
    w->Key = Key;
}
