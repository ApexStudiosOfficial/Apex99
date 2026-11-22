/*
 * comctl2.c - comctl32's bigger controls: the list view, the tree view, the tab control, the
 * header, the toolbar, the rebar and property sheets.
 */
#include "comctl.h"
typedef PVOID HPROPSHEETPAGE_T;
LONG WINAPI user32_GetWindowLongW(HWND h, int i);
BOOL WINAPI user32_SetWindowTextW(HWND h, LPCWSTR s);
int WINAPI user32_LoadStringW(HINSTANCE i, UINT id, LPWSTR b, int n);
BOOL WINAPI user32_EndDialog(HWND h, INT_PTR r);
COLORREF WINAPI gdi32_SetPixel(HDC dc, int x, int y, COLORREF c);
HFONT WINAPI gdi32_CreateFontIndirectW(const LOGFONTW *lf);

static VOID Redraw(PW32_WND w) { W32InvalidateRect(w, NULL, FALSE); }
static HBRUSH ParentBg(PW32_WND w, HDC dc)
{
    return (HBRUSH)(w->Parent ? W32SendMessage(w->Parent, WM_CTLCOLORSTATIC, (WPARAM)dc, (LPARAM)w->Handle, TRUE) : 0);
}
static VOID Checkbox(HDC dc, RECT r, BOOLEAN On)
{
    CcFill(dc, r, W32RGB(0xFF, 0xFF, 0xFF));
    CcFrame(dc, r, W32RGB(0x33, 0x33, 0x33));
    if (!On) return;
    HPEN pen = gdi32_CreatePen(PS_SOLID, 2, W32RGB(0x20, 0x20, 0x20));
    HGDIOBJ o = gdi32_SelectObject(dc, pen);
    gdi32_MoveToEx(dc, r.left + 3, r.top + 6, NULL);
    gdi32_LineTo(dc, r.left + 5, r.top + 9);
    gdi32_LineTo(dc, r.left + 10, r.top + 3);
    gdi32_SelectObject(dc, o);
    gdi32_DeleteObject(pen);
}

/* ============================================================ list view */
#define LVS_ICON 0
#define LVS_REPORT 1
#define LVS_SMALLICON 2
#define LVS_LIST 3
#define LVS_TYPEMASK 3
#define LVS_SINGLESEL 4
#define LVS_SHOWSELALWAYS 8
#define LVS_SORTASCENDING 0x10
#define LVS_SORTDESCENDING 0x20
#define LVS_OWNERDRAWFIXED 0x400
#define LVS_OWNERDATA 0x1000
#define LVS_NOCOLUMNHEADER 0x4000
#define LVS_EX_GRIDLINES 1
#define LVS_EX_CHECKBOXES 4
#define LVS_EX_FULLROWSELECT 0x20
#define LVIF_TEXT 1
#define LVIF_IMAGE 2
#define LVIF_PARAM 4
#define LVIF_STATE 8
#define LVIF_INDENT 0x10
#define LVIF_DI_SETITEM 0x1000
#define LVIS_FOCUSED 1
#define LVIS_SELECTED 2
#define LVIS_CUT 4
#define LVIS_DROPHILITED 8
#define LVIS_STATEIMAGEMASK 0xF000
#define LVCF_FMT 1
#define LVCF_WIDTH 2
#define LVCF_TEXT 4
#define LVCF_SUBITEM 8
#define LVCF_IMAGE 0x10
#define LVCF_ORDER 0x20
#define LVN_ITEMCHANGING (-100)
#define LVN_ITEMCHANGED (-101)
#define LVN_INSERTITEM (-102)
#define LVN_DELETEITEM (-103)
#define LVN_DELETEALLITEMS (-104)
#define LVN_COLUMNCLICK (-108)
#define LVN_BEGINDRAG (-109)
#define LVN_ITEMACTIVATE (-114)
#define LVN_GETDISPINFOA (-150)
#define LVN_GETDISPINFOW (-177)
#define LVN_KEYDOWN (-155)
#define LVN_ODCACHEHINT (-113)

typedef struct { UINT mask; int iItem, iSubItem; UINT state, stateMask; PVOID pszText; int cchTextMax; int iImage; LPARAM lParam; int iIndent; } LVITEMX;
typedef struct { UINT mask; int fmt, cx; PVOID pszText; int cchTextMax, iSubItem, iImage, iOrder; } LVCOLUMNX;
typedef struct { NMHDR hdr; int iItem, iSubItem; UINT uNewState, uOldState, uChanged; POINT ptAction; LPARAM lParam; UINT uKeyFlags; } NMLISTVIEW;
typedef struct { NMHDR hdr; LVITEMX item; } NMLVDISPINFO;
typedef struct { NMHDR hdr; WORD wVKey; UINT flags; } NMKEY;
typedef struct { POINT pt; UINT flags; int iItem, iSubItem, iGroup; } LVHITTESTINFO;
typedef struct { UINT flags; PVOID psz; LPARAM lParam; POINT pt; UINT vkDirection; } LVFINDINFO;

typedef struct { PWCHAR Text; int Image; LPARAM Param; UINT State; int Indent; PWCHAR *Sub; int SubCount; } LVROW;
typedef struct { PWCHAR Text; int Width, Fmt, Sub, Image; } LVCOL;
typedef struct {
    LVROW *Rows;
    int Count, Cap;                  /* Count: also the virtual count with LVS_OWNERDATA */
    LVCOL Cols[32];
    int ColCount;
    int Top, Focus, Anchor, Mark;
    LONG ScrollX;
    LONG RowH, HeadH;
    HIMAGELIST Iml[3];
    DWORD ExStyle;
    COLORREF Bk, TextColor, TextBk;
    BOOLEAN HasFocus, Ansi, Tracking, NoRedraw;
    int PressedCol;
    UINT ViewOverride;               /* LVM_SETVIEW (+1) */
    int IconCols;
} LISTVIEW;

static UINT LvView(PW32_WND w, LISTVIEW *l) { return l->ViewOverride ? l->ViewOverride - 1 : (w->Style & LVS_TYPEMASK); }
static BOOLEAN LvReport(PW32_WND w, LISTVIEW *l) { return LvView(w, l) == LVS_REPORT; }
static BOOLEAN LvIcons(PW32_WND w, LISTVIEW *l) { return LvView(w, l) == LVS_ICON; }
static LONG LvHead(PW32_WND w, LISTVIEW *l) { return LvReport(w, l) && !(w->Style & LVS_NOCOLUMNHEADER) ? l->HeadH : 0; }
static LONG LvItemH(PW32_WND w, LISTVIEW *l) { return LvIcons(w, l) ? 74 : l->RowH; }
static LONG LvIconW(VOID) { return 80; }
static int LvPerRow(PW32_WND w, LISTVIEW *l)
{
    if (!LvIcons(w, l)) return 1;
    RECT r = CcClient(w);
    return MAX(1, (int)((r.right - r.left) / LvIconW()));
}
static int LvVisibleRows(PW32_WND w, LISTVIEW *l)
{
    RECT r = CcClient(w);
    return MAX(1, (int)((r.bottom - LvHead(w, l)) / LvItemH(w, l)));
}
static int LvRowsTotal(PW32_WND w, LISTVIEW *l) { int p = LvPerRow(w, l); return (l->Count + p - 1) / p; }
static LONG LvTotalWidth(LISTVIEW *l) { LONG t = 0; for (int i = 0; i < l->ColCount; i++) t += l->Cols[i].Width; return t; }

static RECT LvItemRect(PW32_WND w, LISTVIEW *l, int i)
{
    RECT c = CcClient(w);
    LONG ih = LvItemH(w, l);
    if (LvIcons(w, l)) {
        int per = LvPerRow(w, l), row = i / per, col = i % per;
        LONG y = LvHead(w, l) + (row - l->Top) * ih;
        return (RECT){ col * LvIconW(), y, (col + 1) * LvIconW(), y + ih };
    }
    LONG y = LvHead(w, l) + (i - l->Top) * ih;
    LONG right = LvReport(w, l) ? MAX(c.right, LvTotalWidth(l) - l->ScrollX) : c.right;
    return (RECT){ -l->ScrollX, y, right, y + ih };
}

/* the text of an item or sub-item, asking the owner for callbacks and owner data */
static LPCWSTR LvText(PW32_WND w, LISTVIEW *l, int i, int Sub, PWCHAR Buf, int Max, int *Image)
{
    LVROW *r = (w->Style & LVS_OWNERDATA) ? NULL : &l->Rows[i];
    PWCHAR t = NULL;
    if (r) {
        if (Image) *Image = r->Image;
        t = !Sub ? r->Text : Sub < r->SubCount ? r->Sub[Sub] : NULL;
        if (t != (PWCHAR)-1 && !(Image && *Image == I_IMAGECALLBACK && !Sub)) return t ? t : L"";
    }
    /* LVN_GETDISPINFO */
    NMLVDISPINFO di;
    memset(&di, 0, sizeof(di));
    di.item.mask = LVIF_TEXT | (Image && !Sub ? LVIF_IMAGE : 0);
    di.item.iItem = i;
    di.item.iSubItem = Sub;
    CHAR a[260];
    Buf[0] = 0;
    a[0] = 0;
    di.item.pszText = l->Ansi ? (PVOID)a : (PVOID)Buf;
    di.item.cchTextMax = l->Ansi ? (int)sizeof(a) : Max;
    di.item.lParam = r ? r->Param : 0;
    CcNotify(w, l->Ansi ? LVN_GETDISPINFOA : LVN_GETDISPINFOW, &di.hdr);
    if (Image && !Sub && (!r || r->Image == I_IMAGECALLBACK)) *Image = di.item.iImage;
    if (r && t != (PWCHAR)-1) return t ? t : L"";
    if (!di.item.pszText) return L"";
    if (l->Ansi) W32AtoW(Buf, Max, (LPCSTR)di.item.pszText, -1);
    else if (di.item.pszText != Buf) { wcsncpy(Buf, di.item.pszText, Max - 1); Buf[Max - 1] = 0; }
    return Buf;
}
static UINT LvState(PW32_WND w, LISTVIEW *l, int i)
{
    if (!(w->Style & LVS_OWNERDATA)) return l->Rows[i].State;
    /* owner data: the control keeps selection and focus itself (in a small array when possible) */
    return (l->Rows && i < l->Cap) ? l->Rows[i].State : 0;
}

static VOID LvScrollInfo(PW32_WND w, LISTVIEW *l)
{
    SCROLLINFO si = { sizeof(si), SIF_RANGE | SIF_PAGE | SIF_POS, 0, MAX(0, LvRowsTotal(w, l) - 1), (UINT)LvVisibleRows(w, l), l->Top, 0 };
    user32_SetScrollInfo(w->Handle, 1, &si, TRUE);
    if (LvReport(w, l)) {
        RECT c = CcClient(w);
        SCROLLINFO h = { sizeof(h), SIF_RANGE | SIF_PAGE | SIF_POS, 0, MAX(0, LvTotalWidth(l) - 1), (UINT)c.right, l->ScrollX, 0 };
        user32_SetScrollInfo(w->Handle, 0, &h, TRUE);
    }
}
static VOID LvSetTop(PW32_WND w, LISTVIEW *l, int Top)
{
    Top = MAX(0, MIN(Top, LvRowsTotal(w, l) - LvVisibleRows(w, l)));
    if (Top == l->Top) return;
    l->Top = Top;
    LvScrollInfo(w, l);
    Redraw(w);
}
static VOID LvEnsureVisible(PW32_WND w, LISTVIEW *l, int i)
{
    int row = i / LvPerRow(w, l), vis = LvVisibleRows(w, l);
    if (row < l->Top) LvSetTop(w, l, row);
    else if (row >= l->Top + vis) LvSetTop(w, l, row - vis + 1);
}

static BOOLEAN LvGrowStates(LISTVIEW *l, int n)
{
    if (n <= l->Cap) return TRUE;
    int cap = MAX(n, l->Cap ? l->Cap * 2 : 32);
    LVROW *r = ExAllocatePoolZero(NonPagedPool, cap * sizeof(LVROW), 'vL23');
    if (!r) return FALSE;
    if (l->Rows) { memcpy(r, l->Rows, l->Cap * sizeof(LVROW)); ExFreePool(l->Rows); }
    l->Rows = r;
    l->Cap = cap;
    return TRUE;
}

static VOID LvNotifyChange(PW32_WND w, LISTVIEW *l, int i, UINT Old, UINT New)
{
    NMLISTVIEW nm;
    memset(&nm, 0, sizeof(nm));
    nm.iItem = i;
    nm.uOldState = Old;
    nm.uNewState = New;
    nm.uChanged = LVIF_STATE;
    if (i >= 0 && !(w->Style & LVS_OWNERDATA) && i < l->Count) nm.lParam = l->Rows[i].Param;
    CcNotify(w, LVN_ITEMCHANGED, &nm.hdr);
}
static VOID LvSetState(PW32_WND w, LISTVIEW *l, int i, UINT State, UINT Mask)
{
    if (i < 0 || i >= l->Count) return;
    if ((w->Style & LVS_OWNERDATA) && !LvGrowStates(l, i + 1)) return;
    UINT old = l->Rows[i].State;
    UINT st = (old & ~Mask) | (State & Mask);
    if (st == old) return;
    /* only one focused item, and one selected one in single selection */
    if ((st & LVIS_FOCUSED) && !(old & LVIS_FOCUSED)) {
        if (l->Focus >= 0 && l->Focus < l->Count && l->Focus != i) LvSetState(w, l, l->Focus, 0, LVIS_FOCUSED);
        l->Focus = i;
    }
    if ((st & LVIS_SELECTED) && !(old & LVIS_SELECTED) && (w->Style & LVS_SINGLESEL))
        for (int k = 0; k < l->Count && k < ((w->Style & LVS_OWNERDATA) ? l->Cap : l->Count); k++)
            if (k != i && (l->Rows[k].State & LVIS_SELECTED)) LvSetState(w, l, k, 0, LVIS_SELECTED);
    l->Rows[i].State = st;
    RECT r = LvItemRect(w, l, i);
    W32InvalidateRect(w, &r, FALSE);
    LvNotifyChange(w, l, i, old, st);
}
static VOID LvSelectOnly(PW32_WND w, LISTVIEW *l, int i)
{
    int n = (w->Style & LVS_OWNERDATA) ? MIN(l->Count, l->Cap) : l->Count;
    for (int k = 0; k < n; k++) if (k != i && (l->Rows[k].State & LVIS_SELECTED)) LvSetState(w, l, k, 0, LVIS_SELECTED);
    if (i >= 0) LvSetState(w, l, i, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    l->Anchor = i;
}

static VOID LvFreeRow(LVROW *r)
{
    CcFreeText(r->Text);
    for (int s = 0; s < r->SubCount; s++) CcFreeText(r->Sub[s]);
    if (r->Sub) ExFreePool(r->Sub);
    memset(r, 0, sizeof(*r));
}

static VOID LvPaintRow(PW32_WND w, LISTVIEW *l, HDC dc, int i)
{
    RECT r = LvItemRect(w, l, i);
    RECT c = CcClient(w);
    if (r.bottom <= LvHead(w, l) || r.top >= c.bottom) return;
    WCHAR buf[260];
    int image = -1;
    UINT st = LvState(w, l, i);
    BOOLEAN sel = (st & LVIS_SELECTED) && (l->HasFocus || (w->Style & LVS_SHOWSELALWAYS));
    COLORREF selBg = l->HasFocus ? W32RGB(0xCC, 0xE8, 0xFF) : W32RGB(0xD9, 0xD9, 0xD9);
    COLORREF fg = l->TextColor == CLR_DEFAULT ? W32SysColor(COLOR_WINDOWTEXT) : l->TextColor;
    gdi32_SetTextColor(dc, fg);
    if (LvIcons(w, l)) {
        LPCWSTR t = LvText(w, l, i, 0, buf, 260, &image);
        int cx = 32, cy = 32;
        if (l->Iml[0]) comctl32_ImageList_GetIconSize(l->Iml[0], &cx, &cy);
        RECT lab = { r.left + 2, r.top + 4 + cy + 2, r.right - 2, r.bottom - 2 };
        if (sel) CcFill(dc, lab, selBg);
        if (l->Iml[0] && image >= 0) CcImlDraw(l->Iml[0], image, dc, (r.left + r.right - cx) / 2, r.top + 4, 0, 0, CLR_NONE, CLR_DEFAULT, 1 | (sel ? 4 : 0));
        CcText(dc, t, lab, DT_CENTER | DT_WORDBREAK | DT_END_ELLIPSIS);
        if ((st & LVIS_FOCUSED) && l->HasFocus) user32_DrawFocusRect(dc, &lab);
        return;
    }
    BOOLEAN full = (l->ExStyle & LVS_EX_FULLROWSELECT) || !LvReport(w, l);
    int cols = LvReport(w, l) ? MAX(l->ColCount, 1) : 1;
    LONG x = r.left;
    for (int ci = 0; ci < cols; ci++) {
        int sub = LvReport(w, l) && l->ColCount ? l->Cols[ci].Sub : 0;
        LONG cw = LvReport(w, l) && l->ColCount ? l->Cols[ci].Width : (LvView(w, l) == LVS_LIST ? 220 : r.right - r.left);
        RECT cell = { x, r.top, x + cw, r.bottom };
        x += cw;
        if (cell.right <= c.left || cell.left >= c.right) continue;
        image = -1;
        LPCWSTR t = LvText(w, l, i, sub, buf, 260, sub == 0 ? &image : NULL);
        LONG tx = cell.left + 4;
        if (sub == 0) {
            if (l->ExStyle & LVS_EX_CHECKBOXES) {
                RECT cb = { tx, (cell.top + cell.bottom - 13) / 2, tx + 13, (cell.top + cell.bottom - 13) / 2 + 13 };
                Checkbox(dc, cb, ((st & LVIS_STATEIMAGEMASK) >> 12) == 2);
                tx += 18;
            } else if (l->Iml[2] && (st & LVIS_STATEIMAGEMASK)) {
                CcImlDraw(l->Iml[2], (int)((st & LVIS_STATEIMAGEMASK) >> 12) - 1, dc, tx, cell.top + 1, 0, 0, CLR_NONE, CLR_DEFAULT, 1);
                tx += 18;
            }
            if (l->Iml[1] && image >= 0) {
                int ix = 16, iy = 16;
                comctl32_ImageList_GetIconSize(l->Iml[1], &ix, &iy);
                CcImlDraw(l->Iml[1], image, dc, tx, (cell.top + cell.bottom - iy) / 2, 0, 0, CLR_NONE, CLR_DEFAULT, 1 | (sel ? 4 : 0));
                tx += ix + 4;
            }
        }
        RECT tr = { tx, cell.top, cell.right - 4, cell.bottom };
        if (sel && (sub == 0 || full)) {
            RECT hb = full ? cell : (RECT){ tx - 2, cell.top, MIN(cell.right, tx + CcTextWidth(dc, t) + 4), cell.bottom };
            if (sub == 0 && !full) hb.left = tx - 2;
            CcFill(dc, hb, selBg);
        }
        int fmt = LvReport(w, l) && l->ColCount ? (l->Cols[ci].Fmt & 3) : 0;
        CcText(dc, t, tr, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | (fmt == 1 ? DT_RIGHT : fmt == 2 ? DT_CENTER : DT_LEFT));
        if (l->ExStyle & LVS_EX_GRIDLINES) CcLine(dc, cell.right - 1, cell.top, cell.right - 1, cell.bottom, W32RGB(0xF0, 0xF0, 0xF0));
    }
    if (l->ExStyle & LVS_EX_GRIDLINES) CcLine(dc, r.left, r.bottom - 1, MIN(x, c.right), r.bottom - 1, W32RGB(0xF0, 0xF0, 0xF0));
    if ((st & LVIS_FOCUSED) && l->HasFocus) { RECT f = { full ? r.left : r.left + 2, r.top, full ? MIN(x, c.right) : r.left + 2 + 120, r.bottom }; if (full) user32_DrawFocusRect(dc, &f); }
}

static VOID LvPaint(PW32_WND w, LISTVIEW *l, HDC dc)
{
    RECT c = CcClient(w);
    CcFill(dc, c, l->Bk == CLR_NONE || l->Bk == CLR_DEFAULT ? W32SysColor(COLOR_WINDOW) : l->Bk);
    HGDIOBJ of = gdi32_SelectObject(dc, CcFont(w));
    gdi32_SetBkMode(dc, TRANSPARENT);
    int per = LvPerRow(w, l), rows = LvVisibleRows(w, l) + 1;
    for (int i = l->Top * per; i < l->Count && i < (l->Top + rows) * per; i++) LvPaintRow(w, l, dc, i);
    /* the header */
    LONG hh = LvHead(w, l);
    if (hh) {
        RECT hr = { 0, 0, c.right, hh };
        CcFill(dc, hr, W32RGB(0xFF, 0xFF, 0xFF));
        CcLine(dc, 0, hh - 1, c.right, hh - 1, W32RGB(0xE5, 0xE5, 0xE5));
        LONG x = -l->ScrollX;
        gdi32_SetTextColor(dc, W32RGB(0x4C, 0x60, 0x7A));
        for (int ci = 0; ci < l->ColCount; ci++) {
            RECT cell = { x, 0, x + l->Cols[ci].Width, hh - 1 };
            x = cell.right;
            if (l->PressedCol == ci) CcFill(dc, cell, W32RGB(0xBC, 0xDC, 0xF4));
            RECT tr = { cell.left + 6, 0, cell.right - 6, hh - 1 };
            int fmt = l->Cols[ci].Fmt & 3;
            CcText(dc, l->Cols[ci].Text, tr, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | (fmt == 1 ? DT_RIGHT : fmt == 2 ? DT_CENTER : DT_LEFT));
            CcLine(dc, cell.right - 1, 3, cell.right - 1, hh - 4, W32RGB(0xE5, 0xE5, 0xE5));
        }
    }
    gdi32_SelectObject(dc, of);
}

static int LvHit(PW32_WND w, LISTVIEW *l, LONG x, LONG y, int *Sub, UINT *Flags)
{
    if (Sub) *Sub = 0;
    if (Flags) *Flags = 1;   /* LVHT_NOWHERE */
    if (y < LvHead(w, l)) return -1;
    LONG ih = LvItemH(w, l);
    int row = l->Top + (int)((y - LvHead(w, l)) / ih);
    int i;
    if (LvIcons(w, l)) { int col = (int)(x / LvIconW()); if (col >= LvPerRow(w, l)) return -1; i = row * LvPerRow(w, l) + col; }
    else i = row;
    if (i < 0 || i >= l->Count) return -1;
    if (Flags) *Flags = 4;   /* LVHT_ONITEMLABEL */
    if (LvReport(w, l) && Sub) {
        LONG cx = -l->ScrollX;
        for (int ci = 0; ci < l->ColCount; ci++) { if (x >= cx && x < cx + l->Cols[ci].Width) { *Sub = l->Cols[ci].Sub; break; } cx += l->Cols[ci].Width; }
    }
    if ((l->ExStyle & LVS_EX_CHECKBOXES) && !LvIcons(w, l) && x - (-l->ScrollX) < 22 && Flags) *Flags = 8;   /* LVHT_ONITEMSTATEICON */
    return i;
}
static int LvColAt(LISTVIEW *l, LONG x, BOOLEAN *Edge)
{
    LONG cx = -l->ScrollX;
    for (int ci = 0; ci < l->ColCount; ci++) {
        cx += l->Cols[ci].Width;
        if (Edge && x >= cx - 4 && x <= cx + 4) { *Edge = TRUE; return ci; }
        if (x < cx) { if (Edge) *Edge = FALSE; return ci; }
    }
    return -1;
}

static int LvInsertRow(PW32_WND w, LISTVIEW *l, const LVITEMX *it, BOOLEAN Ansi)
{
    if (w->Style & LVS_OWNERDATA) return -1;
    if (!LvGrowStates(l, l->Count + 1)) return -1;
    int at = it->iItem;
    LVROW row;
    memset(&row, 0, sizeof(row));
    row.Text = (it->mask & LVIF_TEXT) ? CcDupText(it->pszText, Ansi) : NULL;
    row.Image = (it->mask & LVIF_IMAGE) ? it->iImage : -1;
    row.Param = (it->mask & LVIF_PARAM) ? it->lParam : 0;
    row.State = (it->mask & LVIF_STATE) ? (it->state & it->stateMask) : 0;
    row.Indent = (it->mask & LVIF_INDENT) ? it->iIndent : 0;
    if (w->Style & (LVS_SORTASCENDING | LVS_SORTDESCENDING)) {
        BOOLEAN desc = (w->Style & LVS_SORTDESCENDING) != 0;
        LPCWSTR t = row.Text && row.Text != (PWCHAR)-1 ? row.Text : L"";
        at = 0;
        while (at < l->Count) {
            LPCWSTR o = l->Rows[at].Text && l->Rows[at].Text != (PWCHAR)-1 ? l->Rows[at].Text : L"";
            int c = _wcsicmp(t, o);
            if (desc ? c > 0 : c < 0) break;
            at++;
        }
    } else if (at < 0 || at > l->Count) at = l->Count;
    memmove(&l->Rows[at + 1], &l->Rows[at], (l->Count - at) * sizeof(LVROW));
    l->Rows[at] = row;
    l->Count++;
    if (l->Focus >= at) l->Focus++;
    NMLISTVIEW nm;
    memset(&nm, 0, sizeof(nm));
    nm.iItem = at;
    nm.lParam = row.Param;
    CcNotify(w, LVN_INSERTITEM, &nm.hdr);
    if (!l->NoRedraw) { LvScrollInfo(w, l); Redraw(w); }
    return at;
}
static BOOLEAN LvSetItem(PW32_WND w, LISTVIEW *l, const LVITEMX *it, BOOLEAN Ansi)
{
    int i = it->iItem;
    if (i < 0 || i >= l->Count) return FALSE;
    if (w->Style & LVS_OWNERDATA) {
        if (it->mask & LVIF_STATE) LvSetState(w, l, i, it->state, it->stateMask);
        return TRUE;
    }
    LVROW *r = &l->Rows[i];
    if (it->iSubItem > 0) {
        if (!(it->mask & LVIF_TEXT)) return TRUE;
        int s = it->iSubItem;
        if (s >= r->SubCount) {
            int n = s + 1;
            PWCHAR *ns = ExAllocatePoolZero(NonPagedPool, n * sizeof(PWCHAR), 'vL23');
            if (!ns) return FALSE;
            if (r->Sub) { memcpy(ns, r->Sub, r->SubCount * sizeof(PWCHAR)); ExFreePool(r->Sub); }
            r->Sub = ns;
            r->SubCount = n;
        }
        CcFreeText(r->Sub[s]);
        r->Sub[s] = CcDupText(it->pszText, Ansi);
    } else {
        if (it->mask & LVIF_TEXT) { CcFreeText(r->Text); r->Text = CcDupText(it->pszText, Ansi); }
        if (it->mask & LVIF_IMAGE) r->Image = it->iImage;
        if (it->mask & LVIF_PARAM) r->Param = it->lParam;
        if (it->mask & LVIF_INDENT) r->Indent = it->iIndent;
        if (it->mask & LVIF_STATE) LvSetState(w, l, i, it->state, it->stateMask);
    }
    RECT rr = LvItemRect(w, l, i);
    W32InvalidateRect(w, &rr, FALSE);
    return TRUE;
}
static BOOLEAN LvGetItem(PW32_WND w, LISTVIEW *l, LVITEMX *it, BOOLEAN Ansi)
{
    int i = it->iItem;
    if (i < 0 || i >= l->Count) return FALSE;
    LVROW *r = (w->Style & LVS_OWNERDATA) ? NULL : &l->Rows[i];
    if (it->mask & LVIF_TEXT) {
        WCHAR buf[260];
        LPCWSTR t = LvText(w, l, i, it->iSubItem, buf, 260, NULL);
        CcGiveText(t, it->pszText, it->cchTextMax, Ansi);
    }
    if (it->mask & LVIF_IMAGE) it->iImage = r ? r->Image : -1;
    if (it->mask & LVIF_PARAM) it->lParam = r ? r->Param : 0;
    if (it->mask & LVIF_INDENT) it->iIndent = r ? r->Indent : 0;
    if (it->mask & LVIF_STATE) it->state = LvState(w, l, i) & it->stateMask;
    return TRUE;
}
static VOID LvDeleteRow(PW32_WND w, LISTVIEW *l, int i)
{
    NMLISTVIEW nm;
    memset(&nm, 0, sizeof(nm));
    nm.iItem = i;
    nm.lParam = l->Rows[i].Param;
    CcNotify(w, LVN_DELETEITEM, &nm.hdr);
    LvFreeRow(&l->Rows[i]);
    memmove(&l->Rows[i], &l->Rows[i + 1], (l->Count - i - 1) * sizeof(LVROW));
    l->Count--;
    if (l->Focus == i) l->Focus = -1; else if (l->Focus > i) l->Focus--;
}
static int LvColumn(PW32_WND w, LISTVIEW *l, int At, const LVCOLUMNX *c, BOOLEAN Ansi, BOOLEAN Insert)
{
    int i = At;
    if (Insert) {
        if (l->ColCount >= 32) return -1;
        if (i < 0 || i > l->ColCount) i = l->ColCount;
        memmove(&l->Cols[i + 1], &l->Cols[i], (l->ColCount - i) * sizeof(LVCOL));
        memset(&l->Cols[i], 0, sizeof(LVCOL));
        l->Cols[i].Sub = i;
        l->Cols[i].Width = 80;
        l->ColCount++;
    } else if (i < 0 || i >= l->ColCount) return -1;
    LVCOL *col = &l->Cols[i];
    if (c->mask & LVCF_TEXT) { CcFreeText(col->Text); col->Text = CcDupText(c->pszText, Ansi); if (col->Text == (PWCHAR)-1) col->Text = NULL; }
    if (c->mask & LVCF_WIDTH) col->Width = c->cx;
    if (c->mask & LVCF_FMT) col->Fmt = c->fmt;
    if (c->mask & LVCF_SUBITEM) col->Sub = c->iSubItem;
    if (c->mask & LVCF_IMAGE) col->Image = c->iImage;
    UNREFERENCED_PARAMETER(w);
    LvScrollInfo(w, l);
    Redraw(w);
    return i;
}

static int LvNext(PW32_WND w, LISTVIEW *l, int Start, UINT Flags)
{
    int per = LvPerRow(w, l);
    if (Flags & 0x100) return Start - per >= 0 ? Start - per : -1;       /* LVNI_ABOVE */
    if (Flags & 0x200) return Start + per < l->Count ? Start + per : -1; /* LVNI_BELOW */
    if (Flags & 0x400) return Start > 0 ? Start - 1 : -1;               /* LVNI_TOLEFT */
    if (Flags & 0x800) return Start + 1 < l->Count ? Start + 1 : -1;    /* LVNI_TORIGHT */
    for (int i = Start + 1; i < l->Count; i++) {
        UINT st = LvState(w, l, i);
        if ((Flags & 2) && !(st & LVIS_SELECTED)) continue;
        if ((Flags & 1) && !(st & LVIS_FOCUSED)) continue;
        if ((Flags & 4) && !(st & LVIS_CUT)) continue;
        if ((Flags & 8) && !(st & LVIS_DROPHILITED)) continue;
        return i;
    }
    return -1;
}

static VOID LvClickNotify(PW32_WND w, LISTVIEW *l, int Code, int i, int Sub, LONG x, LONG y)
{
    NMLISTVIEW nm;
    memset(&nm, 0, sizeof(nm));
    nm.iItem = i;
    nm.iSubItem = Sub;
    nm.ptAction = (POINT){ x, y };
    if (i >= 0 && !(w->Style & LVS_OWNERDATA)) nm.lParam = l->Rows[i].Param;
    CcNotify(w, Code, &nm.hdr);
}

typedef int (CALLBACK *PFNLVCOMPARE)(LPARAM, LPARAM, LPARAM);
static VOID LvSort(PW32_WND w, LISTVIEW *l, PFNLVCOMPARE Cmp, LPARAM Data, BOOLEAN ByIndex)
{
    if (!Cmp || (w->Style & LVS_OWNERDATA)) return;
    /* insertion sort keeps equal items in order, as the original's merge sort does */
    if (ByIndex) {
        /* LVM_SORTITEMSEX: the callback compares by current index; a bubble pass keeps indices meaningful */
        for (int pass = 0; pass < l->Count; pass++) {
            BOOLEAN swapped = FALSE;
            for (int i = 0; i + 1 < l->Count - pass; i++)
                if (Cmp(i, i + 1, Data) > 0) { LVROW t = l->Rows[i]; l->Rows[i] = l->Rows[i + 1]; l->Rows[i + 1] = t; swapped = TRUE; }
            if (!swapped) break;
        }
    } else {
        for (int i = 1; i < l->Count; i++) {
            LVROW x = l->Rows[i];
            int j = i - 1;
            while (j >= 0 && Cmp(l->Rows[j].Param, x.Param, Data) > 0) { l->Rows[j + 1] = l->Rows[j]; j--; }
            l->Rows[j + 1] = x;
        }
    }
    l->Focus = -1;
    for (int i = 0; i < l->Count; i++) if (l->Rows[i].State & LVIS_FOCUSED) l->Focus = i;
    Redraw(w);
}

static LONG LvAutoWidth(PW32_WND w, LISTVIEW *l, int ci, BOOLEAN Header)
{
    HDC dc = gdi32_CreateCompatibleDC(NULL);
    HGDIOBJ of = gdi32_SelectObject(dc, CcFont(w));
    LONG m = Header && l->Cols[ci].Text ? CcTextWidth(dc, l->Cols[ci].Text) + 16 : 20;
    WCHAR buf[260];
    for (int i = 0; i < l->Count && i < 2000; i++) {
        LONG tw = CcTextWidth(dc, LvText(w, l, i, l->Cols[ci].Sub, buf, 260, NULL)) + 12;
        if (l->Cols[ci].Sub == 0) tw += (l->Iml[1] ? 20 : 0) + ((l->ExStyle & LVS_EX_CHECKBOXES) ? 18 : 0);
        m = MAX(m, tw);
    }
    gdi32_SelectObject(dc, of);
    gdi32_DeleteDC(dc);
    return m;
}

LRESULT CALLBACK CcListViewProc(HWND h, UINT Msg, WPARAM wp, LPARAM lp)
{
    PW32_WND w = W32WndNoErr(h);
    if (!w) return 0;
    LISTVIEW *l = CcData(w, sizeof(LISTVIEW));
    if (!l) return W32DefWindowProc(w, Msg, wp, lp, TRUE);
    if (!l->RowH) {
        l->RowH = MAX(CcFontHeight(w) + 6, 19);
        l->HeadH = CcFontHeight(w) + 10;
        l->Focus = l->Anchor = l->Mark = l->PressedCol = -1;
        l->Bk = l->TextColor = l->TextBk = CLR_DEFAULT;
        l->Ansi = !CcParentUnicode(w);
    }
    LONG mx = (SHORT)LOWORD(lp), my = (SHORT)HIWORD(lp);
    switch (Msg) {
    case WM_NCDESTROY:
        if (!(w->Style & LVS_OWNERDATA)) for (int i = 0; i < l->Count; i++) LvFreeRow(&l->Rows[i]);
        for (int i = 0; i < l->ColCount; i++) CcFreeText(l->Cols[i].Text);
        if (l->Rows) ExFreePool(l->Rows);
        CcFreeData(w);
        return 0;
    case 0x55: /* WM_NOTIFYFORMAT */ if (lp == 4 /* NF_REQUERY */) l->Ansi = !CcParentUnicode(w); return l->Ansi ? 1 : 2;
    case WM_ERASEBKGND: return 1;
    case WM_GETDLGCODE: return DLGC_WANTARROWS | 4 /* DLGC_WANTCHARS */;
    case WM_SIZE: LvScrollInfo(w, l); Redraw(w); return 0;
    case WM_SETFONT: w->Font = (HFONT)wp; l->RowH = MAX(CcFontHeight(w) + 6, 19); l->HeadH = CcFontHeight(w) + 10; if (lp) Redraw(w); return 0;
    case WM_GETFONT: return (LRESULT)w->Font;
    case WM_SETFOCUS: l->HasFocus = TRUE; Redraw(w); CcNotifySimple(w, NM_SETFOCUS); return 0;
    case WM_KILLFOCUS: l->HasFocus = FALSE; Redraw(w); CcNotifySimple(w, NM_KILLFOCUS); return 0;
    case WM_SETREDRAW: l->NoRedraw = !wp; if (wp) { LvScrollInfo(w, l); Redraw(w); } return 0;
    case WM_STYLECHANGED: LvScrollInfo(w, l); Redraw(w); return 0;
    case WM_PAINT: case WM_PRINTCLIENT: {
        PAINTSTRUCT ps;
        HDC dc = Msg == WM_PAINT ? user32_BeginPaint(h, &ps) : (HDC)wp;
        if (dc && !l->NoRedraw) LvPaint(w, l, dc);
        if (Msg == WM_PAINT) user32_EndPaint(h, &ps);
        return 0;
    }
    case WM_VSCROLL: {
        int vis = LvVisibleRows(w, l);
        switch (LOWORD(wp)) {
        case 0: LvSetTop(w, l, l->Top - 1); break;
        case 1: LvSetTop(w, l, l->Top + 1); break;
        case 2: LvSetTop(w, l, l->Top - vis); break;
        case 3: LvSetTop(w, l, l->Top + vis); break;
        case 4: case 5: LvSetTop(w, l, (SHORT)HIWORD(wp)); break;
        case 6: LvSetTop(w, l, 0); break;
        case 7: LvSetTop(w, l, l->Count); break;
        }
        return 0;
    }
    case WM_HSCROLL: {
        RECT c = CcClient(w);
        LONG x = l->ScrollX, max = MAX(0, LvTotalWidth(l) - c.right);
        switch (LOWORD(wp)) {
        case 0: x -= 20; break;
        case 1: x += 20; break;
        case 2: x -= c.right; break;
        case 3: x += c.right; break;
        case 4: case 5: x = (SHORT)HIWORD(wp); break;
        }
        x = MAX(0, MIN(x, max));
        if (x != l->ScrollX) { l->ScrollX = x; LvScrollInfo(w, l); Redraw(w); }
        return 0;
    }
    case WM_MOUSEWHEEL: LvSetTop(w, l, l->Top - ((SHORT)HIWORD(wp) / 120) * 3); return 0;
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: case WM_RBUTTONDOWN: {
        W32SetFocus(w);
        if (my < LvHead(w, l)) {
            if (Msg != WM_LBUTTONDOWN) return 0;
            BOOLEAN edge;
            int ci = LvColAt(l, mx, &edge);
            if (ci < 0) return 0;
            if (edge) { l->PressedCol = 1000 + ci; W32SetCapture(w); return 0; }
            l->PressedCol = ci;
            Redraw(w);
            W32SetCapture(w);
            return 0;
        }
        int sub;
        UINT fl;
        int i = LvHit(w, l, mx, my, &sub, &fl);
        BOOLEAN ctrl = (W32KeyState[VK_CONTROL] & 0x80) != 0, shift = (W32KeyState[VK_SHIFT] & 0x80) != 0;
        if (i >= 0 && fl == 8 && Msg == WM_LBUTTONDOWN) {
            /* the check box */
            UINT st = LvState(w, l, i);
            UINT img = ((st & LVIS_STATEIMAGEMASK) >> 12) == 2 ? 1 : 2;
            LvSetState(w, l, i, img << 12, LVIS_STATEIMAGEMASK);
            return 0;
        }
        if (i < 0) {
            if (!(ctrl || shift) && Msg != WM_LBUTTONDBLCLK) LvSelectOnly(w, l, -1);
        } else if (ctrl && !(w->Style & LVS_SINGLESEL) && Msg == WM_LBUTTONDOWN) {
            UINT st = LvState(w, l, i);
            LvSetState(w, l, i, (st & LVIS_SELECTED) ? LVIS_FOCUSED : LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            l->Anchor = i;
        } else if (shift && !(w->Style & LVS_SINGLESEL) && l->Anchor >= 0 && Msg == WM_LBUTTONDOWN) {
            for (int k = 0; k < l->Count; k++) LvSetState(w, l, k, (k >= MIN(l->Anchor, i) && k <= MAX(l->Anchor, i)) ? LVIS_SELECTED : 0, LVIS_SELECTED);
            LvSetState(w, l, i, LVIS_FOCUSED, LVIS_FOCUSED);
        } else if (!(LvState(w, l, i) & LVIS_SELECTED) || Msg != WM_RBUTTONDOWN) LvSelectOnly(w, l, i);
        if (Msg == WM_LBUTTONDBLCLK) {
            LvClickNotify(w, l, NM_DBLCLK, i, sub, mx, my);
            if (i >= 0) LvClickNotify(w, l, LVN_ITEMACTIVATE, i, sub, mx, my);
        } else if (Msg == WM_LBUTTONDOWN) {
            l->Tracking = TRUE;
            W32SetCapture(w);
        } else {
            LvClickNotify(w, l, NM_RCLICK, i, sub, mx, my);
            POINT p = { mx, my };
            user32_ClientToScreen(h, &p);
            if (w->Parent) W32SendMessage(w->Parent, WM_CONTEXTMENU, (WPARAM)h, MAKELPARAM(p.x, p.y), TRUE);
        }
        return 0;
    }
    case WM_MOUSEMOVE:
        if (l->PressedCol >= 1000) {
            int ci = l->PressedCol - 1000;
            LONG left = -l->ScrollX;
            for (int k = 0; k < ci; k++) left += l->Cols[k].Width;
            l->Cols[ci].Width = MAX(0, mx - left);
            LvScrollInfo(w, l);
            Redraw(w);
        }
        return 0;
    case WM_LBUTTONUP:
        if (l->PressedCol >= 0) {
            int ci = l->PressedCol;
            l->PressedCol = -1;
            W32ReleaseCapture();
            Redraw(w);
            if (ci < 1000 && my < LvHead(w, l) && LvColAt(l, mx, NULL) == ci) {
                NMLISTVIEW nm;
                memset(&nm, 0, sizeof(nm));
                nm.iItem = -1;
                nm.iSubItem = l->Cols[ci].Sub;
                CcNotify(w, LVN_COLUMNCLICK, &nm.hdr);
            }
            return 0;
        }
        if (l->Tracking) {
            l->Tracking = FALSE;
            W32ReleaseCapture();
            int sub;
            int i = LvHit(w, l, mx, my, &sub, NULL);
            LvClickNotify(w, l, NM_CLICK, i, sub, mx, my);
        }
        return 0;
    case WM_CAPTURECHANGED: l->Tracking = FALSE; if (l->PressedCol >= 0) { l->PressedCol = -1; Redraw(w); } return 0;
    case WM_KEYDOWN: {
        NMKEY k = { { 0 }, (WORD)wp, 0 };
        CcNotify(w, LVN_KEYDOWN, &k.hdr);
        if (!l->Count) return 0;
        int i = l->Focus < 0 ? 0 : l->Focus, per = LvPerRow(w, l), vis = LvVisibleRows(w, l) * per;
        switch (wp) {
        case VK_UP: i -= per; break;
        case VK_DOWN: i += per; break;
        case VK_LEFT: if (per > 1) i--; else { LONG x = MAX(0, l->ScrollX - 20); if (x != l->ScrollX) { l->ScrollX = x; LvScrollInfo(w, l); Redraw(w); } return 0; } break;
        case VK_RIGHT: if (per > 1) i++; else return W32SendMessage(w, WM_HSCROLL, 1, 0, TRUE); break;
        case VK_PRIOR: i -= vis; break;
        case VK_NEXT: i += vis; break;
        case VK_HOME: i = 0; break;
        case VK_END: i = l->Count - 1; break;
        case VK_SPACE:
            if (l->ExStyle & LVS_EX_CHECKBOXES && l->Focus >= 0) {
                UINT st = LvState(w, l, l->Focus);
                LvSetState(w, l, l->Focus, ((((st & LVIS_STATEIMAGEMASK) >> 12) == 2) ? 1u : 2u) << 12, LVIS_STATEIMAGEMASK);
            }
            return 0;
        case VK_RETURN: if (l->Focus >= 0) { CcNotifySimple(w, NM_RETURN); LvClickNotify(w, l, LVN_ITEMACTIVATE, l->Focus, 0, 0, 0); } return 0;
        case 'A': if ((W32KeyState[VK_CONTROL] & 0x80) && !(w->Style & LVS_SINGLESEL)) for (int k = 0; k < l->Count; k++) LvSetState(w, l, k, LVIS_SELECTED, LVIS_SELECTED); return 0;
        default: return 0;
        }
        i = MAX(0, MIN(i, l->Count - 1));
        if ((W32KeyState[VK_SHIFT] & 0x80) && !(w->Style & LVS_SINGLESEL) && l->Anchor >= 0) {
            for (int k = 0; k < l->Count; k++) LvSetState(w, l, k, (k >= MIN(l->Anchor, i) && k <= MAX(l->Anchor, i)) ? LVIS_SELECTED : 0, LVIS_SELECTED);
            LvSetState(w, l, i, LVIS_FOCUSED, LVIS_FOCUSED);
        } else if (W32KeyState[VK_CONTROL] & 0x80) LvSetState(w, l, i, LVIS_FOCUSED, LVIS_FOCUSED);
        else LvSelectOnly(w, l, i);
        LvEnsureVisible(w, l, i);
        return 0;
    }
    case WM_CHAR: {
        /* typing a letter: the next item that starts with it */
        if (wp < 32 || !l->Count) return 0;
        WCHAR buf[260];
        int start = l->Focus < 0 ? 0 : l->Focus + 1;
        for (int k = 0; k < l->Count; k++) {
            int i = (start + k) % l->Count;
            LPCWSTR t = LvText(w, l, i, 0, buf, 260, NULL);
            if (t[0] && W32Upper(t[0]) == W32Upper((WCHAR)wp)) { LvSelectOnly(w, l, i); LvEnsureVisible(w, l, i); break; }
        }
        return 0;
    }

    /* ---- items */
    case 0x1004: return l->Count;                                         /* LVM_GETITEMCOUNT */
    case 0x1007: case 0x104D: return LvInsertRow(w, l, (LVITEMX *)lp, Msg == 0x1007);   /* LVM_INSERTITEM */
    case 0x1006: case 0x104C: return lp ? LvSetItem(w, l, (LVITEMX *)lp, Msg == 0x1006) : FALSE;  /* LVM_SETITEM */
    case 0x1005: case 0x104B: return lp ? LvGetItem(w, l, (LVITEMX *)lp, Msg == 0x1005) : FALSE;  /* LVM_GETITEM */
    case 0x102E: case 0x1074: {                                           /* LVM_SETITEMTEXT */
        if (!lp) return FALSE;
        LVITEMX it = *(LVITEMX *)lp;
        it.iItem = (int)wp;
        it.mask = LVIF_TEXT;
        return LvSetItem(w, l, &it, Msg == 0x102E);
    }
    case 0x102D: case 0x1073: {                                           /* LVM_GETITEMTEXT */
        if (!lp || (int)wp < 0 || (int)wp >= l->Count) return 0;
        LVITEMX *it = (LVITEMX *)lp;
        WCHAR buf[260];
        LPCWSTR t = LvText(w, l, (int)wp, it->iSubItem, buf, 260, NULL);
        CcGiveText(t, it->pszText, it->cchTextMax, Msg == 0x102D);
        return it->pszText ? (Msg == 0x102D ? strlen(it->pszText) : wcslen(it->pszText)) : 0;
    }
    case 0x1008: {                                                        /* LVM_DELETEITEM */
        int i = (int)wp;
        if (i < 0 || i >= l->Count) return FALSE;
        if (w->Style & LVS_OWNERDATA) { l->Count--; Redraw(w); return TRUE; }
        LvDeleteRow(w, l, i);
        LvScrollInfo(w, l);
        if (l->Top > 0 && l->Top >= LvRowsTotal(w, l)) l->Top = MAX(0, LvRowsTotal(w, l) - LvVisibleRows(w, l));
        Redraw(w);
        return TRUE;
    }
    case 0x1009: {                                                        /* LVM_DELETEALLITEMS */
        if (!(w->Style & LVS_OWNERDATA)) {
            BOOLEAN quiet = CcNotifySimple(w, LVN_DELETEALLITEMS) != 0;
            for (int i = l->Count - 1; i >= 0; i--) {
                if (quiet) { LvFreeRow(&l->Rows[i]); continue; }
                LvDeleteRow(w, l, i);
            }
        } else if (l->Rows) memset(l->Rows, 0, l->Cap * sizeof(LVROW));
        l->Count = 0;
        l->Top = 0;
        l->Focus = l->Anchor = l->Mark = -1;
        LvScrollInfo(w, l);
        Redraw(w);
        return TRUE;
    }
    case 0x102F: {                                                        /* LVM_SETITEMCOUNT */
        if (w->Style & LVS_OWNERDATA) { l->Count = (int)wp; LvGrowStates(l, MIN((int)wp, 65536)); }
        else LvGrowStates(l, (int)wp);
        LvScrollInfo(w, l);
        Redraw(w);
        return TRUE;
    }
    case 0x102B: {                                                        /* LVM_SETITEMSTATE */
        LVITEMX *it = (LVITEMX *)lp;
        if (!it) return FALSE;
        if ((int)wp == -1) { for (int i = 0; i < l->Count && (!(w->Style & LVS_OWNERDATA) || i < 65536); i++) LvSetState(w, l, i, it->state, it->stateMask); return TRUE; }
        LvSetState(w, l, (int)wp, it->state, it->stateMask);
        return TRUE;
    }
    case 0x102C: return (int)wp >= 0 && (int)wp < l->Count ? (LvState(w, l, (int)wp) & (UINT)lp) : 0;  /* LVM_GETITEMSTATE */
    case 0x100C: return LvNext(w, l, (int)wp, (UINT)lp);                 /* LVM_GETNEXTITEM */
    case 0x1032: { int n = 0; for (int i = 0; i < l->Count && (!(w->Style & LVS_OWNERDATA) || i < l->Cap); i++) if (LvState(w, l, i) & LVIS_SELECTED) n++; return n; }  /* LVM_GETSELECTEDCOUNT */
    case 0x1042: return l->Mark;                                          /* LVM_GETSELECTIONMARK */
    case 0x1043: { int o = l->Mark; l->Mark = (int)lp; return o; }
    case 0x1013: if ((int)wp >= 0 && (int)wp < l->Count) LvEnsureVisible(w, l, (int)wp); return TRUE;   /* LVM_ENSUREVISIBLE */
    case 0x1014: LvSetTop(w, l, l->Top + (int)lp / MAX(1, (int)LvItemH(w, l))); if (wp) W32SendMessage(w, WM_HSCROLL, MAKEWPARAM(5, MAX(0, l->ScrollX + (int)wp)), 0, TRUE); return TRUE;   /* LVM_SCROLL */
    case 0x1027: return l->Top * LvPerRow(w, l);                         /* LVM_GETTOPINDEX */
    case 0x1028: return LvVisibleRows(w, l) * LvPerRow(w, l);             /* LVM_GETCOUNTPERPAGE */
    case 0x1015: case 0x102A: Redraw(w); return TRUE;                     /* LVM_REDRAWITEMS, LVM_UPDATE */
    case 0x100E: {                                                        /* LVM_GETITEMRECT */
        RECT *r = (RECT *)lp;
        if (!r || (int)wp < 0 || (int)wp >= l->Count) return FALSE;
        int code = r->left;
        RECT ir = LvItemRect(w, l, (int)wp);
        if (code == 1 /* LVIR_ICON */) ir.right = ir.left + (l->Iml[1] ? 22 : 4);
        else if (code == 2 /* LVIR_LABEL */) { ir.left += l->Iml[1] ? 22 : 4; if (LvReport(w, l) && l->ColCount) ir.right = ir.left - (l->Iml[1] ? 22 : 4) + l->Cols[0].Width; }
        *r = ir;
        return TRUE;
    }
    case 0x1038: {                                                        /* LVM_GETSUBITEMRECT */
        RECT *r = (RECT *)lp;
        if (!r || (int)wp < 0 || (int)wp >= l->Count) return FALSE;
        RECT ir = LvItemRect(w, l, (int)wp);
        int sub = r->top;
        LONG x = -l->ScrollX;
        for (int ci = 0; ci < l->ColCount; ci++) { if (l->Cols[ci].Sub == sub) { *r = (RECT){ x, ir.top, x + l->Cols[ci].Width, ir.bottom }; return TRUE; } x += l->Cols[ci].Width; }
        *r = ir;
        return TRUE;
    }
    case 0x1012: case 0x1039: {                                           /* LVM_HITTEST, LVM_SUBITEMHITTEST */
        LVHITTESTINFO *hi = (LVHITTESTINFO *)lp;
        if (!hi) return -1;
        int sub;
        UINT fl;
        hi->iItem = LvHit(w, l, hi->pt.x, hi->pt.y, &sub, &fl);
        hi->flags = fl;
        if (Msg == 0x1039) hi->iSubItem = sub;
        return hi->iItem;
    }
    case 0x100D: case 0x1053: {                                           /* LVM_FINDITEM */
        LVFINDINFO *f = (LVFINDINFO *)lp;
        if (!f) return -1;
        PWCHAR s = (f->flags & 2) && f->psz ? (Msg == 0x100D ? CcDupA(f->psz) : CcDupW(f->psz)) : NULL;
        int found = -1;
        WCHAR buf[260];
        ULONG sl = s ? wcslen(s) : 0;
        for (int k = 0; k < l->Count && found < 0; k++) {
            int i = ((int)wp + 1 + k) % l->Count;
            if ((int)wp < 0) i = k;
            if (f->flags & 1) { if (!(w->Style & LVS_OWNERDATA) && l->Rows[i].Param == f->lParam) found = i; continue; }
            if (!s) continue;
            LPCWSTR t = LvText(w, l, i, 0, buf, 260, NULL);
            if ((f->flags & 8) ? !_wcsnicmp(t, s, sl) : !_wcsicmp(t, s)) found = i;
            if (!(f->flags & 0x20 /* LVFI_WRAP */) && (int)wp >= 0 && i < (int)wp) { if (found == i) found = -1; }
        }
        CcFreeText(s);
        return found;
    }
    case 0x1030: LvSort(w, l, (PFNLVCOMPARE)lp, (LPARAM)wp, FALSE); return TRUE;    /* LVM_SORTITEMS */
    case 0x1051: LvSort(w, l, (PFNLVCOMPARE)lp, (LPARAM)wp, TRUE); return TRUE;     /* LVM_SORTITEMSEX */
    case 0x1011: case 0x1057: {                                           /* LVM_GETSTRINGWIDTH */
        PWCHAR s = lp ? (Msg == 0x1011 ? CcDupA((LPCSTR)lp) : CcDupW((LPCWSTR)lp)) : NULL;
        HDC dc = gdi32_CreateCompatibleDC(NULL);
        HGDIOBJ of = gdi32_SelectObject(dc, CcFont(w));
        LONG tw = CcTextWidth(dc, s);
        gdi32_SelectObject(dc, of);
        gdi32_DeleteDC(dc);
        CcFreeText(s);
        return tw;
    }
    case 0x1017: case 0x1076: return 0;                                   /* LVM_EDITLABEL: no in-place editing */
    case 0x1018: return 0;                                                /* LVM_GETEDITCONTROL */
    case 0x1010: { if (lp) *(POINT *)lp = (POINT){ l->ScrollX, l->Top * (LONG)LvItemH(w, l) }; return TRUE; }   /* LVM_GETORIGIN */
    case 0x1029: case 0x1022: { if (lp) { *(RECT *)lp = CcClient(w); } return TRUE; }   /* LVM_GETVIEWRECT */
    case 0x1033: return MAKELONG(LvIconW(), 74);                          /* LVM_GETITEMSPACING */
    case 0x1035: return MAKELONG(LvIconW(), 74);                          /* LVM_SETICONSPACING */
    case 0x1016: case 0x100F: case 0x1010 + 0x100: return TRUE;           /* LVM_ARRANGE, LVM_SETITEMPOSITION */
    case 0x1031: return TRUE;                                             /* LVM_SETITEMPOSITION32 */

    /* ---- columns */
    case 0x101B: case 0x1061: return lp ? LvColumn(w, l, (int)wp, (LVCOLUMNX *)lp, Msg == 0x101B, TRUE) : -1;  /* LVM_INSERTCOLUMN */
    case 0x101A: case 0x1060: return lp ? LvColumn(w, l, (int)wp, (LVCOLUMNX *)lp, Msg == 0x101A, FALSE) >= 0 : FALSE;  /* LVM_SETCOLUMN */
    case 0x1019: case 0x105F: {                                           /* LVM_GETCOLUMN */
        LVCOLUMNX *c = (LVCOLUMNX *)lp;
        int i = (int)wp;
        if (!c || i < 0 || i >= l->ColCount) return FALSE;
        if (c->mask & LVCF_TEXT) CcGiveText(l->Cols[i].Text, c->pszText, c->cchTextMax, Msg == 0x1019);
        if (c->mask & LVCF_WIDTH) c->cx = l->Cols[i].Width;
        if (c->mask & LVCF_FMT) c->fmt = l->Cols[i].Fmt;
        if (c->mask & LVCF_SUBITEM) c->iSubItem = l->Cols[i].Sub;
        if (c->mask & LVCF_ORDER) c->iOrder = i;
        return TRUE;
    }
    case 0x101C: {                                                        /* LVM_DELETECOLUMN */
        int i = (int)wp;
        if (i < 0 || i >= l->ColCount) return FALSE;
        CcFreeText(l->Cols[i].Text);
        memmove(&l->Cols[i], &l->Cols[i + 1], (l->ColCount - i - 1) * sizeof(LVCOL));
        l->ColCount--;
        LvScrollInfo(w, l);
        Redraw(w);
        return TRUE;
    }
    case 0x101D: return (int)wp >= 0 && (int)wp < l->ColCount ? l->Cols[wp].Width : (l->ColCount ? 0 : 220);  /* LVM_GETCOLUMNWIDTH */
    case 0x101E: {                                                        /* LVM_SETCOLUMNWIDTH */
        int i = (int)wp;
        if (!LvReport(w, l)) return TRUE;
        if (i < 0 || i >= l->ColCount) return FALSE;
        int cx = (SHORT)LOWORD(lp);
        if (cx == -1) cx = LvAutoWidth(w, l, i, FALSE);
        else if (cx == -2) {
            cx = LvAutoWidth(w, l, i, TRUE);
            if (i == l->ColCount - 1) { RECT c = CcClient(w); LONG used = 0; for (int k = 0; k < i; k++) used += l->Cols[k].Width; cx = MAX(cx, c.right - used); }
        }
        l->Cols[i].Width = cx;
        LvScrollInfo(w, l);
        Redraw(w);
        return TRUE;
    }
    case 0x101F: return 0;                                                /* LVM_GETHEADER: drawn inside */
    case 0x103A: case 0x103B: return TRUE;                                /* LVM_SETCOLUMNORDERARRAY / GET */

    /* ---- looks */
    case 0x1002: return (int)wp >= 0 && wp < 3 ? (LRESULT)l->Iml[wp] : 0;   /* LVM_GETIMAGELIST */
    case 0x1003: { if (wp >= 3) return 0; HIMAGELIST o = l->Iml[wp]; l->Iml[wp] = (HIMAGELIST)lp; Redraw(w); return (LRESULT)o; }   /* LVM_SETIMAGELIST */
    case 0x1036: { DWORD o = l->ExStyle; DWORD mask = wp ? (DWORD)wp : 0xFFFFFFFF; l->ExStyle = (l->ExStyle & ~mask) | ((DWORD)lp & mask); Redraw(w); return o; }   /* LVM_SETEXTENDEDLISTVIEWSTYLE */
    case 0x1037: return l->ExStyle;
    case 0x1000: return l->Bk;                                            /* LVM_GETBKCOLOR */
    case 0x1001: l->Bk = (COLORREF)lp; Redraw(w); return TRUE;
    case 0x1023: return l->TextColor;                                     /* LVM_GETTEXTCOLOR */
    case 0x1024: l->TextColor = (COLORREF)lp; Redraw(w); return TRUE;
    case 0x1025: return l->TextBk;
    case 0x1026: l->TextBk = (COLORREF)lp; return TRUE;
    case 0x108E: if (wp > 4) return -1; l->ViewOverride = (UINT)wp + 1; l->Top = 0; LvScrollInfo(w, l); Redraw(w); return 1;   /* LVM_SETVIEW */
    case 0x108F: return LvView(w, l);                                     /* LVM_GETVIEW */
    case 0x104E: case 0x104F: case 0x1050: return 0;                      /* tooltips, unicode format */
    case 0x2005: return 0;                                                /* CCM_SETUNICODEFORMAT */
    case 0x2006: return !l->Ansi;
    }
    return W32DefWindowProc(w, Msg, wp, lp, TRUE);
}

/* ============================================================ header (on its own) */
typedef struct { UINT mask; int cxy; PVOID pszText; HBITMAP hbm; int cchTextMax, fmt; LPARAM lParam; int iImage, iOrder; } HDITEMX;
typedef struct { PWCHAR Text; int Width, Fmt; LPARAM Param; } HDCOL;
typedef struct { HDCOL Cols[32]; int Count; int Pressed; BOOLEAN Ansi; } HEADER;
#define HDI_WIDTH 1
#define HDI_TEXT 2
#define HDI_FORMAT 4
#define HDI_LPARAM 8

LRESULT CALLBACK CcHeaderProc(HWND h, UINT Msg, WPARAM wp, LPARAM lp)
{
    PW32_WND w = W32WndNoErr(h);
    if (!w) return 0;
    HEADER *d = CcData(w, sizeof(HEADER));
    if (!d) return W32DefWindowProc(w, Msg, wp, lp, TRUE);
    switch (Msg) {
    case WM_CREATE: d->Pressed = -1; d->Ansi = !CcParentUnicode(w); return 0;
    case WM_NCDESTROY: for (int i = 0; i < d->Count; i++) CcFreeText(d->Cols[i].Text); CcFreeData(w); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = user32_BeginPaint(h, &ps);
        if (dc) {
            RECT c = CcClient(w);
            CcFill(dc, c, W32RGB(0xFF, 0xFF, 0xFF));
            CcLine(dc, 0, c.bottom - 1, c.right, c.bottom - 1, W32RGB(0xE5, 0xE5, 0xE5));
            HGDIOBJ of = gdi32_SelectObject(dc, CcFont(w));
            gdi32_SetBkMode(dc, TRANSPARENT);
            gdi32_SetTextColor(dc, W32RGB(0x4C, 0x60, 0x7A));
            LONG x = 0;
            for (int i = 0; i < d->Count; i++) {
                RECT cell = { x, 0, x + d->Cols[i].Width, c.bottom - 1 };
                x = cell.right;
                if (d->Pressed == i) CcFill(dc, cell, W32RGB(0xBC, 0xDC, 0xF4));
                RECT tr = { cell.left + 6, 0, cell.right - 6, cell.bottom };
                int fmt = d->Cols[i].Fmt & 3;
                CcText(dc, d->Cols[i].Text, tr, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | (fmt == 1 ? DT_RIGHT : fmt == 2 ? DT_CENTER : DT_LEFT));
                CcLine(dc, cell.right - 1, 3, cell.right - 1, c.bottom - 4, W32RGB(0xE5, 0xE5, 0xE5));
            }
            gdi32_SelectObject(dc, of);
        }
        user32_EndPaint(h, &ps);
        return 0;
    }
    case 0x1200: return d->Count;                                         /* HDM_GETITEMCOUNT */
    case 0x1201: case 0x120A: case 0x1204: case 0x120C: {                 /* HDM_INSERTITEM, HDM_SETITEM */
        HDITEMX *it = (HDITEMX *)lp;
        BOOLEAN ins = Msg == 0x1201 || Msg == 0x120A, ansi = Msg == 0x1201 || Msg == 0x1204;
        int i = (int)wp;
        if (!it) return ins ? -1 : FALSE;
        if (ins) {
            if (d->Count >= 32) return -1;
            if (i < 0 || i > d->Count) i = d->Count;
            memmove(&d->Cols[i + 1], &d->Cols[i], (d->Count - i) * sizeof(HDCOL));
            memset(&d->Cols[i], 0, sizeof(HDCOL));
            d->Count++;
        } else if (i < 0 || i >= d->Count) return FALSE;
        if (it->mask & HDI_TEXT) { CcFreeText(d->Cols[i].Text); d->Cols[i].Text = CcDupText(it->pszText, ansi); if (d->Cols[i].Text == (PWCHAR)-1) d->Cols[i].Text = NULL; }
        if (it->mask & HDI_WIDTH) d->Cols[i].Width = it->cxy;
        if (it->mask & HDI_FORMAT) d->Cols[i].Fmt = it->fmt;
        if (it->mask & HDI_LPARAM) d->Cols[i].Param = it->lParam;
        Redraw(w);
        return ins ? i : TRUE;
    }
    case 0x1203: case 0x120B: {                                           /* HDM_GETITEM */
        HDITEMX *it = (HDITEMX *)lp;
        int i = (int)wp;
        if (!it || i < 0 || i >= d->Count) return FALSE;
        if (it->mask & HDI_TEXT) CcGiveText(d->Cols[i].Text, it->pszText, it->cchTextMax, Msg == 0x1203);
        if (it->mask & HDI_WIDTH) it->cxy = d->Cols[i].Width;
        if (it->mask & HDI_FORMAT) it->fmt = d->Cols[i].Fmt;
        if (it->mask & HDI_LPARAM) it->lParam = d->Cols[i].Param;
        return TRUE;
    }
    case 0x1202: {                                                        /* HDM_DELETEITEM */
        int i = (int)wp;
        if (i < 0 || i >= d->Count) return FALSE;
        CcFreeText(d->Cols[i].Text);
        memmove(&d->Cols[i], &d->Cols[i + 1], (d->Count - i - 1) * sizeof(HDCOL));
        d->Count--;
        Redraw(w);
        return TRUE;
    }
    case 0x1205: {                                                        /* HDM_LAYOUT */
        typedef struct { RECT *prc; PVOID pwpos; } HDLAYOUT;
        typedef struct { HWND hwnd, after; int x, y, cx, cy; UINT flags; } WINDOWPOSX;
        HDLAYOUT *hl = (HDLAYOUT *)lp;
        if (!hl || !hl->prc) return FALSE;
        LONG hh = CcFontHeight(w) + 10;
        WINDOWPOSX *p = hl->pwpos;
        if (p) *p = (WINDOWPOSX){ h, NULL, hl->prc->left, hl->prc->top, hl->prc->right - hl->prc->left, hh, 0 };
        hl->prc->top += hh;
        return TRUE;
    }
    case 0x1207: {                                                        /* HDM_GETITEMRECT */
        int i = (int)wp;
        if (!lp || i < 0 || i >= d->Count) return FALSE;
        LONG x = 0;
        for (int k = 0; k < i; k++) x += d->Cols[k].Width;
        RECT c = CcClient(w);
        *(RECT *)lp = (RECT){ x, 0, x + d->Cols[i].Width, c.bottom };
        return TRUE;
    }
    case WM_LBUTTONDOWN: {
        LONG x = 0, mx = (SHORT)LOWORD(lp);
        for (int i = 0; i < d->Count; i++) { if (mx >= x && mx < x + d->Cols[i].Width) { d->Pressed = i; break; } x += d->Cols[i].Width; }
        W32SetCapture(w);
        Redraw(w);
        return 0;
    }
    case WM_LBUTTONUP:
        if (d->Pressed >= 0) {
            typedef struct { NMHDR hdr; int iItem, iButton; PVOID pitem; } NMHEADER;
            NMHEADER nm = { { 0 }, d->Pressed, 0, NULL };
            d->Pressed = -1;
            W32ReleaseCapture();
            Redraw(w);
            CcNotify(w, d->Ansi ? -302 : -322, &nm.hdr);   /* HDN_ITEMCLICK */
        }
        return 0;
    }
    return W32DefWindowProc(w, Msg, wp, lp, TRUE);
}

/* ============================================================ tree view */
#define TVIF_TEXT 1
#define TVIF_IMAGE 2
#define TVIF_PARAM 4
#define TVIF_STATE 8
#define TVIF_HANDLE 0x10
#define TVIF_SELECTEDIMAGE 0x20
#define TVIF_CHILDREN 0x40
#define TVIS_SELECTED 2
#define TVIS_CUT 4
#define TVIS_DROPHILITED 8
#define TVIS_BOLD 0x10
#define TVIS_EXPANDED 0x20
#define TVIS_EXPANDEDONCE 0x40
#define TVIS_STATEIMAGEMASK 0xF000
#define TVS_HASBUTTONS 1
#define TVS_HASLINES 2
#define TVS_LINESATROOT 4
#define TVS_SHOWSELALWAYS 0x20
#define TVS_CHECKBOXES 0x100
#define TVS_FULLROWSELECT 0x1000
#define TVS_SINGLEEXPAND 0x400
#define TVI_ROOT ((TVNODE *)(ULONG_PTR)0xFFFF0000)
#define TVI_FIRST ((TVNODE *)(ULONG_PTR)0xFFFF0001)
#define TVI_LAST ((TVNODE *)(ULONG_PTR)0xFFFF0002)
#define TVI_SORT ((TVNODE *)(ULONG_PTR)0xFFFF0003)
#define I_CHILDRENCALLBACK (-1)

typedef struct _TVNODE {
    ULONG Magic;
    struct _TVNODE *Parent, *Child, *Next, *Prev;
    PWCHAR Text;
    int Image, SelImage, Children;
    UINT State;
    LPARAM Param;
} TVNODE;
#define TVN_MAGIC 0x4E445654

typedef struct { UINT mask; TVNODE *hItem; UINT state, stateMask; PVOID pszText; int cchTextMax, iImage, iSelectedImage, cChildren; LPARAM lParam; } TVITEMX;
typedef struct { TVNODE *hParent, *hInsertAfter; TVITEMX item; } TVINSERTX;
typedef struct { NMHDR hdr; UINT action; TVITEMX itemOld, itemNew; POINT ptDrag; } NMTREEVIEWX;
typedef struct { NMHDR hdr; TVITEMX item; } NMTVDISPINFOX;
typedef struct { POINT pt; UINT flags; TVNODE *hItem; } TVHITTESTINFOX;

typedef struct {
    TVNODE Root;
    TVNODE *Sel, *Drop;
    int Top;                         /* first visible row */
    LONG RowH, Indent;
    HIMAGELIST Iml[3];
    COLORREF Bk, Fg, LineColor;
    BOOLEAN Focus, Ansi, NoRedraw;
    int Count;
} TREEVIEW;

static TVNODE *TvNode(TREEVIEW *t, PVOID h)
{
    if ((ULONG_PTR)h == 0xFFFF0000) return &t->Root;
    TVNODE *n = h;
    if (!n || (ULONG_PTR)n < MM_USER_LIMIT || ((ULONG_PTR)n & 3) || n->Magic != TVN_MAGIC) return NULL;
    return n;
}
static BOOLEAN TvExpanded(TVNODE *n) { return (n->State & TVIS_EXPANDED) != 0; }
static BOOLEAN TvHasKids(TREEVIEW *t, TVNODE *n) { UNREFERENCED_PARAMETER(t); return n->Child != NULL || n->Children == I_CHILDRENCALLBACK || n->Children > 0; }
static int TvDepth(TREEVIEW *t, TVNODE *n) { int d = 0; for (TVNODE *p = n->Parent; p && p != &t->Root; p = p->Parent) d++; return d; }
/* the next row in display order */
static TVNODE *TvNextVisible(TREEVIEW *t, TVNODE *n)
{
    if (n->Child && TvExpanded(n)) return n->Child;
    while (n && n != &t->Root) { if (n->Next) return n->Next; n = n->Parent; }
    return NULL;
}
static TVNODE *TvPrevVisible(TREEVIEW *t, TVNODE *n)
{
    if (n->Prev) {
        TVNODE *p = n->Prev;
        while (p->Child && TvExpanded(p)) { p = p->Child; while (p->Next) p = p->Next; }
        return p;
    }
    return n->Parent == &t->Root ? NULL : n->Parent;
}
static int TvRowOf(TREEVIEW *t, TVNODE *n)
{
    int r = 0;
    for (TVNODE *p = t->Root.Child; p; p = TvNextVisible(t, p), r++) if (p == n) return r;
    return -1;
}
static TVNODE *TvRow(TREEVIEW *t, int Row)
{
    TVNODE *p = t->Root.Child;
    while (p && Row-- > 0) p = TvNextVisible(t, p);
    return p;
}
static int TvRows(TREEVIEW *t) { int r = 0; for (TVNODE *p = t->Root.Child; p; p = TvNextVisible(t, p)) r++; return r; }
static int TvVisibleRows(PW32_WND w, TREEVIEW *t) { RECT c = CcClient(w); return MAX(1, (int)(c.bottom / t->RowH)); }

static VOID TvScrollInfo(PW32_WND w, TREEVIEW *t)
{
    if (t->NoRedraw) return;
    SCROLLINFO si = { sizeof(si), SIF_RANGE | SIF_PAGE | SIF_POS, 0, MAX(0, TvRows(t) - 1), (UINT)TvVisibleRows(w, t), t->Top, 0 };
    user32_SetScrollInfo(w->Handle, 1, &si, TRUE);
}
static VOID TvSetTop(PW32_WND w, TREEVIEW *t, int Top)
{
    Top = MAX(0, MIN(Top, TvRows(t) - TvVisibleRows(w, t)));
    if (Top == t->Top) return;
    t->Top = Top;
    TvScrollInfo(w, t);
    Redraw(w);
}
static VOID TvEnsureVisible(PW32_WND w, TREEVIEW *t, TVNODE *n);

static LPCWSTR TvText(PW32_WND w, TREEVIEW *t, TVNODE *n, PWCHAR Buf, int Max, int *Img, int *SelImg)
{
    if (Img) *Img = n->Image;
    if (SelImg) *SelImg = n->SelImage;
    BOOLEAN cbText = n->Text == (PWCHAR)-1, cbImg = (Img && n->Image == I_IMAGECALLBACK) || (SelImg && n->SelImage == I_IMAGECALLBACK);
    if (!cbText && !cbImg) return n->Text ? n->Text : L"";
    NMTVDISPINFOX di;
    memset(&di, 0, sizeof(di));
    di.item.mask = (cbText ? TVIF_TEXT : 0) | (cbImg ? TVIF_IMAGE | TVIF_SELECTEDIMAGE : 0);
    di.item.hItem = n;
    di.item.lParam = n->Param;
    di.item.state = n->State;
    CHAR a[260];
    a[0] = 0;
    Buf[0] = 0;
    di.item.pszText = t->Ansi ? (PVOID)a : (PVOID)Buf;
    di.item.cchTextMax = t->Ansi ? (int)sizeof(a) : Max;
    CcNotify(w, t->Ansi ? -403 : -452, &di.hdr);   /* TVN_GETDISPINFO */
    if (Img && n->Image == I_IMAGECALLBACK) *Img = di.item.iImage;
    if (SelImg && n->SelImage == I_IMAGECALLBACK) *SelImg = di.item.iSelectedImage;
    if (!cbText) return n->Text ? n->Text : L"";
    if (!di.item.pszText) return L"";
    if (t->Ansi) W32AtoW(Buf, Max, di.item.pszText, -1);
    else if (di.item.pszText != Buf) { wcsncpy(Buf, di.item.pszText, Max - 1); Buf[Max - 1] = 0; }
    return Buf;
}

static VOID TvFillItem(TREEVIEW *t, TVNODE *n, TVITEMX *it)
{
    UNREFERENCED_PARAMETER(t);
    memset(it, 0, sizeof(*it));
    if (!n) return;
    it->mask = TVIF_HANDLE | TVIF_PARAM | TVIF_STATE | TVIF_IMAGE | TVIF_SELECTEDIMAGE;
    it->hItem = n;
    it->lParam = n->Param;
    it->state = n->State;
    it->stateMask = 0xFFFF;
    it->iImage = n->Image;
    it->iSelectedImage = n->SelImage;
}

static BOOLEAN TvExpand(PW32_WND w, TREEVIEW *t, TVNODE *n, UINT How, BOOLEAN Notify)
{
    if (!n || n == &t->Root) return FALSE;
    BOOLEAN open = TvExpanded(n);
    UINT op = How & 3;
    BOOLEAN want = op == 3 ? !open : op == 2;
    if (op == 0) return FALSE;
    if (want == open && !(How & 0x8000 /* TVE_COLLAPSERESET */)) return TRUE;
    if (Notify && TvHasKids(t, n)) {
        NMTREEVIEWX nm;
        memset(&nm, 0, sizeof(nm));
        nm.action = want ? 2 : 1;
        TvFillItem(t, n, &nm.itemNew);
        if (CcNotify(w, t->Ansi ? -405 : -454, &nm.hdr)) return FALSE;     /* TVN_ITEMEXPANDING */
        if (want) n->State |= TVIS_EXPANDED | TVIS_EXPANDEDONCE; else n->State &= ~TVIS_EXPANDED;
        TvFillItem(t, n, &nm.itemNew);
        CcNotify(w, t->Ansi ? -406 : -455, &nm.hdr);                      /* TVN_ITEMEXPANDED */
    } else {
        if (want) n->State |= TVIS_EXPANDED | TVIS_EXPANDEDONCE; else n->State &= ~TVIS_EXPANDED;
    }
    /* collapsing over the selection moves it up */
    if (!want && t->Sel) for (TVNODE *p = t->Sel->Parent; p; p = p->Parent) if (p == n) { t->Sel = n; n->State |= TVIS_SELECTED; break; }
    TvScrollInfo(w, t);
    Redraw(w);
    return TRUE;
}

static BOOLEAN TvSelect(PW32_WND w, TREEVIEW *t, TVNODE *n, UINT Cause)
{
    if (n == t->Sel) { if (n) TvEnsureVisible(w, t, n); return TRUE; }
    NMTREEVIEWX nm;
    memset(&nm, 0, sizeof(nm));
    nm.action = Cause;
    TvFillItem(t, t->Sel, &nm.itemOld);
    TvFillItem(t, n, &nm.itemNew);
    if (CcNotify(w, t->Ansi ? -401 : -450, &nm.hdr)) return FALSE;         /* TVN_SELCHANGING */
    if (t->Sel) t->Sel->State &= ~TVIS_SELECTED;
    t->Sel = n;
    if (n) n->State |= TVIS_SELECTED;
    if (n && (w->Style & TVS_SINGLEEXPAND) && Cause == 1) TvExpand(w, t, n, 2, TRUE);
    TvFillItem(t, n, &nm.itemNew);
    CcNotify(w, t->Ansi ? -402 : -451, &nm.hdr);                          /* TVN_SELCHANGED */
    if (n) TvEnsureVisible(w, t, n);
    Redraw(w);
    return TRUE;
}
static VOID TvEnsureVisible(PW32_WND w, TREEVIEW *t, TVNODE *n)
{
    for (TVNODE *p = n->Parent; p && p != &t->Root; p = p->Parent) if (!TvExpanded(p)) TvExpand(w, t, p, 2, TRUE);
    int r = TvRowOf(t, n), vis = TvVisibleRows(w, t);
    if (r < 0) return;
    if (r < t->Top) TvSetTop(w, t, r);
    else if (r >= t->Top + vis) TvSetTop(w, t, r - vis + 1);
}

static VOID TvFree(PW32_WND w, TREEVIEW *t, TVNODE *n, BOOLEAN Notify)
{
    while (n->Child) {
        TVNODE *c = n->Child;
        n->Child = c->Next;
        TvFree(w, t, c, Notify);
    }
    if (n == &t->Root) return;
    if (Notify) {
        NMTREEVIEWX nm;
        memset(&nm, 0, sizeof(nm));
        TvFillItem(t, n, &nm.itemOld);
        CcNotify(w, t->Ansi ? -409 : -458, &nm.hdr);                      /* TVN_DELETEITEM */
    }
    if (t->Sel == n) t->Sel = NULL;
    if (t->Drop == n) t->Drop = NULL;
    CcFreeText(n->Text);
    n->Magic = 0;
    ExFreePool(n);
    t->Count--;
}
static VOID TvUnlink(TVNODE *n)
{
    if (n->Prev) n->Prev->Next = n->Next; else if (n->Parent) n->Parent->Child = n->Next;
    if (n->Next) n->Next->Prev = n->Prev;
    n->Next = n->Prev = NULL;
}

static TVNODE *TvInsert(PW32_WND w, TREEVIEW *t, TVINSERTX *ins, BOOLEAN Ansi)
{
    TVNODE *parent = ins->hParent && (ULONG_PTR)ins->hParent != 0xFFFF0000 ? TvNode(t, ins->hParent) : &t->Root;
    if (!parent) return NULL;
    TVNODE *n = ExAllocatePoolZero(NonPagedPool, sizeof(TVNODE), 'vT23');
    if (!n) return NULL;
    n->Magic = TVN_MAGIC;
    n->Parent = parent;
    TVITEMX *it = &ins->item;
    n->Text = (it->mask & TVIF_TEXT) ? CcDupText(it->pszText, Ansi) : NULL;
    n->Image = (it->mask & TVIF_IMAGE) ? it->iImage : 0;
    n->SelImage = (it->mask & TVIF_SELECTEDIMAGE) ? it->iSelectedImage : n->Image;
    n->Param = (it->mask & TVIF_PARAM) ? it->lParam : 0;
    n->State = (it->mask & TVIF_STATE) ? (it->state & it->stateMask & ~TVIS_SELECTED) : 0;
    n->Children = (it->mask & TVIF_CHILDREN) ? it->cChildren : 0;
    if ((w->Style & TVS_CHECKBOXES) && !(n->State & TVIS_STATEIMAGEMASK)) n->State |= 1 << 12;
    TVNODE *after = ins->hInsertAfter;
    if (after == TVI_FIRST || !parent->Child) {
        n->Next = parent->Child;
        if (n->Next) n->Next->Prev = n;
        parent->Child = n;
    } else {
        TVNODE *p = parent->Child;
        if (after == TVI_SORT) {
            LPCWSTR s = n->Text && n->Text != (PWCHAR)-1 ? n->Text : L"";
            TVNODE *prev = NULL;
            while (p && _wcsicmp(p->Text && p->Text != (PWCHAR)-1 ? p->Text : L"", s) <= 0) { prev = p; p = p->Next; }
            if (!prev) { n->Next = parent->Child; parent->Child->Prev = n; parent->Child = n; goto linked; }
            p = prev;
        } else if (after != TVI_LAST && TvNode(t, after) && TvNode(t, after)->Parent == parent) p = TvNode(t, after);
        else while (p->Next) p = p->Next;
        n->Next = p->Next;
        n->Prev = p;
        if (p->Next) p->Next->Prev = n;
        p->Next = n;
    }
linked:
    t->Count++;
    if (!t->NoRedraw) { TvScrollInfo(w, t); Redraw(w); }
    return n;
}

static BOOLEAN TvSetItem(PW32_WND w, TREEVIEW *t, TVITEMX *it, BOOLEAN Ansi)
{
    TVNODE *n = TvNode(t, it->hItem);
    if (!n || n == &t->Root) return FALSE;
    if (it->mask & TVIF_TEXT) { CcFreeText(n->Text); n->Text = CcDupText(it->pszText, Ansi); }
    if (it->mask & TVIF_IMAGE) n->Image = it->iImage;
    if (it->mask & TVIF_SELECTEDIMAGE) n->SelImage = it->iSelectedImage;
    if (it->mask & TVIF_PARAM) n->Param = it->lParam;
    if (it->mask & TVIF_CHILDREN) n->Children = it->cChildren;
    if (it->mask & TVIF_STATE) {
        UINT m = it->stateMask & ~TVIS_SELECTED;
        if ((it->stateMask & TVIS_EXPANDED) && ((it->state ^ n->State) & TVIS_EXPANDED)) TvExpand(w, t, n, (it->state & TVIS_EXPANDED) ? 2 : 1, FALSE);
        n->State = (n->State & ~m) | (it->state & m);
        if ((it->stateMask & TVIS_SELECTED) && (it->state & TVIS_SELECTED)) TvSelect(w, t, n, 0);
    }
    TvScrollInfo(w, t);
    Redraw(w);
    return TRUE;
}
static BOOLEAN TvGetItem(PW32_WND w, TREEVIEW *t, TVITEMX *it, BOOLEAN Ansi)
{
    TVNODE *n = TvNode(t, it->hItem);
    if (!n || n == &t->Root) return FALSE;
    if (it->mask & TVIF_TEXT) {
        WCHAR buf[260];
        LPCWSTR s = TvText(w, t, n, buf, 260, NULL, NULL);
        CcGiveText(s, it->pszText, it->cchTextMax, Ansi);
    }
    if (it->mask & TVIF_IMAGE) it->iImage = n->Image;
    if (it->mask & TVIF_SELECTEDIMAGE) it->iSelectedImage = n->SelImage;
    if (it->mask & TVIF_PARAM) it->lParam = n->Param;
    if (it->mask & TVIF_STATE) it->state = n->State & (it->stateMask ? it->stateMask : 0xFFFF);
    if (it->mask & TVIF_CHILDREN) it->cChildren = n->Child ? 1 : n->Children;
    return TRUE;
}

static LONG TvLevelX(PW32_WND w, TREEVIEW *t, TVNODE *n)
{
    int d = TvDepth(t, n) + ((w->Style & TVS_LINESATROOT) ? 1 : 0);
    return 2 + d * t->Indent;
}
static RECT TvItemRect(PW32_WND w, TREEVIEW *t, TVNODE *n, BOOLEAN TextOnly)
{
    int r = TvRowOf(t, n);
    RECT c = CcClient(w);
    RECT ir = { 0, (r - t->Top) * t->RowH, c.right, (r - t->Top + 1) * t->RowH };
    if (TextOnly) {
        LONG x = TvLevelX(w, t, n);
        if (w->Style & TVS_CHECKBOXES) x += 16;
        if (t->Iml[0]) x += 18;
        HDC dc = gdi32_CreateCompatibleDC(NULL);
        HGDIOBJ of = gdi32_SelectObject(dc, CcFont(w));
        WCHAR buf[260];
        LONG tw = CcTextWidth(dc, TvText(w, t, n, buf, 260, NULL, NULL));
        gdi32_SelectObject(dc, of);
        gdi32_DeleteDC(dc);
        ir.left = x;
        ir.right = x + tw + 6;
    }
    return ir;
}

static VOID TvPaint(PW32_WND w, TREEVIEW *t, HDC dc)
{
    RECT c = CcClient(w);
    CcFill(dc, c, t->Bk == CLR_DEFAULT || t->Bk == CLR_NONE ? W32SysColor(COLOR_WINDOW) : t->Bk);
    HGDIOBJ of = gdi32_SelectObject(dc, CcFont(w));
    gdi32_SetBkMode(dc, TRANSPARENT);
    int vis = TvVisibleRows(w, t) + 1, row = 0;
    TVNODE *n = TvRow(t, t->Top);
    COLORREF line = t->LineColor == CLR_DEFAULT ? W32RGB(0xA0, 0xA0, 0xA0) : t->LineColor;
    for (; n && row < vis; n = TvNextVisible(t, n), row++) {
        LONG y = row * t->RowH, mid = y + t->RowH / 2;
        LONG x = TvLevelX(w, t, n);
        BOOLEAN kids = TvHasKids(t, n);
        /* lines from the parent and the button */
        if ((w->Style & TVS_HASLINES) && (n->Parent != &t->Root || (w->Style & TVS_LINESATROOT))) {
            LONG lx = x - t->Indent / 2;
            for (LONG k = lx + 1; k < x; k += 2) gdi32_SetPixel(dc, k, mid, line);
            for (LONG k = y + ((n->Prev || n->Parent != &t->Root) ? 0 : t->RowH / 2); k < (n->Next ? y + t->RowH : mid); k += 2) gdi32_SetPixel(dc, lx, k, line);
            /* the ancestors' continuing lines */
            LONG ax = lx - t->Indent;
            for (TVNODE *p = n->Parent; p && p != &t->Root; p = p->Parent, ax -= t->Indent)
                if (p->Next && (p->Parent != &t->Root || (w->Style & TVS_LINESATROOT)))
                    for (LONG k = y; k < y + t->RowH; k += 2) gdi32_SetPixel(dc, ax, k, line);
        }
        if (kids && (w->Style & TVS_HASBUTTONS) && (n->Parent != &t->Root || (w->Style & TVS_LINESATROOT))) {
            LONG bx = x - t->Indent / 2;
            CcArrow(dc, bx, mid, TvExpanded(n) ? 1 : 3, 3, TvExpanded(n) ? W32RGB(0x40, 0x40, 0x40) : W32RGB(0x80, 0x80, 0x80));
        }
        if (w->Style & TVS_CHECKBOXES) {
            RECT cb = { x, mid - 6, x + 13, mid + 7 };
            Checkbox(dc, cb, ((n->State & TVIS_STATEIMAGEMASK) >> 12) == 2);
            x += 16;
        } else if (t->Iml[2] && (n->State & TVIS_STATEIMAGEMASK)) {
            CcImlDraw(t->Iml[2], (int)((n->State & TVIS_STATEIMAGEMASK) >> 12) - 1, dc, x, mid - 8, 0, 0, CLR_NONE, CLR_DEFAULT, 1);
            x += 18;
        }
        int img, simg;
        WCHAR buf[260];
        LPCWSTR s = TvText(w, t, n, buf, 260, &img, &simg);
        BOOLEAN sel = n == t->Sel && (t->Focus || (w->Style & TVS_SHOWSELALWAYS));
        if (t->Iml[0]) {
            int ix = 16, iy = 16;
            comctl32_ImageList_GetIconSize(t->Iml[0], &ix, &iy);
            CcImlDraw(t->Iml[0], n == t->Sel ? simg : img, dc, x, mid - iy / 2, 0, 0, CLR_NONE, CLR_DEFAULT, 1);
            x += ix + 2;
        }
        LONG tw = CcTextWidth(dc, s);
        RECT tr = { x, y, (w->Style & TVS_FULLROWSELECT) ? c.right : x + tw + 6, y + t->RowH };
        if (sel || n == t->Drop) CcFill(dc, tr, t->Focus || n == t->Drop ? W32RGB(0xCC, 0xE8, 0xFF) : W32RGB(0xD9, 0xD9, 0xD9));
        if (n == t->Sel && t->Focus) user32_DrawFocusRect(dc, &tr);
        HFONT bold = NULL;
        HGDIOBJ prev = NULL;
        if (n->State & TVIS_BOLD) {
            LOGFONTW lf;
            gdi32_GetObjectW(CcFont(w), sizeof(lf), &lf);
            lf.lfWeight = 700;
            bold = gdi32_CreateFontIndirectW(&lf);
            prev = gdi32_SelectObject(dc, bold);
        }
        gdi32_SetTextColor(dc, t->Fg == CLR_DEFAULT ? W32SysColor(COLOR_WINDOWTEXT) : t->Fg);
        RECT txt = { x + 3, y, c.right, y + t->RowH };
        CcText(dc, s, txt, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
        if (bold) { gdi32_SelectObject(dc, prev); gdi32_DeleteObject(bold); }
    }
    gdi32_SelectObject(dc, of);
}

static TVNODE *TvHit(PW32_WND w, TREEVIEW *t, LONG x, LONG y, UINT *Flags)
{
    *Flags = 1;
    if (y < 0) return NULL;
    TVNODE *n = TvRow(t, t->Top + (int)(y / t->RowH));
    if (!n) return NULL;
    LONG lx = TvLevelX(w, t, n);
    if (x < lx - t->Indent) *Flags = 8;          /* TVHT_ONITEMINDENT */
    else if (x < lx) *Flags = TvHasKids(t, n) ? 0x10 : 8;   /* TVHT_ONITEMBUTTON */
    else {
        LONG xx = lx;
        if ((w->Style & TVS_CHECKBOXES) || t->Iml[2]) { if (x < xx + 16) { *Flags = 0x40; return n; } xx += 16; }
        if (t->Iml[0]) { if (x < xx + 18) { *Flags = 2; return n; } xx += 18; }
        RECT tr = TvItemRect(w, t, n, TRUE);
        *Flags = x < tr.right ? 4 : 0x20;        /* TVHT_ONITEMLABEL, TVHT_ONITEMRIGHT */
    }
    return n;
}

static VOID TvToggleCheck(PW32_WND w, TREEVIEW *t, TVNODE *n)
{
    UINT img = ((n->State & TVIS_STATEIMAGEMASK) >> 12) == 2 ? 1 : 2;
    n->State = (n->State & ~TVIS_STATEIMAGEMASK) | (img << 12);
    Redraw(w);
    UNREFERENCED_PARAMETER(t);
}

LRESULT CALLBACK CcTreeViewProc(HWND h, UINT Msg, WPARAM wp, LPARAM lp)
{
    PW32_WND w = W32WndNoErr(h);
    if (!w) return 0;
    TREEVIEW *t = CcData(w, sizeof(TREEVIEW));
    if (!t) return W32DefWindowProc(w, Msg, wp, lp, TRUE);
    if (!t->RowH) {
        t->RowH = MAX(CcFontHeight(w) + 4, 18);
        t->Indent = 19;
        t->Bk = t->Fg = t->LineColor = CLR_DEFAULT;
        t->Root.State = TVIS_EXPANDED;
        t->Ansi = !CcParentUnicode(w);
    }
    LONG mx = (SHORT)LOWORD(lp), my = (SHORT)HIWORD(lp);
    switch (Msg) {
    case WM_NCDESTROY: TvFree(w, t, &t->Root, FALSE); CcFreeData(w); return 0;
    case 0x55: if (lp == 4) t->Ansi = !CcParentUnicode(w); return t->Ansi ? 1 : 2;
    case WM_ERASEBKGND: return 1;
    case WM_GETDLGCODE: return DLGC_WANTARROWS | 4;
    case WM_SIZE: TvScrollInfo(w, t); Redraw(w); return 0;
    case WM_SETFONT: w->Font = (HFONT)wp; t->RowH = MAX(CcFontHeight(w) + 4, 18); if (lp) Redraw(w); return 0;
    case WM_GETFONT: return (LRESULT)w->Font;
    case WM_SETFOCUS: t->Focus = TRUE; Redraw(w); CcNotifySimple(w, NM_SETFOCUS); return 0;
    case WM_KILLFOCUS: t->Focus = FALSE; Redraw(w); CcNotifySimple(w, NM_KILLFOCUS); return 0;
    case WM_SETREDRAW: t->NoRedraw = !wp; if (wp) { TvScrollInfo(w, t); Redraw(w); } return 0;
    case WM_PAINT: case WM_PRINTCLIENT: {
        PAINTSTRUCT ps;
        HDC dc = Msg == WM_PAINT ? user32_BeginPaint(h, &ps) : (HDC)wp;
        if (dc && !t->NoRedraw) TvPaint(w, t, dc);
        if (Msg == WM_PAINT) user32_EndPaint(h, &ps);
        return 0;
    }
    case WM_VSCROLL: {
        int vis = TvVisibleRows(w, t);
        switch (LOWORD(wp)) {
        case 0: TvSetTop(w, t, t->Top - 1); break;
        case 1: TvSetTop(w, t, t->Top + 1); break;
        case 2: TvSetTop(w, t, t->Top - vis); break;
        case 3: TvSetTop(w, t, t->Top + vis); break;
        case 4: case 5: TvSetTop(w, t, (SHORT)HIWORD(wp)); break;
        case 6: TvSetTop(w, t, 0); break;
        case 7: TvSetTop(w, t, TvRows(t)); break;
        }
        return 0;
    }
    case WM_MOUSEWHEEL: TvSetTop(w, t, t->Top - ((SHORT)HIWORD(wp) / 120) * 3); return 0;
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: case WM_RBUTTONDOWN: {
        W32SetFocus(w);
        UINT fl;
        TVNODE *n = TvHit(w, t, mx, my, &fl);
        if (Msg == WM_RBUTTONDOWN) {
            t->Drop = n;
            Redraw(w);
            if (!CcNotifySimple(w, NM_RCLICK)) {
                POINT p = { mx, my };
                user32_ClientToScreen(h, &p);
                if (w->Parent) W32SendMessage(w->Parent, WM_CONTEXTMENU, (WPARAM)h, MAKELPARAM(p.x, p.y), TRUE);
            }
            t->Drop = NULL;
            Redraw(w);
            return 0;
        }
        if (!n) return 0;
        if (fl == 0x10 && Msg == WM_LBUTTONDOWN) { TvExpand(w, t, n, 3, TRUE); return 0; }
        if (fl == 0x40 && (w->Style & TVS_CHECKBOXES) && Msg == WM_LBUTTONDOWN) { TvToggleCheck(w, t, n); CcNotifySimple(w, NM_CLICK); return 0; }
        TvSelect(w, t, n, 2 /* TVC_BYMOUSE */);
        if (Msg == WM_LBUTTONDBLCLK) { if (!CcNotifySimple(w, NM_DBLCLK)) TvExpand(w, t, n, 3, TRUE); }
        else CcNotifySimple(w, NM_CLICK);
        return 0;
    }
    case WM_KEYDOWN: {
        typedef struct { NMHDR hdr; WORD wVKey; UINT flags; } NMTVKEY;
        NMTVKEY k = { { 0 }, (WORD)wp, 0 };
        CcNotify(w, -412, &k.hdr);                                         /* TVN_KEYDOWN */
        TVNODE *n = t->Sel ? t->Sel : t->Root.Child;
        if (!n) return 0;
        TVNODE *to = n;
        switch (wp) {
        case VK_UP: to = TvPrevVisible(t, n); break;
        case VK_DOWN: to = TvNextVisible(t, n); break;
        case VK_HOME: to = t->Root.Child; break;
        case VK_END: { int r = TvRows(t); to = TvRow(t, r - 1); break; }
        case VK_PRIOR: { int r = TvRowOf(t, n) - TvVisibleRows(w, t) + 1; to = TvRow(t, MAX(0, r)); break; }
        case VK_NEXT: { int r = TvRowOf(t, n) + TvVisibleRows(w, t) - 1; to = TvRow(t, MIN(r, TvRows(t) - 1)); break; }
        case VK_LEFT: if (TvExpanded(n) && TvHasKids(t, n)) { TvExpand(w, t, n, 1, TRUE); return 0; } to = n->Parent != &t->Root ? n->Parent : n; break;
        case VK_RIGHT: if (!TvExpanded(n) && TvHasKids(t, n)) { TvExpand(w, t, n, 2, TRUE); return 0; } to = n->Child ? n->Child : n; break;
        case VK_ADD: TvExpand(w, t, n, 2, TRUE); return 0;
        case VK_SUBTRACT: TvExpand(w, t, n, 1, TRUE); return 0;
        case VK_SPACE: if (w->Style & TVS_CHECKBOXES) TvToggleCheck(w, t, n); return 0;
        case VK_RETURN: CcNotifySimple(w, NM_RETURN); return 0;
        default: return 0;
        }
        if (to && to != n) TvSelect(w, t, to, 1 /* TVC_BYKEYBOARD */);
        return 0;
    }
    case WM_CHAR: {
        if (wp < 32) return 0;
        TVNODE *start = t->Sel ? TvNextVisible(t, t->Sel) : t->Root.Child;
        WCHAR buf[260];
        for (int pass = 0; pass < 2; pass++) {
            for (TVNODE *n = pass ? t->Root.Child : start; n; n = TvNextVisible(t, n)) {
                LPCWSTR s = TvText(w, t, n, buf, 260, NULL, NULL);
                if (s[0] && W32Upper(s[0]) == W32Upper((WCHAR)wp)) { TvSelect(w, t, n, 1); return 0; }
                if (pass && n == start) break;
            }
        }
        return 0;
    }
    case 0x1100: case 0x1132: return lp ? (LRESULT)TvInsert(w, t, (TVINSERTX *)lp, Msg == 0x1100) : 0;   /* TVM_INSERTITEM */
    case 0x1101: {                                                        /* TVM_DELETEITEM */
        if (!lp || lp == (LPARAM)TVI_ROOT) { TvFree(w, t, &t->Root, TRUE); t->Top = 0; TvScrollInfo(w, t); Redraw(w); return TRUE; }
        TVNODE *n = TvNode(t, (PVOID)lp);
        if (!n) return FALSE;
        BOOLEAN wasSel = FALSE;
        for (TVNODE *s = t->Sel; s; s = s->Parent) if (s == n) wasSel = TRUE;
        TVNODE *parent = n->Parent;
        TvUnlink(n);
        TvFree(w, t, n, TRUE);
        if (wasSel) t->Sel = NULL;
        if (parent && parent != &t->Root && !parent->Child && parent->Children != I_CHILDRENCALLBACK) parent->State &= ~TVIS_EXPANDED;
        t->Top = MAX(0, MIN(t->Top, TvRows(t) - TvVisibleRows(w, t)));
        TvScrollInfo(w, t);
        Redraw(w);
        return TRUE;
    }
    case 0x1102: return TvExpand(w, t, TvNode(t, (PVOID)lp), (UINT)wp, TRUE);   /* TVM_EXPAND */
    case 0x1104: {                                                        /* TVM_GETITEMRECT */
        if (!lp) return FALSE;
        TVNODE *n = TvNode(t, *(PVOID *)lp);
        if (!n || TvRowOf(t, n) < 0) return FALSE;
        *(RECT *)lp = TvItemRect(w, t, n, (BOOLEAN)wp);
        return TRUE;
    }
    case 0x1105: return t->Count;                                         /* TVM_GETCOUNT */
    case 0x1106: return t->Indent;
    case 0x1107: t->Indent = MAX(10, (LONG)wp); Redraw(w); return 0;
    case 0x1108: return wp < 3 ? (LRESULT)t->Iml[wp] : 0;                 /* TVM_GETIMAGELIST */
    case 0x1109: {                                                        /* TVM_SETIMAGELIST */
        if (wp >= 3) return 0;
        HIMAGELIST o = t->Iml[wp];
        t->Iml[wp] = (HIMAGELIST)lp;
        if (wp == 0 && lp) { int cx, cy; comctl32_ImageList_GetIconSize((HIMAGELIST)lp, &cx, &cy); t->RowH = MAX(t->RowH, cy + 2); }
        Redraw(w);
        return (LRESULT)o;
    }
    case 0x110A: {                                                        /* TVM_GETNEXTITEM */
        TVNODE *n = lp ? TvNode(t, (PVOID)lp) : NULL;
        switch (wp) {
        case 0: return (LRESULT)t->Root.Child;
        case 1: return n ? (LRESULT)n->Next : 0;
        case 2: return n ? (LRESULT)n->Prev : 0;
        case 3: return n && n->Parent != &t->Root ? (LRESULT)n->Parent : 0;
        case 4: return n ? (LRESULT)n->Child : (LRESULT)t->Root.Child;
        case 5: return (LRESULT)TvRow(t, t->Top);
        case 6: return n ? (LRESULT)TvNextVisible(t, n) : 0;
        case 7: return n ? (LRESULT)TvPrevVisible(t, n) : 0;
        case 8: return (LRESULT)t->Drop;
        case 9: return (LRESULT)t->Sel;
        case 0xA: return (LRESULT)TvRow(t, TvRows(t) - 1);
        }
        return 0;
    }
    case 0x110B: {                                                        /* TVM_SELECTITEM */
        TVNODE *n = lp ? TvNode(t, (PVOID)lp) : NULL;
        if (lp && !n) return FALSE;
        if (wp == 8) { t->Drop = n; Redraw(w); return TRUE; }
        if (wp == 5) { if (n) { int r = TvRowOf(t, n); if (r >= 0) TvSetTop(w, t, r); } return TRUE; }
        return TvSelect(w, t, n, 0);
    }
    case 0x110C: case 0x113E: return lp ? TvGetItem(w, t, (TVITEMX *)lp, Msg == 0x110C) : FALSE;   /* TVM_GETITEM */
    case 0x110D: case 0x113F: return lp ? TvSetItem(w, t, (TVITEMX *)lp, Msg == 0x110D) : FALSE;   /* TVM_SETITEM */
    case 0x110E: case 0x1141: case 0x110F: return 0;                      /* no label editing */
    case 0x1110: return TvVisibleRows(w, t);                              /* TVM_GETVISIBLECOUNT */
    case 0x1111: {                                                        /* TVM_HITTEST */
        TVHITTESTINFOX *hi = (TVHITTESTINFOX *)lp;
        if (!hi) return 0;
        hi->hItem = TvHit(w, t, hi->pt.x, hi->pt.y, &hi->flags);
        return (LRESULT)hi->hItem;
    }
    case 0x1113: case 0x1115: {                                           /* TVM_SORTCHILDREN, TVM_SORTCHILDRENCB */
        TVNODE *p;
        typedef int (CALLBACK *CMP)(LPARAM, LPARAM, LPARAM);
        typedef struct { TVNODE *hParent; CMP fn; LPARAM data; } TVSORTCB;
        TVSORTCB *cb = Msg == 0x1115 ? (TVSORTCB *)lp : NULL;
        p = Msg == 0x1115 ? (cb ? TvNode(t, cb->hParent ? cb->hParent : TVI_ROOT) : NULL) : TvNode(t, lp ? (PVOID)lp : TVI_ROOT);
        if (!p) return FALSE;
        /* insertion sort of the child list */
        TVNODE *sorted = NULL;
        while (p->Child) {
            TVNODE *n = p->Child;
            p->Child = n->Next;
            n->Next = n->Prev = NULL;
            TVNODE **pp = &sorted, *prev = NULL;
            while (*pp) {
                int c = cb ? cb->fn(n->Param, (*pp)->Param, cb->data)
                           : _wcsicmp(n->Text && n->Text != (PWCHAR)-1 ? n->Text : L"", (*pp)->Text && (*pp)->Text != (PWCHAR)-1 ? (*pp)->Text : L"");
                if (c < 0) break;
                prev = *pp;
                pp = &(*pp)->Next;
            }
            n->Next = *pp;
            if (*pp) (*pp)->Prev = n;
            n->Prev = prev;
            *pp = n;
        }
        p->Child = sorted;
        Redraw(w);
        return TRUE;
    }
    case 0x1114: { TVNODE *n = TvNode(t, (PVOID)lp); if (n && n != &t->Root) TvEnsureVisible(w, t, n); return TRUE; }   /* TVM_ENSUREVISIBLE */
    case 0x1116: case 0x1118: case 0x111A: case 0x1121: case 0x1125: return 0;
    case 0x1119: return 0;                                                /* TVM_GETTOOLTIPS */
    case 0x111B: { LONG o = t->RowH; if ((int)wp > 0) t->RowH = (LONG)wp; TvScrollInfo(w, t); Redraw(w); return o; }   /* TVM_SETITEMHEIGHT */
    case 0x111C: return t->RowH;
    case 0x111D: { COLORREF o = t->Bk; t->Bk = (COLORREF)lp; Redraw(w); return o; }
    case 0x111E: { COLORREF o = t->Fg; t->Fg = (COLORREF)lp; Redraw(w); return o; }
    case 0x111F: return t->Bk;
    case 0x1120: return t->Fg;
    case 0x1127: { TVNODE *n = TvNode(t, (PVOID)wp); return n ? (n->State & (UINT)lp) : 0; }   /* TVM_GETITEMSTATE */
    case 0x1128: { COLORREF o = t->LineColor; t->LineColor = (COLORREF)lp; Redraw(w); return o; }
    case 0x1129: return t->LineColor;
    case 0x112C: case 0x112D: return 0;                                   /* TVM_SETEXTENDEDSTYLE */
    case 0x2005: return 0;
    case 0x2006: return !t->Ansi;
    }
    return W32DefWindowProc(w, Msg, wp, lp, TRUE);
}

/* ============================================================ tab control */
#define TCIF_TEXT 1
#define TCIF_IMAGE 2
#define TCIF_PARAM 8
#define TCIF_STATE 0x10
#define TCS_BOTTOM 2
#define TCS_BUTTONS 0x100
#define TCS_MULTILINE 0x200
#define TCS_FIXEDWIDTH 0x400
#define TCS_OWNERDRAWFIXED 0x2000
typedef struct { UINT mask; DWORD dwState, dwStateMask; PVOID pszText; int cchTextMax, iImage; LPARAM lParam; } TCITEMX;
typedef struct { PWCHAR Text; int Image; LPARAM Param; DWORD State; RECT R; } TABITEM;
typedef struct { TABITEM *Items; int Count, Cap, Sel, Focus, Hot; HIMAGELIST Iml; LONG TabH, FixedW; BOOLEAN HasFocus; int Rows; } TABCTL;

static VOID TabLayout(PW32_WND w, TABCTL *t)
{
    RECT c = CcClient(w);
    HDC dc = gdi32_CreateCompatibleDC(NULL);
    HGDIOBJ of = gdi32_SelectObject(dc, CcFont(w));
    LONG x = 2, y = 2, row = 0;
    for (int i = 0; i < t->Count; i++) {
        LONG tw = t->FixedW ? t->FixedW : CcTextWidth(dc, t->Items[i].Text) + 20 + (t->Iml && t->Items[i].Image >= 0 ? 20 : 0);
        if ((w->Style & TCS_MULTILINE) && x + tw > c.right - 2 && x > 2) { x = 2; y += t->TabH; row++; }
        t->Items[i].R = (RECT){ x, y, x + tw, y + t->TabH };
        x += tw;
    }
    t->Rows = row + 1;
    gdi32_SelectObject(dc, of);
    gdi32_DeleteDC(dc);
    if (w->Style & TCS_BOTTOM)
        for (int i = 0; i < t->Count; i++) { LONG h = t->Items[i].R.bottom - t->Items[i].R.top; t->Items[i].R.top = c.bottom - (t->Items[i].R.top + h); t->Items[i].R.bottom = t->Items[i].R.top + h; }
}
static LONG TabStripH(TABCTL *t) { return t->Rows * t->TabH + 2; }
static VOID TabPaint(PW32_WND w, TABCTL *t, HDC dc)
{
    RECT c = CcClient(w);
    HBRUSH bg = ParentBg(w, dc);
    if (bg) user32_FillRect(dc, &c, bg); else CcFill(dc, c, W32SysColor(COLOR_BTNFACE));
    BOOLEAN bottom = (w->Style & TCS_BOTTOM) != 0, buttons = (w->Style & TCS_BUTTONS) != 0;
    LONG sh = TabStripH(t);
    if (!buttons) {
        RECT body = bottom ? (RECT){ 0, 0, c.right, c.bottom - sh } : (RECT){ 0, sh, c.right, c.bottom };
        CcFill(dc, body, W32RGB(0xFF, 0xFF, 0xFF));
        CcFrame(dc, body, W32RGB(0xD9, 0xD9, 0xD9));
    }
    HGDIOBJ of = gdi32_SelectObject(dc, CcFont(w));
    gdi32_SetBkMode(dc, TRANSPARENT);
    for (int i = 0; i < t->Count; i++) {
        RECT r = t->Items[i].R;
        BOOLEAN sel = i == t->Sel;
        if (w->Style & TCS_OWNERDRAWFIXED) {
            DRAWITEMSTRUCT di = { 101 /* ODT_TAB */, (UINT)w->Id, (UINT)i, 1, sel ? 1u : 0u, w->Handle, dc, r, (ULONG_PTR)t->Items[i].Param };
            if (w->Parent) W32SendMessage(w->Parent, WM_DRAWITEM, w->Id, (LPARAM)&di, TRUE);
            continue;
        }
        if (sel && !buttons) { if (bottom) r.bottom += 2; else r.top -= 2; }
        CcFill(dc, r, sel ? W32RGB(0xFF, 0xFF, 0xFF) : i == t->Hot ? W32RGB(0xD8, 0xEA, 0xF9) : W32RGB(0xF0, 0xF0, 0xF0));
        CcFrame(dc, r, W32RGB(0xD9, 0xD9, 0xD9));
        if (sel && !buttons) CcLine(dc, r.left + 1, bottom ? r.top : r.bottom - 1, r.right - 1, bottom ? r.top : r.bottom - 1, W32RGB(0xFF, 0xFF, 0xFF));
        LONG x = r.left + 10;
        if (t->Iml && t->Items[i].Image >= 0) { CcImlDraw(t->Iml, t->Items[i].Image, dc, x, (r.top + r.bottom - 16) / 2, 0, 0, CLR_NONE, CLR_DEFAULT, 1); x += 20; }
        RECT tr = { x, r.top, r.right - 6, r.bottom };
        gdi32_SetTextColor(dc, W32SysColor(COLOR_BTNTEXT));
        if (t->Items[i].Text) W32DrawTextW(dc, t->Items[i].Text, wcslen(t->Items[i].Text), &tr, DT_SINGLELINE | DT_VCENTER | DT_LEFT, NULL);
        if (sel && t->HasFocus) { RECT f = { r.left + 3, r.top + 3, r.right - 3, r.bottom - 3 }; user32_DrawFocusRect(dc, &f); }
    }
    gdi32_SelectObject(dc, of);
}
static BOOLEAN TabSelect(PW32_WND w, TABCTL *t, int i, BOOLEAN Notify)
{
    if (i < 0 || i >= t->Count || i == t->Sel) return FALSE;
    if (Notify && CcNotifySimple(w, -552 /* TCN_SELCHANGING */)) return FALSE;
    t->Sel = t->Focus = i;
    Redraw(w);
    if (Notify) CcNotifySimple(w, -551 /* TCN_SELCHANGE */);
    return TRUE;
}
LRESULT CALLBACK CcTabProc(HWND h, UINT Msg, WPARAM wp, LPARAM lp)
{
    PW32_WND w = W32WndNoErr(h);
    if (!w) return 0;
    TABCTL *t = CcData(w, sizeof(TABCTL));
    if (!t) return W32DefWindowProc(w, Msg, wp, lp, TRUE);
    if (!t->TabH) { t->TabH = CcFontHeight(w) + 10; t->Sel = -1; t->Focus = -1; t->Hot = -1; t->Rows = 1; }
    switch (Msg) {
    case WM_NCDESTROY:
        for (int i = 0; i < t->Count; i++) CcFreeText(t->Items[i].Text);
        if (t->Items) ExFreePool(t->Items);
        CcFreeData(w);
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_GETDLGCODE: return DLGC_WANTARROWS;
    case WM_SIZE: TabLayout(w, t); Redraw(w); return 0;
    case WM_SETFONT: w->Font = (HFONT)wp; t->TabH = CcFontHeight(w) + 10; TabLayout(w, t); if (lp) Redraw(w); return 0;
    case WM_GETFONT: return (LRESULT)w->Font;
    case WM_SETFOCUS: t->HasFocus = TRUE; Redraw(w); return 0;
    case WM_KILLFOCUS: t->HasFocus = FALSE; Redraw(w); return 0;
    case WM_PAINT: case WM_PRINTCLIENT: {
        PAINTSTRUCT ps;
        HDC dc = Msg == WM_PAINT ? user32_BeginPaint(h, &ps) : (HDC)wp;
        if (dc) TabPaint(w, t, dc);
        if (Msg == WM_PAINT) user32_EndPaint(h, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        LONG mx = (SHORT)LOWORD(lp), my = (SHORT)HIWORD(lp);
        for (int i = 0; i < t->Count; i++)
            if (PtInRect(&t->Items[i].R, mx, my)) {
                if (!(w->Style & 0x8000 /* TCS_FOCUSNEVER */)) W32SetFocus(w);
                TabSelect(w, t, i, TRUE);
                CcNotifySimple(w, NM_CLICK);
                break;
            }
        return 0;
    }
    case WM_RBUTTONUP: CcNotifySimple(w, NM_RCLICK); return 0;
    case WM_MOUSEMOVE: {
        LONG mx = (SHORT)LOWORD(lp), my = (SHORT)HIWORD(lp);
        int hot = -1;
        for (int i = 0; i < t->Count; i++) if (PtInRect(&t->Items[i].R, mx, my)) hot = i;
        if (hot != t->Hot) { t->Hot = hot; Redraw(w); }
        return 0;
    }
    case WM_KEYDOWN:
        if (wp == VK_LEFT) TabSelect(w, t, t->Sel - 1, TRUE);
        else if (wp == VK_RIGHT) TabSelect(w, t, t->Sel + 1, TRUE);
        return 0;
    case 0x1302: return (LRESULT)t->Iml;                                  /* TCM_GETIMAGELIST */
    case 0x1303: { HIMAGELIST o = t->Iml; t->Iml = (HIMAGELIST)lp; TabLayout(w, t); Redraw(w); return (LRESULT)o; }
    case 0x1304: return t->Count;                                         /* TCM_GETITEMCOUNT */
    case 0x1307: case 0x133E: {                                           /* TCM_INSERTITEM */
        TCITEMX *it = (TCITEMX *)lp;
        if (!it) return -1;
        if (t->Count == t->Cap) {
            int cap = t->Cap ? t->Cap * 2 : 8;
            TABITEM *n = ExAllocatePoolZero(NonPagedPool, cap * sizeof(TABITEM), 'bT23');
            if (!n) return -1;
            if (t->Items) { memcpy(n, t->Items, t->Count * sizeof(TABITEM)); ExFreePool(t->Items); }
            t->Items = n;
            t->Cap = cap;
        }
        int i = MAX(0, MIN((int)wp, t->Count));
        memmove(&t->Items[i + 1], &t->Items[i], (t->Count - i) * sizeof(TABITEM));
        memset(&t->Items[i], 0, sizeof(TABITEM));
        t->Items[i].Text = (it->mask & TCIF_TEXT) ? CcDupText(it->pszText, Msg == 0x1307) : NULL;
        if (t->Items[i].Text == (PWCHAR)-1) t->Items[i].Text = NULL;
        t->Items[i].Image = (it->mask & TCIF_IMAGE) ? it->iImage : -1;
        t->Items[i].Param = (it->mask & TCIF_PARAM) ? it->lParam : 0;
        t->Count++;
        if (t->Sel < 0) t->Sel = t->Focus = 0;
        else if (t->Sel >= i && t->Count > 1) t->Sel++;
        TabLayout(w, t);
        Redraw(w);
        return i;
    }
    case 0x1306: case 0x133D: case 0x1305: case 0x133C: {                /* TCM_SETITEM, TCM_GETITEM */
        TCITEMX *it = (TCITEMX *)lp;
        int i = (int)wp;
        if (!it || i < 0 || i >= t->Count) return FALSE;
        BOOLEAN set = Msg == 0x1306 || Msg == 0x133D, ansi = Msg == 0x1306 || Msg == 0x1305;
        if (set) {
            if (it->mask & TCIF_TEXT) { CcFreeText(t->Items[i].Text); t->Items[i].Text = CcDupText(it->pszText, ansi); if (t->Items[i].Text == (PWCHAR)-1) t->Items[i].Text = NULL; }
            if (it->mask & TCIF_IMAGE) t->Items[i].Image = it->iImage;
            if (it->mask & TCIF_PARAM) t->Items[i].Param = it->lParam;
            TabLayout(w, t);
            Redraw(w);
        } else {
            if (it->mask & TCIF_TEXT) CcGiveText(t->Items[i].Text, it->pszText, it->cchTextMax, ansi);
            if (it->mask & TCIF_IMAGE) it->iImage = t->Items[i].Image;
            if (it->mask & TCIF_PARAM) it->lParam = t->Items[i].Param;
            if (it->mask & TCIF_STATE) it->dwState = i == t->Sel ? 1 : 0;
        }
        return TRUE;
    }
    case 0x1308: {                                                        /* TCM_DELETEITEM */
        int i = (int)wp;
        if (i < 0 || i >= t->Count) return FALSE;
        CcFreeText(t->Items[i].Text);
        memmove(&t->Items[i], &t->Items[i + 1], (t->Count - i - 1) * sizeof(TABITEM));
        t->Count--;
        if (t->Sel >= t->Count) t->Sel = t->Count - 1;
        TabLayout(w, t);
        Redraw(w);
        return TRUE;
    }
    case 0x1309:                                                          /* TCM_DELETEALLITEMS */
        for (int i = 0; i < t->Count; i++) CcFreeText(t->Items[i].Text);
        t->Count = 0;
        t->Sel = t->Focus = -1;
        Redraw(w);
        return TRUE;
    case 0x130A: if (lp && (int)wp >= 0 && (int)wp < t->Count) { *(RECT *)lp = t->Items[wp].R; return TRUE; } return FALSE;   /* TCM_GETITEMRECT */
    case 0x130B: return t->Sel;                                           /* TCM_GETCURSEL */
    case 0x130C: { int o = t->Sel; if ((int)wp >= 0 && (int)wp < t->Count) { t->Sel = t->Focus = (int)wp; Redraw(w); } return o; }   /* TCM_SETCURSEL */
    case 0x132F: return t->Focus;
    case 0x1330: TabSelect(w, t, (int)wp, TRUE); return 0;               /* TCM_SETCURFOCUS */
    case 0x130D: {                                                        /* TCM_HITTEST */
        typedef struct { POINT pt; UINT flags; } TCHITTESTINFO;
        TCHITTESTINFO *hi = (TCHITTESTINFO *)lp;
        if (!hi) return -1;
        for (int i = 0; i < t->Count; i++) if (PtInRect(&t->Items[i].R, hi->pt.x, hi->pt.y)) { hi->flags = 6; return i; }
        hi->flags = 1;
        return -1;
    }
    case 0x1328: {                                                        /* TCM_ADJUSTRECT */
        RECT *r = (RECT *)lp;
        if (!r) return 0;
        LONG sh = (w->Style & TCS_BUTTONS) ? TabStripH(t) + 2 : TabStripH(t);
        if (wp) { r->left -= 4; r->right += 4; if (w->Style & TCS_BOTTOM) { r->top -= 4; r->bottom += sh + 2; } else { r->top -= sh + 2; r->bottom += 4; } }
        else { r->left += 4; r->right -= 4; if (w->Style & TCS_BOTTOM) { r->top += 4; r->bottom -= sh + 2; } else { r->top += sh + 2; r->bottom -= 4; } }
        return 0;
    }
    case 0x1329: { LRESULT o = MAKELONG(t->FixedW, t->TabH); if (LOWORD(lp)) t->FixedW = LOWORD(lp); if (HIWORD(lp)) t->TabH = HIWORD(lp); TabLayout(w, t); Redraw(w); return o; }   /* TCM_SETITEMSIZE */
    case 0x132C: return t->Rows;
    case 0x130E: case 0x132A: case 0x132B: case 0x132D: case 0x132E: case 0x1331: case 0x1332: case 0x1333: case 0x1334: case 0x1335: return 0;
    }
    return W32DefWindowProc(w, Msg, wp, lp, TRUE);
}

/* ============================================================ toolbar */
typedef struct { int iBitmap, idCommand; BYTE fsState, fsStyle, bReserved[2]; DWORD_PTR dwData; INT_PTR iString; } TBBUTTONX;
#define TBSTATE_CHECKED 1
#define TBSTATE_PRESSED 2
#define TBSTATE_ENABLED 4
#define TBSTATE_HIDDEN 8
#define TBSTATE_INDETERMINATE 0x10
#define TBSTATE_WRAP 0x20
#define BTNS_SEP 1
#define BTNS_CHECK 2
#define BTNS_GROUP 4
#define BTNS_DROPDOWN 8
#define BTNS_AUTOSIZE 0x10
#define BTNS_SHOWTEXT 0x40
#define BTNS_WHOLEDROPDOWN 0x80
#define TBSTYLE_FLAT 0x800
#define TBSTYLE_LIST 0x1000
#define TBSTYLE_WRAPABLE 0x200
#define CCS_NORESIZE 4
#define CCS_NOPARENTALIGN 8
#define CCS_BOTTOM 3
#define CCS_VERT 0x80

typedef struct { int Image, Id; BYTE State, Style; DWORD_PTR Data; PWCHAR Text; RECT R; } TBTN;
typedef struct {
    TBTN *B;
    int Count, Cap;
    PWCHAR Strings[64];
    int StringCount;
    HIMAGELIST Iml, Hot, Disabled, Own;      /* Own: built from TB_ADDBITMAP */
    LONG BtnW, BtnH, BmpW, BmpH;
    int Pressed, HotBtn;
    BOOLEAN Ansi;
    DWORD ExStyle;
    HWND Notify;
} TOOLBAR;

static LPCWSTR TbText(TOOLBAR *t, TBTN *b) { return b->Text; }
static VOID TbLayout(PW32_WND w, TOOLBAR *t)
{
    HDC dc = gdi32_CreateCompatibleDC(NULL);
    HGDIOBJ of = gdi32_SelectObject(dc, CcFont(w));
    BOOLEAN list = (w->Style & TBSTYLE_LIST) != 0;
    LONG th = CcFontHeight(w);
    BOOLEAN anyText = FALSE;
    for (int i = 0; i < t->Count; i++) if (t->B[i].Text && (!list || (t->B[i].Style & BTNS_SHOWTEXT) || !(t->ExStyle & 8 /* TBSTYLE_EX_MIXEDBUTTONS */))) anyText = TRUE;
    LONG bh = MAX(t->BtnH, t->BmpH + 7 + (anyText && !list ? th + 2 : 0));
    RECT c = w->Parent ? CcClient(w->Parent) : CcClient(w);
    LONG x = 0, y = 2, maxX = c.right;
    for (int i = 0; i < t->Count; i++) {
        TBTN *b = &t->B[i];
        if (b->State & TBSTATE_HIDDEN) { b->R = (RECT){ 0, 0, 0, 0 }; continue; }
        LONG bw;
        if (b->Style & BTNS_SEP) bw = b->Image > 0 ? b->Image : 8;
        else {
            bw = t->BmpW + 8;
            LPCWSTR s = TbText(t, b);
            if (s && anyText) { LONG tw = CcTextWidth(dc, s) + 8; bw = list ? bw + tw : MAX(bw, tw); }
            if (!(b->Style & BTNS_AUTOSIZE) && !list) bw = MAX(bw, t->BtnW);
            if (b->Style & BTNS_DROPDOWN) bw += 12;
        }
        if ((w->Style & TBSTYLE_WRAPABLE) && x + bw > maxX && x > 0) { x = 0; y += bh + 2; }
        b->R = (RECT){ x, y, x + bw, y + bh };
        x += bw;
        if (b->State & TBSTATE_WRAP) { x = 0; y += bh + 2; }
    }
    gdi32_SelectObject(dc, of);
    gdi32_DeleteDC(dc);
    if (!(w->Style & (CCS_NORESIZE | CCS_NOPARENTALIGN)) && w->Parent) {
        LONG h = y + bh + 2;
        RECT r = ((w->Style & 3) == CCS_BOTTOM) ? (RECT){ 0, c.bottom - h, c.right, c.bottom } : (RECT){ 0, 0, c.right, h };
        if (memcmp(&r, &w->Rect, sizeof(r))) W32SetWindowRect(w, r, TRUE);
    }
}
static VOID TbPaint(PW32_WND w, TOOLBAR *t, HDC dc)
{
    RECT c = CcClient(w);
    HBRUSH bg = ParentBg(w, dc);
    if (bg) user32_FillRect(dc, &c, bg); else CcFill(dc, c, W32SysColor(COLOR_BTNFACE));
    HGDIOBJ of = gdi32_SelectObject(dc, CcFont(w));
    gdi32_SetBkMode(dc, TRANSPARENT);
    BOOLEAN list = (w->Style & TBSTYLE_LIST) != 0;
    HIMAGELIST iml = t->Iml ? t->Iml : t->Own;
    for (int i = 0; i < t->Count; i++) {
        TBTN *b = &t->B[i];
        if (b->State & TBSTATE_HIDDEN) continue;
        RECT r = b->R;
        if (b->Style & BTNS_SEP) { LONG mx = (r.left + r.right) / 2; CcLine(dc, mx, r.top + 3, mx, r.bottom - 3, W32RGB(0xC8, 0xC8, 0xC8)); continue; }
        BOOLEAN en = (b->State & TBSTATE_ENABLED) != 0, down = (b->State & (TBSTATE_PRESSED | TBSTATE_CHECKED)) || t->Pressed == i;
        if (down) { CcFill(dc, r, W32RGB(0xCC, 0xE4, 0xF7)); CcFrame(dc, r, W32RGB(0x99, 0xCC, 0xFF)); }
        else if (t->HotBtn == i && en) { CcFill(dc, r, W32RGB(0xE5, 0xF3, 0xFF)); CcFrame(dc, r, W32RGB(0xCC, 0xE8, 0xFF)); }
        LONG ix = list ? r.left + 4 : (r.left + r.right - t->BmpW) / 2 - ((b->Style & BTNS_DROPDOWN) ? 6 : 0);
        LONG iy = list ? (r.top + r.bottom - t->BmpH) / 2 : r.top + 3;
        if (iml && b->Image >= 0) {
            HIMAGELIST use = !en && t->Disabled ? t->Disabled : (t->HotBtn == i && t->Hot ? t->Hot : iml);
            CcImlDraw(use, b->Image, dc, ix, iy, 0, 0, CLR_NONE, CLR_DEFAULT, 1);
        }
        LPCWSTR s = TbText(t, b);
        if (s) {
            gdi32_SetTextColor(dc, en ? W32SysColor(COLOR_BTNTEXT) : W32RGB(0xA0, 0xA0, 0xA0));
            RECT tr = list ? (RECT){ ix + t->BmpW + 4, r.top, r.right - 2, r.bottom } : (RECT){ r.left + 2, iy + t->BmpH + 1, r.right - 2, r.bottom - 1 };
            CcText(dc, s, tr, DT_SINGLELINE | (list ? DT_VCENTER | DT_LEFT : DT_CENTER | DT_TOP) | DT_END_ELLIPSIS);
        }
        if (b->Style & BTNS_DROPDOWN) CcArrow(dc, r.right - 7, (r.top + r.bottom) / 2, 1, 3, W32RGB(0x40, 0x40, 0x40));
    }
    gdi32_SelectObject(dc, of);
}
static int TbIndex(TOOLBAR *t, int Id) { for (int i = 0; i < t->Count; i++) if (t->B[i].Id == Id) return i; return -1; }
static BOOLEAN TbAdd(PW32_WND w, TOOLBAR *t, int At, const TBBUTTONX *src, int n, BOOLEAN Ansi)
{
    if (t->Count + n > t->Cap) {
        int cap = MAX(t->Count + n, t->Cap * 2 + 8);
        TBTN *nb = ExAllocatePoolZero(NonPagedPool, cap * sizeof(TBTN), 'bT23');
        if (!nb) return FALSE;
        if (t->B) { memcpy(nb, t->B, t->Count * sizeof(TBTN)); ExFreePool(t->B); }
        t->B = nb;
        t->Cap = cap;
    }
    if (At < 0 || At > t->Count) At = t->Count;
    memmove(&t->B[At + n], &t->B[At], (t->Count - At) * sizeof(TBTN));
    for (int k = 0; k < n; k++) {
        TBTN *b = &t->B[At + k];
        memset(b, 0, sizeof(*b));
        b->Image = src[k].iBitmap;
        b->Id = src[k].idCommand;
        b->State = src[k].fsState;
        b->Style = src[k].fsStyle;
        b->Data = src[k].dwData;
        INT_PTR s = src[k].iString;
        if (s >= 0 && s < t->StringCount) b->Text = CcDupW(t->Strings[s]);
        else if (s > 0xFFFF) b->Text = Ansi ? CcDupA((LPCSTR)s) : CcDupW((LPCWSTR)s);
    }
    t->Count += n;
    TbLayout(w, t);
    Redraw(w);
    return TRUE;
}
static VOID TbClick(PW32_WND w, TOOLBAR *t, int i)
{
    TBTN *b = &t->B[i];
    if (b->Style & BTNS_CHECK) {
        if ((b->Style & BTNS_GROUP) == BTNS_GROUP) {
            for (int k = i - 1; k >= 0 && (t->B[k].Style & BTNS_GROUP) == BTNS_GROUP; k--) t->B[k].State &= ~TBSTATE_CHECKED;
            for (int k = i + 1; k < t->Count && (t->B[k].Style & BTNS_GROUP) == BTNS_GROUP; k++) t->B[k].State &= ~TBSTATE_CHECKED;
            b->State |= TBSTATE_CHECKED;
        } else b->State ^= TBSTATE_CHECKED;
    }
    Redraw(w);
    PW32_WND n = W32WndNoErr(t->Notify);
    if (!n) n = w->Parent;
    if (n) W32SendMessage(n, WM_COMMAND, MAKEWPARAM(b->Id, 0), (LPARAM)w->Handle, TRUE);
}
LRESULT CALLBACK CcToolbarProc(HWND h, UINT Msg, WPARAM wp, LPARAM lp)
{
    PW32_WND w = W32WndNoErr(h);
    if (!w) return 0;
    TOOLBAR *t = CcData(w, sizeof(TOOLBAR));
    if (!t) return W32DefWindowProc(w, Msg, wp, lp, TRUE);
    if (!t->BmpW) { t->BmpW = 16; t->BmpH = 15; t->BtnW = 24; t->BtnH = 22; t->Pressed = t->HotBtn = -1; t->Ansi = !CcParentUnicode(w); t->Notify = w->Parent ? w->Parent->Handle : NULL; }
    LONG mx = (SHORT)LOWORD(lp), my = (SHORT)HIWORD(lp);
    switch (Msg) {
    case WM_NCDESTROY:
        for (int i = 0; i < t->Count; i++) CcFreeText(t->B[i].Text);
        for (int i = 0; i < t->StringCount; i++) CcFreeText(t->Strings[i]);
        if (t->B) ExFreePool(t->B);
        CcFreeData(w);
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_SIZE: return 0;
    case WM_PAINT: case WM_PRINTCLIENT: {
        PAINTSTRUCT ps;
        HDC dc = Msg == WM_PAINT ? user32_BeginPaint(h, &ps) : (HDC)wp;
        if (dc) TbPaint(w, t, dc);
        if (Msg == WM_PAINT) user32_EndPaint(h, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: {
        for (int i = 0; i < t->Count; i++) {
            TBTN *b = &t->B[i];
            if ((b->Style & BTNS_SEP) || !(b->State & TBSTATE_ENABLED) || (b->State & TBSTATE_HIDDEN) || !PtInRect(&b->R, mx, my)) continue;
            if ((b->Style & BTNS_DROPDOWN) && ((b->Style & BTNS_WHOLEDROPDOWN) || mx >= b->R.right - 12)) {
                typedef struct { NMHDR hdr; int iItem; TBBUTTONX tbButton; int cchText; LPWSTR pszText; RECT rcButton; } NMTOOLBARX;
                NMTOOLBARX nm;
                memset(&nm, 0, sizeof(nm));
                nm.iItem = b->Id;
                nm.rcButton = b->R;
                t->Pressed = i;
                Redraw(w);
                CcNotify(w, -710 /* TBN_DROPDOWN */, &nm.hdr);
                t->Pressed = -1;
                Redraw(w);
                return 0;
            }
            t->Pressed = i;
            W32SetCapture(w);
            Redraw(w);
            break;
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        int hot = -1;
        for (int i = 0; i < t->Count; i++) if (!(t->B[i].Style & BTNS_SEP) && PtInRect(&t->B[i].R, mx, my)) hot = i;
        if (hot != t->HotBtn) { t->HotBtn = hot; Redraw(w); }
        return 0;
    }
    case WM_LBUTTONUP:
        if (t->Pressed >= 0) {
            int i = t->Pressed;
            t->Pressed = -1;
            W32ReleaseCapture();
            if (PtInRect(&t->B[i].R, mx, my)) TbClick(w, t, i); else Redraw(w);
        }
        return 0;
    case WM_CAPTURECHANGED: if (t->Pressed >= 0) { t->Pressed = -1; Redraw(w); } return 0;
    case WM_RBUTTONUP: CcNotifySimple(w, NM_RCLICK); return 0;
    case 0x41E: return 0;                                                 /* TB_BUTTONSTRUCTSIZE */
    case 0x414: case 0x444: return TbAdd(w, t, -1, (TBBUTTONX *)lp, (int)wp, Msg == 0x414);   /* TB_ADDBUTTONS */
    case 0x415: case 0x443: return TbAdd(w, t, (int)wp, (TBBUTTONX *)lp, 1, Msg == 0x415);    /* TB_INSERTBUTTON */
    case 0x416: {                                                         /* TB_DELETEBUTTON */
        int i = (int)wp;
        if (i < 0 || i >= t->Count) return FALSE;
        CcFreeText(t->B[i].Text);
        memmove(&t->B[i], &t->B[i + 1], (t->Count - i - 1) * sizeof(TBTN));
        t->Count--;
        TbLayout(w, t);
        Redraw(w);
        return TRUE;
    }
    case 0x417: {                                                         /* TB_GETBUTTON */
        int i = (int)wp;
        TBBUTTONX *o = (TBBUTTONX *)lp;
        if (!o || i < 0 || i >= t->Count) return FALSE;
        memset(o, 0, sizeof(*o));
        o->iBitmap = t->B[i].Image; o->idCommand = t->B[i].Id; o->fsState = t->B[i].State; o->fsStyle = t->B[i].Style; o->dwData = t->B[i].Data;
        return TRUE;
    }
    case 0x418: return t->Count;                                          /* TB_BUTTONCOUNT */
    case 0x419: return TbIndex(t, (int)wp);                               /* TB_COMMANDTOINDEX */
    case 0x401: case 0x402: case 0x403: case 0x404: case 0x405: case 0x406: {   /* enable/check/press/hide/indeterminate/mark */
        int i = TbIndex(t, (int)wp);
        if (i < 0) return FALSE;
        BYTE bit = Msg == 0x401 ? TBSTATE_ENABLED : Msg == 0x402 ? TBSTATE_CHECKED : Msg == 0x403 ? TBSTATE_PRESSED : Msg == 0x404 ? TBSTATE_HIDDEN : Msg == 0x405 ? TBSTATE_INDETERMINATE : 0x80;
        if (LOWORD(lp)) t->B[i].State |= bit; else t->B[i].State &= ~bit;
        if (Msg == 0x404) TbLayout(w, t);
        Redraw(w);
        return TRUE;
    }
    case 0x409: { int i = TbIndex(t, (int)wp); return i >= 0 ? (t->B[i].State & TBSTATE_ENABLED) != 0 : FALSE; }
    case 0x40A: { int i = TbIndex(t, (int)wp); return i >= 0 ? (t->B[i].State & TBSTATE_CHECKED) != 0 : FALSE; }
    case 0x40B: { int i = TbIndex(t, (int)wp); return i >= 0 ? (t->B[i].State & TBSTATE_PRESSED) != 0 : FALSE; }
    case 0x40C: { int i = TbIndex(t, (int)wp); return i >= 0 ? (t->B[i].State & TBSTATE_HIDDEN) != 0 : FALSE; }
    case 0x411: { int i = TbIndex(t, (int)wp); if (i < 0) return FALSE; t->B[i].State = (BYTE)lp; TbLayout(w, t); Redraw(w); return TRUE; }   /* TB_SETSTATE */
    case 0x412: { int i = TbIndex(t, (int)wp); return i >= 0 ? t->B[i].State : -1; }   /* TB_GETSTATE */
    case 0x413: {                                                         /* TB_ADDBITMAP */
        typedef struct { HINSTANCE hInst; UINT_PTR nID; } TBADDBITMAP;
        TBADDBITMAP *ab = (TBADDBITMAP *)lp;
        if (!ab) return -1;
        if (!t->Own) t->Own = comctl32_ImageList_Create(t->BmpW, t->BmpH, 0x21, 16, 16);
        int first = comctl32_ImageList_GetImageCount(t->Own);
        if ((LONG_PTR)ab->hInst == -1) {
            /* the standard images (IDB_STD_*): blank placeholders, as many as asked for */
            int n = (int)wp ? (int)wp : 15;
            HBITMAP bm = gdi32_CreateCompatibleBitmap(NULL, t->BmpW * n, t->BmpH);
            comctl32_ImageList_AddMasked(t->Own, bm, W32RGB(0, 0, 0));
            gdi32_DeleteObject(bm);
            return first;
        }
        HBITMAP bm = ab->hInst ? W32LoadBitmap(ab->hInst, (LPCWSTR)ab->nID) : (HBITMAP)ab->nID;
        if (!bm) return -1;
        comctl32_ImageList_AddMasked(t->Own, bm, W32RGB(0xC0, 0xC0, 0xC0));
        if (ab->hInst) gdi32_DeleteObject(bm);
        TbLayout(w, t);
        Redraw(w);
        return first;
    }
    case 0x432: return 0;                                                 /* TB_LOADIMAGES */
    case 0x41C: case 0x44D: {                                             /* TB_ADDSTRING */
        int first = t->StringCount;
        if (!lp) return -1;
        if (wp && IS_INTRESOURCE(lp)) return -1;
        if (Msg == 0x41C) { for (LPCSTR s = (LPCSTR)lp; *s && t->StringCount < 64; s += strlen(s) + 1) t->Strings[t->StringCount++] = CcDupA(s); }
        else { for (LPCWSTR s = (LPCWSTR)lp; *s && t->StringCount < 64; s += wcslen(s) + 1) t->Strings[t->StringCount++] = CcDupW(s); }
        return first;
    }
    case 0x41D: case 0x433: {                                             /* TB_GETITEMRECT, TB_GETRECT */
        int i = Msg == 0x41D ? (int)wp : TbIndex(t, (int)wp);
        if (!lp || i < 0 || i >= t->Count) return FALSE;
        *(RECT *)lp = t->B[i].R;
        return TRUE;
    }
    case 0x41F: t->BtnW = LOWORD(lp); t->BtnH = HIWORD(lp); TbLayout(w, t); return TRUE;   /* TB_SETBUTTONSIZE */
    case 0x43A: return MAKELONG(t->Count ? t->B[0].R.right - t->B[0].R.left : t->BtnW, t->Count ? t->B[0].R.bottom - t->B[0].R.top : t->BtnH);
    case 0x420: t->BmpW = LOWORD(lp); t->BmpH = HIWORD(lp); TbLayout(w, t); return TRUE;   /* TB_SETBITMAPSIZE */
    case 0x421: TbLayout(w, t); Redraw(w); return 0;                     /* TB_AUTOSIZE */
    case 0x430: { HIMAGELIST o = t->Iml; t->Iml = (HIMAGELIST)lp; if (lp) { int cx, cy; comctl32_ImageList_GetIconSize((HIMAGELIST)lp, &cx, &cy); t->BmpW = cx; t->BmpH = cy; } TbLayout(w, t); Redraw(w); return (LRESULT)o; }
    case 0x431: return (LRESULT)t->Iml;
    case 0x434: { HIMAGELIST o = t->Hot; t->Hot = (HIMAGELIST)lp; return (LRESULT)o; }
    case 0x435: return (LRESULT)t->Hot;
    case 0x436: { HIMAGELIST o = t->Disabled; t->Disabled = (HIMAGELIST)lp; return (LRESULT)o; }
    case 0x437: return (LRESULT)t->Disabled;
    case 0x438: w->Style = (w->Style & 0xFFFF0000u) | ((DWORD)lp & 0xFFFF); TbLayout(w, t); Redraw(w); return 0;   /* TB_SETSTYLE */
    case 0x439: return w->Style & 0xFFFF;
    case 0x454: { DWORD o = t->ExStyle; t->ExStyle = (DWORD)lp; TbLayout(w, t); Redraw(w); return o; }
    case 0x455: return t->ExStyle;
    case 0x425: { HWND o = t->Notify; t->Notify = (HWND)wp; return (LRESULT)o; }   /* TB_SETPARENT */
    case 0x428: return 1;                                                 /* TB_GETROWS */
    case 0x427: return 0;
    case 0x42A: { int i = (int)wp; if (i < 0 || i >= t->Count) return FALSE; t->B[i].Id = (int)lp; return TRUE; }   /* TB_SETCMDID */
    case 0x42B: { int i = TbIndex(t, (int)wp); if (i < 0) return FALSE; t->B[i].Image = (int)lp; Redraw(w); return TRUE; }   /* TB_CHANGEBITMAP */
    case 0x42C: { int i = TbIndex(t, (int)wp); return i >= 0 ? t->B[i].Image : -1; }
    case 0x42D: case 0x44B: { int i = TbIndex(t, (int)wp); if (i < 0) return -1; LPCWSTR s = t->B[i].Text ? t->B[i].Text : L""; if (lp) CcGiveText(s, (PVOID)lp, 256, Msg == 0x42D); return wcslen(s); }
    case 0x43F: case 0x441: case 0x440: case 0x442: {                    /* TB_GET/SETBUTTONINFO */
        typedef struct { UINT cbSize, dwMask; int idCommand, iImage; BYTE fsState, fsStyle; WORD cx; DWORD_PTR lParam; PVOID pszText; int cchText; } TBBUTTONINFOX;
        TBBUTTONINFOX *bi = (TBBUTTONINFOX *)lp;
        if (!bi) return -1;
        int i = (bi->dwMask & 0x80000000 /* TBIF_BYINDEX */) ? (int)wp : TbIndex(t, (int)wp);
        if (i < 0 || i >= t->Count) return -1;
        TBTN *b = &t->B[i];
        BOOLEAN set = Msg == 0x440 || Msg == 0x442, ansi = Msg == 0x441 || Msg == 0x442;
        if (set) {
            if (bi->dwMask & 1) b->Image = bi->iImage;
            if (bi->dwMask & 2) { CcFreeText(b->Text); b->Text = bi->pszText ? (ansi ? CcDupA(bi->pszText) : CcDupW(bi->pszText)) : NULL; }
            if (bi->dwMask & 4) b->State = bi->fsState;
            if (bi->dwMask & 8) b->Style = bi->fsStyle;
            if (bi->dwMask & 0x10) b->Data = bi->lParam;
            if (bi->dwMask & 0x20) b->Id = bi->idCommand;
            TbLayout(w, t);
            Redraw(w);
            return TRUE;
        }
        if (bi->dwMask & 1) bi->iImage = b->Image;
        if (bi->dwMask & 2) CcGiveText(b->Text, bi->pszText, bi->cchText, ansi);
        if (bi->dwMask & 4) bi->fsState = b->State;
        if (bi->dwMask & 8) bi->fsStyle = b->Style;
        if (bi->dwMask & 0x10) bi->lParam = b->Data;
        if (bi->dwMask & 0x20) bi->idCommand = b->Id;
        if (bi->dwMask & 0x40) bi->cx = (WORD)(b->R.right - b->R.left);
        return i;
    }
    case 0x445: {                                                         /* TB_HITTEST */
        POINT *p = (POINT *)lp;
        if (!p) return -1;
        for (int i = 0; i < t->Count; i++) if (PtInRect(&t->B[i].R, p->x, p->y)) return (t->B[i].Style & BTNS_SEP) ? -i - 1 : i;
        return -t->Count - 1;
    }
    case 0x447: return t->HotBtn;
    case 0x448: { int o = t->HotBtn; t->HotBtn = (int)wp; Redraw(w); return o; }
    case 0x453: {                                                         /* TB_GETMAXSIZE */
        SIZE *s = (SIZE *)lp;
        if (!s) return FALSE;
        s->cx = t->Count ? t->B[t->Count - 1].R.right : 0;
        s->cy = t->Count ? t->B[t->Count - 1].R.bottom : t->BtnH;
        return TRUE;
    }
    case 0x423: case 0x424: case 0x41A: case 0x41B: case 0x42E: case 0x42F: case 0x43B: case 0x43C: case 0x446: case 0x449: case 0x456: case 0x457: return 0;
    }
    return W32DefWindowProc(w, Msg, wp, lp, TRUE);
}
HWND WINAPI comctl32_CreateToolbarEx(HWND Parent, DWORD Style, UINT Id, int nBitmaps, HINSTANCE BmInst, UINT_PTR BmId, const TBBUTTONX *Buttons,
                                     int nButtons, int dxButton, int dyButton, int dxBitmap, int dyBitmap, UINT StructSize)
{
    UNREFERENCED_PARAMETER(StructSize);
    HWND h = user32_CreateWindowExW(0, L"ToolbarWindow32", NULL, Style, 0, 0, 100, 30, Parent, (HMENU)(ULONG_PTR)Id, NULL, NULL);
    if (!h) return NULL;
    if (dxBitmap && dyBitmap) user32_SendMessageW(h, 0x420, 0, MAKELONG(dxBitmap, dyBitmap));
    if (dxButton && dyButton) user32_SendMessageW(h, 0x41F, 0, MAKELONG(dxButton, dyButton));
    struct { HINSTANCE hInst; UINT_PTR nID; } ab = { BmInst, BmId };
    if (nBitmaps > 0) user32_SendMessageW(h, 0x413, nBitmaps, (LPARAM)&ab);
    if (Buttons && nButtons > 0) user32_SendMessageW(h, 0x414, nButtons, (LPARAM)Buttons);
    return h;
}
HWND WINAPI comctl32_CreateToolbar(HWND Parent, DWORD Style, UINT Id, int nBitmaps, HINSTANCE BmInst, UINT_PTR BmId, const TBBUTTONX *Buttons, int n)
{
    return comctl32_CreateToolbarEx(Parent, Style, Id, nBitmaps, BmInst, BmId, Buttons, n, 0, 0, 0, 0, sizeof(TBBUTTONX));
}
HBITMAP WINAPI comctl32_CreateMappedBitmap(HINSTANCE Inst, INT_PTR Id, UINT Flags, PVOID Map, int n)
{
    UNREFERENCED_PARAMETER(Flags); UNREFERENCED_PARAMETER(Map); UNREFERENCED_PARAMETER(n);
    return W32LoadBitmap(Inst, (LPCWSTR)Id);
}

/* ============================================================ rebar: bands stacked, each child laid along its row */
typedef struct { UINT cbSize, fMask, fStyle; COLORREF clrFore, clrBack; PVOID lpText; UINT cch; int iImage; HWND hwndChild; UINT cxMinChild, cyMinChild, cx; HBITMAP hbmBack; UINT wID, cyChild, cyMaxChild, cyIntegral, cxIdeal; LPARAM lParam; UINT cxHeader; } REBARBANDINFOX;
typedef struct { HWND Child; UINT Id, Style; LONG MinH, Cx; LPARAM Param; PWCHAR Text; } RBAND;
typedef struct { RBAND Bands[16]; int Count; LONG LastH; } REBAR;
static VOID RbLayout(PW32_WND w, REBAR *r)
{
    RECT pc = w->Parent ? CcClient(w->Parent) : CcClient(w);
    LONG y = 0;
    for (int i = 0; i < r->Count; i++) {
        RBAND *b = &r->Bands[i];
        if (b->Style & 8 /* RBBS_HIDDEN */) continue;
        LONG h = MAX(b->MinH, 22);
        PW32_WND c = W32WndNoErr(b->Child);
        if (c) {
            RECT cr = { 4, y + 1, pc.right - 2, y + 1 + h };
            W32SetWindowRect(c, cr, TRUE);
        }
        y += h + 2;
    }
    if (!(w->Style & (CCS_NORESIZE | CCS_NOPARENTALIGN)) && w->Parent) {
        RECT rr = { 0, 0, pc.right, y };
        if (memcmp(&rr, &w->Rect, sizeof(rr))) W32SetWindowRect(w, rr, TRUE);
    }
    if (y != r->LastH) { r->LastH = y; CcNotifySimple(w, -831 /* RBN_HEIGHTCHANGE */); }
}
LRESULT CALLBACK CcRebarProc(HWND h, UINT Msg, WPARAM wp, LPARAM lp)
{
    PW32_WND w = W32WndNoErr(h);
    if (!w) return 0;
    REBAR *r = CcData(w, sizeof(REBAR));
    if (!r) return W32DefWindowProc(w, Msg, wp, lp, TRUE);
    switch (Msg) {
    case WM_NCDESTROY: for (int i = 0; i < r->Count; i++) CcFreeText(r->Bands[i].Text); CcFreeData(w); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = user32_BeginPaint(h, &ps);
        if (dc) { RECT c = CcClient(w); CcFill(dc, c, W32SysColor(COLOR_BTNFACE)); }
        user32_EndPaint(h, &ps);
        return 0;
    }
    case WM_SIZE: return 0;
    case WM_NOTIFY: case WM_COMMAND: return w->Parent ? W32SendMessage(w->Parent, Msg, wp, lp, TRUE) : 0;   /* bands' children talk to the rebar's parent */
    case 0x401: case 0x40A: case 0x406: case 0x40B: {                     /* RB_INSERTBAND, RB_SETBANDINFO */
        REBARBANDINFOX *bi = (REBARBANDINFOX *)lp;
        if (!bi) return FALSE;
        BOOLEAN ins = Msg == 0x401 || Msg == 0x40A, ansi = Msg == 0x401 || Msg == 0x406;
        int i = (int)wp;
        if (ins) {
            if (r->Count >= 16) return FALSE;
            if (i < 0 || i > r->Count) i = r->Count;
            memmove(&r->Bands[i + 1], &r->Bands[i], (r->Count - i) * sizeof(RBAND));
            memset(&r->Bands[i], 0, sizeof(RBAND));
            r->Count++;
        } else if (i < 0 || i >= r->Count) return FALSE;
        RBAND *b = &r->Bands[i];
        if (bi->fMask & 0x10) { b->Child = bi->hwndChild; PW32_WND c = W32WndNoErr(b->Child); if (c) user32_SetParent(b->Child, h); }
        if (bi->fMask & 0x20) b->MinH = bi->cyMinChild;
        if (bi->fMask & 0x40) b->Cx = bi->cx;
        if (bi->fMask & 1) b->Style = bi->fStyle;
        if (bi->fMask & 0x100) b->Id = bi->wID;
        if (bi->fMask & 0x400) b->Param = bi->lParam;
        if (bi->fMask & 4) { CcFreeText(b->Text); b->Text = bi->lpText ? (ansi ? CcDupA(bi->lpText) : CcDupW(bi->lpText)) : NULL; }
        RbLayout(w, r);
        Redraw(w);
        return TRUE;
    }
    case 0x402: {                                                         /* RB_DELETEBAND */
        int i = (int)wp;
        if (i < 0 || i >= r->Count) return FALSE;
        CcFreeText(r->Bands[i].Text);
        memmove(&r->Bands[i], &r->Bands[i + 1], (r->Count - i - 1) * sizeof(RBAND));
        r->Count--;
        RbLayout(w, r);
        return TRUE;
    }
    case 0x40C: return r->Count;                                          /* RB_GETBANDCOUNT */
    case 0x40D: return r->Count;                                          /* RB_GETROWCOUNT */
    case 0x40E: return (int)wp < r->Count ? MAX(r->Bands[wp].MinH, 22) + 2 : 0;
    case 0x41B: return r->LastH;                                          /* RB_GETBARHEIGHT */
    case 0x410: { for (int i = 0; i < r->Count; i++) if (r->Bands[i].Id == (UINT)wp) return i; return -1; }   /* RB_IDTOINDEX */
    case 0x41C: case 0x405: {                                             /* RB_GETBANDINFO */
        REBARBANDINFOX *bi = (REBARBANDINFOX *)lp;
        int i = (int)wp;
        if (!bi || i < 0 || i >= r->Count) return FALSE;
        if (bi->fMask & 0x10) bi->hwndChild = r->Bands[i].Child;
        if (bi->fMask & 0x20) bi->cyMinChild = r->Bands[i].MinH;
        if (bi->fMask & 0x40) bi->cx = r->Bands[i].Cx;
        if (bi->fMask & 1) bi->fStyle = r->Bands[i].Style;
        if (bi->fMask & 0x100) bi->wID = r->Bands[i].Id;
        if (bi->fMask & 0x400) bi->lParam = r->Bands[i].Param;
        return TRUE;
    }
    case 0x404: case 0x403: return TRUE;                                  /* RB_SETBARINFO, RB_GETBARINFO */
    case 0x423: { int i = (int)wp; if (i < 0 || i >= r->Count) return FALSE; if (lp) r->Bands[i].Style &= ~8u; else r->Bands[i].Style |= 8; RbLayout(w, r); return TRUE; }   /* RB_SHOWBAND */
    case 0x41E: case 0x41F: case 0x420: case 0x421: case 0x422: case 0x424: case 0x425: case 0x426: case 0x427: return 0;
    }
    return W32DefWindowProc(w, Msg, wp, lp, TRUE);
}

/* ============================================================ property sheets */
#define PSH_PROPSHEETPAGE 0x8
#define PSH_WIZARD 0x20
#define PSH_USEPSTARTPAGE 0x40
#define PSH_NOAPPLYNOW 0x80
#define PSH_USECALLBACK 0x100
#define PSH_MODELESS 0x400
#define PSH_WIZARD97 0x2000
#define PSH_AEROWIZARD 0x4000
#define PSP_DLGINDIRECT 1
#define PSP_USETITLE 8
#define PSP_USECALLBACK 0x80
#define PSN_SETACTIVE (-200)
#define PSN_KILLACTIVE (-201)
#define PSN_APPLY (-202)
#define PSN_RESET (-203)
#define PSN_WIZBACK (-206)
#define PSN_WIZNEXT (-207)
#define PSN_WIZFINISH (-208)
#define PSN_QUERYCANCEL (-209)

typedef struct {
    DWORD dwSize, dwFlags;
    HINSTANCE hInstance;
    PVOID pszTemplate;               /* or pResource */
    PVOID hIcon;
    PVOID pszTitle;
    DLGPROC pfnDlgProc;
    LPARAM lParam;
    PVOID pfnCallback;
    UINT *pcRefParent;
} PROPPAGEX;
typedef struct {
    DWORD dwSize, dwFlags;
    HWND hwndParent;
    HINSTANCE hInstance;
    PVOID hIcon;
    PVOID pszCaption;
    UINT nPages;
    UINT_PTR nStartPage;
    PVOID ppsp;                      /* PROPSHEETPAGE array, or HPROPSHEETPAGE array */
    PVOID pfnCallback;
} PROPHDRX;

#define PS_MAXPAGES 32
typedef struct _PSPAGE { ULONG Magic; PROPPAGEX P; BOOLEAN Ansi; UCHAR Copy[256]; } PSPAGE;   /* Copy: the caller's whole structure (extra data after it) */
#define PSPAGE_MAGIC 0x45474150
typedef struct {
    PSPAGE *Pages[PS_MAXPAGES];
    HWND Dlg[PS_MAXPAGES];
    int Count, Cur;
    HWND Frame, Tab;
    BOOLEAN Wizard, Ansi, Changed, Done, Modeless, NoApply;
    INT_PTR Result;
    DWORD WizButtons;
    PWCHAR Caption;
    LONG PageW, PageH;               /* pixels */
} PSHEET;

HPROPSHEETPAGE_T WINAPI comctl32_CreatePropertySheetPageW(const PROPPAGEX *p);
static PSPAGE *NewPage(const PROPPAGEX *p, BOOLEAN Ansi)
{
    if (!p) return NULL;
    PSPAGE *g = ExAllocatePoolZero(NonPagedPool, sizeof(PSPAGE), 'pP23');
    if (!g) return NULL;
    g->Magic = PSPAGE_MAGIC;
    ULONG n = MIN(p->dwSize, (DWORD)sizeof(g->Copy));
    memcpy(g->Copy, p, n);
    memcpy(&g->P, p, MIN(n, (ULONG)sizeof(PROPPAGEX)));
    g->Ansi = Ansi;
    /* the PROPSHEETPAGE the page's WM_INITDIALOG gets is this copy */
    if (g->P.dwFlags & PSP_USECALLBACK && g->P.pfnCallback) ((UINT (CALLBACK *)(HWND, UINT, PVOID))g->P.pfnCallback)(NULL, 1 /* PSPCB_ADDREF */, g->Copy);
    return g;
}
HPROPSHEETPAGE_T WINAPI comctl32_CreatePropertySheetPageW(const PROPPAGEX *p) { return (HPROPSHEETPAGE_T)NewPage(p, FALSE); }
HPROPSHEETPAGE_T WINAPI comctl32_CreatePropertySheetPageA(const PROPPAGEX *p) { return (HPROPSHEETPAGE_T)NewPage(p, TRUE); }
HPROPSHEETPAGE_T WINAPI comctl32_CreatePropertySheetPage(const PROPPAGEX *p) { return (HPROPSHEETPAGE_T)NewPage(p, TRUE); }
BOOL WINAPI comctl32_DestroyPropertySheetPage(HPROPSHEETPAGE_T h) { PSPAGE *g = (PSPAGE *)h; if (!g || g->Magic != PSPAGE_MAGIC) return FALSE; g->Magic = 0; ExFreePool(g); return TRUE; }

const VOID *W32DialogTemplate(HINSTANCE Inst, LPCWSTR Name);   /* u32dlg.c */
static const VOID *PageTemplate(PSPAGE *g)
{
    if (g->P.dwFlags & PSP_DLGINDIRECT) return g->P.pszTemplate;
    LPCWSTR name = g->P.pszTemplate;
    WCHAR buf[128];
    if (g->Ansi && !IS_INTRESOURCE(name)) { W32AtoW(buf, 128, (LPCSTR)name, -1); name = buf; }
    return W32DialogTemplate(g->P.hInstance, name);
}
/* a template's size in dialog units (DLGTEMPLATE or DLGTEMPLATEEX) */
static VOID TemplateSize(const VOID *T, LONG *cx, LONG *cy)
{
    const USHORT *p = T;
    *cx = 212; *cy = 188;
    if (!p) return;
    if (p[0] == 1 && p[1] == 0xFFFF) { *cx = (SHORT)p[11]; *cy = (SHORT)p[12]; }   /* DLGTEMPLATEEX */
    else { *cx = (SHORT)p[7]; *cy = (SHORT)p[8]; }
}

static PSHEET *SheetOf(HWND h) { return (PSHEET *)user32_GetPropW(h, L"ApexPropSheet"); }

static LRESULT PageNotify(PSHEET *s, int i, int Code)
{
    PW32_WND d = W32WndNoErr(s->Dlg[i]);
    if (!d) return 0;
    typedef struct { NMHDR hdr; LPARAM lParam; } PSHNOTIFY;
    PSHNOTIFY nm = { { s->Frame, 0, (UINT)Code }, 0 };
    LONG_PTR old = user32_GetWindowLongW(s->Dlg[i], DWL_MSGRESULT);
    UNREFERENCED_PARAMETER(old);
    user32_SetWindowLongW(s->Dlg[i], DWL_MSGRESULT, 0);
    W32SendMessage(d, WM_NOTIFY, 0, (LPARAM)&nm, TRUE);
    return user32_GetWindowLongW(s->Dlg[i], DWL_MSGRESULT);
}

static VOID SheetButtons(PSHEET *s)
{
    if (!s->Wizard) return;
    HWND back = user32_GetDlgItem(s->Frame, 0x3023), next = user32_GetDlgItem(s->Frame, 0x3024), fin = user32_GetDlgItem(s->Frame, 0x3025);
    user32_EnableWindow(back, (s->WizButtons & 1) != 0);
    BOOLEAN finish = (s->WizButtons & 4) != 0;
    user32_ShowWindow(next, finish ? SW_HIDE : SW_SHOW);
    user32_ShowWindow(fin, finish ? SW_SHOW : SW_HIDE);
    user32_EnableWindow(next, (s->WizButtons & 2) != 0);
    user32_EnableWindow(fin, !(s->WizButtons & 8));
}

static BOOLEAN ShowPage(PSHEET *s, int i)
{
    if (i < 0 || i >= s->Count) return FALSE;
    if (s->Cur >= 0 && s->Cur != i && s->Dlg[s->Cur]) {
        if (PageNotify(s, s->Cur, PSN_KILLACTIVE)) return FALSE;
        user32_ShowWindow(s->Dlg[s->Cur], SW_HIDE);
    }
    if (!s->Dlg[i]) {
        PSPAGE *g = s->Pages[i];
        const VOID *tpl = PageTemplate(g);
        if (!tpl) return FALSE;
        HWND d;
        W32DialogBox(g->P.hInstance, tpl, s->Frame, g->P.pfnDlgProc, (LPARAM)g->Copy, !g->Ansi, FALSE, &d);
        PW32_WND dw = W32WndNoErr(d);
        if (!dw) return FALSE;
        dw->Style = (dw->Style & ~(WS_POPUP | WS_CAPTION | WS_THICKFRAME)) | WS_CHILD;
        s->Dlg[i] = d;
        RECT r = { 7, 7, 7 + s->PageW, 7 + s->PageH };
        if (!s->Wizard) {
            RECT tr;
            user32_GetClientRect(s->Tab, &tr);
            user32_SendMessageW(s->Tab, 0x1328, FALSE, (LPARAM)&tr);
            PW32_WND tw = W32WndNoErr(s->Tab);
            if (tw) { r = tr; r.left += tw->Rect.left; r.right += tw->Rect.left; r.top += tw->Rect.top; r.bottom += tw->Rect.top; }
        }
        W32SetWindowRect(dw, r, TRUE);
    }
    s->Cur = i;
    if (!s->Wizard) user32_SendMessageW(s->Tab, 0x130C, i, 0);
    PageNotify(s, i, PSN_SETACTIVE);
    user32_ShowWindow(s->Dlg[i], SW_SHOW);
    SheetButtons(s);
    return TRUE;
}

static BOOLEAN ApplyAll(PSHEET *s)
{
    if (s->Cur >= 0 && PageNotify(s, s->Cur, PSN_KILLACTIVE)) return FALSE;
    for (int i = 0; i < s->Count; i++) {
        if (!s->Dlg[i]) continue;
        if (PageNotify(s, i, PSN_APPLY) == 2 /* PSNRET_INVALID_NOCHANGEPAGE */) { ShowPage(s, i); return FALSE; }
    }
    s->Changed = FALSE;
    user32_EnableWindow(user32_GetDlgItem(s->Frame, 0x3021), FALSE);
    return TRUE;
}

static VOID EndSheet(PSHEET *s, INT_PTR r)
{
    s->Result = r;
    s->Done = TRUE;
    if (s->Modeless) user32_DestroyWindow(s->Frame);
    else user32_EndDialog(s->Frame, r);
}

static INT_PTR CALLBACK FrameProc(HWND h, UINT Msg, WPARAM wp, LPARAM lp)
{
    PSHEET *s = SheetOf(h);
    switch (Msg) {
    case WM_INITDIALOG: {
        s = (PSHEET *)lp;
        user32_SetPropW(h, L"ApexPropSheet", s);
        s->Frame = h;
        RECT c;
        user32_GetClientRect(h, &c);
        LONG bw = 75, bh = 23, gap = 6, by = c.bottom - bh - 9;
        HFONT f = GdiDefaultGuiFont();
        if (s->Wizard) {
            static const struct { int Id; LPCWSTR Text; int Slot; } wb[] = { { 0x3023, L"< &Back", 3 }, { 0x3024, L"&Next >", 2 }, { 0x3025, L"Finish", 2 }, { IDCANCEL, L"Cancel", 1 } };
            for (int k = 0; k < 4; k++) {
                LONG x = c.right - 9 - wb[k].Slot * (bw + gap) + gap;
                HWND b = user32_CreateWindowExW(0, L"Button", wb[k].Text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | (wb[k].Id == 0x3024 ? 1 : 0), x, by, bw, bh, h, (HMENU)(ULONG_PTR)wb[k].Id, NULL, NULL);
                user32_SendMessageW(b, WM_SETFONT, (WPARAM)f, 0);
            }
            HWND line = user32_CreateWindowExW(0, L"Static", NULL, WS_CHILD | WS_VISIBLE | 0x10 /* SS_ETCHEDHORZ */, 0, by - 10, c.right, 2, h, (HMENU)-1, NULL, NULL);
            UNREFERENCED_PARAMETER(line);
            s->WizButtons = 2;
        } else {
            s->Tab = user32_CreateWindowExW(0, L"SysTabControl32", NULL, WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_TABSTOP, 7, 7, c.right - 14, by - 7 - 9, h, (HMENU)0x3020, NULL, NULL);
            user32_SendMessageW(s->Tab, WM_SETFONT, (WPARAM)f, 0);
            for (int i = 0; i < s->Count; i++) {
                PSPAGE *g = s->Pages[i];
                WCHAR title[128] = L"";
                if ((g->P.dwFlags & PSP_USETITLE) && g->P.pszTitle) {
                    if (IS_INTRESOURCE(g->P.pszTitle)) user32_LoadStringW(g->P.hInstance, (UINT)(ULONG_PTR)g->P.pszTitle, title, 128);
                    else if (g->Ansi) W32AtoW(title, 128, g->P.pszTitle, -1);
                    else wcsncpy(title, g->P.pszTitle, 127);
                } else {
                    /* the page dialog's own caption */
                    const USHORT *t = PageTemplate(g);
                    if (t) {
                        BOOLEAN ex = t[0] == 1 && t[1] == 0xFFFF;
                        const USHORT *p = ex ? t + 13 : t + 9;
                        for (int k = 0; k < 2; k++) { if (*p == 0xFFFF) p += 2; else { while (*p) p++; p++; } }   /* menu, class */
                        wcsncpy(title, (LPCWSTR)p, 127);
                    }
                }
                TCITEMX it = { TCIF_TEXT, 0, 0, title, 0, -1, 0 };
                user32_SendMessageW(s->Tab, 0x133E, i, (LPARAM)&it);
            }
            static const struct { int Id; LPCWSTR Text; } bb[] = { { IDOK, L"OK" }, { IDCANCEL, L"Cancel" }, { 0x3021, L"&Apply" } };
            int nb = s->NoApply ? 2 : 3;
            for (int k = 0; k < nb; k++) {
                LONG x = c.right - 9 - (nb - k) * (bw + gap) + gap;
                HWND b = user32_CreateWindowExW(0, L"Button", bb[k].Text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | (bb[k].Id == IDOK ? 1 : 0), x, by, bw, bh, h, (HMENU)(ULONG_PTR)bb[k].Id, NULL, NULL);
                user32_SendMessageW(b, WM_SETFONT, (WPARAM)f, 0);
                if (bb[k].Id == 0x3021) user32_EnableWindow(b, FALSE);
            }
        }
        if (s->Caption) user32_SetWindowTextW(h, s->Caption);
        s->Cur = -1;
        ShowPage(s, MIN((int)s->Result, s->Count - 1));
        s->Result = 0;
        return TRUE;
    }
    case WM_NOTIFY: {
        NMHDR *nm = (NMHDR *)lp;
        if (s && nm && nm->hwndFrom == s->Tab) {
            if (nm->code == (UINT)-552) { /* TCN_SELCHANGING */
                if (s->Cur >= 0 && PageNotify(s, s->Cur, PSN_KILLACTIVE)) { user32_SetWindowLongW(h, DWL_MSGRESULT, TRUE); return TRUE; }
                return FALSE;
            }
            if (nm->code == (UINT)-551) {
                int i = (int)user32_SendMessageW(s->Tab, 0x130B, 0, 0);
                if (s->Cur >= 0 && s->Dlg[s->Cur]) user32_ShowWindow(s->Dlg[s->Cur], SW_HIDE);
                int prev = s->Cur;
                s->Cur = -1;
                if (!ShowPage(s, i)) ShowPage(s, prev);
            }
        }
        return FALSE;
    }
    case WM_COMMAND: {
        if (!s) return FALSE;
        switch (LOWORD(wp)) {
        case IDOK: if (ApplyAll(s)) EndSheet(s, 1); return TRUE;
        case IDCANCEL:
            if (s->Cur >= 0 && PageNotify(s, s->Cur, PSN_QUERYCANCEL)) return TRUE;
            for (int i = 0; i < s->Count; i++) if (s->Dlg[i]) PageNotify(s, i, PSN_RESET);
            EndSheet(s, 0);
            return TRUE;
        case 0x3021: ApplyAll(s); return TRUE;
        case 0x3023: case 0x3024: {
            BOOLEAN next = LOWORD(wp) == 0x3024;
            LRESULT r = PageNotify(s, s->Cur, next ? PSN_WIZNEXT : PSN_WIZBACK);
            if (r == -1) return TRUE;
            int to = s->Cur + (next ? 1 : -1);
            if (r) {
                /* a dialog resource id: the page made from it */
                for (int i = 0; i < s->Count; i++) if ((LRESULT)s->Pages[i]->P.pszTemplate == r) to = i;
            }
            if (to >= 0 && to < s->Count) ShowPage(s, to);
            return TRUE;
        }
        case 0x3025:
            if (!PageNotify(s, s->Cur, PSN_WIZFINISH)) { for (int i = 0; i < s->Count; i++) if (s->Dlg[i] && i != s->Cur) PageNotify(s, i, PSN_APPLY); EndSheet(s, 1); }
            return TRUE;
        }
        return FALSE;
    }
    case WM_CLOSE: if (s) user32_SendMessageW(h, WM_COMMAND, IDCANCEL, 0); return TRUE;
    case 0x468: if (s) { s->Changed = TRUE; user32_EnableWindow(user32_GetDlgItem(h, 0x3021), TRUE); } return TRUE;   /* PSM_CHANGED */
    case 0x46D: if (s) { s->Changed = FALSE; user32_EnableWindow(user32_GetDlgItem(h, 0x3021), FALSE); } return TRUE; /* PSM_UNCHANGED */
    case 0x465: if (s) { int i = (int)wp; if (lp) for (int k = 0; k < s->Count; k++) if ((LPARAM)s->Pages[k] == lp) i = k; ShowPage(s, i); } return TRUE;   /* PSM_SETCURSEL */
    case 0x472: if (s) for (int k = 0; k < s->Count; k++) if ((LPARAM)s->Pages[k]->P.pszTemplate == lp) ShowPage(s, k); return TRUE;   /* PSM_SETCURSELID */
    case 0x470: if (s) { s->WizButtons = (DWORD)lp; SheetButtons(s); } return TRUE;   /* PSM_SETWIZBUTTONS */
    case 0x471: if (s) { static const int ids[] = { 0x3023, 0x3024, 0x3025, IDOK, 0x3021, IDCANCEL }; if (wp < 6) user32_SendMessageW(h, WM_COMMAND, ids[wp], 0); } return TRUE;   /* PSM_PRESSBUTTON */
    case 0x46B: if (s) { HWND c = user32_GetDlgItem(h, IDCANCEL); user32_EnableWindow(c, FALSE); user32_SetWindowTextW(user32_GetDlgItem(h, IDOK), L"Close"); } return TRUE;   /* PSM_CANCELTOCLOSE */
    case 0x46C: { LRESULT r = 0; if (s) for (int i = 0; i < s->Count && !r; i++) if (s->Dlg[i]) r = user32_SendMessageW(s->Dlg[i], 0x46C, wp, lp); return r; }   /* PSM_QUERYSIBLINGS */
    case 0x46E: return s ? ApplyAll(s) : FALSE;                           /* PSM_APPLY */
    case 0x46F: case 0x478: {                                             /* PSM_SETTITLE */
        WCHAR t[160];
        if (IS_INTRESOURCE(lp)) t[0] = 0; else if (Msg == 0x46F) W32AtoW(t, 160, (LPCSTR)lp, -1); else wcsncpy(t, (LPCWSTR)lp, 159);
        if (wp & 1 /* PSH_PROPTITLE */) { WCHAR u[200]; W32Swprintf(u, 200, L"%s Properties", t); user32_SetWindowTextW(h, u); }
        else user32_SetWindowTextW(h, t);
        return TRUE;
    }
    case 0x473: case 0x479: {                                             /* PSM_SETFINISHTEXT */
        WCHAR t[64];
        if (Msg == 0x473) W32AtoW(t, 64, (LPCSTR)lp, -1); else wcsncpy(t, (LPCWSTR)lp, 63);
        HWND f = user32_GetDlgItem(h, 0x3025);
        user32_SetWindowTextW(f, t);
        user32_ShowWindow(f, SW_SHOW);
        user32_ShowWindow(user32_GetDlgItem(h, 0x3024), SW_HIDE);
        user32_ShowWindow(user32_GetDlgItem(h, 0x3023), SW_HIDE);
        return TRUE;
    }
    case 0x474: return s ? (LRESULT)s->Tab : 0;                           /* PSM_GETTABCONTROL */
    case 0x475: return FALSE;                                             /* PSM_ISDIALOGMESSAGE */
    case 0x476: return s && s->Cur >= 0 ? (LRESULT)s->Dlg[s->Cur] : 0;    /* PSM_GETCURRENTPAGEHWND */
    case 0x466: return TRUE;                                              /* PSM_REMOVEPAGE */
    case 0x467: case 0x477: {                                             /* PSM_ADDPAGE, PSM_INSERTPAGE */
        PSPAGE *g = (PSPAGE *)(Msg == 0x467 ? lp : lp);
        if (!s || !g || g->Magic != PSPAGE_MAGIC || s->Count >= PS_MAXPAGES) return FALSE;
        s->Pages[s->Count++] = g;
        if (s->Tab) { TCITEMX it = { TCIF_TEXT, 0, 0, (PVOID)L"", 0, -1, 0 }; user32_SendMessageW(s->Tab, 0x133E, s->Count - 1, (LPARAM)&it); }
        return TRUE;
    }
    case 0x469: case 0x46A: return TRUE;
    case WM_DESTROY:
        if (s) { user32_RemovePropW(h, L"ApexPropSheet"); if (s->Modeless) { s->Done = TRUE; } }
        return FALSE;
    }
    return FALSE;
}

static INT_PTR Sheet(const PROPHDRX *hd, BOOLEAN Ansi)
{
    if (!hd) return -1;
    PSHEET *s = ExAllocatePoolZero(NonPagedPool, sizeof(PSHEET), 'hP23');
    if (!s) return -1;
    s->Ansi = Ansi;
    s->Wizard = (hd->dwFlags & (PSH_WIZARD | PSH_WIZARD97 | PSH_AEROWIZARD)) != 0;
    s->Modeless = (hd->dwFlags & PSH_MODELESS) != 0;
    s->NoApply = (hd->dwFlags & PSH_NOAPPLYNOW) != 0;
    UINT n = MIN(hd->nPages, (UINT)PS_MAXPAGES);
    for (UINT i = 0; i < n; i++) {
        if (hd->dwFlags & PSH_PROPSHEETPAGE) {
            const PROPPAGEX *p = (const PROPPAGEX *)((PUCHAR)hd->ppsp + i * (((const PROPPAGEX *)hd->ppsp)->dwSize ? ((const PROPPAGEX *)hd->ppsp)->dwSize : sizeof(PROPPAGEX)));
            s->Pages[s->Count++] = NewPage(p, Ansi);
        } else {
            PSPAGE *g = ((PSPAGE **)hd->ppsp)[i];
            if (g && g->Magic == PSPAGE_MAGIC) s->Pages[s->Count++] = g;
        }
    }
    if (!s->Count) { ExFreePool(s); return -1; }
    /* the frame: big enough for the largest page */
    LONG cx = 0, cy = 0;
    for (int i = 0; i < s->Count; i++) { LONG x, y; TemplateSize(PageTemplate(s->Pages[i]), &x, &y); cx = MAX(cx, x); cy = MAX(cy, y); }
    WCHAR cap[160] = L"";
    if (hd->pszCaption && !IS_INTRESOURCE(hd->pszCaption)) {
        if (Ansi) W32AtoW(cap, 140, hd->pszCaption, -1); else wcsncpy(cap, hd->pszCaption, 139);
        if (!s->Wizard && (hd->dwFlags & 1 /* PSH_PROPTITLE */)) wcscat(cap, L" Properties");
    }
    s->Caption = CcDupW(cap);
    /* a DLGTEMPLATE in dialog units: the page, a tab strip and the button row */
    LONG fx = cx + (s->Wizard ? 0 : 14) + 8, fy = cy + (s->Wizard ? 40 : 52);
    USHORT tpl[64];
    memset(tpl, 0, sizeof(tpl));
    DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU | 0x80 /* DS_MODALFRAME */ | 0x40 /* DS_SETFONT */ | 0x800 /* DS_CENTER... */ | (s->Modeless ? WS_VISIBLE : 0);
    tpl[0] = (USHORT)style;
    tpl[1] = (USHORT)(style >> 16);
    tpl[2] = tpl[3] = 0;
    tpl[4] = 0;            /* no items: the controls are made in WM_INITDIALOG */
    tpl[5] = 0; tpl[6] = 0;
    tpl[7] = (USHORT)fx; tpl[8] = (USHORT)fy;
    tpl[9] = 0; tpl[10] = 0; tpl[11] = 0;      /* menu, class, title */
    tpl[12] = 8;                                /* point size */
    memcpy(&tpl[13], L"MS Shell Dlg", 13 * 2);
    /* the page area in pixels, measured like the pages will be */
    RECT pr = { 0, 0, cx, cy };
    HDC dc = gdi32_CreateCompatibleDC(NULL);
    HGDIOBJ of = gdi32_SelectObject(dc, GdiDefaultGuiFont());
    TEXTMETRICW tm;
    gdi32_GetTextMetricsW(dc, &tm);
    SIZE sz;
    gdi32_GetTextExtentPoint32W(dc, L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz", 52, &sz);
    gdi32_SelectObject(dc, of);
    gdi32_DeleteDC(dc);
    LONG bux = (sz.cx / 26 + 1) / 2, buy = tm.tmHeight;
    s->PageW = pr.right * bux / 4;
    s->PageH = pr.bottom * buy / 8;
    UINT start = (hd->dwFlags & PSH_USEPSTARTPAGE) ? 0 : (UINT)hd->nStartPage;
    s->Result = start;
    HWND frame = NULL;
    INT_PTR r = W32DialogBox(hd->hInstance, tpl, hd->hwndParent, FrameProc, (LPARAM)s, TRUE, !s->Modeless, &frame);
    if (s->Modeless) return (INT_PTR)frame;   /* the sheet's memory lives as long as the window */
    r = s->Result;
    for (int i = 0; i < s->Count; i++) if (hd->dwFlags & PSH_PROPSHEETPAGE) comctl32_DestroyPropertySheetPage((HPROPSHEETPAGE_T)s->Pages[i]);
    CcFreeText(s->Caption);
    ExFreePool(s);
    return r;
}
INT_PTR WINAPI comctl32_PropertySheetW(const PROPHDRX *h) { return Sheet(h, FALSE); }
INT_PTR WINAPI comctl32_PropertySheetA(const PROPHDRX *h) { return Sheet(h, TRUE); }
INT_PTR WINAPI comctl32_PropertySheet(const PROPHDRX *h) { return Sheet(h, TRUE); }
