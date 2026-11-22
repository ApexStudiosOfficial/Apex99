/*
 * u32edit.c - user32: the Edit control, single and multi-line.
 *
 * The text is one Unicode buffer. Lines are worked out again after each change: hard breaks
 * at CR LF (or a lone LF), and word wrap at the width of the control when the multi-line
 * control has no ES_AUTOHSCROLL. Characters are measured one by one (with a cache) and
 * drawn with those same advances, so the caret and the mouse always agree with the picture.
 */
#include "w32.h"
COLORREF WINAPI gdi32_GetTextColor(HDC h);
BOOL WINAPI gdi32_GetCharWidth32W(HDC h, UINT First, UINT Last, LPINT out);
BOOL WINAPI user32_IsClipboardFormatAvailable(UINT Fmt);

#define ES_CENTER       0x0001
#define ES_RIGHT        0x0002
#define ES_MULTILINE    0x0004
#define ES_UPPERCASE    0x0008
#define ES_LOWERCASE    0x0010
#define ES_PASSWORD     0x0020
#define ES_AUTOVSCROLL  0x0040
#define ES_AUTOHSCROLL  0x0080
#define ES_NOHIDESEL    0x0100
#define ES_READONLY     0x0800
#define ES_WANTRETURN   0x1000
#define ES_NUMBER       0x2000

#define EN_SETFOCUS 0x0100
#define EN_KILLFOCUS 0x0200
#define EN_CHANGE 0x0300
#define EN_UPDATE 0x0400
#define EN_MAXTEXT 0x0501
#define EN_HSCROLL 0x0601
#define EN_VSCROLL 0x0602

#define CACHE_CHARS 0x500

typedef struct {
    PWCHAR Buf;
    ULONG Len, Cap;
    ULONG Anchor, Caret;
    ULONG *Lines;               /* each line's first character */
    UCHAR *Breaks;              /* how many break characters end it (0 = wrapped or the last) */
    ULONG LineCount, LineCap;
    LONG MaxWidth;
    ULONG TopLine;
    LONG XOff;
    LONG LineH, Ascent, AvgW;
    LONG LeftMargin, RightMargin;
    BOOLEAN Focus, Modified, Tracking, CaretMade;
    ULONG Limit;
    WCHAR PassChar;
    /* undo: what one change replaced */
    PWCHAR UndoText;
    ULONG UndoLen, UndoPos, UndoInsLen;
    BOOLEAN CanUndo;
    int TabCount;
    INT Tabs[32];
    LONG DesiredX;
    HDC Measure;
    USHORT Width[CACHE_CHARS];
    BOOLEAN HaveFormat;
    RECT Format;
} EDIT;

static EDIT *Ed(PW32_WND w) { return w->CtlData; }
static BOOLEAN Multi(PW32_WND w) { return (w->Style & ES_MULTILINE) != 0; }
static BOOLEAN Wrap(PW32_WND w) { return Multi(w) && !(w->Style & ES_AUTOHSCROLL) && !(w->Style & WS_HSCROLL); }

/* ------------------------------------------------------------ measuring */
static VOID SetFont(PW32_WND w, EDIT *e)
{
    if (!e->Measure) e->Measure = gdi32_CreateCompatibleDC(NULL);
    gdi32_SelectObject(e->Measure, W32WndFont(w));
    TEXTMETRICW tm;
    gdi32_GetTextMetricsW(e->Measure, &tm);
    e->LineH = tm.tmHeight;
    e->Ascent = tm.tmAscent;
    e->AvgW = tm.tmAveCharWidth ? tm.tmAveCharWidth : 7;
    for (int i = 0; i < CACHE_CHARS; i++) e->Width[i] = 0xFFFF;
    e->LeftMargin = e->RightMargin = Multi(w) ? 2 : 2;
}

static LONG CharW(EDIT *e, WCHAR c)
{
    if (c < CACHE_CHARS && e->Width[c] != 0xFFFF) return e->Width[c];
    INT w = 0;
    gdi32_GetCharWidth32W(e->Measure, c, c, &w);
    if (c < CACHE_CHARS) e->Width[c] = (USHORT)w;
    return w;
}

static LONG TabStop(EDIT *e, LONG x)
{
    if (e->TabCount > 0) {
        LONG bx = e->AvgW;
        for (int i = 0; i < e->TabCount; i++) { LONG t = e->Tabs[i] * bx / 4; if (t > x) return t; }
        LONG step = e->TabCount == 1 ? e->Tabs[0] * bx / 4 : e->AvgW * 8;
        if (step <= 0) step = e->AvgW * 8;
        return (x / step + 1) * step;
    }
    LONG step = e->AvgW * 8;
    return (x / step + 1) * step;
}

static WCHAR Shown(PW32_WND w, EDIT *e, WCHAR c) { return (w->Style & ES_PASSWORD) && e->PassChar ? e->PassChar : c; }

/* the width from a line's start to a position in it */
static LONG XOf(PW32_WND w, EDIT *e, ULONG Start, ULONG Pos)
{
    LONG x = 0;
    for (ULONG i = Start; i < Pos && i < e->Len; i++) {
        WCHAR c = e->Buf[i];
        if (c == L'\t' && Multi(w)) x = TabStop(e, x);
        else x += CharW(e, Shown(w, e, c));
    }
    return x;
}

/* ------------------------------------------------------------ lines */
static ULONG LineEnd(EDIT *e, ULONG i) { return (i + 1 < e->LineCount ? e->Lines[i + 1] : e->Len) - e->Breaks[i]; }

static BOOLEAN AddLine(EDIT *e, ULONG Start)
{
    if (e->LineCount == e->LineCap) {
        ULONG cap = e->LineCap ? e->LineCap * 2 : 64;
        ULONG *n = ExAllocatePoolWithTag(NonPagedPool, cap * sizeof(ULONG), 'dE23');
        UCHAR *b = ExAllocatePoolWithTag(NonPagedPool, cap, 'dE23');
        if (!n || !b) { if (n) ExFreePool(n); if (b) ExFreePool(b); return FALSE; }
        if (e->Lines) { memcpy(n, e->Lines, e->LineCount * sizeof(ULONG)); memcpy(b, e->Breaks, e->LineCount); ExFreePool(e->Lines); ExFreePool(e->Breaks); }
        e->Lines = n;
        e->Breaks = b;
        e->LineCap = cap;
    }
    e->Lines[e->LineCount] = Start;
    e->Breaks[e->LineCount] = 0;
    e->LineCount++;
    return TRUE;
}

static LONG FormatWidth(PW32_WND w, EDIT *e)
{
    LONG cw = (e->HaveFormat ? e->Format.right - e->Format.left : (w->Client.right - w->Client.left)) - e->LeftMargin - e->RightMargin;
    return MAX(cw, e->AvgW * 2);
}

static VOID Reflow(PW32_WND w, EDIT *e)
{
    e->LineCount = 0;
    e->MaxWidth = 0;
    if (!Multi(w)) {
        AddLine(e, 0);
        e->MaxWidth = XOf(w, e, 0, e->Len);
        return;
    }
    BOOLEAN wrap = Wrap(w);
    LONG width = FormatWidth(w, e);
    ULONG pos = 0;
    for (;;) {
        if (!AddLine(e, pos)) return;
        ULONG li = e->LineCount - 1;
        LONG x = 0;
        ULONG lastSpace = (ULONG)-1, i = pos;
        for (; i < e->Len; i++) {
            WCHAR c = e->Buf[i];
            if (c == L'\r' || c == L'\n') break;
            LONG nx = c == L'\t' ? TabStop(e, x) : x + CharW(e, c);
            if (wrap && nx > width && i > pos && c != L' ') {
                /* back to after the last space, or break the word */
                if (lastSpace != (ULONG)-1 && lastSpace + 1 > pos) i = lastSpace + 1;
                break;
            }
            if (c == L' ' || c == L'\t') lastSpace = i;
            x = nx;
        }
        if (!wrap || i >= e->Len || e->Buf[i] == L'\r' || e->Buf[i] == L'\n') {
            LONG lw = XOf(w, e, pos, i);
            if (lw > e->MaxWidth) e->MaxWidth = lw;
        }
        if (i >= e->Len) break;
        if (e->Buf[i] == L'\r' || e->Buf[i] == L'\n') {
            ULONG n = (e->Buf[i] == L'\r' && i + 1 < e->Len && e->Buf[i + 1] == L'\n') ? 2 : 1;
            e->Breaks[li] = (UCHAR)n;
            pos = i + n;
        } else pos = i;
    }
}

static ULONG LineOf(EDIT *e, ULONG Pos)
{
    ULONG lo = 0, hi = e->LineCount ? e->LineCount - 1 : 0;
    while (lo < hi) {
        ULONG mid = (lo + hi + 1) / 2;
        if (e->Lines[mid] <= Pos) lo = mid; else hi = mid - 1;
    }
    return lo;
}

/* ------------------------------------------------------------ geometry */
static RECT TextRect(PW32_WND w, EDIT *e)
{
    RECT r = e->HaveFormat ? e->Format : (RECT){ 0, 0, w->Client.right - w->Client.left, w->Client.bottom - w->Client.top };
    r.left += e->LeftMargin;
    r.right -= e->RightMargin;
    if (!Multi(w)) {
        /* one line, centred vertically */
        LONG h = r.bottom - r.top;
        if (h > e->LineH) r.top += (h - e->LineH) / 2;
        r.bottom = r.top + e->LineH;
    } else if (!e->HaveFormat) r.top += 1;
    return r;
}

static ULONG VisibleLines(PW32_WND w, EDIT *e)
{
    RECT r = TextRect(w, e);
    return MAX(1, (ULONG)((r.bottom - r.top) / MAX(e->LineH, 1)));
}

/* the line's left edge, given the alignment */
static LONG LineLeft(PW32_WND w, EDIT *e, ULONG Line)
{
    RECT r = TextRect(w, e);
    LONG align = w->Style & 3;
    if (!align) return r.left - e->XOff;
    LONG lw = XOf(w, e, e->Lines[Line], LineEnd(e, Line));
    if (align == ES_RIGHT) return r.right - lw - e->XOff;
    return r.left + (r.right - r.left - lw) / 2 - e->XOff;
}

static POINT PosOf(PW32_WND w, EDIT *e, ULONG Pos)
{
    ULONG line = LineOf(e, Pos);
    RECT r = TextRect(w, e);
    POINT p;
    p.x = LineLeft(w, e, line) + XOf(w, e, e->Lines[line], MIN(Pos, LineEnd(e, line)));
    p.y = r.top + ((LONG)line - (LONG)e->TopLine) * e->LineH;
    return p;
}

static ULONG PosFromPoint(PW32_WND w, EDIT *e, LONG x, LONG y)
{
    RECT r = TextRect(w, e);
    LONG li = (y - r.top) >= 0 ? (y - r.top) / MAX(e->LineH, 1) : -1 - (r.top - y) / MAX(e->LineH, 1);
    li += (LONG)e->TopLine;
    if (li < 0) li = 0;
    if ((ULONG)li >= e->LineCount) li = e->LineCount - 1;
    ULONG start = e->Lines[li], end = LineEnd(e, li);
    LONG cx = LineLeft(w, e, li), px = cx;
    for (ULONG i = start; i < end; i++) {
        WCHAR c = e->Buf[i];
        LONG nx = (c == L'\t' && Multi(w)) ? TabStop(e, px - cx) + cx : px + CharW(e, Shown(w, e, c));
        if (x < (px + nx) / 2) return i;
        px = nx;
    }
    /* a wrapped line ends before the first character of the next */
    if ((ULONG)li + 1 < e->LineCount && !e->Breaks[li] && end > start && end == e->Lines[li + 1]) return end;
    return end;
}

/* ------------------------------------------------------------ scrolling */
static VOID ScrollBars(PW32_WND w, EDIT *e)
{
    if (!Multi(w)) return;
    if (w->Style & WS_VSCROLL) {
        SCROLLINFO si = { sizeof(si), 1 | 2 | 4 | 8, 0, (int)MAX(e->LineCount, 1) - 1, VisibleLines(w, e), (int)e->TopLine, 0 };
        int WINAPI user32_SetScrollInfo(HWND, int, const SCROLLINFO *, BOOL);
        user32_SetScrollInfo(w->Handle, 1, &si, TRUE);
    }
    if (w->Style & WS_HSCROLL) {
        RECT r = TextRect(w, e);
        SCROLLINFO si = { sizeof(si), 1 | 2 | 4 | 8, 0, (int)MAX(e->MaxWidth + e->AvgW, 1), (UINT)MAX(r.right - r.left, 1), (int)e->XOff, 0 };
        int WINAPI user32_SetScrollInfo(HWND, int, const SCROLLINFO *, BOOL);
        user32_SetScrollInfo(w->Handle, 0, &si, TRUE);
    }
}

static VOID Redraw(PW32_WND w) { W32InvalidateRect(w, NULL, TRUE); }

static VOID PlaceCaret(PW32_WND w, EDIT *e)
{
    if (!e->Focus) return;
    POINT p = PosOf(w, e, e->Caret);
    user32_SetCaretPos(p.x, p.y);
}

/* the caret stays in view */
static VOID ShowCaretPos(PW32_WND w, EDIT *e)
{
    RECT r = TextRect(w, e);
    ULONG line = LineOf(e, e->Caret);
    BOOLEAN moved = FALSE;
    if (Multi(w)) {
        ULONG vis = VisibleLines(w, e);
        if (line < e->TopLine) { e->TopLine = line; moved = TRUE; }
        else if (line >= e->TopLine + vis) { e->TopLine = line - vis + 1; moved = TRUE; }
    }
    if (!Wrap(w)) {
        LONG x = XOf(w, e, e->Lines[line], e->Caret);
        LONG width = r.right - r.left;
        if ((w->Style & 3) == 0) {
            if (x < e->XOff) { e->XOff = MAX(0, x - width / 4); moved = TRUE; }
            else if (x > e->XOff + width - 1) { e->XOff = x - width + width / 4; moved = TRUE; }
            if (!Multi(w) && e->XOff > 0 && e->MaxWidth - e->XOff < width - 1) { e->XOff = MAX(0, e->MaxWidth - width + 1); moved = TRUE; }
        }
        if (Multi(w) && !(w->Style & (ES_AUTOHSCROLL | WS_HSCROLL))) e->XOff = 0;
    }
    if (moved) { ScrollBars(w, e); Redraw(w); }
    PlaceCaret(w, e);
}

static VOID ScrollTo(PW32_WND w, EDIT *e, LONG Top, LONG X)
{
    LONG maxTop = MAX(0, (LONG)e->LineCount - 1);
    Top = MAX(0, MIN(Top, maxTop));
    X = MAX(0, X);
    if ((ULONG)Top == e->TopLine && X == e->XOff) return;
    BOOLEAN v = (ULONG)Top != e->TopLine;
    e->TopLine = (ULONG)Top;
    e->XOff = X;
    ScrollBars(w, e);
    Redraw(w);
    PlaceCaret(w, e);
    if (v) W32SendNotify(w, EN_VSCROLL); else W32SendNotify(w, EN_HSCROLL);
}

/* ------------------------------------------------------------ painting */
static VOID Paint(PW32_WND w, EDIT *e, HDC dc)
{
    BOOLEAN ro = (w->Style & (ES_READONLY | WS_DISABLED)) != 0;
    HGDIOBJ of = gdi32_SelectObject(dc, W32WndFont(w));
    gdi32_SetTextColor(dc, W32SysColor(COLOR_WINDOWTEXT));
    gdi32_SetBkColor(dc, W32SysColor(ro ? COLOR_BTNFACE : COLOR_WINDOW));
    HBRUSH bg = NULL;
    if (w->Parent) bg = (HBRUSH)W32SendMessage(w->Parent, ro ? WM_CTLCOLORSTATIC : WM_CTLCOLOREDIT, (WPARAM)dc, (LPARAM)w->Handle, TRUE);
    if (!bg) bg = (HBRUSH)W32DefWindowProc(w, ro ? WM_CTLCOLORSTATIC : WM_CTLCOLOREDIT, (WPARAM)dc, (LPARAM)w->Handle, TRUE);
    /* read-only multi-line boxes still look like boxes */
    if ((w->Style & ES_READONLY) && Multi(w) && !(w->Style & WS_DISABLED) && bg == user32_GetSysColorBrush(COLOR_BTNFACE)) bg = user32_GetSysColorBrush(COLOR_WINDOW);
    RECT cr = { 0, 0, w->Client.right - w->Client.left, w->Client.bottom - w->Client.top };
    user32_FillRect(dc, &cr, bg);
    COLORREF txt = (w->Style & WS_DISABLED) ? W32SysColor(17) : gdi32_GetTextColor(dc);
    gdi32_SetTextColor(dc, txt);
    gdi32_SetBkMode(dc, TRANSPARENT);
    RECT tr = TextRect(w, e);
    int saved = gdi32_SaveDC(dc);
    gdi32_IntersectClipRect(dc, tr.left - e->LeftMargin, cr.top, tr.right + e->RightMargin, cr.bottom);
    ULONG s0 = MIN(e->Anchor, e->Caret), s1 = MAX(e->Anchor, e->Caret);
    BOOLEAN showSel = s0 != s1 && (e->Focus || (w->Style & ES_NOHIDESEL));
    INT *dx = ExAllocatePoolWithTag(NonPagedPool, 1024 * sizeof(INT), 'dE23');
    PWCHAR tmp = ExAllocatePoolWithTag(NonPagedPool, 1024 * sizeof(WCHAR), 'dE23');
    ULONG vis = VisibleLines(w, e) + 1;
    for (ULONG li = e->TopLine; li < e->LineCount && li < e->TopLine + vis && dx && tmp; li++) {
        ULONG start = e->Lines[li], end = LineEnd(e, li);
        LONG y = tr.top + (LONG)(li - e->TopLine) * e->LineH;
        if (y >= cr.bottom) break;
        LONG x = LineLeft(w, e, li);
        /* in pieces of up to 1024 characters */
        LONG px = 0;
        for (ULONG a = start; a < end;) {
            ULONG n = MIN(end - a, 1024u);
            for (ULONG k = 0; k < n; k++) {
                WCHAR c = e->Buf[a + k];
                LONG nx;
                if (c == L'\t' && Multi(w)) { nx = TabStop(e, px); tmp[k] = L' '; }
                else { tmp[k] = Shown(w, e, c); nx = px + CharW(e, tmp[k]); }
                dx[k] = nx - px;
                px = nx;
            }
            LONG segX = x + XOf(w, e, start, a);
            if (segX < cr.right && segX + (px - (segX - x)) > 0) gdi32_ExtTextOutW(dc, segX, y, 0, NULL, tmp, n, dx);
            /* the selected part, again, highlighted */
            if (showSel && s1 > a && s0 < a + n) {
                ULONG ss = MAX(s0, a), se = MIN(s1, a + n);
                LONG sx = x + XOf(w, e, start, ss), ex = x + XOf(w, e, start, se);
                RECT hr = { sx, y, ex, y + e->LineH };
                COLORREF ob = gdi32_SetBkColor(dc, W32SysColor(e->Focus ? COLOR_HIGHLIGHT : COLOR_BTNFACE));
                COLORREF ot = gdi32_SetTextColor(dc, W32SysColor(e->Focus ? COLOR_HIGHLIGHTTEXT : COLOR_WINDOWTEXT));
                gdi32_ExtTextOutW(dc, segX, y, ETO_CLIPPED | ETO_OPAQUE, &hr, tmp, n, dx);
                gdi32_SetBkColor(dc, ob);
                gdi32_SetTextColor(dc, ot);
            }
            a += n;
        }
        /* a selected line break shows as a little block */
        if (showSel && e->Breaks[li] && s0 <= end && s1 > end) {
            LONG ex = x + XOf(w, e, start, end);
            RECT hr = { ex, y, ex + e->AvgW / 2, y + e->LineH };
            HBRUSH hb = gdi32_CreateSolidBrush(W32SysColor(e->Focus ? COLOR_HIGHLIGHT : COLOR_BTNFACE));
            user32_FillRect(dc, &hr, hb);
            gdi32_DeleteObject(hb);
        }
    }
    if (dx) ExFreePool(dx);
    if (tmp) ExFreePool(tmp);
    gdi32_RestoreDC(dc, saved);
    gdi32_SelectObject(dc, of);
}

/* ------------------------------------------------------------ changing the text */
static BOOLEAN Grow(EDIT *e, ULONG Need)
{
    if (Need + 1 <= e->Cap) return TRUE;
    ULONG cap = MAX(Need + 1, e->Cap * 2);
    cap = MAX(cap, 64u);
    PWCHAR n = ExAllocatePoolWithTag(NonPagedPool, cap * sizeof(WCHAR), 'bE23');
    if (!n) return FALSE;
    if (e->Buf) { memcpy(n, e->Buf, e->Len * sizeof(WCHAR)); ExFreePool(e->Buf); }
    e->Buf = n;
    e->Cap = cap;
    return TRUE;
}

/* [From, To) becomes Text; FALSE when it doesn't fit */
static BOOLEAN Replace(PW32_WND w, EDIT *e, ULONG From, ULONG To, LPCWSTR Text, ULONG n, BOOLEAN Undo, BOOLEAN Notify)
{
    From = MIN(From, e->Len);
    To = MIN(MAX(To, From), e->Len);
    ULONG newLen = e->Len - (To - From) + n;
    if (newLen > e->Limit && n > (To - From)) {
        /* as much as fits */
        ULONG room = e->Limit > e->Len - (To - From) ? e->Limit - (e->Len - (To - From)) : 0;
        if (Notify) W32SendNotify(w, EN_MAXTEXT);
        if (!room) return FALSE;
        n = room;
        newLen = e->Len - (To - From) + n;
    }
    if (!Grow(e, newLen)) return FALSE;
    if (Undo) {
        if (e->UndoText) { ExFreePool(e->UndoText); e->UndoText = NULL; }
        e->UndoLen = To - From;
        if (e->UndoLen) {
            e->UndoText = ExAllocatePoolWithTag(NonPagedPool, e->UndoLen * sizeof(WCHAR), 'uE23');
            if (e->UndoText) memcpy(e->UndoText, e->Buf + From, e->UndoLen * sizeof(WCHAR));
            else e->UndoLen = 0;
        }
        e->UndoPos = From;
        e->UndoInsLen = n;
        e->CanUndo = TRUE;
    }
    memmove(e->Buf + From + n, e->Buf + To, (e->Len - To) * sizeof(WCHAR));
    if (n) memcpy(e->Buf + From, Text, n * sizeof(WCHAR));
    e->Len = newLen;
    e->Buf[e->Len] = 0;
    e->Anchor = e->Caret = From + n;
    e->Modified = TRUE;
    Reflow(w, e);
    if (e->TopLine >= e->LineCount) e->TopLine = e->LineCount ? e->LineCount - 1 : 0;
    if (Notify) W32SendNotify(w, EN_UPDATE);
    ScrollBars(w, e);
    Redraw(w);
    ShowCaretPos(w, e);
    if (Notify && W32WndNoErr(w->Handle)) W32SendNotify(w, EN_CHANGE);
    return TRUE;
}

static VOID SetAll(PW32_WND w, EDIT *e, LPCWSTR Text)
{
    ULONG n = Text ? (ULONG)wcslen(Text) : 0;
    ULONG keep = e->Limit;
    e->Limit = MAX(e->Limit, n);
    Replace(w, e, 0, e->Len, Text, n, FALSE, FALSE);
    e->Limit = keep;
    e->Anchor = e->Caret = 0;
    e->TopLine = 0;
    e->XOff = 0;
    e->Modified = FALSE;
    e->CanUndo = FALSE;
    ScrollBars(w, e);
    Redraw(w);
    PlaceCaret(w, e);
}

static VOID Select(PW32_WND w, EDIT *e, ULONG Anchor, ULONG Caret)
{
    Anchor = MIN(Anchor, e->Len);
    Caret = MIN(Caret, e->Len);
    /* never between CR and LF */
    if (Caret > 0 && Caret < e->Len && e->Buf[Caret - 1] == L'\r' && e->Buf[Caret] == L'\n') Caret++;
    if (Anchor > 0 && Anchor < e->Len && e->Buf[Anchor - 1] == L'\r' && e->Buf[Anchor] == L'\n') Anchor++;
    if (Anchor == e->Anchor && Caret == e->Caret) { ShowCaretPos(w, e); return; }
    BOOLEAN hadSel = e->Anchor != e->Caret, hasSel = Anchor != Caret;
    e->Anchor = Anchor;
    e->Caret = Caret;
    if (hadSel || hasSel) Redraw(w);
    ShowCaretPos(w, e);
}

/* ------------------------------------------------------------ the clipboard */
static VOID Copy(PW32_WND w, EDIT *e)
{
    ULONG s0 = MIN(e->Anchor, e->Caret), s1 = MAX(e->Anchor, e->Caret);
    if (s0 == s1 || (w->Style & ES_PASSWORD)) return;
    HGLOBAL WINAPI kernel32_GlobalAlloc(UINT, SIZE_T);
    LPVOID WINAPI kernel32_GlobalLock(HGLOBAL);
    BOOL WINAPI kernel32_GlobalUnlock(HGLOBAL);
    HGLOBAL g = kernel32_GlobalAlloc(0x0042, (s1 - s0 + 1) * sizeof(WCHAR));
    PWCHAR p = g ? kernel32_GlobalLock(g) : NULL;
    if (!p) return;
    memcpy(p, e->Buf + s0, (s1 - s0) * sizeof(WCHAR));
    p[s1 - s0] = 0;
    kernel32_GlobalUnlock(g);
    if (user32_OpenClipboard(w->Handle)) {
        user32_EmptyClipboard();
        user32_SetClipboardData(13, g);
        user32_CloseClipboard();
    }
}

static VOID Paste(PW32_WND w, EDIT *e)
{
    if (w->Style & ES_READONLY) return;
    LPVOID WINAPI kernel32_GlobalLock(HGLOBAL);
    BOOL WINAPI kernel32_GlobalUnlock(HGLOBAL);
    HGLOBAL WINAPI kernel32_GlobalFree(HGLOBAL);
    if (!user32_OpenClipboard(w->Handle)) return;
    HANDLE g = user32_GetClipboardData(13);
    user32_CloseClipboard();
    PWCHAR p = g ? kernel32_GlobalLock(g) : NULL;
    if (p) {
        ULONG n = (ULONG)wcslen(p);
        /* one line only for a single-line box */
        if (!Multi(w)) { ULONG k = 0; while (k < n && p[k] != L'\r' && p[k] != L'\n') k++; n = k; }
        ULONG s0 = MIN(e->Anchor, e->Caret), s1 = MAX(e->Anchor, e->Caret);
        Replace(w, e, s0, s1, p, n, TRUE, TRUE);
        kernel32_GlobalUnlock(g);
    }
    if (g) kernel32_GlobalFree(g);
}

static VOID DoUndo(PW32_WND w, EDIT *e)
{
    if (!e->CanUndo) return;
    /* the inserted text goes back to what was there; and that can be undone again */
    ULONG pos = e->UndoPos, ins = e->UndoInsLen;
    PWCHAR old = e->UndoText;
    ULONG oldLen = e->UndoLen;
    e->UndoText = NULL;
    Replace(w, e, pos, pos + ins, old, oldLen, TRUE, TRUE);
    if (old) ExFreePool(old);
    e->Anchor = pos;
    e->Caret = pos + oldLen;
    Redraw(w);
    ShowCaretPos(w, e);
}

/* ------------------------------------------------------------ words */
static BOOLEAN IsWordChar(WCHAR c) { return c > L' ' && !wcschr(L".,;:!?\"'()[]{}<>/\\|-+=*&^%$#@~`", c); }
static ULONG WordLeft(EDIT *e, ULONG p)
{
    while (p > 0 && !IsWordChar(e->Buf[p - 1])) p--;
    while (p > 0 && IsWordChar(e->Buf[p - 1])) p--;
    return p;
}
static ULONG WordRight(EDIT *e, ULONG p)
{
    while (p < e->Len && IsWordChar(e->Buf[p])) p++;
    while (p < e->Len && !IsWordChar(e->Buf[p]) && e->Buf[p] != L'\r' && e->Buf[p] != L'\n') p++;
    if (p < e->Len && (e->Buf[p] == L'\r' || e->Buf[p] == L'\n') && p == e->Len) p++;
    return p;
}

/* ------------------------------------------------------------ keys */
static VOID Key(PW32_WND w, EDIT *e, UINT vk)
{
    BOOLEAN shift = (W32KeyState[VK_SHIFT] & 0x80) != 0, ctrl = (W32KeyState[VK_CONTROL] & 0x80) != 0;
    ULONG c = e->Caret, line = LineOf(e, c);
    ULONG s0 = MIN(e->Anchor, e->Caret), s1 = MAX(e->Anchor, e->Caret);
    BOOLEAN keepX = FALSE;
    switch (vk) {
    case VK_LEFT:
        if (!shift && s0 != s1) { c = s0; break; }
        if (ctrl) c = WordLeft(e, c);
        else if (c > 0) { c--; if (c > 0 && e->Buf[c] == L'\n' && e->Buf[c - 1] == L'\r') c--; }
        break;
    case VK_RIGHT:
        if (!shift && s0 != s1) { c = s1; break; }
        if (ctrl) c = WordRight(e, c);
        else if (c < e->Len) { if (e->Buf[c] == L'\r' && c + 1 < e->Len && e->Buf[c + 1] == L'\n') c += 2; else c++; }
        break;
    case VK_UP: case VK_DOWN: case VK_PRIOR: case VK_NEXT: {
        if (!Multi(w)) {
            if (vk == VK_UP || vk == VK_PRIOR) c = 0; else c = e->Len;
            break;
        }
        LONG step = (vk == VK_UP || vk == VK_DOWN) ? 1 : (LONG)VisibleLines(w, e) - 1;
        if (step < 1) step = 1;
        LONG nl = (LONG)line + ((vk == VK_UP || vk == VK_PRIOR) ? -step : step);
        if (nl < 0) { c = ctrl ? c : 0; if (vk == VK_UP) nl = 0; }
        if (nl >= (LONG)e->LineCount) nl = e->LineCount - 1;
        if (vk == VK_PRIOR || vk == VK_NEXT) {
            LONG top = (LONG)e->TopLine + ((vk == VK_PRIOR) ? -step : step);
            top = MAX(0, MIN(top, MAX(0, (LONG)e->LineCount - (LONG)VisibleLines(w, e))));
            e->TopLine = (ULONG)top;
            ScrollBars(w, e);
            Redraw(w);
        }
        if (!e->DesiredX) e->DesiredX = PosOf(w, e, c).x + e->XOff + 1;
        RECT r = TextRect(w, e);
        LONG y = r.top + (nl - (LONG)e->TopLine) * e->LineH;
        LONG tx = e->DesiredX - 1 - e->XOff;
        c = PosFromPoint(w, e, tx, y);
        keepX = TRUE;
        break;
    }
    case VK_HOME: c = ctrl ? 0 : e->Lines[line]; break;
    case VK_END: c = ctrl ? e->Len : LineEnd(e, line); break;
    case VK_DELETE:
        if (w->Style & ES_READONLY) return;
        if (shift && s0 != s1) { Copy(w, e); Replace(w, e, s0, s1, NULL, 0, TRUE, TRUE); return; }
        if (s0 != s1) { Replace(w, e, s0, s1, NULL, 0, TRUE, TRUE); return; }
        if (c >= e->Len) return;
        {
            ULONG to = ctrl ? WordRight(e, c) : (e->Buf[c] == L'\r' && c + 1 < e->Len && e->Buf[c + 1] == L'\n') ? c + 2 : c + 1;
            Replace(w, e, c, to, NULL, 0, TRUE, TRUE);
        }
        return;
    case VK_INSERT:
        if (ctrl) Copy(w, e);
        else if (shift) Paste(w, e);
        return;
    default: return;
    }
    if (!keepX) e->DesiredX = 0;
    Select(w, e, shift ? e->Anchor : c, c);
}

static VOID Char(PW32_WND w, EDIT *e, WCHAR ch)
{
    ULONG s0 = MIN(e->Anchor, e->Caret), s1 = MAX(e->Anchor, e->Caret);
    BOOLEAN ro = (w->Style & ES_READONLY) != 0;
    e->DesiredX = 0;
    switch (ch) {
    case 1: Select(w, e, 0, e->Len); return;                      /* Ctrl+A */
    case 3: Copy(w, e); return;                                    /* Ctrl+C */
    case 22: if (!ro) Paste(w, e); return;                         /* Ctrl+V */
    case 24: if (!ro && s0 != s1) { Copy(w, e); Replace(w, e, s0, s1, NULL, 0, TRUE, TRUE); } return;   /* Ctrl+X */
    case 26: if (!ro) DoUndo(w, e); return;                        /* Ctrl+Z */
    case 8:                                                        /* Backspace */
        if (ro) return;
        if (s0 != s1) { Replace(w, e, s0, s1, NULL, 0, TRUE, TRUE); return; }
        if (!s0) return;
        {
            ULONG from = s0 - 1;
            if (from > 0 && e->Buf[from] == L'\n' && e->Buf[from - 1] == L'\r') from--;
            Replace(w, e, from, s0, NULL, 0, TRUE, TRUE);
        }
        return;
    case 0x7F:                                                     /* Ctrl+Backspace */
        if (ro) return;
        Replace(w, e, WordLeft(e, s0), s1, NULL, 0, TRUE, TRUE);
        return;
    case L'\r': case L'\n':
        if (ro || !Multi(w)) return;
        Replace(w, e, s0, s1, L"\r\n", 2, TRUE, TRUE);
        return;
    case L'\t':
        if (ro || !Multi(w)) return;
        break;
    case 0x1B: return;
    }
    if (ro || (ch < L' ' && ch != L'\t')) return;
    if ((w->Style & ES_NUMBER) && (ch < L'0' || ch > L'9')) { user32_MessageBeep(0); return; }
    if (w->Style & ES_UPPERCASE) ch = W32Upper(ch);
    if (w->Style & ES_LOWERCASE) ch = W32Lower(ch);
    if (!Replace(w, e, s0, s1, &ch, 1, TRUE, TRUE)) user32_MessageBeep(0);
}

/* ------------------------------------------------------------ the window procedure */
static VOID MakeCaret(PW32_WND w, EDIT *e)
{
    user32_CreateCaret(w->Handle, NULL, 1, e->LineH);
    PlaceCaret(w, e);
    user32_ShowCaret(w->Handle);
    e->CaretMade = TRUE;
}

static VOID ContextMenu(PW32_WND w, EDIT *e, LONG x, LONG y)
{
    HMENU WINAPI user32_CreatePopupMenu(VOID);
    BOOL WINAPI user32_AppendMenuW(HMENU, UINT, UINT_PTR, LPCWSTR);
    BOOL WINAPI user32_DestroyMenu(HMENU);
    HMENU m = user32_CreatePopupMenu();
    BOOLEAN ro = (w->Style & ES_READONLY) != 0, sel = e->Anchor != e->Caret, pw = (w->Style & ES_PASSWORD) != 0;
    user32_AppendMenuW(m, e->CanUndo && !ro ? 0 : MF_GRAYED, WM_UNDO, L"&Undo");
    user32_AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    user32_AppendMenuW(m, sel && !ro && !pw ? 0 : MF_GRAYED, WM_CUT, L"Cu&t");
    user32_AppendMenuW(m, sel && !pw ? 0 : MF_GRAYED, WM_COPY, L"&Copy");
    user32_AppendMenuW(m, !ro && user32_IsClipboardFormatAvailable(13) ? 0 : MF_GRAYED, WM_PASTE, L"&Paste");
    user32_AppendMenuW(m, sel && !ro ? 0 : MF_GRAYED, WM_CLEAR, L"&Delete");
    user32_AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    user32_AppendMenuW(m, e->Len ? 0 : MF_GRAYED, 0xB1 /* EM_SETSEL */, L"Select &All");
    if (x == -1 && y == -1) { POINT p = PosOf(w, e, e->Caret); W32ClientToScreen(w, &p); x = p.x; y = p.y + e->LineH; }
    int cmd = W32TrackPopupMenu(m, TPM_RETURNCMD | TPM_NONOTIFY, x, y, w, TRUE);
    user32_DestroyMenu(m);
    if (cmd == 0xB1) Select(w, e, 0, e->Len);
    else if (cmd) W32SendMessage(w, (UINT)cmd, 0, 0, TRUE);
}

LRESULT CALLBACK W32EditProc(HWND h, UINT Msg, WPARAM wp, LPARAM lp)
{
    PW32_WND w = W32WndNoErr(h);
    if (!w) return 0;
    EDIT *e = Ed(w);
    if (!e) {
        if (Msg != WM_NCCREATE) return W32DefWindowProc(w, Msg, wp, lp, TRUE);
        e = ExAllocatePoolZero(NonPagedPool, sizeof(EDIT), 'dE23');
        if (!e) return FALSE;
        w->CtlData = e;
        e->Limit = Multi(w) ? 0x7FFFFFFE : 0x7FFE;
        e->PassChar = (w->Style & ES_PASSWORD) ? 0x25CF : 0;
        Grow(e, 16);
        if (e->Buf) e->Buf[0] = 0;
        SetFont(w, e);
        /* a single-line box scrolls sideways always */
        if (!Multi(w)) w->Style |= ES_AUTOHSCROLL;
        CREATESTRUCTW *cs = (CREATESTRUCTW *)lp;
        Reflow(w, e);
        if (cs && cs->lpszName && (ULONG_PTR)cs->lpszName >= 0x10000) SetAll(w, e, cs->lpszName);
        W32SetText(w, L"");
        return TRUE;
    }
    switch (Msg) {
    case WM_CREATE: ScrollBars(w, e); return 0;
    case WM_NCDESTROY:
        if (e->Buf) ExFreePool(e->Buf);
        if (e->Lines) ExFreePool(e->Lines);
        if (e->Breaks) ExFreePool(e->Breaks);
        if (e->UndoText) ExFreePool(e->UndoText);
        if (e->Measure) gdi32_DeleteDC(e->Measure);
        ExFreePool(e);
        w->CtlData = NULL;
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = user32_BeginPaint(h, &ps);
        if (dc) Paint(w, e, dc);
        user32_EndPaint(h, &ps);
        return 0;
    }
    case WM_SIZE:
        Reflow(w, e);
        if (e->TopLine >= e->LineCount) e->TopLine = e->LineCount ? e->LineCount - 1 : 0;
        ScrollBars(w, e);
        Redraw(w);
        PlaceCaret(w, e);
        return 0;
    case WM_SETFONT:
        w->Font = (HFONT)wp;
        SetFont(w, e);
        Reflow(w, e);
        ScrollBars(w, e);
        if (e->Focus) MakeCaret(w, e);
        if (lp) Redraw(w);
        return 0;
    case WM_GETFONT: return (LRESULT)w->Font;
    case WM_SETTEXT: SetAll(w, e, (LPCWSTR)lp); if (!Multi(w)) W32SendNotify(w, EN_CHANGE); return TRUE;
    case WM_GETTEXT: {
        ULONG n = (ULONG)wp;
        if (!n || !lp) return 0;
        ULONG k = MIN(e->Len, n - 1);
        memcpy((PWCHAR)lp, e->Buf, k * sizeof(WCHAR));
        ((PWCHAR)lp)[k] = 0;
        return k;
    }
    case WM_GETTEXTLENGTH: return e->Len;
    case WM_GETDLGCODE: {
        LRESULT code = DLGC_WANTCHARS | DLGC_HASSETSEL | DLGC_WANTARROWS;
        LPMSG m = (LPMSG)lp;
        if (Multi(w) && m && m->message == WM_KEYDOWN && m->wParam == VK_RETURN && (w->Style & ES_WANTRETURN)) code |= DLGC_WANTALLKEYS;
        if (m && m->message == WM_KEYDOWN && m->wParam == VK_ESCAPE && Multi(w)) code &= ~DLGC_WANTALLKEYS;
        return code;
    }
    case WM_SETFOCUS:
        e->Focus = TRUE;
        MakeCaret(w, e);
        if (e->Anchor != e->Caret) Redraw(w);
        W32SendNotify(w, EN_SETFOCUS);
        return 0;
    case WM_KILLFOCUS:
        e->Focus = FALSE;
        e->Tracking = FALSE;
        if (e->CaretMade) { user32_DestroyCaret(); e->CaretMade = FALSE; }
        if (e->Anchor != e->Caret) Redraw(w);
        W32SendNotify(w, EN_KILLFOCUS);
        return 0;
    case WM_ENABLE: Redraw(w); return 0;
    case WM_KEYDOWN: Key(w, e, (UINT)wp); return 0;
    case WM_CHAR: Char(w, e, (WCHAR)wp); return 0;
    case WM_LBUTTONDOWN: {
        if (!e->Focus) W32SetFocus(w);
        ULONG p = PosFromPoint(w, e, (SHORT)LOWORD(lp), (SHORT)HIWORD(lp));
        e->DesiredX = 0;
        Select(w, e, (wp & MK_SHIFT) ? e->Anchor : p, p);
        e->Tracking = TRUE;
        W32SetCapture(w);
        return 0;
    }
    case WM_LBUTTONDBLCLK: {
        ULONG p = PosFromPoint(w, e, (SHORT)LOWORD(lp), (SHORT)HIWORD(lp));
        ULONG a = p, b = p;
        while (a > 0 && IsWordChar(e->Buf[a - 1])) a--;
        while (b < e->Len && IsWordChar(e->Buf[b])) b++;
        while (b < e->Len && e->Buf[b] == L' ') b++;
        Select(w, e, a, b);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (e->Tracking) {
            LONG x = (SHORT)LOWORD(lp), y = (SHORT)HIWORD(lp);
            RECT r = TextRect(w, e);
            if (Multi(w)) {
                if (y < r.top && e->TopLine > 0) ScrollTo(w, e, (LONG)e->TopLine - 1, e->XOff);
                else if (y >= r.bottom && e->TopLine + VisibleLines(w, e) < e->LineCount) ScrollTo(w, e, (LONG)e->TopLine + 1, e->XOff);
            }
            ULONG p = PosFromPoint(w, e, x, y);
            Select(w, e, e->Anchor, p);
        }
        return 0;
    case WM_LBUTTONUP: case WM_CAPTURECHANGED:
        if (e->Tracking) { e->Tracking = FALSE; if (Msg == WM_LBUTTONUP) W32SetCapture(NULL); }
        return 0;
    case WM_RBUTTONUP: {
        POINT p = { (SHORT)LOWORD(lp), (SHORT)HIWORD(lp) };
        W32ClientToScreen(w, &p);
        if (w->Parent && W32SendMessage(w, WM_CONTEXTMENU, (WPARAM)h, MAKELPARAM(p.x, p.y), TRUE)) return 0;
        return 0;
    }
    case WM_CONTEXTMENU:
        if (!e->Focus) W32SetFocus(w);
        ContextMenu(w, e, (SHORT)LOWORD(lp), (SHORT)HIWORD(lp));
        return 0;
    case WM_MOUSEWHEEL:
        if (Multi(w)) { ScrollTo(w, e, (LONG)e->TopLine - ((SHORT)HIWORD(wp) / 120) * 3, e->XOff); return 0; }
        break;
    case WM_VSCROLL: {
        LONG vis = (LONG)VisibleLines(w, e), top = (LONG)e->TopLine;
        switch (LOWORD(wp)) {
        case 0: top--; break;
        case 1: top++; break;
        case 2: top -= vis; break;
        case 3: top += vis; break;
        case 4: case 5: top = (SHORT)HIWORD(wp); break;
        case 6: top = 0; break;
        case 7: top = (LONG)e->LineCount; break;
        default: return 0;
        }
        top = MIN(top, MAX(0, (LONG)e->LineCount - vis));
        ScrollTo(w, e, top, e->XOff);
        return 0;
    }
    case WM_HSCROLL: {
        RECT r = TextRect(w, e);
        LONG x = e->XOff, page = r.right - r.left;
        switch (LOWORD(wp)) {
        case 0: x -= e->AvgW; break;
        case 1: x += e->AvgW; break;
        case 2: x -= page; break;
        case 3: x += page; break;
        case 4: case 5: x = (SHORT)HIWORD(wp); break;
        case 6: x = 0; break;
        case 7: x = e->MaxWidth; break;
        default: return 0;
        }
        x = MIN(x, MAX(0, e->MaxWidth + e->AvgW - page));
        ScrollTo(w, e, (LONG)e->TopLine, x);
        return 0;
    }
    case WM_CUT: { ULONG s0 = MIN(e->Anchor, e->Caret), s1 = MAX(e->Anchor, e->Caret); if (s0 != s1 && !(w->Style & ES_READONLY)) { Copy(w, e); Replace(w, e, s0, s1, NULL, 0, TRUE, TRUE); } return 0; }
    case WM_COPY: Copy(w, e); return 0;
    case WM_PASTE: Paste(w, e); return 0;
    case WM_CLEAR: { ULONG s0 = MIN(e->Anchor, e->Caret), s1 = MAX(e->Anchor, e->Caret); if (s0 != s1 && !(w->Style & ES_READONLY)) Replace(w, e, s0, s1, NULL, 0, TRUE, TRUE); return 0; }
    case WM_UNDO: case 0x00C7: /* EM_UNDO */ DoUndo(w, e); return TRUE;

    case 0x00B0: { /* EM_GETSEL */
        ULONG s0 = MIN(e->Anchor, e->Caret), s1 = MAX(e->Anchor, e->Caret);
        if (wp) *(DWORD *)wp = s0;
        if (lp) *(DWORD *)lp = s1;
        return MAKELONG(MIN(s0, 0xFFFFu), MIN(s1, 0xFFFFu));
    }
    case 0x00B1: { /* EM_SETSEL */
        LONG a = (LONG)wp, b = (LONG)lp;
        if (a == -1) { Select(w, e, e->Caret, e->Caret); return 0; }
        if (b == -1 || (ULONG)b > e->Len) b = (LONG)e->Len;
        if ((ULONG)a > e->Len) a = (LONG)e->Len;
        if (a < 0) a = 0;
        Select(w, e, (ULONG)a, (ULONG)b);
        return 0;
    }
    case 0x00B2: /* EM_GETRECT */ if (lp) *(RECT *)lp = TextRect(w, e); return 0;
    case 0x00B3: case 0x00B4: /* EM_SETRECT(NP) */
        if (lp) { e->Format = *(RECT *)lp; e->HaveFormat = TRUE; } else e->HaveFormat = FALSE;
        Reflow(w, e);
        if (Msg == 0x00B3) Redraw(w);
        return 0;
    case 0x00B5: { /* EM_SCROLL */
        LONG before = (LONG)e->TopLine;
        W32SendMessage(w, WM_VSCROLL, wp, 0, TRUE);
        return MAKELONG((LONG)e->TopLine - before, 1);
    }
    case 0x00B6: /* EM_LINESCROLL */ ScrollTo(w, e, (LONG)e->TopLine + (LONG)lp, e->XOff + (LONG)wp * e->AvgW); return TRUE;
    case 0x00B7: /* EM_SCROLLCARET */ ShowCaretPos(w, e); return TRUE;
    case 0x00B8: return e->Modified;
    case 0x00B9: e->Modified = wp != 0; return 0;
    case 0x00BA: return e->LineCount;
    case 0x00BB: { /* EM_LINEINDEX */
        LONG li = (LONG)wp;
        if (li == -1) li = (LONG)LineOf(e, e->Caret);
        if (li < 0 || (ULONG)li >= e->LineCount) return -1;
        return e->Lines[li];
    }
    case 0x00BC: { /* EM_SETHANDLE */
        LPVOID WINAPI kernel32_LocalLock(HANDLE);
        BOOL WINAPI kernel32_LocalUnlock(HANDLE);
        PVOID p = kernel32_LocalLock((HANDLE)wp);
        if (p) {
            if (w->Unicode) SetAll(w, e, p);
            else { PWCHAR t = W32DupAtoW(p); SetAll(w, e, t); if (t) W32Free(t); }
            kernel32_LocalUnlock((HANDLE)wp);
        }
        return 0;
    }
    case 0x00BD: { /* EM_GETHANDLE: a copy the program can read */
        HANDLE WINAPI kernel32_LocalAlloc(UINT, SIZE_T);
        LPVOID WINAPI kernel32_LocalLock(HANDLE);
        BOOL WINAPI kernel32_LocalUnlock(HANDLE);
        HANDLE hm = kernel32_LocalAlloc(0x0042, (e->Len + 1) * sizeof(WCHAR));
        PVOID p = hm ? kernel32_LocalLock(hm) : NULL;
        if (p) {
            if (w->Unicode) { memcpy(p, e->Buf, e->Len * sizeof(WCHAR)); ((PWCHAR)p)[e->Len] = 0; }
            else W32WtoA(p, e->Len * 2 + 1, e->Buf, (int)e->Len), ((PCHAR)p)[e->Len] = 0;
            kernel32_LocalUnlock(hm);
        }
        return (LRESULT)hm;
    }
    case 0x00BE: return e->TopLine;   /* EM_GETTHUMB */
    case 0x00C1: { /* EM_LINELENGTH */
        LONG ci = (LONG)wp;
        if (ci == -1) {
            ULONG s0 = MIN(e->Anchor, e->Caret), s1 = MAX(e->Anchor, e->Caret);
            ULONG l0 = LineOf(e, s0), l1 = LineOf(e, s1);
            return (s0 - e->Lines[l0]) + (LineEnd(e, l1) - s1);
        }
        if ((ULONG)ci > e->Len) return 0;
        ULONG li = LineOf(e, (ULONG)ci);
        return LineEnd(e, li) - e->Lines[li];
    }
    case 0x00C2: { /* EM_REPLACESEL */
        LPCWSTR t = (LPCWSTR)lp;
        ULONG s0 = MIN(e->Anchor, e->Caret), s1 = MAX(e->Anchor, e->Caret);
        Replace(w, e, s0, s1, t, t ? (ULONG)wcslen(t) : 0, wp != 0, TRUE);
        return 0;
    }
    case 0x00C4: { /* EM_GETLINE */
        if ((ULONG)wp >= e->LineCount || !lp) return 0;
        ULONG max = *(WORD *)lp, n = MIN(LineEnd(e, (ULONG)wp) - e->Lines[wp], max);
        memcpy((PWCHAR)lp, e->Buf + e->Lines[wp], n * sizeof(WCHAR));
        return n;
    }
    case 0x00C5: /* EM_LIMITTEXT / EM_SETLIMITTEXT */
        e->Limit = wp ? (ULONG)wp : (Multi(w) ? 0x7FFFFFFE : 0x7FFFFFFE);
        return 0;
    case 0x00D5: return e->Limit;
    case 0x00C6: return e->CanUndo;
    case 0x00C8: return wp;            /* EM_FMTLINES */
    case 0x00C9: { /* EM_LINEFROMCHAR */
        LONG ci = (LONG)wp;
        if (ci == -1) ci = (LONG)MIN(e->Anchor, e->Caret);
        return LineOf(e, MIN((ULONG)ci, e->Len));
    }
    case 0x00CB: { /* EM_SETTABSTOPS */
        e->TabCount = MIN((int)wp, 32);
        for (int i = 0; i < e->TabCount; i++) e->Tabs[i] = ((INT *)lp)[i];
        Reflow(w, e);
        Redraw(w);
        return TRUE;
    }
    case 0x00CC: /* EM_SETPASSWORDCHAR */
        e->PassChar = (WCHAR)wp;
        if (wp) w->Style |= ES_PASSWORD; else w->Style &= ~ES_PASSWORD;
        Reflow(w, e);
        Redraw(w);
        return 0;
    case 0x00D2: return e->PassChar;
    case 0x00CD: e->CanUndo = FALSE; return 0;
    case 0x00CE: return Multi(w) ? e->TopLine : 0;
    case 0x00CF: /* EM_SETREADONLY */
        if (wp) w->Style |= ES_READONLY; else w->Style &= ~ES_READONLY;
        Redraw(w);
        return TRUE;
    case 0x00D0: case 0x00D1: return 0;     /* word break procedures */
    case 0x00D3: /* EM_SETMARGINS */
        if (wp & 1) e->LeftMargin = LOWORD(lp) == 0xFFFF ? 2 : LOWORD(lp);
        if (wp & 2) e->RightMargin = HIWORD(lp) == 0xFFFF ? 2 : HIWORD(lp);
        Reflow(w, e);
        Redraw(w);
        return 0;
    case 0x00D4: return MAKELONG(e->LeftMargin, e->RightMargin);
    case 0x00D6: { /* EM_POSFROMCHAR */
        if ((ULONG)wp > e->Len) return -1;
        POINT p = PosOf(w, e, (ULONG)wp);
        return MAKELONG((SHORT)p.x, (SHORT)p.y);
    }
    case 0x00D7: { /* EM_CHARFROMPOS */
        ULONG p = PosFromPoint(w, e, (SHORT)LOWORD(lp), (SHORT)HIWORD(lp));
        return MAKELONG(MIN(p, 0xFFFFu), MIN(LineOf(e, p), 0xFFFFu));
    }
    case 0x00D8: case 0x00D9: return 0;     /* IME */
    case 0x1501: case 0x1502: return 0;     /* EM_SETCUEBANNER, EM_GETCUEBANNER */
    }
    return W32DefWindowProc(w, Msg, wp, lp, TRUE);
}
