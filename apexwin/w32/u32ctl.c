/*
 * u32ctl.c - user32: the standard controls. Button, Static, ScrollBar (and the scroll bars
 * of any window), ListBox and ComboBox. (Edit is in u32edit.c.) All are Unicode window
 * procedures; ANSI programs reach them through W32CallProc's conversions.
 */
#include "w32.h"
COLORREF WINAPI gdi32_GetTextColor(HDC h);
HDC WINAPI user32_GetWindowDC(HWND h);

/* ------------------------------------------------------------ shared */
HFONT W32WndFont(PW32_WND w) { return w && w->Font ? w->Font : GdiDefaultGuiFont(); }

VOID W32SendNotify(PW32_WND c, UINT Code)
{
    if (!c || !c->Parent) return;
    W32SendMessage(c->Parent, WM_COMMAND, MAKEWPARAM((UINT)c->Id, Code), (LPARAM)c->Handle, TRUE);
}

static RECT ClientR(PW32_WND w) { return (RECT){ 0, 0, w->Client.right - w->Client.left, w->Client.bottom - w->Client.top }; }

/* the background brush the parent wants (WM_CTLCOLORxxx), with the DC's colours set */
static HBRUSH CtlColor(PW32_WND w, HDC dc, UINT Msg)
{
    gdi32_SetTextColor(dc, W32SysColor(Msg == WM_CTLCOLOREDIT || Msg == WM_CTLCOLORLISTBOX ? COLOR_WINDOWTEXT : 18 /* COLOR_BTNTEXT */));
    gdi32_SetBkColor(dc, W32SysColor(Msg == WM_CTLCOLOREDIT || Msg == WM_CTLCOLORLISTBOX ? COLOR_WINDOW : COLOR_BTNFACE));
    HBRUSH b = NULL;
    if (w->Parent) b = (HBRUSH)W32SendMessage(w->Parent, Msg, (WPARAM)dc, (LPARAM)w->Handle, TRUE);
    if (!b) b = (HBRUSH)W32DefWindowProc(w, Msg, (WPARAM)dc, (LPARAM)w->Handle, TRUE);
    return b;
}

static PVOID CtlAlloc(PW32_WND w, ULONG Size)
{
    if (!w->CtlData) w->CtlData = ExAllocatePoolZero(NonPagedPool, Size, 'lC23');
    return w->CtlData;
}
static VOID CtlFree(PW32_WND w) { if (w->CtlData) { ExFreePool(w->CtlData); w->CtlData = NULL; } }

static VOID Fill(HDC dc, RECT r, COLORREF c) { HBRUSH b = gdi32_CreateSolidBrush(c); user32_FillRect(dc, &r, b); gdi32_DeleteObject(b); }
static VOID Frame(HDC dc, RECT r, COLORREF c) { HBRUSH b = gdi32_CreateSolidBrush(c); user32_FrameRect(dc, &r, b); gdi32_DeleteObject(b); }

/* ------------------------------------------------------------ Button */
#define BS_TYPEMASK 0xF
#define BM_GETCHECK 0x00F0
#define BM_SETCHECK 0x00F1
#define BM_GETSTATE 0x00F2
#define BM_SETSTATE 0x00F3
#define BM_SETSTYLE 0x00F4
#define BM_CLICK 0x00F5
#define BM_GETIMAGE 0x00F6
#define BM_SETIMAGE 0x00F7
#define BST_CHECKED 1
#define BST_INDETERMINATE 2
#define BST_PUSHED 4
#define BST_FOCUS 8

typedef struct { UINT Check; BOOLEAN Pushed, Focus, Hot, Tracking; HANDLE Image; UINT ImageType; } BTN;

static UINT BtnType(PW32_WND w) { return w->Style & BS_TYPEMASK; }
static BOOLEAN IsPush(UINT t) { return t == 0 || t == 1 || t == 0xA || t == 0xB; }

static VOID BtnPaint(PW32_WND w, HDC dc)
{
    BTN *b = w->CtlData;
    if (!b) return;
    RECT r = ClientR(w);
    UINT t = BtnType(w);
    BOOLEAN dis = (w->Style & WS_DISABLED) != 0;
    HGDIOBJ oldFont = gdi32_SelectObject(dc, W32WndFont(w));
    if (t == 0xB) {
        /* owner drawn */
        DRAWITEMSTRUCT di = { 4 /* ODT_BUTTON */, (UINT)w->Id, 0, 1 /* ODA_DRAWENTIRE */,
                              (b->Pushed ? 1 : 0) | (b->Focus ? 0x10 : 0) | (dis ? 4 : 0), w->Handle, dc, r, 0 };
        if (w->Parent) W32SendMessage(w->Parent, WM_DRAWITEM, w->Id, (LPARAM)&di, TRUE);
        gdi32_SelectObject(dc, oldFont);
        return;
    }
    BOOLEAN push = IsPush(t) || (w->Style & 0x1000 /* BS_PUSHLIKE */);
    HBRUSH bg = CtlColor(w, dc, push ? WM_CTLCOLORBTN : WM_CTLCOLORSTATIC);
    WCHAR text[256];
    ULONG n = MIN(w->TextLen, 255u);
    if (w->Text) memcpy(text, w->Text, n * sizeof(WCHAR));
    text[n] = 0;
    gdi32_SetBkMode(dc, TRANSPARENT);
    UINT halign = w->Style & 0x300;
    if (t == 7) {
        /* group box: a line around, the text breaking it at the top left */
        user32_FillRect(dc, &r, bg);
        TEXTMETRICW tm;
        gdi32_GetTextMetricsW(dc, &tm);
        RECT box = { r.left, r.top + tm.tmHeight / 2, r.right, r.bottom };
        W32DrawFrameEdge(dc, box, EDGE_ETCHED, BF_RECT);
        if (n) {
            RECT tr = { r.left + 8, r.top, r.right - 8, r.top + tm.tmHeight };
            RECT calc = tr;
            W32DrawTextW(dc, text, n, &calc, DT_SINGLELINE | DT_CALCRECT, NULL);
            RECT under = { tr.left - 2, tr.top, calc.right + 2, tr.bottom };
            user32_FillRect(dc, &under, bg);
            if (dis) gdi32_SetTextColor(dc, W32SysColor(17));
            W32DrawTextW(dc, text, n, &tr, DT_SINGLELINE | DT_LEFT, NULL);
        }
        gdi32_SelectObject(dc, oldFont);
        return;
    }
    if (push) {
        /* a modern flat button */
        BOOLEAN def = t == 1 || (b->Focus && t == 0);
        BOOLEAN down = b->Pushed || ((w->Style & 0x1000) && b->Check);
        user32_FillRect(dc, &r, bg);
        COLORREF face = down ? W32RGB(0xCC, 0xE4, 0xF7) : b->Hot ? W32RGB(0xE5, 0xF1, 0xFB) : W32RGB(0xE1, 0xE1, 0xE1);
        COLORREF edge = dis ? W32RGB(0xBF, 0xBF, 0xBF) : down ? W32RGB(0x00, 0x54, 0x99) : (b->Hot || def) ? W32RGB(0x00, 0x78, 0xD7) : W32RGB(0xAD, 0xAD, 0xAD);
        if (dis) face = W32RGB(0xCC, 0xCC, 0xCC);
        RECT f = r;
        Fill(dc, f, face);
        Frame(dc, f, edge);
        if (def && !dis) { RECT in = { f.left + 1, f.top + 1, f.right - 1, f.bottom - 1 }; Frame(dc, in, edge); }
        RECT tr = { r.left + 4, r.top + 2, r.right - 4, r.bottom - 2 };
        if (down) { tr.left++; tr.top++; tr.right++; tr.bottom++; }
        if (b->Image && (w->Style & (0x40 | 0x80))) {
            if (b->ImageType == 1) W32DrawIcon(dc, (tr.left + tr.right - 32) / 2, (tr.top + tr.bottom - 32) / 2, b->Image, 32, 32);
            else {
                BITMAP bm;
                if (gdi32_GetObjectW(b->Image, sizeof(bm), &bm)) {
                    HDC mem = gdi32_CreateCompatibleDC(dc);
                    HGDIOBJ o = gdi32_SelectObject(mem, b->Image);
                    gdi32_BitBlt(dc, (tr.left + tr.right - bm.bmWidth) / 2, (tr.top + tr.bottom - bm.bmHeight) / 2, bm.bmWidth, bm.bmHeight, mem, 0, 0, SRCCOPY);
                    gdi32_SelectObject(mem, o);
                    gdi32_DeleteDC(mem);
                }
            }
        } else {
            gdi32_SetTextColor(dc, dis ? W32SysColor(17) : W32SysColor(18));
            UINT fmt = (w->Style & 0x2000) ? DT_WORDBREAK | DT_CENTER : DT_SINGLELINE | DT_VCENTER | (halign == 0x100 ? DT_LEFT : halign == 0x200 ? DT_RIGHT : DT_CENTER);
            if (w->Style & 0x2000) {
                RECT calc = tr;
                W32DrawTextW(dc, text, n, &calc, fmt | DT_CALCRECT, NULL);
                LONG hh = calc.bottom - calc.top;
                tr.top += ((tr.bottom - tr.top) - hh) / 2;
            }
            W32DrawTextW(dc, text, n, &tr, fmt, NULL);
        }
        if (b->Focus && !dis) { RECT fr = { r.left + 3, r.top + 3, r.right - 3, r.bottom - 3 }; user32_DrawFocusRect(dc, &fr); }
        gdi32_SelectObject(dc, oldFont);
        return;
    }
    /* check boxes and radio buttons */
    user32_FillRect(dc, &r, bg);
    LONG box = 13;
    BOOLEAN left = (w->Style & 0x20 /* BS_LEFTTEXT */) != 0;
    LONG by = (r.top + r.bottom - box) / 2;
    if ((w->Style & 0xC00) == 0x400) by = r.top + 1;
    RECT br = left ? (RECT){ r.right - box, by, r.right, by + box } : (RECT){ r.left, by, r.left + box, by + box };
    BOOLEAN radio = t == 4 || t == 9;
    COLORREF edge = dis ? W32RGB(0xBC, 0xBC, 0xBC) : b->Hot || b->Pushed ? W32RGB(0x00, 0x78, 0xD7) : W32RGB(0x33, 0x33, 0x33);
    COLORREF inner = b->Pushed ? W32RGB(0xCC, 0xE4, 0xF7) : dis ? W32RGB(0xF0, 0xF0, 0xF0) : W32RGB(0xFF, 0xFF, 0xFF);
    COLORREF mark = dis ? W32RGB(0xA0, 0xA0, 0xA0) : W32RGB(0x20, 0x20, 0x20);
    if (radio) {
        HPEN pen = gdi32_CreatePen(PS_SOLID, 1, edge);
        HBRUSH fill = gdi32_CreateSolidBrush(inner);
        HGDIOBJ op = gdi32_SelectObject(dc, pen), ob = gdi32_SelectObject(dc, fill);
        BOOL WINAPI gdi32_Ellipse(HDC, int, int, int, int);
        gdi32_Ellipse(dc, br.left, br.top, br.right, br.bottom);
        gdi32_SelectObject(dc, op);
        gdi32_SelectObject(dc, ob);
        gdi32_DeleteObject(pen);
        gdi32_DeleteObject(fill);
        if (b->Check) {
            HBRUSH dot = gdi32_CreateSolidBrush(mark);
            HPEN np = gdi32_GetStockObject(NULL_PEN);
            op = gdi32_SelectObject(dc, np);
            ob = gdi32_SelectObject(dc, dot);
            gdi32_Ellipse(dc, br.left + 3, br.top + 3, br.right - 2, br.bottom - 2);
            gdi32_SelectObject(dc, op);
            gdi32_SelectObject(dc, ob);
            gdi32_DeleteObject(dot);
        }
    } else {
        Fill(dc, br, inner);
        Frame(dc, br, edge);
        if (b->Check == BST_CHECKED) {
            HPEN pen = gdi32_CreatePen(PS_SOLID, 2, mark);
            HGDIOBJ op = gdi32_SelectObject(dc, pen);
            gdi32_MoveToEx(dc, br.left + 3, br.top + 6, NULL);
            gdi32_LineTo(dc, br.left + 5, br.top + 9);
            gdi32_LineTo(dc, br.left + 10, br.top + 3);
            gdi32_SelectObject(dc, op);
            gdi32_DeleteObject(pen);
        } else if (b->Check == BST_INDETERMINATE) {
            RECT m = { br.left + 3, br.top + 3, br.right - 3, br.bottom - 3 };
            Fill(dc, m, mark);
        }
    }
    RECT tr = left ? (RECT){ r.left, r.top, r.right - box - 5, r.bottom } : (RECT){ r.left + box + 5, r.top, r.right, r.bottom };
    gdi32_SetTextColor(dc, dis ? W32SysColor(17) : gdi32_GetTextColor(dc));
    UINT fmt = (w->Style & 0x2000) ? DT_WORDBREAK : DT_SINGLELINE | DT_VCENTER;
    if (halign == 0x300) fmt |= DT_CENTER; else if (halign == 0x200 || left) fmt |= DT_RIGHT;
    RECT calc = tr;
    W32DrawTextW(dc, text, n, &calc, fmt | DT_CALCRECT, NULL);
    if (w->Style & 0x2000) { LONG hh = calc.bottom - calc.top; tr.top += ((tr.bottom - tr.top) - hh) / 2; }
    W32DrawTextW(dc, text, n, &tr, fmt, NULL);
    if (b->Focus && n) {
        TEXTMETRICW tm;
        gdi32_GetTextMetricsW(dc, &tm);
        LONG tw = calc.right - calc.left, th = (w->Style & 0x2000) ? calc.bottom - calc.top : tm.tmHeight;
        LONG ty = (w->Style & 0x2000) ? tr.top : (tr.top + tr.bottom - th) / 2;
        LONG tx = (fmt & DT_RIGHT) ? tr.right - tw : (fmt & DT_CENTER) ? (tr.left + tr.right - tw) / 2 : tr.left;
        RECT fr = { tx - 1, ty, tx + tw + 1, ty + th };
        user32_DrawFocusRect(dc, &fr);
    }
    gdi32_SelectObject(dc, oldFont);
}

static VOID BtnRedraw(PW32_WND w)
{
    HDC dc = user32_GetDC(w->Handle);
    if (dc) { BtnPaint(w, dc); user32_ReleaseDC(w->Handle, dc); }
}

static VOID BtnClick(PW32_WND w)
{
    BTN *b = w->CtlData;
    UINT t = BtnType(w);
    HWND h = w->Handle;
    switch (t) {
    case 3: b->Check = !b->Check; BtnRedraw(w); break;                      /* BS_AUTOCHECKBOX */
    case 6: b->Check = (b->Check + 1) % 3; BtnRedraw(w); break;             /* BS_AUTO3STATE */
    case 9:                                                                 /* BS_AUTORADIOBUTTON */
        if (w->Parent) {
            /* the others in the group go off */
            PW32_WND first = w, p = w->Parent;
            for (PW32_WND c = p->FirstChild; c; c = c->Next) { if (c->Style & WS_GROUP) first = c; if (c == w) break; }
            for (PW32_WND c = first; c; c = c->Next) {
                if (c != first && (c->Style & WS_GROUP)) break;
                if (c != w && !_wcsicmp(c->Class->Name, L"Button") && BtnType(c) == 9 && c->CtlData && ((BTN *)c->CtlData)->Check) {
                    ((BTN *)c->CtlData)->Check = 0;
                    BtnRedraw(c);
                }
            }
        }
        if (!b->Check) { b->Check = 1; BtnRedraw(w); }
        break;
    }
    if (W32WndNoErr(h)) W32SendNotify(w, 0 /* BN_CLICKED */);
}

static LRESULT CALLBACK ButtonProc(HWND h, UINT Msg, WPARAM wp, LPARAM lp)
{
    PW32_WND w = W32WndNoErr(h);
    if (!w) return 0;
    BTN *b = CtlAlloc(w, sizeof(BTN));
    if (!b) return W32DefWindowProc(w, Msg, wp, lp, TRUE);
    UINT t = BtnType(w);
    switch (Msg) {
    case WM_CREATE: return 0;
    case WM_NCDESTROY: CtlFree(w); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = user32_BeginPaint(h, &ps);
        if (dc) BtnPaint(w, dc);
        user32_EndPaint(h, &ps);
        return 0;
    }
    case WM_ENABLE: case WM_SETTEXT: {
        LRESULT r = W32DefWindowProc(w, Msg, wp, lp, TRUE);
        W32InvalidateRect(w, NULL, TRUE);
        return r;
    }
    case WM_SETFONT: w->Font = (HFONT)wp; if (lp) W32InvalidateRect(w, NULL, TRUE); return 0;
    case WM_GETFONT: return (LRESULT)w->Font;
    case WM_GETDLGCODE:
        if (t == 7) return DLGC_STATIC;
        if (t == 4 || t == 9) return DLGC_BUTTON | DLGC_RADIOBUTTON;
        if (t == 0 || t == 0xA) return DLGC_BUTTON | DLGC_UNDEFPUSHBUTTON;
        if (t == 1) return DLGC_BUTTON | DLGC_DEFPUSHBUTTON;
        return DLGC_BUTTON;
    case WM_NCHITTEST: if (t == 7) return HTTRANSPARENT; break;
    case WM_SETFOCUS: b->Focus = TRUE; BtnRedraw(w); if (w->Style & 0x4000) W32SendNotify(w, 6 /* BN_SETFOCUS */); return 0;
    case WM_KILLFOCUS:
        b->Focus = FALSE;
        if (b->Pushed && !b->Tracking) b->Pushed = FALSE;
        BtnRedraw(w);
        if (w->Style & 0x4000) W32SendNotify(w, 7 /* BN_KILLFOCUS */);
        return 0;
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK:
        if (t == 7) return 0;
        if (Msg == WM_LBUTTONDBLCLK && (t == 4 || t == 9 || (w->Style & 0x4000))) { W32SendNotify(w, 5 /* BN_DOUBLECLICKED */); if (t == 4 || t == 9) return 0; }
        W32SetFocus(w);
        W32SetCapture(w);
        b->Tracking = TRUE;
        b->Pushed = TRUE;
        BtnRedraw(w);
        return 0;
    case WM_MOUSEMOVE: {
        POINT p = { (SHORT)LOWORD(lp), (SHORT)HIWORD(lp) };
        RECT r = ClientR(w);
        BOOLEAN in = PtInRect(&r, p.x, p.y);
        if (b->Tracking) {
            if (in != b->Pushed) { b->Pushed = in; BtnRedraw(w); }
        }
        if (in != b->Hot) {
            b->Hot = in;
            BtnRedraw(w);
            if (in) {
                TRACKMOUSEEVENT tme = { sizeof(tme), 2, h, 0 };
                user32_TrackMouseEvent(&tme);
            }
        }
        return 0;
    }
    case WM_MOUSELEAVE: if (b->Hot) { b->Hot = FALSE; BtnRedraw(w); } return 0;
    case WM_LBUTTONUP: {
        if (!b->Tracking) return 0;
        b->Tracking = FALSE;
        BOOLEAN click = b->Pushed;
        b->Pushed = FALSE;
        W32SetCapture(NULL);
        BtnRedraw(w);
        if (click) BtnClick(w);
        return 0;
    }
    case WM_CAPTURECHANGED: if (b->Tracking) { b->Tracking = FALSE; b->Pushed = FALSE; BtnRedraw(w); } return 0;
    case WM_KEYDOWN:
        if (wp == VK_SPACE && t != 7) { b->Pushed = TRUE; BtnRedraw(w); return 0; }
        if (wp == VK_RETURN && IsPush(t) && w->Parent && !w->Parent->Dialog) { BtnClick(w); return 0; }
        break;
    case WM_KEYUP:
        if (wp == VK_SPACE && b->Pushed) { b->Pushed = FALSE; BtnRedraw(w); BtnClick(w); return 0; }
        break;
    case WM_CHAR: if (wp == L' ') return 0; break;
    case BM_GETCHECK: return b->Check;
    case BM_SETCHECK:
        if (t == 7 || IsPush(t)) { if (!(w->Style & 0x1000)) return 0; }
        b->Check = (UINT)wp;
        if (t == 2 || t == 3) b->Check = !!wp;
        W32InvalidateRect(w, NULL, FALSE);
        return 0;
    case BM_GETSTATE: return b->Check | (b->Pushed ? BST_PUSHED : 0) | (b->Focus ? BST_FOCUS : 0);
    case BM_SETSTATE: b->Pushed = wp != 0; BtnRedraw(w); return 0;
    case BM_SETSTYLE:
        w->Style = (w->Style & ~0xFFFFu) | (DWORD)(wp & 0xFFFF);
        if (lp) W32InvalidateRect(w, NULL, TRUE);
        return 0;
    case BM_CLICK:
        if (w->Style & WS_DISABLED) return 0;
        b->Pushed = TRUE;
        BtnRedraw(w);
        b->Pushed = FALSE;
        BtnRedraw(w);
        BtnClick(w);
        return 0;
    case BM_GETIMAGE: return (LRESULT)b->Image;
    case BM_SETIMAGE: { HANDLE old = b->Image; b->Image = (HANDLE)lp; b->ImageType = (UINT)wp; W32InvalidateRect(w, NULL, TRUE); return (LRESULT)old; }
    }
    return W32DefWindowProc(w, Msg, wp, lp, TRUE);
}

/* ------------------------------------------------------------ Static */
typedef struct { HANDLE Image; UINT ImageType; } STATICD;

static LRESULT CALLBACK StaticProc(HWND h, UINT Msg, WPARAM wp, LPARAM lp)
{
    PW32_WND w = W32WndNoErr(h);
    if (!w) return 0;
    STATICD *s = CtlAlloc(w, sizeof(STATICD));
    UINT t = w->Style & 0x1F;
    switch (Msg) {
    case WM_NCCREATE: {
        LRESULT r = W32DefWindowProc(w, Msg, wp, lp, TRUE);
        CREATESTRUCTW *cs = (CREATESTRUCTW *)lp;
        if (s && (t == 3 || t == 0xE) && cs && cs->lpszName) {
            LPCWSTR n = cs->lpszName;
            LPCWSTR id = n[0] == 0xFFFF ? MAKEINTRESOURCEW(n[1]) : n;
            if (n[0] || n[0] == 0xFFFF) {
                if (t == 3) { s->Image = W32LoadIcon(w->Instance, id, 32, 32, FALSE); s->ImageType = 1; if (!s->Image) s->Image = W32LoadIcon(NULL, id, 32, 32, FALSE); }
                else { s->Image = W32LoadBitmap(w->Instance, id); s->ImageType = 0; }
            }
            W32SetText(w, L"");
        }
        return r;
    }
    case WM_CREATE:
        if (s && s->Image && !(w->Style & 0x200 /* SS_CENTERIMAGE */) && !(w->Style & 0x40 /* SS_REALSIZECONTROL */)) {
            LONG iw = 32, ih = 32;
            if (s->ImageType == 0) { BITMAP bm; if (gdi32_GetObjectW(s->Image, sizeof(bm), &bm)) { iw = bm.bmWidth; ih = bm.bmHeight; } }
            RECT r = { w->Rect.left, w->Rect.top, w->Rect.left + iw, w->Rect.top + ih };
            W32SetWindowRect(w, r, FALSE);
        }
        return 0;
    case WM_NCDESTROY: CtlFree(w); return 0;
    case WM_NCHITTEST: return (w->Style & 0x100 /* SS_NOTIFY */) ? HTCLIENT : HTTRANSPARENT;
    case WM_GETDLGCODE: return DLGC_STATIC;
    case WM_ERASEBKGND: return 1;
    case WM_SETFONT: w->Font = (HFONT)wp; if (lp) W32InvalidateRect(w, NULL, TRUE); return 0;
    case WM_GETFONT: return (LRESULT)w->Font;
    case WM_ENABLE: W32InvalidateRect(w, NULL, TRUE); return 0;
    case WM_SETTEXT: {
        if (t == 3 && lp) {
            HICON i = W32LoadIcon(w->Instance, (LPCWSTR)lp, 32, 32, FALSE);
            if (i && s) { s->Image = i; s->ImageType = 1; }
            W32InvalidateRect(w, NULL, TRUE);
            return TRUE;
        }
        LRESULT r = W32DefWindowProc(w, Msg, wp, lp, TRUE);
        W32InvalidateRect(w, NULL, TRUE);
        return r;
    }
    case WM_LBUTTONDOWN: if (w->Style & 0x100) W32SendNotify(w, 0 /* STN_CLICKED */); return 0;
    case WM_LBUTTONDBLCLK: if (w->Style & 0x100) W32SendNotify(w, 1 /* STN_DBLCLK */); return 0;
    case 0x0170: /* STM_SETICON */ { HANDLE o = s ? s->Image : NULL; if (s) { s->Image = (HANDLE)wp; s->ImageType = 1; } W32InvalidateRect(w, NULL, TRUE); return (LRESULT)o; }
    case 0x0171: return (LRESULT)(s ? s->Image : NULL);
    case 0x0172: /* STM_SETIMAGE */ { HANDLE o = s ? s->Image : NULL; if (s) { s->Image = (HANDLE)lp; s->ImageType = (UINT)wp; } W32InvalidateRect(w, NULL, TRUE); return (LRESULT)o; }
    case 0x0173: return (LRESULT)(s ? s->Image : NULL);
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = user32_BeginPaint(h, &ps);
        if (!dc) return 0;
        RECT r = ClientR(w);
        HGDIOBJ of = gdi32_SelectObject(dc, W32WndFont(w));
        switch (t) {
        case 4: Fill(dc, r, W32SysColor(21)); break;                          /* SS_BLACKRECT */
        case 5: Fill(dc, r, W32SysColor(16)); break;                          /* SS_GRAYRECT */
        case 6: Fill(dc, r, W32SysColor(20)); break;                          /* SS_WHITERECT */
        case 7: Frame(dc, r, W32SysColor(21)); break;
        case 8: Frame(dc, r, W32SysColor(16)); break;
        case 9: Frame(dc, r, W32SysColor(20)); break;
        case 0x10: { RECT l = { r.left, r.top, r.right, r.top + 2 }; W32DrawFrameEdge(dc, l, EDGE_ETCHED, BF_TOP); break; }
        case 0x11: { RECT l = { r.left, r.top, r.left + 2, r.bottom }; W32DrawFrameEdge(dc, l, EDGE_ETCHED, BF_LEFT); break; }
        case 0x12: W32DrawFrameEdge(dc, r, EDGE_ETCHED, BF_RECT); break;
        case 0xD: {
            DRAWITEMSTRUCT di = { 5 /* ODT_STATIC */, (UINT)w->Id, 0, 1, (w->Style & WS_DISABLED) ? 4u : 0u, h, dc, r, 0 };
            if (w->Parent) W32SendMessage(w->Parent, WM_DRAWITEM, w->Id, (LPARAM)&di, TRUE);
            break;
        }
        case 3: case 0xE: {
            HBRUSH bg = CtlColor(w, dc, WM_CTLCOLORSTATIC);
            user32_FillRect(dc, &r, bg);
            if (s && s->Image) {
                if (s->ImageType == 1) {
                    LONG x = (w->Style & 0x200) ? (r.right - 32) / 2 : 0, y = (w->Style & 0x200) ? (r.bottom - 32) / 2 : 0;
                    W32DrawIcon(dc, x, y, s->Image, 32, 32);
                } else {
                    BITMAP bm;
                    if (gdi32_GetObjectW(s->Image, sizeof(bm), &bm)) {
                        HDC mem = gdi32_CreateCompatibleDC(dc);
                        HGDIOBJ o = gdi32_SelectObject(mem, s->Image);
                        LONG x = (w->Style & 0x200) ? (r.right - bm.bmWidth) / 2 : 0, y = (w->Style & 0x200) ? (r.bottom - bm.bmHeight) / 2 : 0;
                        gdi32_BitBlt(dc, x, y, bm.bmWidth, bm.bmHeight, mem, 0, 0, SRCCOPY);
                        gdi32_SelectObject(mem, o);
                        gdi32_DeleteDC(mem);
                    }
                }
            }
            break;
        }
        default: {
            HBRUSH bg = CtlColor(w, dc, WM_CTLCOLORSTATIC);
            user32_FillRect(dc, &r, bg);
            gdi32_SetBkMode(dc, TRANSPARENT);
            if (w->Style & WS_DISABLED) gdi32_SetTextColor(dc, W32SysColor(17));
            UINT fmt = DT_EXPANDTABS;
            if (t == 1) fmt |= DT_CENTER | DT_WORDBREAK;
            else if (t == 2) fmt |= DT_RIGHT | DT_WORDBREAK;
            else if (t == 0xB) fmt |= DT_SINGLELINE;
            else if (t == 0xC) fmt |= 0;
            else fmt |= DT_WORDBREAK;
            if (w->Style & 0x80) fmt |= DT_NOPREFIX;
            if (w->Style & 0x200) { fmt |= DT_SINGLELINE | DT_VCENTER; fmt &= ~DT_WORDBREAK; }
            if (w->Style & 0x4000) fmt |= DT_END_ELLIPSIS;
            if (w->Style & 0x8000) fmt |= DT_PATH_ELLIPSIS;
            if (w->Text) W32DrawTextW(dc, w->Text, w->TextLen, &r, fmt, NULL);
        }
        }
        if (w->Style & 0x1000 /* SS_SUNKEN */) W32DrawFrameEdge(dc, r, BDR_SUNKENOUTER, BF_RECT);
        gdi32_SelectObject(dc, of);
        user32_EndPaint(h, &ps);
        return 0;
    }
    }
    return W32DefWindowProc(w, Msg, wp, lp, TRUE);
}

/* ------------------------------------------------------------ scroll bars */
#define SBW 17
#define SIF_RANGE 1
#define SIF_PAGE 2
#define SIF_POS 4
#define SIF_DISABLENOSCROLL 8
#define SIF_TRACKPOS 0x10
#define SB_CTL 2

typedef struct { SCROLLINFO Info; BOOLEAN Vertical; UINT Disabled; int HotPart; } SBCTL;

/* the scroll info for a bar of a window (0 horizontal, 1 vertical, 2 the control itself) */
static SCROLLINFO *SbInfo(PW32_WND w, int Bar, BOOLEAN *Vert)
{
    if (Bar == SB_CTL) {
        SBCTL *c = w->CtlData;
        if (!c || _wcsicmp(w->Class->Name, L"ScrollBar")) return NULL;
        if (Vert) *Vert = c->Vertical;
        return &c->Info;
    }
    if (Vert) *Vert = Bar == 1;
    return &w->Scroll[Bar ? 1 : 0];
}

/* where a window's own scroll bar is, in window coordinates */
VOID W32ScrollBarRect(PW32_WND w, int Bar, RECT *Out)
{
    LONG cl = w->Client.left - w->Rect.left, ct = w->Client.top - w->Rect.top;
    LONG cw = w->Client.right - w->Client.left, ch = w->Client.bottom - w->Client.top;
    if (Bar == 1) *Out = (RECT){ cl + cw, ct, cl + cw + SBW, ct + ch };
    else *Out = (RECT){ cl, ct + ch, cl + cw, ct + ch + SBW };
}

typedef struct { LONG Start, Len, ThumbPos, ThumbLen; } SBLAYOUT;
static VOID SbLayout(const SCROLLINFO *si, RECT r, BOOLEAN Vert, SBLAYOUT *L)
{
    LONG len = Vert ? r.bottom - r.top : r.right - r.left, th = Vert ? r.right - r.left : r.bottom - r.top;
    LONG arrow = MIN(th, len / 2);
    L->Start = arrow;
    L->Len = MAX(0, len - 2 * arrow);
    LONG range = si->nMax - si->nMin + 1;
    if (range <= 0 || L->Len < 8) { L->ThumbLen = 0; L->ThumbPos = 0; return; }
    LONG page = (LONG)si->nPage;
    L->ThumbLen = page ? MAX(8, (LONG)((LONGLONG)L->Len * page / range)) : MIN(th, L->Len);
    if (L->ThumbLen >= L->Len) { L->ThumbLen = 0; return; }
    LONG span = range - MAX(page, 1);
    LONG pos = si->nPos - si->nMin;
    L->ThumbPos = span > 0 ? L->Start + (LONG)((LONGLONG)(L->Len - L->ThumbLen) * pos / span) : L->Start;
}

static VOID SbDraw(HDC dc, RECT r, const SCROLLINFO *si, BOOLEAN Vert, BOOLEAN Disabled, int Pressed)
{
    SBLAYOUT L;
    SbLayout(si, r, Vert, &L);
    LONG a = L.Start;
    RECT a1 = Vert ? (RECT){ r.left, r.top, r.right, r.top + a } : (RECT){ r.left, r.top, r.left + a, r.bottom };
    RECT a2 = Vert ? (RECT){ r.left, r.bottom - a, r.right, r.bottom } : (RECT){ r.right - a, r.top, r.right, r.bottom };
    COLORREF track = W32RGB(0xF0, 0xF0, 0xF0), thumb = Pressed == 5 ? W32RGB(0x60, 0x60, 0x60) : W32RGB(0xC2, 0xC3, 0xC9);
    RECT tr = Vert ? (RECT){ r.left, a1.bottom, r.right, a2.top } : (RECT){ a1.right, r.top, a2.left, r.bottom };
    Fill(dc, tr, track);
    Fill(dc, a1, Pressed == 1 ? W32RGB(0xDA, 0xDA, 0xDA) : track);
    Fill(dc, a2, Pressed == 2 ? W32RGB(0xDA, 0xDA, 0xDA) : track);
    /* arrows */
    COLORREF ac = Disabled ? W32RGB(0xBF, 0xBF, 0xBF) : W32RGB(0x60, 0x60, 0x60);
    HBRUSH ab = gdi32_CreateSolidBrush(ac);
    HPEN np = gdi32_GetStockObject(NULL_PEN);
    HGDIOBJ op = gdi32_SelectObject(dc, np), ob = gdi32_SelectObject(dc, ab);
    BOOL WINAPI gdi32_Polygon(HDC, const POINT *, int);
    for (int k = 0; k < 2; k++) {
        RECT q = k ? a2 : a1;
        LONG cx = (q.left + q.right) / 2, cy = (q.top + q.bottom) / 2, s = 4;
        POINT p[3];
        if (Vert && !k) { p[0] = (POINT){ cx - s, cy + 2 }; p[1] = (POINT){ cx + s + 1, cy + 2 }; p[2] = (POINT){ cx, cy - 3 }; }
        else if (Vert) { p[0] = (POINT){ cx - s, cy - 2 }; p[1] = (POINT){ cx + s + 1, cy - 2 }; p[2] = (POINT){ cx, cy + 3 }; }
        else if (!k) { p[0] = (POINT){ cx + 2, cy - s }; p[1] = (POINT){ cx + 2, cy + s + 1 }; p[2] = (POINT){ cx - 3, cy }; }
        else { p[0] = (POINT){ cx - 2, cy - s }; p[1] = (POINT){ cx - 2, cy + s + 1 }; p[2] = (POINT){ cx + 3, cy }; }
        gdi32_Polygon(dc, p, 3);
    }
    gdi32_SelectObject(dc, op);
    gdi32_SelectObject(dc, ob);
    gdi32_DeleteObject(ab);
    if (!Disabled && L.ThumbLen) {
        RECT t = Vert ? (RECT){ r.left + 2, r.top + L.ThumbPos, r.right - 2, r.top + L.ThumbPos + L.ThumbLen }
                      : (RECT){ r.left + L.ThumbPos, r.top + 2, r.left + L.ThumbPos + L.ThumbLen, r.bottom - 2 };
        Fill(dc, t, thumb);
    }
}

static BOOLEAN BarUsable(const SCROLLINFO *si) { return si->nMax > si->nMin && (LONG)si->nPage <= si->nMax - si->nMin; }

VOID W32ScrollBarPaint(PW32_WND w, HDC dc)
{
    for (int bar = 0; bar < 2; bar++) {
        if (!(w->Style & (bar ? WS_VSCROLL : WS_HSCROLL))) continue;
        RECT r;
        W32ScrollBarRect(w, bar, &r);
        SbDraw(dc, r, &w->Scroll[bar], bar == 1, !BarUsable(&w->Scroll[bar]) || (w->Style & WS_DISABLED), 0);
    }
    if ((w->Style & WS_VSCROLL) && (w->Style & WS_HSCROLL)) {
        RECT v, hz;
        W32ScrollBarRect(w, 1, &v);
        W32ScrollBarRect(w, 0, &hz);
        RECT corner = { v.left, hz.top, v.right, hz.bottom };
        Fill(dc, corner, W32SysColor(COLOR_BTNFACE));
    }
}

static VOID RedrawBar(PW32_WND w, int Bar)
{
    if (Bar == SB_CTL) { W32InvalidateRect(w, NULL, FALSE); return; }
    W32NcPaint(w);
    if (!(w->Style & WS_CHILD)) {
        /* a top-level window's bars are drawn in its surface by the same code */
        HDC dc = user32_GetWindowDC(w->Handle);
        if (dc) { W32ScrollBarPaint(w, dc); user32_ReleaseDC(w->Handle, dc); }
    }
}
HDC WINAPI user32_GetWindowDC(HWND h);

static VOID ClampInfo(SCROLLINFO *si)
{
    if (si->nMax < si->nMin) si->nMax = si->nMin;
    LONG range = si->nMax - si->nMin + 1;
    if ((LONG)si->nPage > range) si->nPage = (UINT)range;
    LONG maxPos = si->nMax - MAX((LONG)si->nPage - 1, 0);
    if (si->nPos > maxPos) si->nPos = maxPos;
    if (si->nPos < si->nMin) si->nPos = si->nMin;
}

int WINAPI user32_SetScrollInfo(HWND h, int Bar, const SCROLLINFO *in, BOOL Redraw)
{
    PW32_WND w = W32Wnd(h);
    if (!w || !in) return 0;
    SCROLLINFO *si = SbInfo(w, Bar, NULL);
    if (!si) return 0;
    if (in->fMask & SIF_RANGE) { si->nMin = in->nMin; si->nMax = in->nMax; }
    if (in->fMask & SIF_PAGE) si->nPage = in->nPage;
    if (in->fMask & SIF_POS) si->nPos = in->nPos;
    ClampInfo(si);
    if (Bar != SB_CTL && (in->fMask & (SIF_RANGE | SIF_PAGE))) {
        /* a bar with nothing to scroll goes away, unless the program keeps it disabled */
        DWORD bit = Bar ? WS_VSCROLL : WS_HSCROLL;
        BOOLEAN want = BarUsable(si) || (in->fMask & SIF_DISABLENOSCROLL);
        if (want != ((w->Style & bit) != 0)) {
            if (want) w->Style |= bit; else w->Style &= ~bit;
            W32SetPos(w, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        }
    }
    if (Redraw) RedrawBar(w, Bar);
    return si->nPos;
}
BOOL WINAPI user32_GetScrollInfo(HWND h, int Bar, SCROLLINFO *out)
{
    PW32_WND w = W32Wnd(h);
    if (!w || !out) return FALSE;
    SCROLLINFO *si = SbInfo(w, Bar, NULL);
    if (!si) return FALSE;
    if (out->fMask & SIF_RANGE) { out->nMin = si->nMin; out->nMax = si->nMax; }
    if (out->fMask & SIF_PAGE) out->nPage = si->nPage;
    if (out->fMask & SIF_POS) out->nPos = si->nPos;
    if (out->fMask & SIF_TRACKPOS) out->nTrackPos = si->nTrackPos;
    return TRUE;
}
int WINAPI user32_SetScrollPos(HWND h, int Bar, int Pos, BOOL Redraw)
{
    PW32_WND w = W32Wnd(h);
    if (!w) return 0;
    SCROLLINFO *si = SbInfo(w, Bar, NULL);
    if (!si) return 0;
    int old = si->nPos;
    si->nPos = Pos;
    ClampInfo(si);
    if (Redraw) RedrawBar(w, Bar);
    return old;
}
int WINAPI user32_GetScrollPos(HWND h, int Bar) { PW32_WND w = W32Wnd(h); SCROLLINFO *si = w ? SbInfo(w, Bar, NULL) : NULL; return si ? si->nPos : 0; }
BOOL WINAPI user32_SetScrollRange(HWND h, int Bar, int Min, int Max, BOOL Redraw)
{
    SCROLLINFO s = { sizeof(s), SIF_RANGE, Min, Max, 0, 0, 0 };
    PW32_WND w = W32Wnd(h);
    if (!w) return FALSE;
    SCROLLINFO *si = SbInfo(w, Bar, NULL);
    if (si) s.nPage = si->nPage;
    user32_SetScrollInfo(h, Bar, &s, Redraw);
    return TRUE;
}
BOOL WINAPI user32_GetScrollRange(HWND h, int Bar, LPINT Min, LPINT Max)
{
    PW32_WND w = W32Wnd(h);
    SCROLLINFO *si = w ? SbInfo(w, Bar, NULL) : NULL;
    if (!si) return FALSE;
    if (Min) *Min = si->nMin;
    if (Max) *Max = si->nMax;
    return TRUE;
}
BOOL WINAPI user32_ShowScrollBar(HWND h, int Bar, BOOL Show)
{
    PW32_WND w = W32Wnd(h);
    if (!w) return FALSE;
    if (Bar == SB_CTL) { W32ShowWindow(w, Show ? SW_SHOW : SW_HIDE); return TRUE; }
    DWORD bits = Bar == 3 ? (WS_HSCROLL | WS_VSCROLL) : Bar ? WS_VSCROLL : WS_HSCROLL;
    DWORD old = w->Style;
    if (Show) w->Style |= bits; else w->Style &= ~bits;
    if (old != w->Style) W32SetPos(w, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    return TRUE;
}
BOOL WINAPI user32_EnableScrollBar(HWND h, UINT Bar, UINT Arrows)
{
    PW32_WND w = W32Wnd(h);
    if (!w) return FALSE;
    if (Bar == SB_CTL) { SBCTL *c = w->CtlData; if (c) c->Disabled = Arrows; }
    RedrawBar(w, (int)Bar);
    return TRUE;
}
typedef struct { DWORD cbSize; RECT rcScrollBar; int dxyLineButton, xyThumbTop, xyThumbBottom, reserved; DWORD rgstate[6]; } SCROLLBARINFO;
BOOL WINAPI user32_GetScrollBarInfo(HWND h, LONG Obj, SCROLLBARINFO *sbi)
{
    PW32_WND w = W32Wnd(h);
    if (!w || !sbi) return FALSE;
    int bar = Obj == (LONG)0xFFFFFFFB ? 1 : Obj == (LONG)0xFFFFFFFA ? 0 : SB_CTL;   /* OBJID_VSCROLL, OBJID_HSCROLL, OBJID_CLIENT */
    RECT r;
    BOOLEAN vert = bar == 1;
    if (bar == SB_CTL) { r = ClientR(w); SbInfo(w, SB_CTL, &vert); }
    else W32ScrollBarRect(w, bar, &r);
    SCROLLINFO *si = SbInfo(w, bar, NULL);
    SBLAYOUT L = { 0 };
    if (si) SbLayout(si, r, vert, &L);
    POINT o = { w->Rect.left, w->Rect.top };
    sbi->rcScrollBar = (RECT){ r.left + o.x, r.top + o.y, r.right + o.x, r.bottom + o.y };
    sbi->dxyLineButton = L.Start;
    sbi->xyThumbTop = L.ThumbPos;
    sbi->xyThumbBottom = L.ThumbPos + L.ThumbLen;
    memset(sbi->rgstate, 0, sizeof(sbi->rgstate));
    if (bar != SB_CTL && !(w->Style & (bar ? WS_VSCROLL : WS_HSCROLL))) sbi->rgstate[0] = 0x8000;    /* STATE_SYSTEM_INVISIBLE */
    return TRUE;
}

/* tracking the mouse on a bar: a little modal loop, as in Windows */
static int SbPart(const SCROLLINFO *si, RECT r, BOOLEAN Vert, POINT p)
{
    SBLAYOUT L;
    SbLayout(si, r, Vert, &L);
    LONG c = Vert ? p.y - r.top : p.x - r.left, len = Vert ? r.bottom - r.top : r.right - r.left;
    if (c < L.Start) return 1;
    if (c >= len - L.Start) return 2;
    if (!L.ThumbLen) return 0;
    if (c < L.ThumbPos) return 3;
    if (c >= L.ThumbPos + L.ThumbLen) return 4;
    return 5;
}

static VOID SbTrack(PW32_WND w, int Bar, POINT p, RECT r, PW32_WND Target, UINT Msg, HWND Ctl)
{
    BOOLEAN vert;
    SCROLLINFO *si = SbInfo(w, Bar, &vert);
    if (!si || !BarUsable(si)) return;
    HWND h = w->Handle, th = Target->Handle;
    int part = SbPart(si, r, vert, p);
    if (!part) return;
    static const WPARAM codes[] = { 0, 0 /* SB_LINEUP */, 1 /* SB_LINEDOWN */, 2 /* SB_PAGEUP */, 3 /* SB_PAGEDOWN */ };
    SBLAYOUT L;
    SbLayout(si, r, vert, &L);
    LONG grab = (vert ? p.y - r.top : p.x - r.left) - L.ThumbPos;
    W32SetCapture(w);
    PW32_THREAD t = W32CurrentThread();
    if (t) t->CaptureNc = TRUE;
    if (part != 5) W32SendMessage(Target, Msg, codes[part], (LPARAM)Ctl, TRUE);
    ULONGLONG next = KeQueryTickCount() + 350;
    POINT cur = p;
    for (;;) {
        w = W32WndNoErr(h);
        PW32_WND tg = W32WndNoErr(th);
        if (!w || !tg) break;
        MSG m;
        BOOLEAN up = FALSE;
        while (W32GetMessage(&m, NULL, WM_MOUSEFIRST, WM_MOUSELAST, PM_REMOVE, FALSE, TRUE)) {
            if (m.message == WM_LBUTTONUP) { up = TRUE; break; }
            if (m.message == WM_MOUSEMOVE || m.message == WM_NCMOUSEMOVE) {
                POINT sp = m.pt;
                /* back to the bar's coordinates */
                POINT o = W32ScreenOrigin(w);
                if (Bar == SB_CTL) cur = (POINT){ sp.x - o.x, sp.y - o.y };
                else cur = (POINT){ sp.x - o.x + (w->Client.left - w->Rect.left), sp.y - o.y + (w->Client.top - w->Rect.top) };
                if (part == 5) {
                    LONG c = (vert ? cur.y - r.top : cur.x - r.left) - grab;
                    LONG span = L.Len - L.ThumbLen;
                    LONG range = si->nMax - si->nMin + 1 - MAX((LONG)si->nPage, 1);
                    LONG pos = span > 0 ? si->nMin + (LONG)((LONGLONG)(c - L.Start) * range / span) : si->nMin;
                    pos = MAX(si->nMin, MIN(pos, si->nMin + range));
                    if (pos != si->nTrackPos) {
                        si->nTrackPos = pos;
                        W32SendMessage(tg, Msg, MAKEWPARAM(5 /* SB_THUMBTRACK */, (WORD)pos), (LPARAM)Ctl, TRUE);
                    }
                }
            }
        }
        if (up) break;
        if (!(W32KeyState[VK_LBUTTON] & 0x80)) break;
        /* paint what the scrolling changed */
        while (W32GetMessage(&m, NULL, WM_PAINT, WM_PAINT, PM_REMOVE, FALSE, TRUE)) {
            LRESULT WINAPI user32_DispatchMessageW(const MSG *);
            user32_DispatchMessageW(&m);
        }
        if (part != 5 && KeQueryTickCount() >= next) {
            int now = SbPart(si, r, vert, cur);
            if (now == part) W32SendMessage(tg, Msg, codes[part], (LPARAM)Ctl, TRUE);
            next = KeQueryTickCount() + 50;
        }
        KeSleepMs(10);
        W32CheckExit();
    }
    if (t) t->CaptureNc = FALSE;
    W32SetCapture(NULL);
    PW32_WND tg = W32WndNoErr(th);
    if (tg && part == 5) W32SendMessage(tg, Msg, MAKEWPARAM(4 /* SB_THUMBPOSITION */, (WORD)si->nTrackPos), (LPARAM)Ctl, TRUE);
    if (tg) W32SendMessage(tg, Msg, 8 /* SB_ENDSCROLL */, (LPARAM)Ctl, TRUE);
}

BOOLEAN W32ScrollBarMouse(PW32_WND w, UINT Msg, POINT p)
{
    if (Msg != WM_LBUTTONDOWN) return FALSE;
    for (int bar = 1; bar >= 0; bar--) {
        if (!(w->Style & (bar ? WS_VSCROLL : WS_HSCROLL))) continue;
        RECT r;
        W32ScrollBarRect(w, bar, &r);
        if (!PtInRect(&r, p.x, p.y)) continue;
        SbTrack(w, bar, p, r, w, bar ? WM_VSCROLL : WM_HSCROLL, NULL);
        return TRUE;
    }
    return FALSE;
}

static LRESULT CALLBACK ScrollBarProc(HWND h, UINT Msg, WPARAM wp, LPARAM lp)
{
    PW32_WND w = W32WndNoErr(h);
    if (!w) return 0;
    SBCTL *c = CtlAlloc(w, sizeof(SBCTL));
    if (!c) return W32DefWindowProc(w, Msg, wp, lp, TRUE);
    switch (Msg) {
    case WM_CREATE:
        c->Vertical = (w->Style & 1 /* SBS_VERT */) != 0;
        c->Info.cbSize = sizeof(SCROLLINFO);
        c->Info.nMax = 100;
        return 0;
    case WM_NCDESTROY: CtlFree(w); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_GETDLGCODE: return DLGC_WANTARROWS;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = user32_BeginPaint(h, &ps);
        if (dc) {
            if (w->Style & 8 /* SBS_SIZEGRIP / SIZEBOX */) Fill(dc, ClientR(w), W32SysColor(COLOR_BTNFACE));
            else SbDraw(dc, ClientR(w), &c->Info, c->Vertical, (w->Style & WS_DISABLED) || c->Disabled == 3, 0);
        }
        user32_EndPaint(h, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: {
        POINT p = { (SHORT)LOWORD(lp), (SHORT)HIWORD(lp) };
        if (w->Style & WS_TABSTOP) W32SetFocus(w);
        if (w->Parent) SbTrack(w, SB_CTL, p, ClientR(w), w->Parent, c->Vertical ? WM_VSCROLL : WM_HSCROLL, h);
        return 0;
    }
    case WM_KEYDOWN: {
        if (!w->Parent) break;
        UINT msg = c->Vertical ? WM_VSCROLL : WM_HSCROLL;
        WPARAM code = (WPARAM)-1;
        switch (wp) {
        case VK_UP: case VK_LEFT: code = 0; break;
        case VK_DOWN: case VK_RIGHT: code = 1; break;
        case VK_PRIOR: code = 2; break;
        case VK_NEXT: code = 3; break;
        case VK_HOME: code = 6; break;
        case VK_END: code = 7; break;
        }
        if (code != (WPARAM)-1) { W32SendMessage(w->Parent, msg, code, (LPARAM)h, TRUE); W32SendMessage(w->Parent, msg, 8, (LPARAM)h, TRUE); }
        return 0;
    }
    case 0x00E0: /* SBM_SETPOS */ { int o = c->Info.nPos; c->Info.nPos = (int)wp; ClampInfo(&c->Info); if (lp) W32InvalidateRect(w, NULL, FALSE); return o; }
    case 0x00E1: return c->Info.nPos;
    case 0x00E2: case 0x00E6: /* SBM_SETRANGE(REDRAW) */ c->Info.nMin = (int)wp; c->Info.nMax = (int)lp; ClampInfo(&c->Info); W32InvalidateRect(w, NULL, FALSE); return c->Info.nPos;
    case 0x00E3: if (wp) *(int *)wp = c->Info.nMin; if (lp) *(int *)lp = c->Info.nMax; return 0;
    case 0x00E4: c->Disabled = (UINT)wp; W32InvalidateRect(w, NULL, FALSE); return TRUE;
    case 0x00E9: return user32_SetScrollInfo(h, SB_CTL, (SCROLLINFO *)lp, (BOOL)wp);
    case 0x00EA: return user32_GetScrollInfo(h, SB_CTL, (SCROLLINFO *)lp);
    }
    return W32DefWindowProc(w, Msg, wp, lp, TRUE);
}

/* ------------------------------------------------------------ ListBox */
#define LB_ERR (-1)
typedef struct { PWCHAR Text; ULONG_PTR Data; BOOLEAN Sel; LONG Height; } LBITEM;
typedef struct {
    LBITEM *Items;
    int Count, Cap;
    int Top, Caret, Sel, Anchor;
    LONG ItemH, HExtent, XOff;
    BOOLEAN Focus, Tracking, NoRedraw;
    PW32_WND Combo;                         /* the combo box this list belongs to, if any */
    BOOLEAN WantVScroll, WantHScroll;        /* the styles it was made with: the bars come and go */
    int TabCount;
    INT Tabs[32];
    WCHAR Search[32];
    ULONG SearchLen;
    ULONGLONG SearchTime;
} LBOX;

static BOOLEAN LbOwnerDraw(PW32_WND w) { return (w->Style & 0x30) != 0; }
static BOOLEAN LbHasStrings(PW32_WND w) { return !LbOwnerDraw(w) || (w->Style & 0x40); }
static BOOLEAN LbMulti(PW32_WND w) { return (w->Style & (0x8 | 0x800)) != 0; }
static BOOLEAN LbNoSel(PW32_WND w) { return (w->Style & 0x4000) != 0; }

static PW32_WND LbOwner(PW32_WND w, LBOX *l) { return l->Combo ? l->Combo : w->Parent; }

static LONG LbItemHeight(PW32_WND w, LBOX *l, int i)
{
    if ((w->Style & 0x20) && i >= 0 && i < l->Count && l->Items[i].Height) return l->Items[i].Height;
    return l->ItemH;
}

static int LbVisible(PW32_WND w, LBOX *l)
{
    LONG h = w->Client.bottom - w->Client.top, y = 0;
    int n = 0;
    for (int i = l->Top; i < l->Count; i++) { y += LbItemHeight(w, l, i); if (y > h) break; n++; }
    return MAX(n, 1);
}

static VOID LbScrollInfo(PW32_WND w, LBOX *l)
{
    SCROLLINFO si = { sizeof(si), SIF_RANGE | SIF_PAGE | SIF_POS | ((w->Style & 0x1000) ? SIF_DISABLENOSCROLL : 0), 0, l->Count ? l->Count - 1 : 0, (UINT)LbVisible(w, l), l->Top, 0 };
    if (l->WantVScroll || l->Combo) user32_SetScrollInfo(w->Handle, 1, &si, TRUE);
}

static VOID LbDrawItem(PW32_WND w, LBOX *l, HDC dc, int i, RECT r, BOOLEAN Erase)
{
    BOOLEAN sel = i >= 0 && i < l->Count && l->Items[i].Sel;
    BOOLEAN focus = l->Focus && i == l->Caret;
    BOOLEAN dis = (w->Style & WS_DISABLED) != 0;
    if (LbOwnerDraw(w)) {
        DRAWITEMSTRUCT di = { l->Combo ? 3u /* ODT_COMBOBOX */ : 2u /* ODT_LISTBOX */, (UINT)(l->Combo ? l->Combo->Id : w->Id), (UINT)i, 1,
                              (sel ? 1u : 0u) | (focus ? 0x10u : 0u) | (dis ? 4u : 0u), l->Combo ? l->Combo->Handle : w->Handle, dc, r,
                              i >= 0 && i < l->Count ? l->Items[i].Data : 0 };
        PW32_WND o = LbOwner(w, l);
        if (o) W32SendMessage(o, WM_DRAWITEM, di.CtlID, (LPARAM)&di, TRUE);
        return;
    }
    if (sel) {
        Fill(dc, r, W32SysColor(COLOR_HIGHLIGHT));
        gdi32_SetTextColor(dc, W32SysColor(COLOR_HIGHLIGHTTEXT));
    } else {
        if (Erase) { HBRUSH bg = CtlColor(w, dc, WM_CTLCOLORLISTBOX); user32_FillRect(dc, &r, bg); }
        else gdi32_SetTextColor(dc, W32SysColor(COLOR_WINDOWTEXT));
        if (dis) gdi32_SetTextColor(dc, W32SysColor(17));
    }
    gdi32_SetBkMode(dc, TRANSPARENT);
    if (i >= 0 && i < l->Count && l->Items[i].Text) {
        RECT tr = { r.left + 2 - l->XOff, r.top, r.right, r.bottom };
        LPCWSTR s = l->Items[i].Text;
        if (w->Style & 0x80 /* LBS_USETABSTOPS */) {
            LONG WINAPI user32_TabbedTextOutW(HDC, int, int, LPCWSTR, int, int, const INT *, int);
            TEXTMETRICW tm;
            gdi32_GetTextMetricsW(dc, &tm);
            INT px[32];
            LONG WINAPI user32_GetDialogBaseUnits(VOID);
            LONG bx = LOWORD(user32_GetDialogBaseUnits());
            for (int k = 0; k < l->TabCount; k++) px[k] = l->Tabs[k] * bx / 4;
            user32_TabbedTextOutW(dc, tr.left, tr.top + (r.bottom - r.top - tm.tmHeight) / 2, s, (int)wcslen(s), l->TabCount ? l->TabCount : 0, l->TabCount ? px : NULL, tr.left);
        } else W32DrawTextW(dc, s, (int)wcslen(s), &tr, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_EXPANDTABS, NULL);
    }
    if (focus && !l->Combo) user32_DrawFocusRect(dc, &r);
}

static VOID LbRedraw(PW32_WND w, LBOX *l)
{
    if (l->NoRedraw) return;
    W32InvalidateRect(w, NULL, TRUE);
}

static RECT LbItemRect(PW32_WND w, LBOX *l, int i)
{
    LONG y = 0;
    if (i >= l->Top) for (int k = l->Top; k < i; k++) y += LbItemHeight(w, l, k);
    else for (int k = i; k < l->Top; k++) y -= LbItemHeight(w, l, k);
    return (RECT){ 0, y, w->Client.right - w->Client.left, y + LbItemHeight(w, l, i) };
}

static VOID LbPaint(PW32_WND w, LBOX *l, HDC dc)
{
    HGDIOBJ of = gdi32_SelectObject(dc, W32WndFont(l->Combo ? l->Combo : w));
    HBRUSH bg = CtlColor(w, dc, WM_CTLCOLORLISTBOX);
    COLORREF txt = gdi32_GetTextColor(dc);
    RECT cr = ClientR(w);
    LONG y = 0;
    for (int i = l->Top; i < l->Count && y < cr.bottom; i++) {
        RECT r = { 0, y, cr.right, y + LbItemHeight(w, l, i) };
        if (!l->Items[i].Sel) { user32_FillRect(dc, &r, bg); gdi32_SetTextColor(dc, txt); }
        LbDrawItem(w, l, dc, i, r, FALSE);
        y = r.bottom;
    }
    RECT rest = { 0, y, cr.right, cr.bottom };
    if (!RectEmpty(&rest)) user32_FillRect(dc, &rest, bg);
    if (!l->Count && l->Focus && !l->Combo) { RECT f = { 0, 0, cr.right, l->ItemH }; user32_DrawFocusRect(dc, &f); }
    gdi32_SelectObject(dc, of);
}

static VOID LbEnsureVisible(PW32_WND w, LBOX *l, int i)
{
    if (i < 0 || i >= l->Count) return;
    int vis = LbVisible(w, l);
    if (i < l->Top) l->Top = i;
    else if (i >= l->Top + vis) l->Top = MAX(0, i - vis + 1);
    LbScrollInfo(w, l);
}

static VOID LbSetTop(PW32_WND w, LBOX *l, int top)
{
    int vis = LbVisible(w, l);
    top = MAX(0, MIN(top, MAX(0, l->Count - vis)));
    if (top != l->Top) { l->Top = top; LbScrollInfo(w, l); LbRedraw(w, l); }
}

static int LbCompare(PW32_WND w, LBOX *l, LPCWSTR a, ULONG_PTR ad, int i)
{
    if (LbHasStrings(w)) return _wcsicmp(a, l->Items[i].Text ? l->Items[i].Text : L"");
    typedef struct { UINT CtlType, CtlID; HWND hwndItem; UINT itemID1; ULONG_PTR itemData1; UINT itemID2; ULONG_PTR itemData2; DWORD dwLocaleId; } COMPAREITEMSTRUCT;
    COMPAREITEMSTRUCT cis = { 2, (UINT)w->Id, w->Handle, (UINT)-1, ad, (UINT)i, l->Items[i].Data, 0x409 };
    PW32_WND o = LbOwner(w, l);
    return o ? (int)W32SendMessage(o, WM_COMPAREITEM, w->Id, (LPARAM)&cis, TRUE) : 0;
}

static int LbInsert(PW32_WND w, LBOX *l, int at, LPCWSTR s, BOOLEAN Sort)
{
    if (l->Count == l->Cap) {
        int cap = l->Cap ? l->Cap * 2 : 16;
        LBITEM *n = ExAllocatePoolZero(NonPagedPool, cap * sizeof(LBITEM), 'bL23');
        if (!n) return -2;          /* LB_ERRSPACE */
        if (l->Items) { memcpy(n, l->Items, l->Count * sizeof(LBITEM)); ExFreePool(l->Items); }
        l->Items = n;
        l->Cap = cap;
    }
    ULONG_PTR data = 0;
    PWCHAR text = NULL;
    if (LbHasStrings(w)) {
        ULONG len = s ? (ULONG)wcslen(s) : 0;
        text = ExAllocatePoolWithTag(NonPagedPool, (len + 1) * sizeof(WCHAR), 'bL23');
        if (!text) return -2;
        if (len) memcpy(text, s, len * sizeof(WCHAR));
        text[len] = 0;
    } else data = (ULONG_PTR)s;
    if (Sort) {
        at = 0;
        while (at < l->Count && LbCompare(w, l, text ? text : (LPCWSTR)data, data, at) >= 0) at++;
    } else if (at < 0 || at > l->Count) at = l->Count;
    memmove(&l->Items[at + 1], &l->Items[at], (l->Count - at) * sizeof(LBITEM));
    l->Items[at] = (LBITEM){ text, data, FALSE, 0 };
    l->Count++;
    if (l->Sel >= at) l->Sel++;
    if (l->Caret >= at && l->Count > 1) l->Caret++;
    if (w->Style & 0x20) {
        /* variable heights: the owner says */
        MEASUREITEMSTRUCT mi = { 2, (UINT)w->Id, (UINT)at, 0, (UINT)l->ItemH, data };
        PW32_WND o = LbOwner(w, l);
        if (o) W32SendMessage(o, WM_MEASUREITEM, w->Id, (LPARAM)&mi, TRUE);
        l->Items[at].Height = mi.itemHeight ? (LONG)mi.itemHeight : l->ItemH;
    }
    LbScrollInfo(w, l);
    LbRedraw(w, l);
    return at;
}

static VOID LbDelete(PW32_WND w, LBOX *l, int i)
{
    if (LbOwnerDraw(w)) {
        typedef struct { UINT CtlType, CtlID, itemID; HWND hwndItem; ULONG_PTR itemData; } DELETEITEMSTRUCT;
        DELETEITEMSTRUCT d = { 2, (UINT)w->Id, (UINT)i, w->Handle, l->Items[i].Data };
        PW32_WND o = LbOwner(w, l);
        if (o) W32SendMessage(o, WM_DELETEITEM, w->Id, (LPARAM)&d, TRUE);
    }
    if (l->Items[i].Text) ExFreePool(l->Items[i].Text);
    memmove(&l->Items[i], &l->Items[i + 1], (l->Count - i - 1) * sizeof(LBITEM));
    l->Count--;
    if (l->Sel == i) l->Sel = -1; else if (l->Sel > i) l->Sel--;
    if (l->Caret >= l->Count) l->Caret = l->Count - 1;
    if (l->Top > 0 && l->Top >= l->Count) l->Top = MAX(0, l->Count - 1);
}

static VOID LbReset(PW32_WND w, LBOX *l)
{
    while (l->Count) LbDelete(w, l, l->Count - 1);
    l->Sel = -1;
    l->Caret = 0;
    l->Top = 0;
    l->Anchor = 0;
    LbScrollInfo(w, l);
    LbRedraw(w, l);
}

static int LbFind(PW32_WND w, LBOX *l, int After, LPCWSTR s, BOOLEAN Exact)
{
    if (!l->Count) return LB_ERR;
    ULONG n = s && LbHasStrings(w) ? (ULONG)wcslen(s) : 0;
    for (int k = 1; k <= l->Count; k++) {
        int i = (After + k) % l->Count;
        if (After < 0) i = (k - 1) % l->Count;
        if (!LbHasStrings(w)) { if (l->Items[i].Data == (ULONG_PTR)s) return i; continue; }
        LPCWSTR t = l->Items[i].Text ? l->Items[i].Text : L"";
        if (Exact ? !_wcsicmp(t, s) : !_wcsnicmp(t, s, n)) return i;
    }
    return LB_ERR;
}

static VOID LbSelect(PW32_WND w, LBOX *l, int i, BOOLEAN Notify)
{
    if (LbNoSel(w)) return;
    if (!LbMulti(w)) {
        if (l->Sel >= 0 && l->Sel < l->Count) l->Items[l->Sel].Sel = FALSE;
        l->Sel = i;
        if (i >= 0 && i < l->Count) l->Items[i].Sel = TRUE;
    }
    if (i >= 0) { l->Caret = i; LbEnsureVisible(w, l, i); }
    LbRedraw(w, l);
    if (Notify && (w->Style & 1 /* LBS_NOTIFY */ || l->Combo)) {
        if (l->Combo) W32SendMessage(l->Combo, WM_USER + 0x7F /* our "selection changed" */, i, 0, TRUE);
        else W32SendNotify(w, 1 /* LBN_SELCHANGE */);
    }
}

static int LbItemAt(PW32_WND w, LBOX *l, LONG y)
{
    LONG top = 0;
    if (y < 0) return l->Top - 1;
    for (int i = l->Top; i < l->Count; i++) { LONG h = LbItemHeight(w, l, i); if (y < top + h) return i; top += h; }
    return l->Count;
}

static VOID LbMouseSelect(PW32_WND w, LBOX *l, int i, BOOLEAN Down)
{
    if (i < 0) i = 0;
    if (i >= l->Count) i = l->Count - 1;
    if (i < 0) return;
    if (w->Style & 0x8 /* LBS_MULTIPLESEL */) {
        if (Down) { l->Items[i].Sel = !l->Items[i].Sel; l->Caret = i; LbRedraw(w, l); if (w->Style & 1) W32SendNotify(w, 1); }
        return;
    }
    if (w->Style & 0x800 /* LBS_EXTENDEDSEL */) {
        BOOLEAN shift = (W32KeyState[VK_SHIFT] & 0x80) != 0, ctrl = (W32KeyState[VK_CONTROL] & 0x80) != 0;
        if (Down && ctrl) { l->Items[i].Sel = !l->Items[i].Sel; l->Anchor = i; }
        else {
            if (Down && !shift) l->Anchor = i;
            for (int k = 0; k < l->Count; k++) l->Items[k].Sel = (k >= MIN(l->Anchor, i) && k <= MAX(l->Anchor, i));
        }
        l->Caret = i;
        LbEnsureVisible(w, l, i);
        LbRedraw(w, l);
        if (w->Style & 1) W32SendNotify(w, 1);
        return;
    }
    if (i != l->Sel) LbSelect(w, l, i, TRUE);
}

static VOID LbKey(PW32_WND w, LBOX *l, UINT vk)
{
    int i = l->Caret, vis = LbVisible(w, l);
    switch (vk) {
    case VK_UP: case VK_LEFT: i--; break;
    case VK_DOWN: case VK_RIGHT: i++; break;
    case VK_PRIOR: i -= vis - 1; break;
    case VK_NEXT: i += vis - 1; break;
    case VK_HOME: i = 0; break;
    case VK_END: i = l->Count - 1; break;
    case VK_SPACE:
        if (LbMulti(w) && l->Caret >= 0 && l->Caret < l->Count) { l->Items[l->Caret].Sel = !l->Items[l->Caret].Sel; LbRedraw(w, l); if (w->Style & 1) W32SendNotify(w, 1); }
        return;
    default: return;
    }
    i = MAX(0, MIN(i, l->Count - 1));
    if (l->Count == 0) return;
    if (w->Style & 0x8) { l->Caret = i; LbEnsureVisible(w, l, i); LbRedraw(w, l); return; }
    if (w->Style & 0x800) {
        if (!(W32KeyState[VK_SHIFT] & 0x80)) l->Anchor = i;
        for (int k = 0; k < l->Count; k++) l->Items[k].Sel = (k >= MIN(l->Anchor, i) && k <= MAX(l->Anchor, i));
        l->Caret = i;
        LbEnsureVisible(w, l, i);
        LbRedraw(w, l);
        if (w->Style & 1) W32SendNotify(w, 1);
        return;
    }
    LbSelect(w, l, i, TRUE);
}

static LBOX *LbData(PW32_WND w)
{
    LBOX *l = w->CtlData;
    if (l) return l;
    l = CtlAlloc(w, sizeof(LBOX));
    if (!l) return NULL;
    l->Sel = -1;
    l->WantVScroll = (w->Style & WS_VSCROLL) != 0;
    l->WantHScroll = (w->Style & WS_HSCROLL) != 0;
    HDC dc = gdi32_CreateCompatibleDC(NULL);
    HGDIOBJ o = gdi32_SelectObject(dc, W32WndFont(w));
    TEXTMETRICW tm;
    gdi32_GetTextMetricsW(dc, &tm);
    gdi32_SelectObject(dc, o);
    gdi32_DeleteDC(dc);
    l->ItemH = tm.tmHeight + 1;
    return l;
}

static LRESULT ListBoxI(PW32_WND w, UINT Msg, WPARAM wp, LPARAM lp)
{
    HWND h = w->Handle;
    LBOX *l = LbData(w);
    if (!l) return W32DefWindowProc(w, Msg, wp, lp, TRUE);
    switch (Msg) {
    case WM_CREATE: {
        CREATESTRUCTW *cs = (CREATESTRUCTW *)lp;
        /* a combo box's list says whose it is */
        if (cs && cs->lpCreateParams && !_wcsicmp(w->Class->Name, L"ComboLBox")) l->Combo = W32WndNoErr((HWND)cs->lpCreateParams);
        if (w->Style & 0x10) {
            MEASUREITEMSTRUCT mi = { l->Combo ? 3u : 2u, (UINT)(l->Combo ? l->Combo->Id : w->Id), 0, 0, (UINT)l->ItemH, 0 };
            PW32_WND o = LbOwner(w, l);
            if (o) W32SendMessage(o, WM_MEASUREITEM, mi.CtlID, (LPARAM)&mi, TRUE);
            if (mi.itemHeight) l->ItemH = mi.itemHeight;
        }
        LbScrollInfo(w, l);
        return 0;
    }
    case WM_NCDESTROY:
        LbReset(w, l);
        if (l->Items) ExFreePool(l->Items);
        CtlFree(w);
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = user32_BeginPaint(h, &ps);
        if (dc) LbPaint(w, l, dc);
        user32_EndPaint(h, &ps);
        return 0;
    }
    case WM_SIZE: LbScrollInfo(w, l); return 0;
    case WM_SETFONT: {
        w->Font = (HFONT)wp;
        if (!LbOwnerDraw(w)) {
            HDC dc = gdi32_CreateCompatibleDC(NULL);
            HGDIOBJ o = gdi32_SelectObject(dc, W32WndFont(w));
            TEXTMETRICW tm;
            gdi32_GetTextMetricsW(dc, &tm);
            gdi32_SelectObject(dc, o);
            gdi32_DeleteDC(dc);
            l->ItemH = tm.tmHeight + 1;
        }
        if (lp) LbRedraw(w, l);
        return 0;
    }
    case WM_GETFONT: return (LRESULT)w->Font;
    case WM_SETREDRAW: l->NoRedraw = !wp; if (wp) { LbScrollInfo(w, l); LbRedraw(w, l); } return 0;
    case WM_GETDLGCODE: return DLGC_WANTARROWS | DLGC_WANTCHARS;
    case WM_SETFOCUS: l->Focus = TRUE; LbRedraw(w, l); if (w->Style & 1) W32SendNotify(w, 4); return 0;
    case WM_KILLFOCUS: l->Focus = FALSE; LbRedraw(w, l); if (w->Style & 1) W32SendNotify(w, 5); return 0;
    case WM_ENABLE: LbRedraw(w, l); return 0;
    case WM_VSCROLL: {
        int vis = LbVisible(w, l);
        switch (LOWORD(wp)) {
        case 0: LbSetTop(w, l, l->Top - 1); break;
        case 1: LbSetTop(w, l, l->Top + 1); break;
        case 2: LbSetTop(w, l, l->Top - vis); break;
        case 3: LbSetTop(w, l, l->Top + vis); break;
        case 4: case 5: LbSetTop(w, l, (SHORT)HIWORD(wp)); break;
        case 6: LbSetTop(w, l, 0); break;
        case 7: LbSetTop(w, l, l->Count); break;
        }
        return 0;
    }
    case WM_MOUSEWHEEL: LbSetTop(w, l, l->Top - ((SHORT)HIWORD(wp) / 120) * 3); return 0;
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: {
        if (!l->Combo) W32SetFocus(w);
        int i = LbItemAt(w, l, (SHORT)HIWORD(lp));
        if (i >= l->Count) { if (Msg == WM_LBUTTONDBLCLK) return 0; }
        LbMouseSelect(w, l, i, TRUE);
        l->Tracking = TRUE;
        W32SetCapture(w);
        if (Msg == WM_LBUTTONDBLCLK && i < l->Count && (w->Style & 1) && !l->Combo) W32SendNotify(w, 2 /* LBN_DBLCLK */);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (l->Tracking || l->Combo) {
            LONG y = (SHORT)HIWORD(lp), x = (SHORT)LOWORD(lp);
            RECT cr = ClientR(w);
            int i = LbItemAt(w, l, y);
            if (l->Combo && !l->Tracking) {
                /* a drop-down list follows the pointer */
                if (PtInRect(&cr, x, y) && i < l->Count && i != l->Sel) LbSelect(w, l, i, FALSE);
                return 0;
            }
            if (y < 0) LbSetTop(w, l, l->Top - 1);
            if (y >= cr.bottom) LbSetTop(w, l, l->Top + 1);
            if (!(w->Style & 0x8)) LbMouseSelect(w, l, i, FALSE);
        }
        return 0;
    case WM_LBUTTONUP:
        if (l->Tracking) {
            l->Tracking = FALSE;
            if (!l->Combo) W32SetCapture(NULL);
            if (l->Combo) W32SendMessage(l->Combo, WM_USER + 0x7E /* close, chosen */, l->Sel, 0, TRUE);
        }
        return 0;
    case WM_CAPTURECHANGED: l->Tracking = FALSE; return 0;
    case WM_KEYDOWN: {
        if (w->Style & 0x400 /* LBS_WANTKEYBOARDINPUT */) {
            LRESULT r = w->Parent ? W32SendMessage(w->Parent, WM_VKEYTOITEM, MAKEWPARAM(wp, l->Caret), (LPARAM)h, TRUE) : -1;
            if (r == -2) return 0;
            if (r >= 0) { LbSelect(w, l, (int)r, TRUE); return 0; }
        }
        LbKey(w, l, (UINT)wp);
        return 0;
    }
    case WM_CHAR: {
        if (!LbHasStrings(w) || wp < L' ') return 0;
        ULONGLONG now = KeQueryTickCount();
        if (now - l->SearchTime > 1000) l->SearchLen = 0;
        l->SearchTime = now;
        if (l->SearchLen < 31) l->Search[l->SearchLen++] = (WCHAR)wp;
        l->Search[l->SearchLen] = 0;
        int i = LbFind(w, l, l->SearchLen == 1 ? l->Caret : l->Caret - 1, l->Search, FALSE);
        if (i >= 0) LbMouseSelect(w, l, i, TRUE);
        return 0;
    }
    /* messages */
    case 0x0180: /* LB_ADDSTRING */ return LbInsert(w, l, -1, (LPCWSTR)lp, (w->Style & 2 /* LBS_SORT */) != 0);
    case 0x0181: /* LB_INSERTSTRING */ return LbInsert(w, l, (int)wp, (LPCWSTR)lp, FALSE);
    case 0x0182: /* LB_DELETESTRING */
        if ((int)wp < 0 || (int)wp >= l->Count) return LB_ERR;
        LbDelete(w, l, (int)wp);
        LbScrollInfo(w, l);
        LbRedraw(w, l);
        return l->Count;
    case 0x0184: /* LB_RESETCONTENT */ LbReset(w, l); return 0;
    case 0x0185: /* LB_SETSEL */
        if (!LbMulti(w)) return LB_ERR;
        if ((int)lp == -1) for (int i = 0; i < l->Count; i++) l->Items[i].Sel = wp != 0;
        else if ((int)lp >= 0 && (int)lp < l->Count) { l->Items[lp].Sel = wp != 0; l->Caret = (int)lp; }
        else return LB_ERR;
        LbRedraw(w, l);
        return 0;
    case 0x0186: /* LB_SETCURSEL */
        if (LbMulti(w)) return LB_ERR;
        if ((int)wp < -1 || (int)wp >= l->Count) { LbSelect(w, l, -1, FALSE); return LB_ERR; }
        LbSelect(w, l, (int)wp, FALSE);
        return (int)wp;
    case 0x0187: /* LB_GETSEL */ return (int)wp >= 0 && (int)wp < l->Count ? l->Items[wp].Sel : LB_ERR;
    case 0x0188: /* LB_GETCURSEL */ return LbMulti(w) ? l->Caret : l->Sel;
    case 0x0189: /* LB_GETTEXT */
        if ((int)wp < 0 || (int)wp >= l->Count) return LB_ERR;
        if (!LbHasStrings(w)) { *(ULONG_PTR *)lp = l->Items[wp].Data; return sizeof(ULONG_PTR); }
        wcscpy((PWCHAR)lp, l->Items[wp].Text);
        return (LRESULT)wcslen(l->Items[wp].Text);
    case 0x018A: /* LB_GETTEXTLEN */
        if ((int)wp < 0 || (int)wp >= l->Count) return LB_ERR;
        return LbHasStrings(w) ? (LRESULT)wcslen(l->Items[wp].Text) : (LRESULT)sizeof(ULONG_PTR);
    case 0x018B: /* LB_GETCOUNT */ return l->Count;
    case 0x018C: /* LB_SELECTSTRING */ {
        int i = LbFind(w, l, (int)wp, (LPCWSTR)lp, FALSE);
        if (i >= 0) { if (LbMulti(w)) { l->Items[i].Sel = TRUE; LbRedraw(w, l); } else LbSelect(w, l, i, FALSE); }
        return i;
    }
    case 0x018D: /* LB_DIR */ {
        /* the files matching a pattern */
        typedef struct { DWORD a; FILETIME c, at, wt; DWORD sh, sl, r0, r1; WCHAR name[MAX_PATH]; WCHAR alt[14]; } FDW;
        HANDLE WINAPI kernel32_FindFirstFileW(LPCWSTR, FDW *);
        BOOL WINAPI kernel32_FindNextFileW(HANDLE, FDW *);
        BOOL WINAPI kernel32_FindClose(HANDLE);
        FDW fd;
        HANDLE f = kernel32_FindFirstFileW((LPCWSTR)lp, &fd);
        int last = LB_ERR;
        if (f != INVALID_HANDLE_VALUE) {
            do {
                BOOLEAN dir = (fd.a & FILE_ATTRIBUTE_DIRECTORY) != 0;
                if (dir && !(wp & 0x10 /* DDL_DIRECTORY */)) continue;
                if (!dir && (wp & 0x8000 /* DDL_EXCLUSIVE */)) continue;
                if (!wcscmp(fd.name, L".")) continue;
                WCHAR item[MAX_PATH + 4];
                if (dir) W32Swprintf(item, MAX_PATH + 4, L"[%s]", fd.name); else wcscpy(item, fd.name);
                last = LbInsert(w, l, -1, item, TRUE);
            } while (kernel32_FindNextFileW(f, &fd));
            kernel32_FindClose(f);
        }
        if (wp & 0x4000 /* DDL_DRIVES */) last = LbInsert(w, l, -1, L"[-c-]", TRUE);
        return last;
    }
    case 0x018E: /* LB_GETTOPINDEX */ return l->Top;
    case 0x018F: /* LB_FINDSTRING */ return LbFind(w, l, (int)wp, (LPCWSTR)lp, FALSE);
    case 0x0190: /* LB_GETSELCOUNT */ {
        if (!LbMulti(w)) return LB_ERR;
        int n = 0;
        for (int i = 0; i < l->Count; i++) n += l->Items[i].Sel;
        return n;
    }
    case 0x0191: /* LB_GETSELITEMS */ {
        if (!LbMulti(w)) return LB_ERR;
        int n = 0;
        for (int i = 0; i < l->Count && n < (int)wp; i++) if (l->Items[i].Sel) ((INT *)lp)[n++] = i;
        return n;
    }
    case 0x0192: /* LB_SETTABSTOPS */ {
        l->TabCount = MIN((int)wp, 32);
        for (int i = 0; i < l->TabCount; i++) l->Tabs[i] = ((INT *)lp)[i];
        if (wp == 0) l->TabCount = 0;
        return TRUE;
    }
    case 0x0193: return l->HExtent;
    case 0x0194: l->HExtent = (LONG)wp; return 0;
    case 0x0195: return 0;          /* LB_SETCOLUMNWIDTH */
    case 0x0196: return LbInsert(w, l, -1, (LPCWSTR)lp, TRUE);
    case 0x0197: /* LB_SETTOPINDEX */ LbSetTop(w, l, (int)wp); return 0;
    case 0x0198: /* LB_GETITEMRECT */ if ((int)wp < 0 || (int)wp >= MAX(l->Count, 1)) return LB_ERR; *(RECT *)lp = LbItemRect(w, l, (int)wp); return 1;
    case 0x0199: /* LB_GETITEMDATA */ return (int)wp >= 0 && (int)wp < l->Count ? (LRESULT)l->Items[wp].Data : LB_ERR;
    case 0x019A: /* LB_SETITEMDATA */ if ((int)wp < 0 || (int)wp >= l->Count) return LB_ERR; l->Items[wp].Data = (ULONG_PTR)lp; return TRUE;
    case 0x019B: /* LB_SELITEMRANGE */ {
        if (!LbMulti(w)) return LB_ERR;
        for (int i = LOWORD(lp); i <= HIWORD(lp) && i < l->Count; i++) l->Items[i].Sel = wp != 0;
        LbRedraw(w, l);
        return 0;
    }
    case 0x0183: /* LB_SELITEMRANGEEX */ {
        if (!LbMulti(w)) return LB_ERR;
        int a = (int)wp, b = (int)lp;
        for (int i = MIN(a, b); i <= MAX(a, b) && i < l->Count; i++) if (i >= 0) l->Items[i].Sel = a <= b;
        LbRedraw(w, l);
        return 0;
    }
    case 0x019C: l->Anchor = (int)wp; return 0;
    case 0x019D: return l->Anchor;
    case 0x019E: /* LB_SETCARETINDEX */ if ((int)wp < 0 || (int)wp >= l->Count) return LB_ERR; l->Caret = (int)wp; LbEnsureVisible(w, l, (int)wp); LbRedraw(w, l); return 0;
    case 0x019F: return l->Caret;
    case 0x01A0: /* LB_SETITEMHEIGHT */
        if (w->Style & 0x20) { if ((int)wp >= 0 && (int)wp < l->Count) l->Items[wp].Height = LOWORD(lp); }
        else l->ItemH = LOWORD(lp);
        LbScrollInfo(w, l);
        LbRedraw(w, l);
        return 0;
    case 0x01A1: /* LB_GETITEMHEIGHT */ return LbItemHeight(w, l, (int)wp);
    case 0x01A2: /* LB_FINDSTRINGEXACT */ return LbFind(w, l, (int)wp, (LPCWSTR)lp, TRUE);
    case 0x01A5: case 0x01A6: return 0x409;
    case 0x01A7: /* LB_SETCOUNT */ return LB_ERR;
    case 0x01A8: /* LB_INITSTORAGE */ return l->Cap;
    case 0x01A9: /* LB_ITEMFROMPOINT */ {
        int i = LbItemAt(w, l, (SHORT)HIWORD(lp));
        RECT cr = ClientR(w);
        BOOLEAN out = i >= l->Count || !PtInRect(&cr, (SHORT)LOWORD(lp), (SHORT)HIWORD(lp));
        if (i >= l->Count) i = MAX(l->Count - 1, 0);
        return MAKELONG(i, out ? 1 : 0);
    }
    case 0x01B2: return 1;          /* LB_GETLISTBOXINFO: items per column */
    }
    return W32DefWindowProc(w, Msg, wp, lp, TRUE);
}
static LRESULT CALLBACK ListBoxProc(HWND h, UINT Msg, WPARAM wp, LPARAM lp)
{
    PW32_WND w = W32WndNoErr(h);
    return w ? ListBoxI(w, Msg, wp, lp) : 0;
}

/* ------------------------------------------------------------ ComboBox */
#define CB_ERR (-1)
typedef struct {
    HWND Edit, List;
    BOOLEAN Dropped, Focus, Pressed, Hot;
    LONG DropH;                     /* the list's height when open */
    int SelOnDrop;
    LONG ItemH;
} CBOX;

static UINT CbType(PW32_WND w) { return w->Style & 3; }
static LONG CbButtonW(VOID) { return 17; }

static LBOX *CbList(CBOX *c, PW32_WND *Lw)
{
    PW32_WND l = c->List ? W32WndNoErr(c->List) : NULL;
    if (Lw) *Lw = l;
    return l ? LbData(l) : NULL;
}

static LRESULT CbToList(CBOX *c, UINT Msg, WPARAM wp, LPARAM lp)
{
    PW32_WND l = c->List ? W32WndNoErr(c->List) : NULL;
    return l ? ListBoxI(l, Msg, wp, lp) : CB_ERR;
}

static VOID CbUpdateText(PW32_WND w, CBOX *c)
{
    PW32_WND lw;
    LBOX *l = CbList(c, &lw);
    if (!l) return;
    PW32_WND e = c->Edit ? W32WndNoErr(c->Edit) : NULL;
    if (e) {
        LPCWSTR t = l->Sel >= 0 && l->Sel < l->Count && l->Items[l->Sel].Text ? l->Items[l->Sel].Text : L"";
        W32SendMessage(e, WM_SETTEXT, 0, (LPARAM)t, TRUE);
        W32SendMessage(e, 0x00B1 /* EM_SETSEL */, 0, -1, TRUE);
    }
    W32InvalidateRect(w, NULL, TRUE);
}

static VOID CbShowList(PW32_WND w, CBOX *c, BOOLEAN Show)
{
    PW32_WND lw;
    LBOX *l = CbList(c, &lw);
    if (!lw || CbType(w) == 1 /* CBS_SIMPLE */) return;
    if (Show == c->Dropped) return;
    PW32_WND top = W32TopOf(w);
    if (Show) {
        W32SendNotify(w, 7 /* CBN_DROPDOWN */);
        /* below the combo box, inside the top-level window */
        POINT o = W32ScreenOrigin(w), to = W32ScreenOrigin(top);
        LONG x = o.x - to.x, y = o.y - to.y + (w->Client.bottom - w->Client.top);
        LONG width = w->Client.right - w->Client.left;
        LONG want = c->DropH;
        LONG items = l ? l->Count : 0;
        LONG itemH = l ? l->ItemH : 16;
        if (items) want = MIN(want, items * itemH + 2);
        want = MAX(want, itemH + 2);
        LONG room = (top->Client.bottom - top->Client.top) - y;
        if (room < want && (o.y - to.y) > room) { want = MIN(want, o.y - to.y); y = o.y - to.y - want; }
        else want = MIN(want, room);
        /* reparent under the top-level window, at the front */
        if (lw->Parent != top) {
            HWND WINAPI user32_SetParent(HWND, HWND);
            user32_SetParent(lw->Handle, top->Handle);
        }
        W32SetPos(lw, HWND_TOP, x, y, width, want, SWP_NOACTIVATE);
        if (top->Top) top->Top->Overlay = lw->Handle;
        c->SelOnDrop = l ? l->Sel : -1;
        W32ShowWindow(lw, SW_SHOWNA);
        if (l) { l->Tracking = FALSE; LbEnsureVisible(lw, l, MAX(l->Sel, 0)); }
        c->Dropped = TRUE;
        W32SetCapture(lw);
        if (l) l->Tracking = FALSE;
    } else {
        c->Dropped = FALSE;
        if (W32GetCaptureWnd() == lw) W32SetCapture(NULL);
        if (top && top->Top && top->Top->Overlay == lw->Handle) top->Top->Overlay = NULL;
        W32ShowWindow(lw, SW_HIDE);
        W32SendNotify(w, 8 /* CBN_CLOSEUP */);
    }
    W32InvalidateRect(w, NULL, TRUE);
}

static VOID CbPaint(PW32_WND w, CBOX *c, HDC dc)
{
    RECT r = ClientR(w);
    UINT t = CbType(w);
    BOOLEAN dis = (w->Style & WS_DISABLED) != 0;
    HGDIOBJ of = gdi32_SelectObject(dc, W32WndFont(w));
    HBRUSH bg = CtlColor(w, dc, t == 3 ? WM_CTLCOLORSTATIC : WM_CTLCOLOREDIT);
    if (t == 1) { user32_FillRect(dc, &r, bg); gdi32_SelectObject(dc, of); return; }
    COLORREF edge = dis ? W32RGB(0xBF, 0xBF, 0xBF) : (c->Hot || c->Focus || c->Dropped) ? W32RGB(0x00, 0x78, 0xD7) : W32RGB(0x7A, 0x7A, 0x7A);
    COLORREF face = t == 3 ? (dis ? W32RGB(0xF0, 0xF0, 0xF0) : c->Hot || c->Dropped ? W32RGB(0xE5, 0xF1, 0xFB) : W32RGB(0xF0, 0xF0, 0xF0)) : W32RGB(0xFF, 0xFF, 0xFF);
    Fill(dc, r, face);
    Frame(dc, r, edge);
    LONG bw = CbButtonW();
    RECT arrow = { r.right - bw, r.top + 1, r.right - 1, r.bottom - 1 };
    if (t == 2 && (c->Hot || c->Dropped)) Fill(dc, arrow, W32RGB(0xE5, 0xF1, 0xFB));
    /* the arrow */
    HPEN pen = gdi32_CreatePen(PS_SOLID, 1, dis ? W32RGB(0xA0, 0xA0, 0xA0) : W32RGB(0x40, 0x40, 0x40));
    HGDIOBJ op = gdi32_SelectObject(dc, pen);
    LONG cx = (arrow.left + arrow.right) / 2, cy = (arrow.top + arrow.bottom) / 2;
    for (int i = 0; i < 4; i++) { gdi32_MoveToEx(dc, cx - 4 + i, cy - 2 + i, NULL); gdi32_LineTo(dc, cx + 5 - i, cy - 2 + i); }
    gdi32_SelectObject(dc, op);
    gdi32_DeleteObject(pen);
    if (t == 3) {
        /* the selected item */
        PW32_WND lw;
        LBOX *l = CbList(c, &lw);
        RECT ir = { r.left + 2, r.top + 2, r.right - bw - 1, r.bottom - 2 };
        if (l && (w->Style & 0x30)) {
            DRAWITEMSTRUCT di = { 3, (UINT)w->Id, (UINT)l->Sel, 1, (c->Focus && !c->Dropped ? 0x11u : 0u) | 0x1000u /* ODS_COMBOBOXEDIT */ | (dis ? 4u : 0u),
                                  w->Handle, dc, ir, l->Sel >= 0 && l->Sel < l->Count ? l->Items[l->Sel].Data : 0 };
            if (w->Parent) W32SendMessage(w->Parent, WM_DRAWITEM, w->Id, (LPARAM)&di, TRUE);
        } else {
            BOOLEAN hl = c->Focus && !c->Dropped;
            if (hl) { Fill(dc, ir, W32SysColor(COLOR_HIGHLIGHT)); gdi32_SetTextColor(dc, W32SysColor(COLOR_HIGHLIGHTTEXT)); }
            else gdi32_SetTextColor(dc, dis ? W32SysColor(17) : W32SysColor(COLOR_WINDOWTEXT));
            gdi32_SetBkMode(dc, TRANSPARENT);
            if (l && l->Sel >= 0 && l->Sel < l->Count && l->Items[l->Sel].Text) {
                RECT tr = { ir.left + 2, ir.top, ir.right, ir.bottom };
                W32DrawTextW(dc, l->Items[l->Sel].Text, (int)wcslen(l->Items[l->Sel].Text), &tr, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS, NULL);
            }
            if (hl) user32_DrawFocusRect(dc, &ir);
        }
    }
    gdi32_SelectObject(dc, of);
}

static VOID CbLayout(PW32_WND w, CBOX *c)
{
    PW32_WND e = c->Edit ? W32WndNoErr(c->Edit) : NULL;
    LONG cw = w->Client.right - w->Client.left;
    if (e) {
        LONG eh = c->ItemH + 2;
        if (CbType(w) == 1) W32SetPos(e, NULL, 0, 0, cw, eh, SWP_NOZORDER | SWP_NOACTIVATE);
        else W32SetPos(e, NULL, 3, 3, cw - CbButtonW() - 4, (w->Client.bottom - w->Client.top) - 6, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    if (CbType(w) == 1) {
        PW32_WND lw = c->List ? W32WndNoErr(c->List) : NULL;
        if (lw) W32SetPos(lw, NULL, 0, c->ItemH + 4, cw, (w->Client.bottom - w->Client.top) - c->ItemH - 4, SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

static LRESULT CALLBACK ComboProc(HWND h, UINT Msg, WPARAM wp, LPARAM lp)
{
    PW32_WND w = W32WndNoErr(h);
    if (!w) return 0;
    CBOX *c = CtlAlloc(w, sizeof(CBOX));
    if (!c) return W32DefWindowProc(w, Msg, wp, lp, TRUE);
    UINT t = CbType(w);
    switch (Msg) {
    case WM_NCCREATE:
        /* WS_VSCROLL on a combo box is for its list */
        w->Style &= ~(WS_VSCROLL | WS_HSCROLL);
        W32SetWindowRect(w, w->Rect, FALSE);
        break;
    case WM_CREATE: {
        HDC dc = gdi32_CreateCompatibleDC(NULL);
        HGDIOBJ o = gdi32_SelectObject(dc, W32WndFont(w));
        TEXTMETRICW tm;
        gdi32_GetTextMetricsW(dc, &tm);
        gdi32_SelectObject(dc, o);
        gdi32_DeleteDC(dc);
        c->ItemH = tm.tmHeight + 1;
        /* the height given is the dropped height; the box itself is one line */
        c->DropH = MAX(w->Rect.bottom - w->Rect.top, 3 * c->ItemH);
        if (t != 1) {
            LONG ch = c->ItemH + 8;
            if (w->Style & 0x10) {
                MEASUREITEMSTRUCT mi = { 3, (UINT)w->Id, (UINT)-1, 0, (UINT)c->ItemH, 0 };
                if (w->Parent) W32SendMessage(w->Parent, WM_MEASUREITEM, w->Id, (LPARAM)&mi, TRUE);
                if (mi.itemHeight) ch = mi.itemHeight + 6;
            }
            RECT r = { w->Rect.left, w->Rect.top, w->Rect.right, w->Rect.top + ch };
            W32SetWindowRect(w, r, FALSE);
        }
        DWORD ls = WS_CHILD | WS_VSCROLL | (w->Style & 0x30) | ((w->Style & 0x100) ? 2 : 0) | ((w->Style & 0x200) ? 0x40 : 0) | 0x100 /* LBS_NOINTEGRALHEIGHT */;
        if (t == 1) ls |= WS_VISIBLE | WS_BORDER;
        else ls |= WS_BORDER;
        c->List = W32CreateWindow(0, L"ComboLBox", L"", ls, 0, 0, 10, 10, h, (HMENU)1000, w->Instance, (PVOID)h, TRUE);
        if (t != 3) c->Edit = W32CreateWindow(0, L"Edit", L"", WS_CHILD | WS_VISIBLE | (t == 1 ? WS_BORDER : 0) | ((w->Style & 0x40) ? 0x80 : 0),
                                                0, 0, 10, 10, h, (HMENU)1001, w->Instance, NULL, TRUE);
        CbLayout(w, c);
        return 0;
    }
    case WM_NCDESTROY: CtlFree(w); return 0;
    case WM_DESTROY: {
        /* the list may have moved under the top-level window */
        PW32_WND lw = c->List ? W32WndNoErr(c->List) : NULL;
        if (lw && lw->Parent != w) W32DestroyWindow(lw);
        return 0;
    }
    case WM_SIZE: CbLayout(w, c); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = user32_BeginPaint(h, &ps);
        if (dc) CbPaint(w, c, dc);
        user32_EndPaint(h, &ps);
        return 0;
    }
    case WM_SETFONT: {
        w->Font = (HFONT)wp;
        PW32_WND e = c->Edit ? W32WndNoErr(c->Edit) : NULL, lw = c->List ? W32WndNoErr(c->List) : NULL;
        if (e) W32SendMessage(e, WM_SETFONT, wp, lp, TRUE);
        if (lw) W32SendMessage(lw, WM_SETFONT, wp, lp, TRUE);
        if (lp) W32InvalidateRect(w, NULL, TRUE);
        return 0;
    }
    case WM_GETFONT: return (LRESULT)w->Font;
    case WM_GETDLGCODE: return DLGC_WANTARROWS | DLGC_WANTCHARS | (c->Dropped ? DLGC_WANTALLKEYS : 0);
    case WM_SETFOCUS: {
        PW32_WND e = c->Edit ? W32WndNoErr(c->Edit) : NULL;
        if (e) { W32SetFocus(e); W32SendMessage(e, 0x00B1, 0, -1, TRUE); }
        c->Focus = TRUE;
        W32InvalidateRect(w, NULL, TRUE);
        W32SendNotify(w, 3 /* CBN_SETFOCUS */);
        return 0;
    }
    case WM_KILLFOCUS: {
        PW32_WND nf = W32WndNoErr((HWND)wp);
        if (nf && (nf->Handle == c->Edit || nf->Handle == c->List)) return 0;
        if (c->Dropped) CbShowList(w, c, FALSE);
        c->Focus = FALSE;
        W32InvalidateRect(w, NULL, TRUE);
        W32SendNotify(w, 4 /* CBN_KILLFOCUS */);
        return 0;
    }
    case WM_ENABLE: W32InvalidateRect(w, NULL, TRUE); { PW32_WND e = c->Edit ? W32WndNoErr(c->Edit) : NULL; if (e) user32_EnableWindow(e->Handle, (BOOL)wp); } return 0;
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: {
        if (t == 1) return 0;
        LONG x = (SHORT)LOWORD(lp);
        if (t == 3 || x >= (w->Client.right - w->Client.left) - CbButtonW()) {
            if (!c->Focus) W32SetFocus(w);
            CbShowList(w, c, !c->Dropped);
        }
        return 0;
    }
    case WM_MOUSEMOVE:
        if (!c->Hot) {
            c->Hot = TRUE;
            W32InvalidateRect(w, NULL, TRUE);
            TRACKMOUSEEVENT tme = { sizeof(tme), 2, h, 0 };
            user32_TrackMouseEvent(&tme);
        }
        return 0;
    case WM_MOUSELEAVE: c->Hot = FALSE; W32InvalidateRect(w, NULL, TRUE); return 0;
    case WM_MOUSEWHEEL: {
        if (c->Dropped) { PW32_WND lw = c->List ? W32WndNoErr(c->List) : NULL; if (lw) ListBoxI(lw, Msg, wp, lp); return 0; }
        PW32_WND lw;
        LBOX *l = CbList(c, &lw);
        if (!l || !l->Count) return 0;
        int i = MAX(0, MIN(l->Sel + ((SHORT)HIWORD(wp) > 0 ? -1 : 1), l->Count - 1));
        if (i != l->Sel) { LbSelect(lw, l, i, FALSE); CbUpdateText(w, c); W32SendNotify(w, 1 /* CBN_SELCHANGE */); }
        return 0;
    }
    case WM_KEYDOWN: case WM_SYSKEYDOWN: {
        PW32_WND lw;
        LBOX *l = CbList(c, &lw);
        if (!l) return 0;
        if ((wp == VK_DOWN && (W32KeyState[VK_MENU] & 0x80)) || wp == VK_F1 + 3) { CbShowList(w, c, !c->Dropped); return 0; }
        if (c->Dropped && (wp == VK_RETURN || wp == VK_ESCAPE)) {
            if (wp == VK_ESCAPE && c->SelOnDrop != l->Sel) { LbSelect(lw, l, c->SelOnDrop, FALSE); CbUpdateText(w, c); }
            CbShowList(w, c, FALSE);
            if (wp == VK_RETURN) W32SendNotify(w, 9 /* CBN_SELENDOK */);
            return 0;
        }
        if (Msg == WM_KEYDOWN && (wp == VK_UP || wp == VK_DOWN || wp == VK_PRIOR || wp == VK_NEXT || wp == VK_HOME || wp == VK_END)) {
            int old = l->Sel;
            LbKey(lw, l, (UINT)wp);
            if (l->Sel != old) { CbUpdateText(w, c); W32SendNotify(w, 1 /* CBN_SELCHANGE */); }
            return 0;
        }
        break;
    }
    case WM_CHAR: {
        if (t != 3) break;
        PW32_WND lw;
        LBOX *l = CbList(c, &lw);
        if (!l) return 0;
        int old = l->Sel;
        ListBoxI(lw, WM_CHAR, wp, lp);
        if (l->Sel != old) { CbUpdateText(w, c); W32SendNotify(w, 1); }
        return 0;
    }
    case WM_COMMAND:
        /* from the edit box */
        if ((HWND)lp == c->Edit) {
            if (HIWORD(wp) == 0x300 /* EN_CHANGE */) W32SendNotify(w, 5 /* CBN_EDITCHANGE */);
            if (HIWORD(wp) == 0x400 /* EN_UPDATE */) W32SendNotify(w, 6 /* CBN_EDITUPDATE */);
            if (HIWORD(wp) == 0x200 /* EN_KILLFOCUS */) {
                PW32_WND f = W32GetFocus();
                if (!f || (f != w && f->Handle != c->List)) { c->Focus = FALSE; if (c->Dropped) CbShowList(w, c, FALSE); W32SendNotify(w, 4); }
            }
            if (HIWORD(wp) == 0x100 /* EN_SETFOCUS */) { if (!c->Focus) { c->Focus = TRUE; W32SendNotify(w, 3); } }
        }
        return 0;
    case WM_USER + 0x7F: { /* the list's selection moved */
        CbUpdateText(w, c);
        if (t == 1) W32SendNotify(w, 1 /* CBN_SELCHANGE */);
        return 0;
    }
    case WM_USER + 0x7E: { /* an item was clicked in the drop-down list */
        if (!c->Dropped) {
            if (t == 1) { CbUpdateText(w, c); W32SendNotify(w, 1); }
            return 0;
        }
        PW32_WND lw;
        LBOX *l = CbList(c, &lw);
        /* a click outside the list closes it as it was */
        POINT p;
        BOOL WINAPI user32_GetCursorPos(LPPOINT);
        user32_GetCursorPos(&p);
        BOOLEAN inside = lw && PtInRect(&(RECT){ 0, 0, lw->Client.right - lw->Client.left, lw->Client.bottom - lw->Client.top },
                                        p.x - W32ScreenOrigin(lw).x, p.y - W32ScreenOrigin(lw).y);
        if (!inside && l) { if (l->Sel != c->SelOnDrop) LbSelect(lw, l, c->SelOnDrop, FALSE); }
        CbShowList(w, c, FALSE);
        if (inside && l) {
            CbUpdateText(w, c);
            W32SendNotify(w, 1 /* CBN_SELCHANGE */);
            W32SendNotify(w, 9 /* CBN_SELENDOK */);
        } else W32SendNotify(w, 10 /* CBN_SELENDCANCEL */);
        return 0;
    }
    /* combo box messages: most go to the list */
    case 0x0143: /* CB_ADDSTRING */ return CbToList(c, 0x0180, wp, lp);
    case 0x0144: /* CB_DELETESTRING */ { LRESULT r = CbToList(c, 0x0182, wp, lp); CbUpdateText(w, c); return r; }
    case 0x0145: /* CB_DIR */ return CbToList(c, 0x018D, wp, lp);
    case 0x0146: /* CB_GETCOUNT */ return CbToList(c, 0x018B, 0, 0);
    case 0x0147: /* CB_GETCURSEL */ return CbToList(c, 0x0188, 0, 0);
    case 0x0148: /* CB_GETLBTEXT */ return CbToList(c, 0x0189, wp, lp);
    case 0x0149: /* CB_GETLBTEXTLEN */ return CbToList(c, 0x018A, wp, lp);
    case 0x014A: /* CB_INSERTSTRING */ return CbToList(c, 0x0181, wp, lp);
    case 0x014B: /* CB_RESETCONTENT */ { CbToList(c, 0x0184, 0, 0); CbUpdateText(w, c); return CB_ERR + 1; }
    case 0x014C: /* CB_FINDSTRING */ return CbToList(c, 0x018F, wp, lp);
    case 0x014D: /* CB_SELECTSTRING */ { LRESULT r = CbToList(c, 0x018C, wp, lp); CbUpdateText(w, c); return r; }
    case 0x014E: /* CB_SETCURSEL */ { LRESULT r = CbToList(c, 0x0186, wp, 0); CbUpdateText(w, c); return r; }
    case 0x014F: /* CB_SHOWDROPDOWN */ CbShowList(w, c, wp != 0); return TRUE;
    case 0x0150: /* CB_GETITEMDATA */ return CbToList(c, 0x0199, wp, 0);
    case 0x0151: /* CB_SETITEMDATA */ return CbToList(c, 0x019A, wp, lp);
    case 0x0152: /* CB_GETDROPPEDCONTROLRECT */ {
        RECT r;
        user32_GetWindowRect(h, &r);
        r.bottom = r.top + c->DropH;
        *(RECT *)lp = r;
        return TRUE;
    }
    case 0x0153: /* CB_SETITEMHEIGHT */ if ((int)wp == -1) { c->ItemH = LOWORD(lp); return 0; } return CbToList(c, 0x01A0, wp, lp);
    case 0x0154: /* CB_GETITEMHEIGHT */ return (int)wp == -1 ? c->ItemH : CbToList(c, 0x01A1, wp, 0);
    case 0x0155: /* CB_SETEXTENDEDUI */ return 0;
    case 0x0156: return 0;
    case 0x0157: /* CB_GETDROPPEDSTATE */ return c->Dropped;
    case 0x0158: /* CB_FINDSTRINGEXACT */ return CbToList(c, 0x01A2, wp, lp);
    case 0x0159: case 0x015A: return 0x409;
    case 0x015B: return CbToList(c, 0x018E, 0, 0);
    case 0x015C: return CbToList(c, 0x0197, wp, 0);
    case 0x015D: return 0;
    case 0x015E: return 0;
    case 0x015F: /* CB_GETDROPPEDWIDTH */ return w->Client.right - w->Client.left;
    case 0x0160: return w->Client.right - w->Client.left;
    case 0x0161: /* CB_INITSTORAGE */ return 0;
    case 0x0141: /* CB_LIMITTEXT */ { PW32_WND e = c->Edit ? W32WndNoErr(c->Edit) : NULL; if (e) W32SendMessage(e, 0x00C5, wp, 0, TRUE); return TRUE; }
    case 0x0140: /* CB_GETEDITSEL */ { PW32_WND e = c->Edit ? W32WndNoErr(c->Edit) : NULL; return e ? W32SendMessage(e, 0x00B0, wp, lp, TRUE) : CB_ERR; }
    case 0x0142: /* CB_SETEDITSEL */ { PW32_WND e = c->Edit ? W32WndNoErr(c->Edit) : NULL; if (e) W32SendMessage(e, 0x00B1, (SHORT)LOWORD(lp), (SHORT)HIWORD(lp), TRUE); return e ? TRUE : CB_ERR; }
    case 0x0164: /* CB_GETCOMBOBOXINFO */ return FALSE;
    case WM_SETTEXT: {
        PW32_WND e = c->Edit ? W32WndNoErr(c->Edit) : NULL;
        if (e) return W32SendMessage(e, WM_SETTEXT, wp, lp, TRUE);
        /* a drop-down list: select the matching item */
        PW32_WND lw;
        LBOX *l = CbList(c, &lw);
        if (!l) return CB_ERR;
        int i = LbFind(lw, l, -1, (LPCWSTR)lp, TRUE);
        if (i < 0) return CB_ERR;
        LbSelect(lw, l, i, FALSE);
        W32InvalidateRect(w, NULL, TRUE);
        return TRUE;
    }
    case WM_GETTEXT: case WM_GETTEXTLENGTH: {
        PW32_WND e = c->Edit ? W32WndNoErr(c->Edit) : NULL;
        if (e) return W32SendMessage(e, Msg, wp, lp, TRUE);
        PW32_WND lw;
        LBOX *l = CbList(c, &lw);
        LPCWSTR s = l && l->Sel >= 0 && l->Sel < l->Count && l->Items[l->Sel].Text ? l->Items[l->Sel].Text : L"";
        ULONG n = (ULONG)wcslen(s);
        if (Msg == WM_GETTEXTLENGTH) return n;
        if (!wp) return 0;
        ULONG k = MIN(n, (ULONG)wp - 1);
        memcpy((PWCHAR)lp, s, k * sizeof(WCHAR));
        ((PWCHAR)lp)[k] = 0;
        return k;
    }
    }
    return W32DefWindowProc(w, Msg, wp, lp, TRUE);
}

/* the list of a combo box: a list box that reports to its combo box */
static LRESULT CALLBACK ComboLBoxProc(HWND h, UINT Msg, WPARAM wp, LPARAM lp)
{
    PW32_WND w = W32WndNoErr(h);
    if (!w) return 0;
    LBOX *l = LbData(w);
    if (l && l->Combo && !W32WndNoErr(l->Combo->Handle)) l->Combo = NULL;
    if (l && l->Combo && (Msg == WM_LBUTTONDOWN || Msg == WM_LBUTTONDBLCLK)) {
        /* a click while dropped: outside the list closes it */
        RECT cr = ClientR(w);
        LONG x = (SHORT)LOWORD(lp), y = (SHORT)HIWORD(lp);
        CBOX *c = l->Combo->CtlData;
        if (c && c->Dropped && !PtInRect(&cr, x, y)) {
            /* not over the scroll bar either */
            RECT sb;
            W32ScrollBarRect(w, 1, &sb);
            POINT wp2 = { x + (w->Client.left - w->Rect.left), y + (w->Client.top - w->Rect.top) };
            if ((w->Style & WS_VSCROLL) && PtInRect(&sb, wp2.x, wp2.y)) {
                W32SetCapture(NULL);
                W32ScrollBarMouse(w, WM_LBUTTONDOWN, wp2);
                W32SetCapture(w);
                return 0;
            }
            W32SendMessage(l->Combo, WM_USER + 0x7E, 0, 0, TRUE);
            return 0;
        }
        l->Tracking = TRUE;
        int i = LbItemAt(w, l, y);
        if (i < l->Count) LbSelect(w, l, i, FALSE);
        return 0;
    }
    if (l && l->Combo && Msg == WM_LBUTTONUP) {
        CBOX *c = l->Combo->CtlData;
        if (l->Tracking) {
            l->Tracking = FALSE;
            RECT cr = ClientR(w);
            if (c && c->Dropped && PtInRect(&cr, (SHORT)LOWORD(lp), (SHORT)HIWORD(lp))) W32SendMessage(l->Combo, WM_USER + 0x7E, l->Sel, 0, TRUE);
            else if (c && !c->Dropped) W32SendMessage(l->Combo, WM_USER + 0x7F, l->Sel, 0, TRUE);
        }
        return 0;
    }
    if (l && l->Combo && Msg == WM_MOUSEACTIVATE) return 3;    /* MA_NOACTIVATE */
    return ListBoxI(w, Msg, wp, lp);
}

/* ------------------------------------------------------------ the classes */
LRESULT CALLBACK W32EditProc(HWND h, UINT Msg, WPARAM wp, LPARAM lp);
VOID W32RegisterDialogClass(VOID);
VOID W32WndInitialize(VOID);
VOID W32MsgInitialize(VOID);
VOID W32MenuInitialize(VOID);
VOID W32RegisterCommonControls(VOID);

static VOID Reg(LPCWSTR Name, WNDPROC Proc, UINT Style, HCURSOR Cur, int Bg)
{
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = Style | CS_GLOBALCLASS;
    wc.lpfnWndProc = Proc;
    wc.hCursor = Cur;
    wc.hbrBackground = Bg ? (HBRUSH)(ULONG_PTR)Bg : NULL;
    wc.lpszClassName = Name;
    W32RegisterClass(&wc, TRUE, TRUE);
}

VOID W32RegisterSystemClasses(VOID)
{
    W32WndInitialize();
    W32MsgInitialize();
    W32MenuInitialize();
    Reg(L"Button", ButtonProc, CS_DBLCLKS | CS_PARENTDC, NULL, 0);
    Reg(L"Static", StaticProc, CS_DBLCLKS | CS_PARENTDC, NULL, 0);
    Reg(L"Edit", W32EditProc, CS_DBLCLKS | CS_PARENTDC, NULL, 0);
    Reg(L"ListBox", ListBoxProc, CS_DBLCLKS | CS_PARENTDC, NULL, 0);
    Reg(L"ComboBox", ComboProc, CS_DBLCLKS | CS_PARENTDC | CS_VREDRAW | CS_HREDRAW, NULL, 0);
    Reg(L"ComboLBox", ComboLBoxProc, CS_DBLCLKS | CS_SAVEBITS, NULL, 0);
    Reg(L"ScrollBar", ScrollBarProc, CS_DBLCLKS | CS_PARENTDC | CS_VREDRAW | CS_HREDRAW, NULL, 0);
    W32RegisterDialogClass();
    W32RegisterCommonControls();
}
