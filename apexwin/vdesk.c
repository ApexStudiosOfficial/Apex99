/*
 * vdesk.c - virtual desktops, Task View and hot corners (Milestone 36)
 *
 * Virtual desktops (Windows 10's, Linux's workspaces): up to 9 desktops, each with its own windows.
 *   Win+Ctrl+D          a new desktop          Win+Ctrl+Left/Right   the desktop before/after
 *   Win+Ctrl+F4         close this desktop (its windows move to the one before)
 *   Win+Ctrl+Shift+Left/Right   take the active window to the desktop before/after
 * Task View (Win+Tab, or a hot corner): this desktop's windows as thumbnails, and the desktops along
 * the top: click one to go there, drag a window onto one to move it, or right-click a window.
 * Hot corners (the Mac's): pushing the pointer into a corner runs what Multitasking says.
 */
#include "shell.h"

SHWINDOW TaskViewWindow, MultitaskWindow;

#define MAX_DESKS 9
#define MAP_MAX 256
ULONG ShDeskCount = 1, ShCurDesk;
BOOLEAN ShTaskbarAllDesks, ShAltTabAllDesks;
UCHAR ShHotCorners[4];                   /* top-left, top-right, bottom-left, bottom-right: HC_* */
static struct { PSHWINDOW W; UCHAR D; } Map[MAP_MAX];
static ULONG MapCount;

/* ------------------------------------------------------------ which desktop a window is on */
static int MapFind(PSHWINDOW w)
{
    for (ULONG i = 0; i < MapCount; i++) if (Map[i].W == w) return (int)i;
    return -1;
}

ULONG ShWindowDesk(PSHWINDOW w)
{
    while (w->Owner) w = w->Owner;                      /* dialogs go with their window */
    int i = MapFind(w);
    if (i >= 0) return Map[i].D;
    if (MapCount < MAP_MAX) { Map[MapCount].W = w; Map[MapCount].D = (UCHAR)ShCurDesk; MapCount++; }
    return ShCurDesk;
}

VOID ShSetWindowDesk(PSHWINDOW w, ULONG Desk)
{
    while (w->Owner) w = w->Owner;
    int i = MapFind(w);
    if (i < 0) {
        if (MapCount >= MAP_MAX) {                      /* reuse the place of a window that's closed */
            for (ULONG k = 0; k < MapCount; k++) if (!Map[k].W->Open) { i = (int)k; break; }
            if (i < 0) return;
        } else i = (int)MapCount++;
        Map[i].W = w;
    }
    Map[i].D = (UCHAR)MIN(Desk, MAX_DESKS - 1);
}

BOOLEAN ShOnCurrentDesk(PSHWINDOW w) { return ShDeskCount == 1 || ShWindowDesk(w) == ShCurDesk; }

/* ------------------------------------------------------------ switching */
VOID ShSwitchDesktop(ULONG Desk)
{
    if (Desk >= ShDeskCount || Desk == ShCurDesk) return;
    DbgPrint("Shell: desktop %u -> %u\n", ShCurDesk + 1, Desk + 1);
    ShCurDesk = Desk;
    ShDesktopChanged();
    CHAR t[32];
    _snprintf(t, sizeof(t), "Desktop %u", Desk + 1);
    ShShowOsd(t);
}

VOID ShNewDesktop(BOOLEAN Go)
{
    if (ShDeskCount >= MAX_DESKS) { ShDing(); return; }
    ShDeskCount++;
    if (Go) ShSwitchDesktop(ShDeskCount - 1);
    else ShDesktopChanged();
}

/* its windows go to the desktop before it (or after, for the first) */
VOID ShCloseDesktop(ULONG Desk)
{
    if (ShDeskCount <= 1 || Desk >= ShDeskCount) return;
    ULONG to = Desk ? Desk - 1 : 0;
    for (ULONG i = 0; i < MapCount; i++) {
        if (Map[i].D == Desk) Map[i].D = (UCHAR)to;
        else if (Map[i].D > Desk) Map[i].D--;
    }
    ShDeskCount--;
    if (ShCurDesk > Desk || ShCurDesk >= ShDeskCount) ShCurDesk = ShCurDesk ? ShCurDesk - 1 : 0;
    else if (ShCurDesk == Desk) ShCurDesk = to;
    ShDesktopChanged();
}

VOID ShMoveWindowToDesk(PSHWINDOW w, ULONG Desk, BOOLEAN Follow)
{
    if (!w || Desk >= ShDeskCount) return;
    ShSetWindowDesk(w, Desk);
    if (Follow) { ShCurDesk = Desk; ShShowOsd(Desk == 0 ? "Desktop 1" : NULL); }
    ShDesktopChanged();
    if (Follow) ShBringToFront(w);
}

/* the keys: Win+Ctrl+... (shell.c passes them on); TRUE = used */
BOOLEAN ShVdKey(USHORT Code, BOOLEAN E0, BOOLEAN Shift)
{
    if (Code == 0x20 && !E0) { ShNewDesktop(TRUE); return TRUE; }                 /* D */
    if (Code == 0x3E && !E0) { ShCloseDesktop(ShCurDesk); return TRUE; }          /* F4 */
    if (E0 && (Code == 0x4B || Code == 0x4D)) {
        ULONG to = Code == 0x4B ? (ShCurDesk ? ShCurDesk - 1 : 0) : MIN(ShCurDesk + 1, ShDeskCount - 1);
        if (to == ShCurDesk) { ShDing(); return TRUE; }
        if (Shift) { PSHWINDOW top = ShTopWindow(); if (top) { ShMoveWindowToDesk(top, to, TRUE); return TRUE; } }
        ShSwitchDesktop(to);
        return TRUE;
    }
    return FALSE;
}

/* ------------------------------------------------------------ Task View */
#define TV_MAX 24
static PSHWINDOW TvWin[TV_MAX];
static PSURFACE TvThumb[TV_MAX];
static RECT TvRect[TV_MAX];
static int TvCount;
static PSURFACE DeskPic;                /* the wallpaper, card-sized */
static int DragFrom = -1;
static LONG DragX, DragY;
static PSHWINDOW MenuWin;
enum { TV_THUMB = 100, TV_CLOSE = 200, TV_DESK = 300, TV_DESKX = 400, TV_NEW = 500, CMD_MOVETO = 600, CMD_MOVENEW = 620, CMD_CLOSEWIN };

#define CARD_W 176
#define CARD_H 99
static RECT DeskCard(int i)
{
    int n = (int)ShDeskCount + (ShDeskCount < MAX_DESKS ? 1 : 0);
    LONG total = n * CARD_W + (n - 1) * 20, x0 = (Apxw.Width - total) / 2;
    return MakeRect(x0 + i * (CARD_W + 20), 28, CARD_W, CARD_H);
}

static VOID FreeThumbs(VOID)
{
    for (int i = 0; i < TvCount; i++) if (TvThumb[i]) GdiFreeSurface(TvThumb[i]);
    TvCount = 0;
}

static VOID Build(VOID)
{
    FreeThumbs();
    PSHWINDOW all[TV_MAX + 8];
    int n = ShEnumTaskWindows(all, ARRAYSIZE(all));
    for (int i = 0; i < n && TvCount < TV_MAX; i++)
        if (all[i] != &TaskViewWindow && ShWindowDesk(all[i]) == ShCurDesk) TvWin[TvCount++] = all[i];
    if (!TvCount) return;
    /* a grid that fits under the desktops */
    LONG top = 28 + CARD_H + 50, availW = Apxw.Width - 80, availH = Apxw.Height - top - 60;
    int cols = 1;
    while (cols < TvCount && (LONG)((TvCount + cols - 1) / cols) * availW * 10 / cols > availH * 16) cols++;   /* no floating point in the kernel */
    cols = MIN(cols, 4);
    int rows = (TvCount + cols - 1) / cols;
    LONG cw = MIN(360, availW / cols - 28), ch = MIN(260, availH / rows - 44);
    for (int i = 0; i < TvCount; i++) {
        TvThumb[i] = ShWindowThumbnail(TvWin[i], cw, ch);
        LONG tw = TvThumb[i] ? TvThumb[i]->Width : cw, th = TvThumb[i] ? TvThumb[i]->Height : ch;
        int r = i / cols, c = i % cols, inRow = MIN(cols, TvCount - r * cols);
        LONG rowW = inRow * (cw + 28), x0 = (Apxw.Width - rowW) / 2;
        LONG x = x0 + c * (cw + 28) + 14 + (cw - tw) / 2, y = top + r * (ch + 44) + 30 + (ch - th) / 2;
        TvRect[i] = MakeRect(x, y, tw, th);
    }
}

static VOID DrawMiniDesk(PSURFACE s, RECT r, ULONG Desk)
{
    if (DeskPic) GdiBlit(s, r.left, r.top, DeskPic);
    else GdiFillRect(s, r, RGB(30, 80, 150));
    /* its windows, as little boxes */
    PSHWINDOW all[48];
    int n = ShEnumTaskWindows(all, ARRAYSIZE(all));
    for (int i = n - 1; i >= 0; i--) {
        if (all[i] == &TaskViewWindow || ShWindowDesk(all[i]) != Desk || all[i]->Minimized) continue;
        RECT wr = all[i]->Rect;
        RECT m = MakeRect(r.left + wr.left * CARD_W / Apxw.Width, r.top + wr.top * CARD_H / Apxw.Height,
                          MAX(4, (wr.right - wr.left) * CARD_W / Apxw.Width), MAX(3, (wr.bottom - wr.top) * CARD_H / Apxw.Height));
        RECT clip;
        if (!IntersectRect(&clip, &m, &r)) continue;
        GdiFillRect(s, clip, ARGB(230, 245, 247, 250));
        GdiFillRect(s, MakeRect(clip.left, clip.top, clip.right - clip.left, MIN(3, clip.bottom - clip.top)), ARGB(255, 60, 120, 210));
    }
}

static VOID TvPaint(PSHWINDOW w, PSURFACE s, RECT c)
{
    GdiCopySurface(s, Apxw.Wallpaper, c);
    GdiFillRect(s, c, ARGB(165, 8, 12, 20));
    /* the desktops */
    for (ULONG d = 0; d < ShDeskCount; d++) {
        RECT r = DeskCard((int)d);
        BOOLEAN hot = w->Hot == (int)(TV_DESK + d) || w->Hot == (int)(TV_DESKX + d) || (DragFrom >= 0 && PtInRect(&r, DragX, DragY));
        if (d == ShCurDesk || hot) GdiRoundFrame(s, InflateRectR(r, 3), 4, d == ShCurDesk ? RGB(255, 255, 255) : RGB(140, 180, 230));
        DrawMiniDesk(s, r, d);
        CHAR t[24];
        _snprintf(t, sizeof(t), "Desktop %u", d + 1);
        LONG tw = FontMeasure(Apxw.FontUi, t);
        FontDraw(s, Apxw.FontUi, r.left + (CARD_W - tw) / 2, r.bottom + 20, t, RGB(255, 255, 255));
        if (hot && ShDeskCount > 1) {
            RECT x = MakeRect(r.right - 24, r.top + 4, 20, 20);
            GdiRoundRect(s, x, 3, w->Hot == (int)(TV_DESKX + d) ? RGB(200, 50, 40) : ARGB(200, 40, 40, 48), ARGB(200, 40, 40, 48));
            for (int k = -4; k <= 4; k++) {
                GdiFillRect(s, MakeRect(x.left + 9 + k, x.top + 10 + k, 2, 1), RGB(255, 255, 255));
                GdiFillRect(s, MakeRect(x.left + 9 + k, x.top + 10 - k, 2, 1), RGB(255, 255, 255));
            }
        }
    }
    if (ShDeskCount < MAX_DESKS) {
        RECT r = DeskCard((int)ShDeskCount);
        BOOLEAN hot = w->Hot == TV_NEW || (DragFrom >= 0 && PtInRect(&r, DragX, DragY));
        GdiRoundRect(s, r, 4, hot ? ARGB(110, 255, 255, 255) : ARGB(60, 255, 255, 255), hot ? ARGB(110, 255, 255, 255) : ARGB(60, 255, 255, 255));
        GdiFillRect(s, MakeRect(r.left + CARD_W / 2 - 12, r.top + CARD_H / 2 - 1, 24, 3), RGB(255, 255, 255));
        GdiFillRect(s, MakeRect(r.left + CARD_W / 2 - 1, r.top + CARD_H / 2 - 12, 3, 24), RGB(255, 255, 255));
        LONG tw = FontMeasure(Apxw.FontUi, "New desktop");
        FontDraw(s, Apxw.FontUi, r.left + (CARD_W - tw) / 2, r.bottom + 20, "New desktop", RGB(255, 255, 255));
    }
    /* this desktop's windows */
    if (!TvCount) {
        PCSTR t = "No windows are open on this desktop";
        LONG tw = FontMeasure(Apxw.FontUi, t);
        FontDraw(s, Apxw.FontUi, (Apxw.Width - tw) / 2, Apxw.Height / 2 + 40, t, RGB(220, 224, 232));
    }
    for (int i = 0; i < TvCount; i++) {
        if (i == DragFrom) continue;
        RECT r = TvRect[i];
        BOOLEAN hot = w->Hot == TV_THUMB + i || w->Hot == TV_CLOSE + i;
        if (hot) GdiRoundRect(s, InflateRectR(r, 8), 6, ARGB(70, 255, 255, 255), ARGB(70, 255, 255, 255));
        if (TvThumb[i]) GdiBlit(s, r.left, r.top, TvThumb[i]); else GdiFillRect(s, r, RGB(240, 240, 240));
        if (TvWin[i]->Icon) GdiDrawImageScaled(s, TvWin[i]->Icon, MakeRect(r.left, r.top - 22, 16, 16), 255);
        FontDrawFit(s, Apxw.FontUi, r.left + 22, r.top - 10, TvWin[i]->Title ? TvWin[i]->Title : "", RGB(255, 255, 255), r.right - r.left - 50);
        if (hot) {
            RECT x = MakeRect(r.right - 22, r.top - 26, 22, 22);
            GdiRoundRect(s, x, 3, w->Hot == TV_CLOSE + i ? RGB(200, 50, 40) : ARGB(160, 60, 60, 70), ARGB(160, 60, 60, 70));
            for (int k = -4; k <= 4; k++) {
                GdiFillRect(s, MakeRect(x.left + 10 + k, x.top + 11 + k, 2, 1), RGB(255, 255, 255));
                GdiFillRect(s, MakeRect(x.left + 10 + k, x.top + 11 - k, 2, 1), RGB(255, 255, 255));
            }
        }
    }
    if (DragFrom >= 0 && TvThumb[DragFrom]) {
        PSURFACE t = TvThumb[DragFrom];
        LONG tw = t->Width / 2, th = t->Height / 2;
        RECT r = MakeRect(DragX - tw / 2, DragY - th / 2, tw, th);
        GdiStretchSurface(s, r, t, MakeRect(0, 0, t->Width, t->Height), 0);
        GdiRoundFrame(s, r, 0, RGB(255, 255, 255));
    }
    PCSTR hint = "Win+Ctrl+D: new desktop     Win+Ctrl+Left/Right: switch     Drag a window onto a desktop to move it";
    LONG hw = FontMeasure(Apxw.FontSmall, hint);
    FontDraw(s, Apxw.FontSmall, (Apxw.Width - hw) / 2, Apxw.Height - 16, hint, RGB(170, 176, 190));
}

static int TvHit(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w); UNREFERENCED_PARAMETER(c);
    for (ULONG d = 0; d < ShDeskCount; d++) {
        RECT r = DeskCard((int)d), xr = MakeRect(r.right - 24, r.top + 4, 20, 20);
        if (ShDeskCount > 1 && PtInRect(&xr, x, y)) return (int)(TV_DESKX + d);
        if (PtInRect(&r, x, y)) return (int)(TV_DESK + d);
    }
    if (ShDeskCount < MAX_DESKS) { RECT r = DeskCard((int)ShDeskCount); if (PtInRect(&r, x, y)) return TV_NEW; }
    for (int i = 0; i < TvCount; i++) {
        RECT r = TvRect[i], xr = MakeRect(r.right - 22, r.top - 26, 22, 22);
        if (PtInRect(&xr, x, y)) return TV_CLOSE + i;
        r.top -= 28;
        if (PtInRect(&r, x, y)) return TV_THUMB + i;
    }
    return 0;
}

static VOID TvClose(VOID)
{
    ShCloseWindow(&TaskViewWindow);
    FreeThumbs();
    DragFrom = -1;
}

static VOID TvClick(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl);
    if (id >= TV_THUMB && id < TV_THUMB + TV_MAX) {
        PSHWINDOW t = TvWin[id - TV_THUMB];
        TvClose();
        ShOpenWindow(t);
        return;
    }
    if (id >= TV_CLOSE && id < TV_CLOSE + TV_MAX) { ShRequestClose(TvWin[id - TV_CLOSE]); ShBringToFront(w); Build(); }
    else if (id >= TV_DESKX && id < TV_DESKX + MAX_DESKS) { ShCloseDesktop((ULONG)(id - TV_DESKX)); Build(); }
    else if (id >= TV_DESK && id < TV_DESK + MAX_DESKS) {
        ULONG d = (ULONG)(id - TV_DESK);
        TvClose();
        if (d != ShCurDesk) ShSwitchDesktop(d);
        return;
    } else if (id == TV_NEW) ShNewDesktop(FALSE);
    ShInvalidateWindow(w);
}

static VOID TvDrag(PSHWINDOW w, int id, LONG x, LONG y, DRAG_PHASE Phase)
{
    if (id < TV_THUMB || id >= TV_THUMB + TV_MAX) return;
    if (Phase == DRAG_BEGIN) { DragFrom = id - TV_THUMB; }
    DragX = x; DragY = y;
    if (Phase == DRAG_END && DragFrom >= 0) {
        PSHWINDOW moved = TvWin[DragFrom];
        int at = TvHit(w, x, y, ShClientRect(w));
        DragFrom = -1;
        if (at >= TV_DESK && at < TV_DESK + MAX_DESKS && (ULONG)(at - TV_DESK) != ShCurDesk) { ShMoveWindowToDesk(moved, (ULONG)(at - TV_DESK), FALSE); Build(); }
        else if (at >= TV_DESKX && at < TV_DESKX + MAX_DESKS && (ULONG)(at - TV_DESKX) != ShCurDesk) { ShMoveWindowToDesk(moved, (ULONG)(at - TV_DESKX), FALSE); Build(); }
        else if (at == TV_NEW && ShDeskCount < MAX_DESKS) { ShNewDesktop(FALSE); ShMoveWindowToDesk(moved, ShDeskCount - 1, FALSE); Build(); }
        else if (at == TV_THUMB + (int)(moved == TvWin[0] ? 0 : -1)) { }
        ShBringToFront(w);
    }
    ShInvalidateWindow(w);
}

static VOID TvContext(PSHWINDOW w, int id, LONG x, LONG y)
{
    if (id < TV_THUMB || id >= TV_THUMB + TV_MAX) return;
    MenuWin = TvWin[id - TV_THUMB];
    static SH_MENU_ITEM sub[MAX_DESKS + 1], m[3];
    static CHAR names[MAX_DESKS][16];
    ULONG n = 0;
    for (ULONG d = 0; d < ShDeskCount; d++) {
        if (d == ShCurDesk) continue;
        _snprintf(names[d], sizeof(names[d]), "Desktop %u", d + 1);
        sub[n++] = (SH_MENU_ITEM){ names[d], (int)(CMD_MOVETO + d) };
    }
    sub[n++] = (SH_MENU_ITEM){ "New desktop", CMD_MOVENEW, ShDeskCount >= MAX_DESKS };
    m[0] = (SH_MENU_ITEM){ "Move to", 0, FALSE, FALSE, sub, n };
    m[1] = (SH_MENU_ITEM){ NULL, 0 };
    m[2] = (SH_MENU_ITEM){ "Close", CMD_CLOSEWIN };
    ShShowPopupMenu(w, m, 3, x, y);
}

static VOID TvMenu(PSHWINDOW w, int Cmd)
{
    if (!MenuWin) return;
    if (Cmd >= CMD_MOVETO && Cmd < CMD_MOVETO + MAX_DESKS) ShMoveWindowToDesk(MenuWin, (ULONG)(Cmd - CMD_MOVETO), FALSE);
    else if (Cmd == CMD_MOVENEW) { ShNewDesktop(FALSE); ShMoveWindowToDesk(MenuWin, ShDeskCount - 1, FALSE); }
    else if (Cmd == CMD_CLOSEWIN) ShRequestClose(MenuWin);
    MenuWin = NULL;
    ShBringToFront(w);
    Build();
    ShInvalidateWindow(w);
}

static VOID TvKey(PSHWINDOW w, PKEY_EVENT k)
{
    UNREFERENCED_PARAMETER(w);
    if ((k->Code == 0x01 && !k->E0) || (k->Code == 0x0F && !k->E0)) { TvClose(); return; }
    if (k->Code == 0x1C && TvCount) { PSHWINDOW t = TvWin[0]; TvClose(); ShOpenWindow(t); }
}

static VOID TvTick(PSHWINDOW w)
{
    if (w->Open && !ShIsActive(w) && !ShPopupMenuOpen() && DragFrom < 0) TvClose();
}

VOID ShShowTaskView(VOID)
{
    if (TaskViewWindow.Open) { TvClose(); return; }
    if (!DeskPic || DeskPic->Width != CARD_W) {
        if (DeskPic) GdiFreeSurface(DeskPic);
        DeskPic = GdiCreateSurface(CARD_W, CARD_H);
    }
    TaskViewWindow.Rect = MakeRect(0, 0, Apxw.Width, Apxw.Height);
    ShSetWindowDesk(&TaskViewWindow, ShCurDesk);
    Build();
    if (DeskPic && Apxw.Wallpaper)
        GdiStretchSurface(DeskPic, MakeRect(0, 0, CARD_W, CARD_H), Apxw.Wallpaper, MakeRect(0, 0, Apxw.Wallpaper->Width, Apxw.Wallpaper->Height), 0);
    ShOpenWindow(&TaskViewWindow);
}

/* ------------------------------------------------------------ hot corners */
PCSTR const ShHotCornerNames[HC_COUNT] = { "Nothing", "Task View", "Show the desktop", "Start menu", "Action Center", "Start the screen saver",
                                           "Lock the computer" };

VOID ShHotCornerTick(BOOLEAN Busy)
{
    static int armedCorner = -1;
    static ULONGLONG since;
    LONG x = ShMouseX, y = ShMouseY, W = Apxw.Width, H = Apxw.Height;
    int corner = -1;
    if (x <= 1 && y <= 1) corner = 0;
    else if (x >= W - 2 && y <= 1) corner = 1;
    else if (x <= 1 && y >= H - 2) corner = 2;
    else if (x >= W - 2 && y >= H - 2) corner = 3;
    if (corner < 0) {
        if (armedCorner == -2 && (x > 24 || y > 24) && (x < W - 24 || y > 24) && (x > 24 || y < H - 24) && (x < W - 24 || y < H - 24))
            armedCorner = -1;                                   /* out of every corner: ready again */
        else if (armedCorner >= 0) armedCorner = -1;
        return;
    }
    if (Busy || armedCorner == -2 || !ShHotCorners[corner]) return;
    ULONGLONG now = KeQueryTickCount();
    if (armedCorner != corner) { armedCorner = corner; since = now; return; }
    if (now - since < 120) return;                               /* a moment in the corner, not passing through */
    armedCorner = -2;
    DbgPrint("Shell: hot corner %u: %s\n", corner, ShHotCornerNames[ShHotCorners[corner]]);
    ShRunHotCorner(ShHotCorners[corner]);
}

/* settings.ini */
BOOLEAN ShVdSetting(PCSTR Key, PCSTR Value)
{
    if (!_stricmp(Key, "HotCorners")) {
        for (int i = 0; i < 4 && *Value; i++) {
            ULONG v = 0;
            while (*Value >= '0' && *Value <= '9') v = v * 10 + (ULONG)(*Value++ - '0');
            if (*Value == ',') Value++;
            ShHotCorners[i] = (UCHAR)(v < HC_COUNT ? v : 0);
        }
        return TRUE;
    }
    if (!_stricmp(Key, "TaskbarAllDesktops")) { ShTaskbarAllDesks = *Value != '0'; return TRUE; }
    if (!_stricmp(Key, "AltTabAllDesktops")) { ShAltTabAllDesks = *Value != '0'; return TRUE; }
    return FALSE;
}

ULONG ShVdWriteSettings(PCHAR Out, ULONG Size)
{
    return (ULONG)_snprintf(Out, Size, "[Multitasking]\r\nHotCorners=%u,%u,%u,%u\r\nTaskbarAllDesktops=%u\r\nAltTabAllDesktops=%u\r\n",
                            ShHotCorners[0], ShHotCorners[1], ShHotCorners[2], ShHotCorners[3], ShTaskbarAllDesks ? 1 : 0, ShAltTabAllDesks ? 1 : 0);
}

/* ------------------------------------------------------------ the Multitasking page */
enum { MT_CORNER = EL_FIRST, MT_TBALL = MT_CORNER + 4, MT_ATALL, MT_CLOSE, CMD_CORNER = 700 };
static int MenuCorner;
static PCSTR const CornerLabels[4] = { "Top-left corner:", "Top-right corner:", "Bottom-left corner:", "Bottom-right corner:" };

static RECT McCombo(RECT c, int i) { return MakeRect(c.left + 190, c.top + 70 + i * 34, c.right - c.left - 214, 26); }
static RECT McCheck(RECT c, int id) { return MakeRect(c.left + 24, c.top + (id == MT_TBALL ? 284 : 312), c.right - c.left - 48, 18); }
static RECT McClose(RECT c) { return MakeRect(c.right - 96, c.bottom - 38, 84, 26); }

static VOID McPaint(PSHWINDOW w, PSURFACE s, RECT c)
{
    GdiFillRect(s, c, RGB(240, 240, 240));
    RECT p = { c.left + 10, c.top + 8, c.right - 10, c.bottom - 50 };
    GdiFillRect(s, p, RGB(255, 255, 255));
    GdiRoundFrame(s, p, 1, RGB(180, 184, 192));
    FontDraw(s, Apxw.FontUiBold, c.left + 24, c.top + 34, "Hot corners", ShColors.Heading);
    FontDrawFit(s, Apxw.FontSmall, c.left + 24, c.top + 54, "Push the pointer into a corner of the screen to do this:", RGB(96, 104, 116), c.right - c.left - 48);
    for (int i = 0; i < 4; i++) {
        FontDraw(s, Apxw.FontUi, c.left + 28, c.top + 88 + i * 34, CornerLabels[i], RGB(20, 20, 20));
        ShDrawCombo(s, McCombo(c, i), ShHotCornerNames[ShHotCorners[i] % HC_COUNT], w->Hot == MT_CORNER + i, TRUE);
    }
    FontDraw(s, Apxw.FontUiBold, c.left + 24, c.top + 240, "Virtual desktops", ShColors.Heading);
    CHAR t[96];
    _snprintf(t, sizeof(t), "You have %u desktop%s. Win+Tab shows them all; Win+Ctrl+D adds one.", ShDeskCount, ShDeskCount == 1 ? "" : "s");
    FontDrawFit(s, Apxw.FontSmall, c.left + 24, c.top + 260, t, RGB(96, 104, 116), c.right - c.left - 48);
    static const PCSTR labels[] = { "Show windows from every desktop on the taskbar", "Alt+Tab shows windows from every desktop" };
    for (int id = MT_TBALL; id <= MT_ATALL; id++) {
        RECT r = McCheck(c, id);
        ShDrawCheckbox(s, r.left, r.top + 1, id == MT_TBALL ? ShTaskbarAllDesks : ShAltTabAllDesks, w->Hot == id);
        FontDrawFit(s, Apxw.FontUi, r.left + 22, r.top + 13, labels[id - MT_TBALL], RGB(20, 20, 20), r.right - r.left - 24);
    }
    ShDrawButton(s, McClose(c), "Close", w->Hot == MT_CLOSE, w->Pressed == MT_CLOSE);
}

static int McHit(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    for (int i = 0; i < 4; i++) { RECT r = McCombo(c, i); if (PtInRect(&r, x, y)) return MT_CORNER + i; }
    for (int id = MT_TBALL; id <= MT_ATALL; id++) { RECT r = McCheck(c, id); r.right = r.left + 340; if (PtInRect(&r, x, y)) return id; }
    RECT r = McClose(c);
    return PtInRect(&r, x, y) ? MT_CLOSE : 0;
}

static VOID McClick(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl);
    RECT c = ShClientRect(w);
    if (id >= MT_CORNER && id < MT_CORNER + 4) {
        static SH_MENU_ITEM m[HC_COUNT];
        MenuCorner = id - MT_CORNER;
        for (int k = 0; k < HC_COUNT; k++) m[k] = (SH_MENU_ITEM){ ShHotCornerNames[k], CMD_CORNER + k, FALSE, ShHotCorners[MenuCorner] == k, .Radio = TRUE };
        RECT r = McCombo(c, MenuCorner);
        ShShowPopupMenu(w, m, HC_COUNT, r.left, r.bottom + 1);
        return;
    }
    if (id == MT_TBALL) { ShTaskbarAllDesks = !ShTaskbarAllDesks; ShSaveSettings(); ShDesktopChanged(); }
    else if (id == MT_ATALL) { ShAltTabAllDesks = !ShAltTabAllDesks; ShSaveSettings(); }
    else if (id == MT_CLOSE) { ShCloseWindow(w); return; }
    ShInvalidateWindow(w);
}

static VOID McMenu(PSHWINDOW w, int Cmd)
{
    if (Cmd >= CMD_CORNER && Cmd < CMD_CORNER + HC_COUNT) { ShHotCorners[MenuCorner] = (UCHAR)(Cmd - CMD_CORNER); ShSaveSettings(); }
    ShInvalidateWindow(w);
}

static VOID McKey(PSHWINDOW w, PKEY_EVENT k) { if ((k->Code == 0x01 || k->Code == 0x1C) && !k->E0) ShCloseWindow(w); }

VOID VdeskInitialize(VOID)
{
    SHWINDOW *w = &TaskViewWindow;
    w->Title = "Task View";
    w->Dialog = TRUE;
    w->Frameless = TRUE;
    w->FixedSize = TRUE;
    w->NoDarkFilter = TRUE;
    w->Paint = TvPaint;
    w->HitTest = TvHit;
    w->Click = TvClick;
    w->Drag = TvDrag;
    w->ContextMenu = TvContext;
    w->MenuCommand = TvMenu;
    w->Key = TvKey;
    w->Tick = TvTick;

    w = &MultitaskWindow;
    w->Title = "Multitasking";
    w->Icon = ShIcons.Taskbar16;
    w->Rect = MakeRect(330, 110, 460 + 2 * FRAME, 390 + TITLE_H + FRAME);
    w->FixedSize = TRUE;
    w->Paint = McPaint;
    w->HitTest = McHit;
    w->Click = McClick;
    w->MenuCommand = McMenu;
    w->Key = McKey;
}

/* ------------------------------------------------------------ the on-screen note (Milestone 36)
   "Desktop 2", "Magnifier 200%", "Brightness 60%": in the middle of the screen for a moment */
static CHAR OsdText[32];
static ULONGLONG OsdUntil;

static RECT OsdRect(VOID)
{
    LONG w = MAX(180, FontMeasure(Apxw.FontDisplay, OsdText) + 60);
    return MakeRect((Apxw.Width - w) / 2, (Apxw.Height - 64) / 2, w, 64);
}

VOID ShShowOsd(PCSTR Text)
{
    if (OsdUntil) ShInvalidate(OsdRect());
    if (!Text) { OsdUntil = 0; return; }
    strncpy(OsdText, Text, sizeof(OsdText) - 1);
    OsdUntil = KeQueryTickCount() + 900;
    ShInvalidate(OsdRect());
}

VOID ShOsdPaint(PSURFACE s)
{
    if (!OsdUntil) return;
    RECT r = OsdRect();
    GdiRoundRect(s, r, 8, ARGB(215, 28, 30, 36), ARGB(215, 28, 30, 36));
    LONG tw = FontMeasure(Apxw.FontDisplay, OsdText);
    FontDraw(s, Apxw.FontDisplay, r.left + (r.right - r.left - tw) / 2, r.top + 42, OsdText, RGB(255, 255, 255));
}

/* each pass of the desktop loop: the note goes, the hot corners are watched */
VOID ShVdTick(BOOLEAN Busy)
{
    if (OsdUntil && KeQueryTickCount() >= OsdUntil) { ShInvalidate(OsdRect()); OsdUntil = 0; }
    ShHotCornerTick(Busy);
}
