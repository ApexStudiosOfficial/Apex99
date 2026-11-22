/*
 * switcher.c - Alt+Tab and window thumbnails (Milestone 27)
 *
 * Alt+Tab shows the open windows in the current family's way, and Alt let go switches:
 *   Classic   a grey box of icons, the chosen one framed, its title underneath (Windows 9x)
 *   Kid's Toy the same on a rounded blue panel (XP)
 *   Aero      thumbnails on a glass panel, the title above (Windows 7)
 *   Metro     big thumbnails across a dimmed screen, each titled, a white frame round the chosen
 *             one (Windows 10)
 *   Fluent    the same on a rounded dark panel with rounded thumbnails (Windows 11)
 * Tab and Shift+Tab (or the arrow keys) move; Esc cancels; a click picks.
 *
 * ShWindowThumbnail draws a window (frame and all) off screen and shrinks it, for these and for
 * the taskbar's previews.
 */
#include "shell.h"

#define MAX_SW 16

static BOOLEAN Active;
static PSHWINDOW List[MAX_SW];
static PSURFACE Thumbs[MAX_SW];
static int Count, Sel;
static RECT Bounds;
static PSURFACE Whole;                    /* a screen-sized surface to draw a window into */

/* ------------------------------------------------------------ thumbnails */
PSURFACE ShWindowThumbnail(PSHWINDOW w, LONG MaxW, LONG MaxH)
{
    LONG sw = Apxw.Width, sh = Apxw.Height;
    if (!Whole || Whole->Width != sw || Whole->Height != sh) {
        if (Whole) GdiFreeSurface(Whole);
        Whole = GdiCreateSurface(sw, sh);
        if (!Whole) return NULL;
    }
    RECT r = w->Rect, scr = { 0, 0, sw, sh };
    if (!IntersectRect(&r, &r, &scr)) return NULL;
    GdiSetClip(Whole, &r);
    GdiCopySurface(Whole, Apxw.Wallpaper, r);
    ShDrawWindowTo(Whole, w);
    GdiSetClip(Whole, NULL);
    LONG ww = r.right - r.left, wh = r.bottom - r.top;
    LONG tw = MaxW, th = wh * MaxW / MAX(ww, 1);
    if (th > MaxH) { th = MaxH; tw = ww * MaxH / MAX(wh, 1); }
    PSURFACE t = GdiCreateSurface(MAX(tw, 1), MAX(th, 1));
    if (t) GdiStretchSurface(t, MakeRect(0, 0, t->Width, t->Height), Whole, r, 0);
    return t;
}

/* ------------------------------------------------------------ layout */
static BOOLEAN UsesThumbs(VOID) { return ShStyle == STYLE_AERO || ShStyle == STYLE_METRO || ShStyle == STYLE_FLUENT; }
static LONG CellW(VOID) { return ShStyle == STYLE_AERO ? 176 : ShStyle == STYLE_METRO ? 220 : ShStyle == STYLE_FLUENT ? 208 : 44; }
static LONG CellH(VOID) { return ShStyle == STYLE_AERO ? 124 : ShStyle == STYLE_METRO ? 168 : ShStyle == STYLE_FLUENT ? 160 : 44; }
static int PerRow(VOID) { LONG w = Apxw.Width - 80; int n = (int)(w / (CellW() + 12)); return MAX(1, MIN(n, UsesThumbs() ? 5 : 12)); }

static RECT Layout(VOID)
{
    int per = MIN(PerRow(), Count), rows = (Count + per - 1) / per;
    LONG cw = CellW(), ch = CellH(), gap = UsesThumbs() ? 12 : 4;
    LONG top = UsesThumbs() ? (ShStyle == STYLE_AERO ? 44 : 20) : 16, bottom = UsesThumbs() ? 16 : 52;
    LONG w = per * cw + (per - 1) * gap + 40, h = rows * ch + (rows - 1) * gap + top + bottom;
    return MakeRect(Apxw.Width / 2 - w / 2, Apxw.Height / 2 - h / 2, w, h);
}

static RECT CellRect(int i)
{
    int per = MIN(PerRow(), Count);
    LONG cw = CellW(), ch = CellH(), gap = UsesThumbs() ? 12 : 4;
    LONG top = UsesThumbs() ? (ShStyle == STYLE_AERO ? 44 : 20) : 16;
    int row = i / per, col = i % per, inRow = MIN(per, Count - row * per);
    LONG rowW = inRow * cw + (inRow - 1) * gap;
    return MakeRect(Bounds.left + (Bounds.right - Bounds.left - rowW) / 2 + col * (cw + gap), Bounds.top + top + row * (ch + gap), cw, ch);
}

/* ------------------------------------------------------------ painting */
static VOID ThumbIn(PSURFACE s, RECT box, int i, LONG Radius)
{
    PSURFACE t = Thumbs[i];
    if (!t) { GdiDrawImageScaled(s, List[i]->Icon, MakeRect((box.left + box.right) / 2 - 24, (box.top + box.bottom) / 2 - 24, 48, 48), 255); return; }
    LONG x = (box.left + box.right) / 2 - t->Width / 2, y = (box.top + box.bottom) / 2 - t->Height / 2;
    GdiStretchSurface(s, MakeRect(x, y, t->Width, t->Height), t, MakeRect(0, 0, t->Width, t->Height), Radius);
}

static VOID PaintIcons(PSURFACE s)
{
    BOOLEAN luna = ShStyle == STYLE_LUNA;
    RECT b = Bounds;
    if (luna) {
        GdiRoundRect(s, b, 8, RGB(40, 110, 230), RGB(10, 60, 180));
        GdiRoundFrame(s, b, 8, RGB(150, 190, 255));
    } else {                                                      /* the 3D grey box */
        GdiFillRect(s, b, RGB(192, 192, 192));
        GdiFillRect(s, MakeRect(b.left, b.top, b.right - b.left, 1), RGB(255, 255, 255));
        GdiFillRect(s, MakeRect(b.left, b.top, 1, b.bottom - b.top), RGB(255, 255, 255));
        GdiFillRect(s, MakeRect(b.left, b.bottom - 1, b.right - b.left, 1), RGB(0, 0, 0));
        GdiFillRect(s, MakeRect(b.right - 1, b.top, 1, b.bottom - b.top), RGB(0, 0, 0));
    }
    for (int i = 0; i < Count; i++) {
        RECT c = CellRect(i);
        if (i == Sel) {
            if (luna) GdiRoundRect(s, c, 4, ARGB(90, 255, 255, 255), ARGB(60, 255, 255, 255));
            else { GdiFillRect(s, c, RGB(0, 0, 0)); GdiFillRect(s, InflateRectR(c, -1), RGB(192, 192, 192)); GdiFillRect(s, InflateRectR(c, -2), RGB(0, 0, 128)); GdiFillRect(s, InflateRectR(c, -3), RGB(192, 192, 192)); }
        }
        GdiDrawImageScaled(s, List[i]->Icon, MakeRect(c.left + 6, c.top + 6, 32, 32), 255);
    }
    RECT t = MakeRect(b.left + 10, b.bottom - 40, b.right - b.left - 20, 28);
    if (!luna) {                                                  /* the sunken title box */
        GdiFillRect(s, t, RGB(128, 128, 128));
        GdiFillRect(s, MakeRect(t.left + 1, t.top + 1, t.right - t.left - 1, t.bottom - t.top - 1), RGB(255, 255, 255));
        GdiFillRect(s, MakeRect(t.left + 1, t.top + 1, t.right - t.left - 2, t.bottom - t.top - 2), RGB(192, 192, 192));
    }
    PCSTR title = List[Sel]->Title ? List[Sel]->Title : "";
    LONG tw = FontMeasure(Apxw.FontUiBold, title);
    FontDrawFit(s, Apxw.FontUiBold, MAX(t.left + 6, (t.left + t.right) / 2 - tw / 2), t.top + 19, title, luna ? RGB(255, 255, 255) : RGB(0, 0, 0), t.right - t.left - 12);
}

static VOID PaintAero(PSURFACE s)
{
    RECT b = Bounds;
    GdiFillRect(s, b, ARGB(0, 0, 0, 0));
    if (Apxw.WallBlur) GdiGlass(s, Apxw.WallBlur, b, 8, ARGB(120, 30, 60, 100), 60);
    else GdiRoundRect(s, b, 8, RGB(60, 90, 130), RGB(30, 50, 80));
    PCSTR title = List[Sel]->Title ? List[Sel]->Title : "";
    FontDrawGlow(s, Apxw.FontUi, b.left + 20, b.top + 28, title, RGB(255, 255, 255), ARGB(160, 0, 0, 0));
    for (int i = 0; i < Count; i++) {
        RECT c = CellRect(i);
        if (i == Sel) {
            GdiRoundRect(s, InflateRectR(c, 2), 5, ARGB(90, 255, 255, 255), ARGB(50, 200, 230, 255));
            GdiRoundFrame(s, InflateRectR(c, 2), 5, ARGB(200, 255, 255, 255));
        }
        ThumbIn(s, InflateRectR(c, -8), i, 0);
        GdiDrawImageScaled(s, List[i]->Icon, MakeRect(c.right - 34, c.bottom - 34, 32, 32), 255);
    }
}

static VOID PaintModern(PSURFACE s)
{
    BOOLEAN fluent = ShStyle == STYLE_FLUENT;
    RECT b = Bounds;
    if (fluent) {
        if (Apxw.WallBlur) GdiGlass(s, Apxw.WallBlur, b, 12, ARGB(200, 32, 32, 36), 0);
        else GdiRoundRect(s, b, 12, RGB(40, 40, 44), RGB(32, 32, 36));
        GdiRoundFrame(s, b, 12, ARGB(90, 255, 255, 255));
    } else GdiFillRect(s, MakeRect(0, 0, Apxw.Width, Apxw.Height), ARGB(160, 0, 0, 0));
    for (int i = 0; i < Count; i++) {
        RECT c = CellRect(i);
        if (i == Sel) {
            if (fluent) { GdiRoundFrame(s, InflateRectR(c, 2), 8, ShColors.Accent); GdiRoundFrame(s, InflateRectR(c, 1), 7, ShColors.Accent); }
            else for (int k = 1; k <= 3; k++) GdiRoundFrame(s, InflateRectR(c, k), 0, RGB(255, 255, 255));
        }
        GdiDrawImageScaled(s, List[i]->Icon, MakeRect(c.left + 6, c.top + 6, 16, 16), 255);
        FontDrawFit(s, Apxw.FontUi, c.left + 28, c.top + 19, List[i]->Title ? List[i]->Title : "", RGB(255, 255, 255), c.right - c.left - 34);
        ThumbIn(s, MakeRect(c.left + 6, c.top + 28, c.right - c.left - 12, c.bottom - c.top - 34), i, fluent ? 6 : 0);
    }
}

VOID ShSwitcherPaint(PSURFACE s)
{
    if (!Active || !Count) return;
    if (!UsesThumbs()) PaintIcons(s);
    else if (ShStyle == STYLE_AERO) PaintAero(s);
    else PaintModern(s);
}

BOOLEAN ShSwitcherActive(VOID) { return Active; }
RECT ShSwitcherBounds(VOID)
{
    if (!Active) return MakeRect(0, 0, 0, 0);
    return ShStyle == STYLE_METRO ? MakeRect(0, 0, Apxw.Width, Apxw.Height) : InflateRectR(Bounds, 6);
}

/* ------------------------------------------------------------ keys */
static VOID FreeThumbs(VOID)
{
    for (int i = 0; i < MAX_SW; i++) if (Thumbs[i]) { GdiFreeSurface(Thumbs[i]); Thumbs[i] = NULL; }
}

static VOID Close(BOOLEAN Switch)
{
    RECT old = ShSwitcherBounds();
    Active = FALSE;
    ShInvalidate(old);
    if (Switch && Sel >= 0 && Sel < Count && List[Sel]->Open) {
        if (List[Sel]->Minimized) { List[Sel]->Minimized = FALSE; ShInvalidateWindow(List[Sel]); }
        ShBringToFront(List[Sel]);
    }
    FreeThumbs();
}

/* Alt+Tab: TRUE when it's taken */
BOOLEAN ShSwitcherStart(BOOLEAN Back)
{
    if (Active) {
        ShInvalidate(ShSwitcherBounds());
        Sel = (Sel + (Back ? Count - 1 : 1)) % Count;
        ShInvalidate(ShSwitcherBounds());
        return TRUE;
    }
    Count = ShEnumTaskWindows(List, MAX_SW);
    if (Count < 1) return FALSE;
    if (UsesThumbs()) {
        LONG tw = CellW() - (ShStyle == STYLE_AERO ? 16 : 12), th = CellH() - (ShStyle == STYLE_AERO ? 16 : 34);
        for (int i = 0; i < Count; i++) Thumbs[i] = ShWindowThumbnail(List[i], tw, th);
    }
    Sel = Count > 1 ? (Back ? Count - 1 : 1) : 0;
    Active = TRUE;
    Bounds = Layout();
    ShInvalidate(ShSwitcherBounds());
    return TRUE;
}

/* keys while it's showing: TRUE when used */
BOOLEAN ShSwitcherKey(USHORT Code, BOOLEAN E0, BOOLEAN Up, BOOLEAN Shift)
{
    if (!Active) return FALSE;
    if (Code == 0x38 && Up) { Close(TRUE); return TRUE; }        /* Alt let go: switch */
    if (Up) return TRUE;
    if (Code == 0x01) { Close(FALSE); return TRUE; }             /* Esc */
    if (Code == 0x0F) { ShSwitcherStart(Shift); return TRUE; }
    if (E0 && (Code == 0x4B || Code == 0x4D)) { ShSwitcherStart(Code == 0x4B); return TRUE; }
    if (Code == 0x1C) { Close(TRUE); return TRUE; }
    return TRUE;
}

BOOLEAN ShSwitcherClick(LONG X, LONG Y)
{
    if (!Active) return FALSE;
    for (int i = 0; i < Count; i++) {
        RECT c = CellRect(i);
        if (PtInRect(&c, X, Y)) { Sel = i; Close(TRUE); return TRUE; }
    }
    Close(FALSE);
    return TRUE;
}
