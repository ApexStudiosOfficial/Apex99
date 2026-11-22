/*
 * apxver.c - About ApexOS (apxver, or winver), Milestone 29: the version box
 * Windows has shown since 3.0. The current family's logo and the edition's
 * name across the top, then the version, build and architecture, and who
 * this copy of ApexOS is licensed to.
 */
#include "shell.h"

SHWINDOW ApxVerWindow;
enum { AV_OK = EL_FIRST };

#ifdef __x86_64__
#define ARCH_TEXT "x86-64 (64-bit)"
#else
#define ARCH_TEXT "x86 (32-bit)"
#endif

static RECT OkRect(RECT c) { return MakeRect(c.right - 96, c.bottom - 40, 80, 26); }

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    GdiFillRect(s, c, RGB(255, 255, 255));
    /* the banner: the family's logo and the edition, on the theme's colour */
    RECT ban = { c.left, c.top, c.right, c.top + 96 };
    ULONG acc = ShColors.Accent & 0xFFFFFF;
    GdiGradientRect(s, ban, ShMix(acc, RGB(0, 0, 0), 120), ShMix(acc, RGB(0, 0, 0), 40));
    GdiSoftGlow(s, ban.left + 60, ban.top + 48, 90, ARGB(70, 255, 255, 255));
    PAPXIMAGE logo = StyLogo(FALSE);
    if (ShStyle == STYLE_AERO) logo = Apxw.OrbBig ? Apxw.OrbBig : Apxw.Orb;
    GdiDrawImageScaled(s, logo, MakeRect(ban.left + 24, ban.top + 16, 64, 64), 255);
    FontDraw(s, Apxw.FontDisplay, ban.left + 104, ban.top + 52, ShEditionName(), RGB(255, 255, 255));
    FontDraw(s, Apxw.FontUi, ban.left + 106, ban.top + 74, "The operating system with five eras of looks", ARGB(220, 255, 255, 255));
    GdiFillRect(s, MakeRect(c.left, ban.bottom, c.right - c.left, 3), ShMix(acc, RGB(255, 255, 255), 120));

    LONG x = c.left + 24, y = ban.bottom + 30;
    ULONG ink = RGB(30, 38, 50), soft = RGB(90, 100, 114);
    CHAR b[160];
    FontDraw(s, Apxw.FontUiBold, x, y, "ApexOS", ink);
    y += 22;
    _snprintf(b, sizeof(b), "Version %s (Build %u)  -  " ARCH_TEXT, APEX_MILESTONE_STR, (ULONG)APEX_BUILD_NUMBER);
    FontDraw(s, Apxw.FontUi, x, y, b, ink);
    y += 20;
    FontDraw(s, Apxw.FontUi, x, y, "Copyright (c) 2026 Apex Studios. All rights reserved.", soft);
    y += 30;
    _snprintf(b, sizeof(b), "%s and its look are protected by the ApexOS License Terms.", ShEditionName());
    FontDrawFit(s, Apxw.FontUi, x, y, b, soft, c.right - x - 20);
    y += 20;
    if (ShPlusParts()) { FontDraw(s, Apxw.FontUi, x, y, "Apex Plus is installed.", soft); y += 20; }
    y += 14;
    GdiFillRect(s, MakeRect(x, y - 14, c.right - x - 24, 1), RGB(220, 224, 232));
    FontDraw(s, Apxw.FontUi, x, y + 4, "This product is licensed under the ApexOS License Terms to:", ink);
    y += 26;
    FontDraw(s, Apxw.FontUiBold, x + 24, y, ShUserName[0] ? ShUserName : "(the live disc)", ink);
    y += 20;
    if (ShComputerName[0]) FontDraw(s, Apxw.FontUi, x + 24, y, ShComputerName, soft);
    ShDrawButton(s, OkRect(c), "OK", w->Hot == AV_OK, w->Pressed == AV_OK);
}

static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    RECT r = OkRect(c);
    return PtInRect(&r, x, y) ? AV_OK : 0;
}

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl);
    if (id == AV_OK) ShCloseWindow(w);
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Up) return;
    if (k->Ch == '\n' || k->Code == 0x01) ShCloseWindow(w);
}

static VOID Opened(PSHWINDOW w)
{
    RECT wa = ShWorkArea();
    LONG ww = w->Rect.right - w->Rect.left, wh = w->Rect.bottom - w->Rect.top;
    w->Rect = MakeRect(wa.left + (wa.right - wa.left - ww) / 2, wa.top + (wa.bottom - wa.top - wh) / 2, ww, wh);
}

VOID ApxVerInitialize(VOID)
{
    SHWINDOW *w = &ApxVerWindow;
    w->Title = "About ApexOS";
    w->Icon = ShIcons.Pc;
    w->Rect = MakeRect(200, 120, 500, 400);
    w->FixedSize = TRUE;
    w->Paint = Paint;
    w->HitTest = HitTest;
    w->Click = Click;
    w->Key = Key;
    w->Opened = Opened;
}
