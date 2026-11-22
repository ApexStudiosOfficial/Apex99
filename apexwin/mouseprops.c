/*
 * mouseprops.c - Mouse settings (Milestone 27), like Windows' Mouse Properties:
 *   Pointer speed           1-20 (the middle, 10, moves the pointer as far as the mouse says)
 *   Enhance pointer precision   quick moves go further, slow ones stay exact (on by default)
 *   Switch primary and secondary buttons
 *   Double-click speed      200-900 ms, with a folder to try it on
 * Saved with the rest of the settings (shell.c).
 */
#include "shell.h"

SHWINDOW MousePropsWindow;

enum { MP_SPEED = EL_FIRST, MP_PRECISION, MP_SWAP, MP_DBL, MP_TEST, MP_OK, MP_CANCEL };

static LONG OldSpeed;
static BOOLEAN OldPrecision, OldSwap;
static ULONG OldDbl;
static BOOLEAN TestOpen;

static RECT SpeedRect(RECT c) { return MakeRect(c.left + 40, c.top + 66, 260, 22); }
static RECT PrecisionRect(RECT c) { return MakeRect(c.left + 40, c.top + 100, 300, 18); }
static RECT SwapRect(RECT c) { return MakeRect(c.left + 40, c.top + 168, 300, 18); }
static RECT DblRect(RECT c) { return MakeRect(c.left + 40, c.top + 236, 220, 22); }
static RECT TestRect(RECT c) { return MakeRect(c.left + 300, c.top + 222, 48, 48); }
static RECT BtnRect(RECT c, int i) { return MakeRect(c.right - 12 - (2 - i) * 88, c.bottom - 40, 80, 26); }

static VOID Slider(PSHWINDOW w, PSURFACE s, RECT r, LONG Pos, LONG Max, PCSTR Lo, PCSTR Hi, int Id)
{
    LONG y = r.top + 10;
    GdiFillRect(s, MakeRect(r.left, y, r.right - r.left, 3), RGB(190, 196, 206));
    GdiFillRect(s, MakeRect(r.left, y, (r.right - r.left) * Pos / Max, 3), ShColors.Accent);
    for (int t = 0; t <= 10; t++) GdiFillRect(s, MakeRect(r.left + (r.right - r.left) * t / 10, y + 8, 1, 4), RGB(150, 156, 166));
    LONG kx = r.left + (r.right - r.left) * Pos / Max;
    RECT k = MakeRect(kx - 5, r.top + 1, 10, 18);
    GdiRoundRect(s, k, 3, w->Hot == Id ? RGB(235, 244, 252) : RGB(250, 250, 250), RGB(220, 224, 230));
    GdiRoundFrame(s, k, 3, RGB(110, 120, 135));
    FontDraw(s, Apxw.FontSmall, r.left - 30, y + 5, Lo, RGB(90, 98, 110));
    FontDraw(s, Apxw.FontSmall, r.right + 8, y + 5, Hi, RGB(90, 98, 110));
}

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    GdiFillRect(s, c, RGB(255, 255, 255));
    FontDraw(s, Apxw.FontUiBold, c.left + 20, c.top + 30, "Motion", ShColors.Heading);
    FontDraw(s, Apxw.FontUi, c.left + 20, c.top + 52, "Select a pointer speed:", RGB(30, 36, 46));
    Slider(w, s, SpeedRect(c), ShPointerSpeed - 1, 19, "Slow", "Fast", MP_SPEED);
    RECT p = PrecisionRect(c);
    ShDrawCheckbox(s, p.left, p.top, ShPointerPrecision, w->Hot == MP_PRECISION);
    FontDraw(s, Apxw.FontUi, p.left + 22, p.top + 13, "Enhance pointer precision", RGB(30, 36, 46));
    FontDraw(s, Apxw.FontSmall, p.left + 22, p.top + 30, "Quick moves go further; slow ones land exactly where you aim.", RGB(110, 118, 130));

    FontDraw(s, Apxw.FontUiBold, c.left + 20, c.top + 154, "Buttons", ShColors.Heading);
    RECT sw = SwapRect(c);
    ShDrawCheckbox(s, sw.left, sw.top, ShSwapButtons, w->Hot == MP_SWAP);
    FontDraw(s, Apxw.FontUi, sw.left + 22, sw.top + 13, "Switch primary and secondary buttons", RGB(30, 36, 46));

    FontDraw(s, Apxw.FontUiBold, c.left + 20, c.top + 210, "Double-click speed", ShColors.Heading);
    Slider(w, s, DblRect(c), 900 - (LONG)ShDoubleClickMs, 700, "Slow", "Fast", MP_DBL);
    RECT t = TestRect(c);
    GdiDrawImageScaled(s, TestOpen ? ShIcons.FDocuments : ShIcons.Folder, t, 255);
    FontDraw(s, Apxw.FontSmall, t.left - 4, t.bottom + 14, "Double-click", RGB(110, 118, 130));
    FontDraw(s, Apxw.FontSmall, t.left + 6, t.bottom + 27, "to test", RGB(110, 118, 130));

    GdiFillRect(s, MakeRect(c.left, c.bottom - 52, c.right - c.left, 52), RGB(240, 240, 240));
    ShDrawButton(s, BtnRect(c, 0), "OK", w->Hot == MP_OK, w->Pressed == MP_OK);
    ShDrawButton(s, BtnRect(c, 1), "Cancel", w->Hot == MP_CANCEL, w->Pressed == MP_CANCEL);
}

static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    RECT r = InflateRectR(SpeedRect(c), 6); if (PtInRect(&r, x, y)) return MP_SPEED;
    r = PrecisionRect(c); if (PtInRect(&r, x, y)) return MP_PRECISION;
    r = SwapRect(c); if (PtInRect(&r, x, y)) return MP_SWAP;
    r = InflateRectR(DblRect(c), 6); if (PtInRect(&r, x, y)) return MP_DBL;
    r = TestRect(c); if (PtInRect(&r, x, y)) return MP_TEST;
    for (int i = 0; i < 2; i++) { r = BtnRect(c, i); if (PtInRect(&r, x, y)) return MP_OK + i; }
    return 0;
}

static VOID SetFromX(PSHWINDOW w, int id, LONG x)
{
    RECT c = ShClientRect(w);
    if (id == MP_SPEED) { RECT r = SpeedRect(c); ShPointerSpeed = 1 + CLAMP((x - r.left) * 19 + (r.right - r.left) / 2, 0, 19 * (r.right - r.left)) / (r.right - r.left); }
    if (id == MP_DBL) { RECT r = DblRect(c); ShDoubleClickMs = (ULONG)(900 - CLAMP((x - r.left) * 700 / (r.right - r.left), 0, 700)); }
    ShInvalidateWindow(w);
}

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(y);
    if (id == MP_SPEED || id == MP_DBL) SetFromX(w, id, x);
    else if (id == MP_PRECISION) ShPointerPrecision = !ShPointerPrecision;
    else if (id == MP_SWAP) ShSwapButtons = !ShSwapButtons;
    else if (id == MP_TEST && Dbl) TestOpen = !TestOpen;
    else if (id == MP_OK) { ShSaveSettings(); ShCloseWindow(w); return; }
    else if (id == MP_CANCEL) {
        ShPointerSpeed = OldSpeed; ShPointerPrecision = OldPrecision; ShSwapButtons = OldSwap; ShDoubleClickMs = OldDbl;
        ShCloseWindow(w);
        return;
    }
    ShInvalidateWindow(w);
}

static VOID Drag(PSHWINDOW w, int id, LONG x, LONG y, DRAG_PHASE Phase)
{
    UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Phase);
    if (id == MP_SPEED || id == MP_DBL) SetFromX(w, id, x);
}

static VOID Opened(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    OldSpeed = ShPointerSpeed; OldPrecision = ShPointerPrecision; OldSwap = ShSwapButtons; OldDbl = ShDoubleClickMs;
    TestOpen = FALSE;
}

VOID MousePropsInitialize(VOID)
{
    SHWINDOW *w = &MousePropsWindow;
    w->Title = "Mouse";
    w->Icon = ShIcons.Mouse16 ? ShIcons.Mouse16 : ShIcons.CPanel16;
    w->Rect = MakeRect(260, 120, 400 + 2 * FRAME, 360 + TITLE_H + FRAME);
    w->FixedSize = TRUE;
    w->Paint = Paint;
    w->HitTest = HitTest;
    w->Click = Click;
    w->Drag = Drag;
    w->Opened = Opened;
}
