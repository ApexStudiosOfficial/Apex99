/*
 * u32dlg.c - user32: dialog boxes (templates, the modal loop, the dialog manager's
 * keyboard handling, DefDlgProc) and message boxes (the ApexOS message box, run modally).
 *
 * A dialog's DWL_MSGRESULT, DWL_DLGPROC and DWL_USER live in its window extra bytes at
 * 0, 4 and 8, as in Windows, so programs can read and change them with Get/SetWindowLong.
 */
#include "w32.h"

#ifdef __x86_64__
#define DLGWINDOWEXTRA 48
#define DWLP_RESULT 0
#define DWLP_PROC 8
#define DWLP_USER 16
#else
#define DLGWINDOWEXTRA 30
#define DWLP_RESULT 0
#define DWLP_PROC 4
#define DWLP_USER 8
#endif

static LONG_PTR DlgGet(PW32_WND w, int off) { LONG_PTR v = 0; if (w && w->ExtraSize >= (ULONG)off + sizeof(PVOID)) memcpy(&v, w->Extra + off, sizeof(PVOID)); return v; }
static VOID DlgSet(PW32_WND w, int off, LONG_PTR v) { if (w && w->ExtraSize >= (ULONG)off + sizeof(PVOID)) memcpy(w->Extra + off, &v, sizeof(PVOID)); }

/* ------------------------------------------------------------ dialog base units */
static VOID BaseUnits(HFONT Font, LONG *cx, LONG *cy)
{
    HDC dc = gdi32_CreateCompatibleDC(NULL);
    HGDIOBJ old = Font ? gdi32_SelectObject(dc, Font) : NULL;
    SIZE sz = { 0, 0 };
    gdi32_GetTextExtentPoint32W(dc, L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz", 52, &sz);
    TEXTMETRICW tm;
    gdi32_GetTextMetricsW(dc, &tm);
    if (old) gdi32_SelectObject(dc, old);
    gdi32_DeleteDC(dc);
    *cx = (sz.cx / 26 + 1) / 2;
    *cy = tm.tmHeight;
    if (*cx < 4) *cx = 6;
    if (*cy < 8) *cy = 13;
}
LONG WINAPI user32_GetDialogBaseUnits(VOID)
{
    LONG cx, cy;
    BaseUnits(GdiDefaultGuiFont(), &cx, &cy);
    return MAKELONG(cx, cy);
}

/* ------------------------------------------------------------ templates */
typedef struct {
    DWORD Style, ExStyle, HelpId;
    WORD Count;
    short x, y, cx, cy;
    LPCWSTR Menu, Class, Title;
    WORD PointSize, Weight;
    BOOLEAN Italic, Ex;
    LPCWSTR Face;
    const UCHAR *Items;
} DLGHDR;

typedef struct {
    DWORD Style, ExStyle, HelpId, Id;
    short x, y, cx, cy;
    LPCWSTR Class, Title;
    WORD ExtraLen;
    const UCHAR *Extra;
} DLGITEM;

/* a string or an ordinal (0xFFFF, n) */
static const UCHAR *SzOrOrd(const UCHAR *p, LPCWSTR *Out)
{
    const WORD *w = (const WORD *)p;
    if (w[0] == 0xFFFF) { *Out = MAKEINTRESOURCEW(w[1]); return p + 4; }
    if (w[0] == 0) { *Out = NULL; return p + 2; }
    *Out = (LPCWSTR)p;
    return p + (wcslen((LPCWSTR)p) + 1) * 2;
}
static const UCHAR *Align4(const UCHAR *p) { return (const UCHAR *)(((ULONG_PTR)p + 3) & ~3u); }

static BOOLEAN ParseHeader(const UCHAR *p, DLGHDR *h)
{
    memset(h, 0, sizeof(*h));
    if (*(const WORD *)p == 1 && *(const WORD *)(p + 2) == 0xFFFF) {
        h->Ex = TRUE;
        h->HelpId = *(const DWORD *)(p + 4);
        h->ExStyle = *(const DWORD *)(p + 8);
        h->Style = *(const DWORD *)(p + 12);
        h->Count = *(const WORD *)(p + 16);
        h->x = *(const short *)(p + 18); h->y = *(const short *)(p + 20);
        h->cx = *(const short *)(p + 22); h->cy = *(const short *)(p + 24);
        p += 26;
    } else {
        h->Style = *(const DWORD *)p;
        h->ExStyle = *(const DWORD *)(p + 4);
        h->Count = *(const WORD *)(p + 8);
        h->x = *(const short *)(p + 10); h->y = *(const short *)(p + 12);
        h->cx = *(const short *)(p + 14); h->cy = *(const short *)(p + 16);
        p += 18;
    }
    p = SzOrOrd(p, &h->Menu);
    p = SzOrOrd(p, &h->Class);
    LPCWSTR t;
    p = SzOrOrd(p, &t);
    h->Title = (ULONG_PTR)t < 0x10000 ? L"" : t;
    if (h->Style & (DS_SETFONT | DS_SHELLFONT)) {
        h->PointSize = *(const WORD *)p;
        p += 2;
        if (h->Ex) { h->Weight = *(const WORD *)p; h->Italic = p[2] != 0; p += 4; }
        h->Face = (LPCWSTR)p;
        p += (wcslen(h->Face) + 1) * 2;
    }
    h->Items = Align4(p);
    return TRUE;
}

static const UCHAR *ParseItem(const UCHAR *p, BOOLEAN Ex, DLGITEM *it)
{
    memset(it, 0, sizeof(*it));
    p = Align4(p);
    if (Ex) {
        it->HelpId = *(const DWORD *)p;
        it->ExStyle = *(const DWORD *)(p + 4);
        it->Style = *(const DWORD *)(p + 8);
        it->x = *(const short *)(p + 12); it->y = *(const short *)(p + 14);
        it->cx = *(const short *)(p + 16); it->cy = *(const short *)(p + 18);
        it->Id = *(const DWORD *)(p + 20);
        p += 24;
    } else {
        it->Style = *(const DWORD *)p;
        it->ExStyle = *(const DWORD *)(p + 4);
        it->x = *(const short *)(p + 8); it->y = *(const short *)(p + 10);
        it->cx = *(const short *)(p + 12); it->cy = *(const short *)(p + 14);
        it->Id = *(const WORD *)(p + 16);
        p += 18;
    }
    p = SzOrOrd(p, &it->Class);
    /* the title may be an ordinal (a static control's icon): keep it as the raw words */
    if (*(const WORD *)p == 0xFFFF) { it->Title = (LPCWSTR)p; p += 4; }
    else p = SzOrOrd(p, &it->Title);
    it->ExtraLen = *(const WORD *)p;
    p += 2;
    it->Extra = it->ExtraLen ? p : NULL;
    p += it->ExtraLen;
    return p;
}

static LPCWSTR PredefClass(LPCWSTR c)
{
    if ((ULONG_PTR)c >= 0x10000) return c;
    switch ((ULONG_PTR)c) {
    case 0x80: return L"Button";
    case 0x81: return L"Edit";
    case 0x82: return L"Static";
    case 0x83: return L"ListBox";
    case 0x84: return L"ScrollBar";
    case 0x85: return L"ComboBox";
    }
    return L"Static";
}

static LONG MulDivI(LONG a, LONG b, LONG c) { return c ? (LONG)(((LONGLONG)a * b + c / 2) / c) : -1; }

/* ------------------------------------------------------------ creating a dialog */
static HWND CreateDlg(HINSTANCE Inst, const VOID *Template, HWND Owner, DLGPROC Proc, LPARAM Param, BOOLEAN Unicode)
{
    DLGHDR h;
    if (!Template || !ParseHeader(Template, &h)) return NULL;
    /* the font */
    HFONT font = NULL;
    if (h.Face) {
        LOGFONTW lf;
        memset(&lf, 0, sizeof(lf));
        lf.lfHeight = -(LONG)MulDivI(h.PointSize ? h.PointSize : 8, 96, 72);
        lf.lfWeight = h.Weight ? h.Weight : FW_NORMAL;
        lf.lfItalic = h.Italic;
        wcsncpy(lf.lfFaceName, h.Face, LF_FACESIZE - 1);
        HFONT WINAPI gdi32_CreateFontIndirectW(const LOGFONTW *);
        font = gdi32_CreateFontIndirectW(&lf);
    }
    LONG bx, by;
    BaseUnits(font ? font : GdiDefaultGuiFont(), &bx, &by);
#define DUX(v) ((LONG)(v) * bx / 4)
#define DUY(v) ((LONG)(v) * by / 8)
    DWORD style = h.Style & ~WS_VISIBLE;
    BOOLEAN child = (style & WS_CHILD) != 0;
    if (!child) style |= WS_CAPTION;
    RECT r = { 0, 0, DUX(h.cx), DUY(h.cy) };
    PW32_WND owner = Owner ? W32WndNoErr(Owner) : NULL;
    HMENU menu = NULL;
    if (h.Menu) { HMENU WINAPI user32_LoadMenuW(HINSTANCE, LPCWSTR); menu = user32_LoadMenuW(Inst, h.Menu); }
    user32_AdjustWindowRectEx(&r, style, menu != NULL, h.ExStyle);
    LONG w = r.right - r.left, hh = r.bottom - r.top, x, y;
    if (child) { x = DUX(h.x); y = DUY(h.y); }
    else {
        RECT work = { 0, 0, Apxw.Width, Apxw.Height - TASKBAR_H };
        PW32_WND ot = owner ? W32TopOf(owner) : NULL;
        if ((h.Style & DS_CENTER) || !ot) {
            RECT around = ot && W32IsVisible(ot) ? ot->Rect : work;
            x = (around.left + around.right - w) / 2;
            y = (around.top + around.bottom - hh) / 2;
        } else if (h.Style & DS_ABSALIGN) { x = DUX(h.x); y = DUY(h.y); }
        else {
            POINT o = W32ScreenOrigin(ot);
            x = o.x + DUX(h.x) + r.left;
            y = o.y + DUY(h.y) + r.top;
        }
        x = MAX(work.left, MIN(x, work.right - w));
        y = MAX(work.top, MIN(y, work.bottom - hh));
    }
    LPCWSTR cls = h.Class ? PredefClass(h.Class) : L"#32770";
    HWND dlg = W32CreateWindow(h.ExStyle, cls, h.Title, style, x, y, w, hh, Owner, child ? NULL : menu, Inst, NULL, Unicode);
    PW32_WND d = W32WndNoErr(dlg);
    if (!d) return NULL;
    if (child && menu) { BOOL WINAPI user32_DestroyMenu(HMENU); user32_DestroyMenu(menu); }
    d->Dialog = TRUE;
    d->DlgUnicode = Unicode;
    d->Font = font;
    if (d->ExtraSize >= DLGWINDOWEXTRA) DlgSet(d, DWLP_PROC, (LONG_PTR)Proc);
    else d->DlgProc = (PVOID)Proc;
    d->DlgProc = (PVOID)Proc;
    if (font) W32SendMessage(d, WM_SETFONT, (WPARAM)font, FALSE, TRUE);
    /* the controls */
    const UCHAR *p = h.Items;
    HWND first = NULL;
    for (WORD i = 0; i < h.Count; i++) {
        DLGITEM it;
        p = ParseItem(p, h.Ex, &it);
        LPCWSTR ccls = PredefClass(it.Class);
        DWORD cs = it.Style | WS_CHILD;
        HWND c = W32CreateWindow(it.ExStyle | WS_EX_NOPARENTNOTIFY, ccls, it.Title, cs, DUX(it.x), DUY(it.y), DUX(it.cx), DUY(it.cy),
                                 dlg, (HMENU)(UINT_PTR)it.Id, Inst, (PVOID)it.Extra, Unicode);
        if (!W32WndNoErr(dlg)) return NULL;
        if (!c) {
            W32LOG("W32: dialog control %u (%ws) not created\n", it.Id, (ULONG_PTR)ccls >= 0x10000 ? ccls : L"?");
            if (!(h.Style & 0x10 /* DS_NOFAILCREATE */)) continue;
            continue;
        }
        PW32_WND cw = W32WndNoErr(c);
        if (cw) W32SendMessage(cw, WM_SETFONT, (WPARAM)(font ? font : GdiDefaultGuiFont()), FALSE, TRUE);
        if (!first && (cs & WS_TABSTOP) && !(cs & WS_DISABLED)) first = c;
    }
    /* the default button */
    for (PW32_WND c = d->FirstChild; c; c = c->Next)
        if ((c->Style & 0xF) == 1 /* BS_DEFPUSHBUTTON */ && !_wcsicmp(c->Class->Name, L"Button")) { d->DlgDefId = (HWND)(ULONG_PTR)c->Id; break; }
    if (!first) for (PW32_WND c = d->FirstChild; c; c = c->Next) if (!(c->Style & WS_DISABLED) && (c->Style & WS_VISIBLE)) { first = c->Handle; break; }
    LRESULT focus = W32SendMessage(d, WM_INITDIALOG, (WPARAM)first, Param, Unicode);
    d = W32WndNoErr(dlg);
    if (!d) return NULL;
    if (focus && first && W32WndNoErr(first)) {
        PW32_WND f = W32WndNoErr(first);
        d->FocusChild = first;
        if (!_wcsicmp(f->Class->Name, L"Edit")) W32SendMessage(f, 0x00B1 /* EM_SETSEL */, 0, -1, TRUE);
    }
    if (h.Style & WS_VISIBLE) {
        W32ShowWindow(d, SW_SHOW);
        if (focus && d->FocusChild) { PW32_WND f = W32WndNoErr(d->FocusChild); if (f) W32SetFocus(f); }
    }
    return dlg;
#undef DUX
#undef DUY
}

HWND WINAPI user32_CreateDialogIndirectParamW(HINSTANCE Inst, const VOID *T, HWND Owner, DLGPROC Proc, LPARAM lp) { return CreateDlg(Inst, T, Owner, Proc, lp, TRUE); }
HWND WINAPI user32_CreateDialogIndirectParamA(HINSTANCE Inst, const VOID *T, HWND Owner, DLGPROC Proc, LPARAM lp) { return CreateDlg(Inst, T, Owner, Proc, lp, FALSE); }
static const VOID *FindTemplate(HINSTANCE Inst, LPCWSTR Name);
const VOID *W32DialogTemplate(HINSTANCE Inst, LPCWSTR Name) { return FindTemplate(Inst, Name); }
static const VOID *FindTemplate(HINSTANCE Inst, LPCWSTR Name)
{
    PW32_MODULE m = W32ModuleFromHandle(Inst);
    ULONG size;
    PVOID p = m ? W32ResourceFind(m, Name, MAKEINTRESOURCEW(5), 0, &size) : NULL;
    if (!p) { W32LOG("W32: dialog %p not found\n", Name); W32SetLastError(ERROR_RESOURCE_NAME_NOT_FOUND); }
    return p;
}
static LPCWSTR NameA(LPCSTR n, PWCHAR buf) { if ((ULONG_PTR)n < 0x10000) return (LPCWSTR)n; W32AtoW(buf, 128, n, -1); return buf; }
HWND WINAPI user32_CreateDialogParamW(HINSTANCE Inst, LPCWSTR Name, HWND Owner, DLGPROC Proc, LPARAM lp) { return CreateDlg(Inst, FindTemplate(Inst, Name), Owner, Proc, lp, TRUE); }
HWND WINAPI user32_CreateDialogParamA(HINSTANCE Inst, LPCSTR Name, HWND Owner, DLGPROC Proc, LPARAM lp) { WCHAR b[128]; return CreateDlg(Inst, FindTemplate(Inst, NameA(Name, b)), Owner, Proc, lp, FALSE); }

/* ------------------------------------------------------------ modal dialogs */
static INT_PTR RunModal(HWND dlg, HWND Owner)
{
    PW32_WND d = W32WndNoErr(dlg);
    if (!d) return -1;
    PW32_WND own = Owner ? W32TopOf(W32WndNoErr(Owner)) : NULL;
    BOOLEAN reenable = FALSE;
    if (own && !(own->Style & WS_DISABLED)) { user32_EnableWindow(own->Handle, FALSE); reenable = TRUE; }
    d->DlgModal = TRUE;
    if (!(d->Style & WS_VISIBLE)) {
        W32ShowWindow(d, SW_SHOW);
        if (d->FocusChild) { PW32_WND f = W32WndNoErr(d->FocusChild); if (f) W32SetFocus(f); }
    }
    MSG m;
    while ((d = W32WndNoErr(dlg)) && !d->DlgEnded) {
        if (!W32GetMessage(&m, NULL, 0, 0, PM_REMOVE, TRUE, d->DlgUnicode)) break;
        if (m.message == WM_QUIT) { W32PostThreadMessage(W32CurrentThread(), NULL, WM_QUIT, m.wParam, 0); W32CurrentThread()->QuitPosted = TRUE; W32CurrentThread()->QuitCode = (int)m.wParam; break; }
        if (!W32IsDialogMessage(d, &m)) {
            BOOL WINAPI user32_TranslateMessage(const MSG *);
            LRESULT WINAPI user32_DispatchMessageW(const MSG *);
            user32_TranslateMessage(&m);
            user32_DispatchMessageW(&m);
        }
    }
    INT_PTR r = d ? d->DlgResult : -1;
    if (reenable && own && W32WndNoErr(own->Handle)) user32_EnableWindow(own->Handle, TRUE);
    if (d) W32DestroyWindow(d);
    if (own && W32WndNoErr(own->Handle)) { W32Activate(own, TRUE); if (own->Top) { own->Top->WantFront = TRUE; ShWakeDesktop(); } }
    return r;
}

INT_PTR W32DialogBox(HINSTANCE Inst, const VOID *Template, HWND Parent, DLGPROC Proc, LPARAM Param, BOOLEAN Unicode, BOOLEAN Modal, HWND *Created)
{
    /* the dialog starts hidden; the modal loop shows it */
    DLGHDR h;
    if (!Template || !ParseHeader(Template, &h)) return -1;
    HWND dlg = CreateDlg(Inst, Template, Parent, Proc, Param, Unicode);
    if (Created) *Created = dlg;
    if (!dlg) return -1;
    if (!Modal) return 0;
    return RunModal(dlg, Parent);
}

INT_PTR WINAPI user32_DialogBoxIndirectParamW(HINSTANCE Inst, const VOID *T, HWND Owner, DLGPROC Proc, LPARAM lp) { return W32DialogBox(Inst, T, Owner, Proc, lp, TRUE, TRUE, NULL); }
INT_PTR WINAPI user32_DialogBoxIndirectParamA(HINSTANCE Inst, const VOID *T, HWND Owner, DLGPROC Proc, LPARAM lp) { return W32DialogBox(Inst, T, Owner, Proc, lp, FALSE, TRUE, NULL); }
INT_PTR WINAPI user32_DialogBoxParamW(HINSTANCE Inst, LPCWSTR Name, HWND Owner, DLGPROC Proc, LPARAM lp)
{
    const VOID *t = FindTemplate(Inst, Name);
    return t ? W32DialogBox(Inst, t, Owner, Proc, lp, TRUE, TRUE, NULL) : -1;
}
INT_PTR WINAPI user32_DialogBoxParamA(HINSTANCE Inst, LPCSTR Name, HWND Owner, DLGPROC Proc, LPARAM lp)
{
    WCHAR b[128];
    const VOID *t = FindTemplate(Inst, NameA(Name, b));
    return t ? W32DialogBox(Inst, t, Owner, Proc, lp, FALSE, TRUE, NULL) : -1;
}

BOOL WINAPI user32_EndDialog(HWND h, INT_PTR Result)
{
    PW32_WND d = W32Wnd(h);
    if (!d) return FALSE;
    d->DlgEnded = TRUE;
    d->DlgResult = Result;
    /* the owner comes back now, so it is active when the dialog goes */
    if (d->DlgModal) {
        PW32_WND own = d->Owner;
        if (own && (own->Style & WS_DISABLED)) user32_EnableWindow(own->Handle, TRUE);
        W32ShowWindow(d, SW_HIDE);
    }
    if (d->Thread) KeSetEvent(&d->Thread->QueueEvent, 0, FALSE);
    return TRUE;
}

/* ------------------------------------------------------------ the dialog manager */
PW32_WND W32DlgItem(PW32_WND Dlg, int Id)
{
    if (!Dlg) return NULL;
    for (PW32_WND c = Dlg->FirstChild; c; c = c->Next) if ((int)c->Id == Id && !c->Destroyed) return c;
    /* controls inside child dialogs (property pages) */
    for (PW32_WND c = Dlg->FirstChild; c; c = c->Next)
        if (c->ExStyle & WS_EX_CONTROLPARENT) { PW32_WND x = W32DlgItem(c, Id); if (x) return x; }
    return NULL;
}
HWND WINAPI user32_GetDlgItem(HWND h, int Id) { PW32_WND c = W32DlgItem(W32Wnd(h), Id); return c ? c->Handle : NULL; }
int WINAPI user32_GetDlgCtrlID(HWND h) { PW32_WND w = W32Wnd(h); return w && (w->Style & WS_CHILD) ? (int)w->Id : 0; }
LRESULT WINAPI user32_SendDlgItemMessageW(HWND h, int Id, UINT Msg, WPARAM wp, LPARAM lp) { PW32_WND c = W32DlgItem(W32Wnd(h), Id); return c ? W32SendMessage(c, Msg, wp, lp, TRUE) : 0; }
LRESULT WINAPI user32_SendDlgItemMessageA(HWND h, int Id, UINT Msg, WPARAM wp, LPARAM lp) { PW32_WND c = W32DlgItem(W32Wnd(h), Id); return c ? W32SendMessage(c, Msg, wp, lp, FALSE) : 0; }
BOOL WINAPI user32_SetDlgItemTextW(HWND h, int Id, LPCWSTR s) { PW32_WND c = W32DlgItem(W32Wnd(h), Id); return c ? (BOOL)W32SendMessage(c, WM_SETTEXT, 0, (LPARAM)s, TRUE) : FALSE; }
BOOL WINAPI user32_SetDlgItemTextA(HWND h, int Id, LPCSTR s) { PW32_WND c = W32DlgItem(W32Wnd(h), Id); return c ? (BOOL)W32SendMessage(c, WM_SETTEXT, 0, (LPARAM)s, FALSE) : FALSE; }
UINT WINAPI user32_GetDlgItemTextW(HWND h, int Id, LPWSTR s, int n)
{
    PW32_WND c = W32DlgItem(W32Wnd(h), Id);
    if (s && n > 0) s[0] = 0;
    return c && s && n > 0 ? (UINT)W32SendMessage(c, WM_GETTEXT, n, (LPARAM)s, TRUE) : 0;
}
UINT WINAPI user32_GetDlgItemTextA(HWND h, int Id, LPSTR s, int n)
{
    PW32_WND c = W32DlgItem(W32Wnd(h), Id);
    if (s && n > 0) s[0] = 0;
    return c && s && n > 0 ? (UINT)W32SendMessage(c, WM_GETTEXT, n, (LPARAM)s, FALSE) : 0;
}
BOOL WINAPI user32_SetDlgItemInt(HWND h, int Id, UINT v, BOOL Signed)
{
    WCHAR b[16];
    if (Signed) W32Swprintf(b, 16, L"%d", (int)v); else W32Swprintf(b, 16, L"%u", v);
    return user32_SetDlgItemTextW(h, Id, b);
}
UINT WINAPI user32_GetDlgItemInt(HWND h, int Id, BOOL *Ok, BOOL Signed)
{
    WCHAR b[32];
    if (Ok) *Ok = FALSE;
    if (!user32_GetDlgItemTextW(h, Id, b, 32)) return 0;
    PWCHAR p = b;
    while (*p == L' ') p++;
    BOOLEAN neg = FALSE;
    if (*p == L'-' && Signed) { neg = TRUE; p++; }
    else if (*p == L'+') p++;
    if (*p < L'0' || *p > L'9') return 0;
    ULONGLONG v = 0;
    while (*p >= L'0' && *p <= L'9') { v = v * 10 + (*p++ - L'0'); if (v > 0xFFFFFFFFULL) return 0; }
    while (*p == L' ') p++;
    if (*p) return 0;
    if (Signed && v > (neg ? 0x80000000ULL : 0x7FFFFFFFULL)) return 0;
    if (Ok) *Ok = TRUE;
    return neg ? (UINT)(-(LONG)v) : (UINT)v;
}
#define BM_GETCHECK 0x00F0
#define BM_SETCHECK 0x00F1
BOOL WINAPI user32_CheckDlgButton(HWND h, int Id, UINT Check) { return user32_SendDlgItemMessageW(h, Id, BM_SETCHECK, Check, 0) != (LRESULT)-1; }
UINT WINAPI user32_IsDlgButtonChecked(HWND h, int Id) { return (UINT)user32_SendDlgItemMessageW(h, Id, BM_GETCHECK, 0, 0); }
BOOL WINAPI user32_CheckRadioButton(HWND h, int First, int Last, int Check)
{
    for (int id = First; id <= Last; id++) user32_SendDlgItemMessageW(h, id, BM_SETCHECK, id == Check, 0);
    return TRUE;
}
BOOL WINAPI user32_MapDialogRect(HWND h, LPRECT r)
{
    PW32_WND d = W32Wnd(h);
    if (!d || !r) return FALSE;
    LONG bx, by;
    BaseUnits(d->Font ? d->Font : GdiDefaultGuiFont(), &bx, &by);
    r->left = r->left * bx / 4; r->right = r->right * bx / 4;
    r->top = r->top * by / 8; r->bottom = r->bottom * by / 8;
    return TRUE;
}

static LRESULT DlgCode(PW32_WND c, LPMSG m) { return c ? W32SendMessage(c, WM_GETDLGCODE, m ? m->wParam : 0, (LPARAM)m, TRUE) : 0; }
static BOOLEAN Tabbable(PW32_WND c) { return c && (c->Style & WS_TABSTOP) && (c->Style & WS_VISIBLE) && !(c->Style & WS_DISABLED); }

/* the next (or previous) control with a tab stop */
static PW32_WND NextTab(PW32_WND Dlg, PW32_WND From, BOOLEAN Prev)
{
    PW32_WND list[256];
    int n = 0, at = -1;
    for (PW32_WND c = Dlg->FirstChild; c && n < 256; c = c->Next) {
        if (c == From) at = n;
        list[n++] = c;
    }
    if (!n) return NULL;
    for (int k = 1; k <= n; k++) {
        int i = at < 0 ? (Prev ? n - k : k - 1) : ((at + (Prev ? -k : k)) % n + n) % n;
        if (Tabbable(list[i])) return list[i];
    }
    return NULL;
}
HWND WINAPI user32_GetNextDlgTabItem(HWND d, HWND c, BOOL Prev)
{
    PW32_WND dlg = W32Wnd(d), from = c ? W32WndNoErr(c) : NULL;
    if (!dlg) return NULL;
    PW32_WND r = NextTab(dlg, from, Prev != 0);
    return r ? r->Handle : NULL;
}
/* the next control in the same group (the arrow keys) */
static PW32_WND NextGroup(PW32_WND Dlg, PW32_WND From, BOOLEAN Prev)
{
    if (!From) return NULL;
    /* the group: from the WS_GROUP control at or before From to just before the next WS_GROUP */
    PW32_WND list[256];
    int n = 0, at = -1;
    for (PW32_WND c = Dlg->FirstChild; c && n < 256; c = c->Next) { if (c == From) at = n; list[n++] = c; }
    if (at < 0) return NULL;
    int start = at;
    while (start > 0 && !(list[start]->Style & WS_GROUP)) start--;
    int end = at + 1;
    while (end < n && !(list[end]->Style & WS_GROUP)) end++;
    int len = end - start;
    for (int k = 1; k < len; k++) {
        int i = start + (((at - start) + (Prev ? -k : k)) % len + len) % len;
        PW32_WND c = list[i];
        if ((c->Style & WS_VISIBLE) && !(c->Style & WS_DISABLED)) return c;
    }
    return From;
}
HWND WINAPI user32_GetNextDlgGroupItem(HWND d, HWND c, BOOL Prev)
{
    PW32_WND dlg = W32Wnd(d), from = c ? W32WndNoErr(c) : NULL;
    if (!dlg) return NULL;
    PW32_WND r = NextGroup(dlg, from, Prev != 0);
    return r ? r->Handle : NULL;
}

static VOID FocusCtl(PW32_WND Dlg, PW32_WND c)
{
    if (!c) return;
    W32SetFocus(c);
    Dlg->FocusChild = c->Handle;
    LRESULT code = DlgCode(c, NULL);
    if (code & DLGC_HASSETSEL) W32SendMessage(c, 0x00B1 /* EM_SETSEL */, 0, -1, TRUE);
    /* the default button follows push buttons */
    if (code & (DLGC_DEFPUSHBUTTON | DLGC_UNDEFPUSHBUTTON)) {}
}

static WCHAR MnemonicOf(PW32_WND c)
{
    LPCWSTR t = c->Text;
    for (ULONG i = 0; t && i < c->TextLen; i++)
        if (t[i] == L'&' && i + 1 < c->TextLen) { if (t[i + 1] == L'&') { i++; continue; } return W32Upper(t[i + 1]); }
    return 0;
}

/* a key that picks a control by its underlined letter */
static BOOLEAN Mnemonic(PW32_WND Dlg, WCHAR Ch)
{
    Ch = W32Upper(Ch);
    for (PW32_WND c = Dlg->FirstChild; c; c = c->Next) {
        if (!(c->Style & WS_VISIBLE) || (c->Style & WS_DISABLED)) continue;
        if (MnemonicOf(c) != Ch) continue;
        LRESULT code = DlgCode(c, NULL);
        if (code & DLGC_STATIC) {
            /* a label: the next control gets the focus */
            PW32_WND n = c->Next;
            while (n && (!(n->Style & WS_VISIBLE) || (n->Style & WS_DISABLED) || (DlgCode(n, NULL) & DLGC_STATIC))) n = n->Next;
            if (n) FocusCtl(Dlg, n);
            return TRUE;
        }
        if (code & DLGC_BUTTON || code & (DLGC_DEFPUSHBUTTON | DLGC_UNDEFPUSHBUTTON | DLGC_RADIOBUTTON)) {
            FocusCtl(Dlg, c);
            W32SendMessage(c, 0x00F5 /* BM_CLICK */, 0, 0, TRUE);
            return TRUE;
        }
        FocusCtl(Dlg, c);
        return TRUE;
    }
    return FALSE;
}

static VOID DefaultButton(PW32_WND Dlg, UINT Id)
{
    PW32_WND b = W32DlgItem(Dlg, Id);
    if (b && (b->Style & WS_DISABLED)) return;
    W32SendMessage(Dlg, WM_COMMAND, MAKEWPARAM(Id, 0 /* BN_CLICKED */), (LPARAM)(b ? b->Handle : NULL), TRUE);
}

BOOL W32IsDialogMessage(PW32_WND Dlg, LPMSG m)
{
    if (!Dlg || !m) return FALSE;
    /* only the dialog's own messages */
    PW32_WND t = W32WndNoErr(m->hwnd);
    BOOLEAN mine = FALSE;
    for (PW32_WND p = t; p; p = (p->Style & WS_CHILD) ? p->Parent : NULL) if (p == Dlg) { mine = TRUE; break; }
    if (!mine) return FALSE;
    BOOL WINAPI user32_TranslateMessage(const MSG *);
    LRESULT WINAPI user32_DispatchMessageW(const MSG *);
    LRESULT code = DlgCode(t, m);
    if (m->message == WM_KEYDOWN) {
        switch (m->wParam) {
        case VK_TAB:
            if (code & (DLGC_WANTTAB | DLGC_WANTALLKEYS)) break;
            FocusCtl(Dlg, NextTab(Dlg, t != Dlg ? t : NULL, (W32KeyState[VK_SHIFT] & 0x80) != 0));
            return TRUE;
        case VK_LEFT: case VK_RIGHT: case VK_UP: case VK_DOWN:
            if (code & (DLGC_WANTARROWS | DLGC_WANTALLKEYS)) break;
            if (t != Dlg) {
                PW32_WND n = NextGroup(Dlg, t, m->wParam == VK_LEFT || m->wParam == VK_UP);
                if (n && n != t) {
                    FocusCtl(Dlg, n);
                    if (DlgCode(n, NULL) & DLGC_RADIOBUTTON) W32SendMessage(n, 0x00F5 /* BM_CLICK */, 0, 0, TRUE);
                }
                return TRUE;
            }
            break;
        case VK_RETURN: {
            if (code & (DLGC_WANTALLKEYS | DLGC_WANTMESSAGE)) break;
            /* a focused push button is pressed; otherwise the default one */
            if (code & DLGC_DEFPUSHBUTTON || code & DLGC_UNDEFPUSHBUTTON) { DefaultButton(Dlg, (UINT)t->Id); return TRUE; }
            LRESULT def = W32SendMessage(Dlg, DM_GETDEFID, 0, 0, TRUE);
            DefaultButton(Dlg, HIWORD(def) == 0x534B ? LOWORD(def) : IDOK);
            return TRUE;
        }
        case VK_ESCAPE:
            if (code & DLGC_WANTALLKEYS) break;
            {
                PW32_WND b = W32DlgItem(Dlg, IDCANCEL);
                W32SendMessage(Dlg, WM_COMMAND, MAKEWPARAM(IDCANCEL, 0), (LPARAM)(b ? b->Handle : NULL), TRUE);
            }
            return TRUE;
        }
    }
    if (m->message == WM_CHAR) {
        if (!(code & (DLGC_WANTCHARS | DLGC_WANTALLKEYS | DLGC_WANTMESSAGE)) && m->wParam > L' ' && Mnemonic(Dlg, (WCHAR)m->wParam)) return TRUE;
        if (m->wParam == L'\t' || m->wParam == L'\r' || m->wParam == 0x1B) {
            if (!(code & (DLGC_WANTALLKEYS | DLGC_WANTMESSAGE | DLGC_WANTCHARS | DLGC_WANTTAB))) return TRUE;
        }
    }
    if (m->message == WM_SYSCHAR && m->wParam > L' ') {
        if (Mnemonic(Dlg, (WCHAR)m->wParam)) return TRUE;
    }
    user32_TranslateMessage(m);
    user32_DispatchMessageW(m);
    return TRUE;
}
BOOL WINAPI user32_IsDialogMessageW(HWND h, LPMSG m) { return W32IsDialogMessage(W32WndNoErr(h), m); }
BOOL WINAPI user32_IsDialogMessageA(HWND h, LPMSG m) { return W32IsDialogMessage(W32WndNoErr(h), m); }
BOOL WINAPI user32_IsDialogMessage(HWND h, LPMSG m) { return W32IsDialogMessage(W32WndNoErr(h), m); }

/* ------------------------------------------------------------ DefDlgProc */
static BOOLEAN ResultIsReturn(UINT Msg)
{
    switch (Msg) {
    case WM_CTLCOLORMSGBOX: case WM_CTLCOLOREDIT: case WM_CTLCOLORLISTBOX: case WM_CTLCOLORBTN: case WM_CTLCOLORDLG:
    case WM_CTLCOLORSCROLLBAR: case WM_CTLCOLORSTATIC: case WM_COMPAREITEM: case WM_VKEYTOITEM: case WM_CHARTOITEM:
    case WM_QUERYDRAGICON: case WM_INITDIALOG:
        return TRUE;
    }
    return FALSE;
}

LRESULT W32DefDlgProc(PW32_WND w, UINT Msg, WPARAM wp, LPARAM lp, BOOLEAN Unicode)
{
    if (!w) return 0;
    HWND h = w->Handle;
    DLGPROC proc = (DLGPROC)(w->ExtraSize >= DLGWINDOWEXTRA ? DlgGet(w, DWLP_PROC) : (LONG_PTR)w->DlgProc);
    if (!proc) proc = (DLGPROC)w->DlgProc;
    if (proc) {
        if (w->ExtraSize >= DLGWINDOWEXTRA) DlgSet(w, DWLP_RESULT, 0);
        BOOLEAN pu = (ULONG_PTR)proc >= MM_USER_LIMIT ? TRUE : w->DlgUnicode;
        INT_PTR r = (INT_PTR)W32CallProc((WNDPROC)proc, pu, h, Msg, wp, lp, Unicode);
        w = W32WndNoErr(h);
        if (!w) return 0;
        if (r) {
            if (ResultIsReturn(Msg)) return r;
            return w->ExtraSize >= DLGWINDOWEXTRA ? DlgGet(w, DWLP_RESULT) : TRUE;
        }
    }
    switch (Msg) {
    case WM_ERASEBKGND: {
        HBRUSH WINAPI user32_GetSysColorBrush(int);
        HBRUSH b = (HBRUSH)W32SendMessage(w, WM_CTLCOLORDLG, wp, (LPARAM)h, TRUE);
        if (!b) b = user32_GetSysColorBrush(COLOR_BTNFACE);
        RECT r = { 0, 0, w->Client.right - w->Client.left, w->Client.bottom - w->Client.top };
        user32_FillRect((HDC)wp, &r, b);
        return 1;
    }
    case WM_CLOSE: {
        PW32_WND b = W32DlgItem(w, IDCANCEL);
        if (b && (b->Style & WS_DISABLED)) return 0;
        W32PostMessage(w, h, WM_COMMAND, MAKEWPARAM(IDCANCEL, 0), (LPARAM)(b ? b->Handle : NULL));
        return 0;
    }
    case WM_ACTIVATE:
        if (LOWORD(wp) != WA_INACTIVE) {
            PW32_WND f = w->FocusChild ? W32WndNoErr(w->FocusChild) : NULL;
            if (!f || f->Parent != w) f = NextTab(w, NULL, FALSE);
            if (f) FocusCtl(w, f); else W32SetFocus(w);
        } else {
            PW32_WND f = W32GetFocus();
            if (f && f != w && W32TopOf(f) == w) w->FocusChild = f->Handle;
        }
        return 0;
    case WM_SETFOCUS: {
        PW32_WND f = w->FocusChild ? W32WndNoErr(w->FocusChild) : NULL;
        if (!f) f = NextTab(w, NULL, FALSE);
        if (f) FocusCtl(w, f);
        return 0;
    }
    case DM_GETDEFID: return w->DlgDefId ? MAKELONG((WORD)(ULONG_PTR)w->DlgDefId, 0x534B /* DC_HASDEFID */) : 0;
    case DM_SETDEFID: {
        /* the old default button loses its look, the new one gets it */
        PW32_WND old = w->DlgDefId ? W32DlgItem(w, (int)(ULONG_PTR)w->DlgDefId) : NULL;
        if (old) W32SendMessage(old, 0x00F4 /* BM_SETSTYLE */, 0 /* BS_PUSHBUTTON */, TRUE, TRUE);
        w->DlgDefId = (HWND)(ULONG_PTR)wp;
        PW32_WND n = W32DlgItem(w, (int)wp);
        if (n) W32SendMessage(n, 0x00F4, 1 /* BS_DEFPUSHBUTTON */, TRUE, TRUE);
        return TRUE;
    }
    case WM_NEXTDLGCTL: {
        PW32_WND f;
        if (LOWORD(lp)) f = W32WndNoErr((HWND)wp);
        else f = NextTab(w, W32GetFocus(), wp != 0);
        if (f) FocusCtl(w, f);
        return 0;
    }
    case WM_GETFONT: return (LRESULT)w->Font;
    case WM_SETFONT: w->Font = (HFONT)wp; return 0;
    case WM_SHOWWINDOW: return 0;
    case WM_INITDIALOG: return 0;
    case WM_NCDESTROY:
        if (w->Font && w->Font != GdiDefaultGuiFont()) { gdi32_DeleteObject(w->Font); w->Font = NULL; }
        return 0;
    case WM_CTLCOLORMSGBOX: case WM_CTLCOLOREDIT: case WM_CTLCOLORLISTBOX: case WM_CTLCOLORBTN: case WM_CTLCOLORDLG:
    case WM_CTLCOLORSCROLLBAR: case WM_CTLCOLORSTATIC:
        return W32DefWindowProc(w, Msg, wp, lp, Unicode);
    }
    return W32DefWindowProc(w, Msg, wp, lp, Unicode);
}
LRESULT WINAPI user32_DefDlgProcW(HWND h, UINT Msg, WPARAM wp, LPARAM lp) { return W32DefDlgProc(W32WndNoErr(h), Msg, wp, lp, TRUE); }
LRESULT WINAPI user32_DefDlgProcA(HWND h, UINT Msg, WPARAM wp, LPARAM lp) { return W32DefDlgProc(W32WndNoErr(h), Msg, wp, lp, FALSE); }

/* the dialog class */
static LRESULT CALLBACK DialogClassProc(HWND h, UINT Msg, WPARAM wp, LPARAM lp) { return W32DefDlgProc(W32WndNoErr(h), Msg, wp, lp, TRUE); }
VOID W32RegisterDialogClass(VOID)
{
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS | CS_SAVEBITS;
    wc.lpfnWndProc = DialogClassProc;
    wc.cbWndExtra = DLGWINDOWEXTRA;
    wc.hbrBackground = (HBRUSH)(ULONG_PTR)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"#32770";
    W32RegisterClass(&wc, TRUE, TRUE);
}

/* ------------------------------------------------------------ message boxes */
typedef struct {
    W32_TOPWIN *Owner;
    CHAR Title[256];
    CHAR Text[2048];
    SH_MB_ICON Icon;
    PCSTR Buttons[3];
    int Ids[3];
    int Count, Default, Cancel;
    volatile int Chosen;
    volatile BOOLEAN Done;
    PW32_THREAD Thread;
} MSGBOXRQ;

static VOID MsgBoxDone(PVOID Ctx, int Button)
{
    MSGBOXRQ *r = Ctx;
    r->Chosen = Button;
    r->Done = TRUE;
    W32PostThreadMessage(r->Thread, NULL, WM_W32_WAKE, 0, 0);
}
static VOID MsgBoxShow(PVOID Ctx)
{
    MSGBOXRQ *r = Ctx;
    ShMessageBox(r->Owner ? &r->Owner->Win : NULL, r->Title, r->Text, r->Icon, r->Buttons, r->Count, r->Default, r->Cancel, MsgBoxDone, r);
}

int W32MessageBox(HWND Owner, LPCWSTR Text, LPCWSTR Caption, UINT Type)
{
    MSGBOXRQ *r = ExAllocatePoolZero(NonPagedPool, sizeof(MSGBOXRQ), 'bM23');
    if (!r) return 0;
    W32Utf8FromW(r->Title, sizeof(r->Title), Caption ? Caption : L"Error");
    W32Utf8FromW(r->Text, sizeof(r->Text), Text ? Text : L"");
    switch (Type & MB_ICONMASK) {
    case MB_ICONHAND: r->Icon = MB_ICON_ERROR; break;
    case MB_ICONQUESTION: r->Icon = MB_ICON_QUESTION; break;
    case MB_ICONEXCLAMATION: r->Icon = MB_ICON_WARNING; break;
    case MB_ICONASTERISK: r->Icon = MB_ICON_INFO; break;
    default: r->Icon = MB_ICON_NONE;
    }
    static const struct { PCSTR B[3]; int Id[3]; int N, Cancel; } kinds[] = {
        { { "OK" }, { IDOK }, 1, 0 },
        { { "OK", "Cancel" }, { IDOK, IDCANCEL }, 2, 1 },
        { { "Abort", "Retry", "Ignore" }, { IDABORT, IDRETRY, IDIGNORE }, 3, -1 },
        { { "Yes", "No", "Cancel" }, { IDYES, IDNO, IDCANCEL }, 3, 2 },
        { { "Yes", "No" }, { IDYES, IDNO }, 2, -1 },
        { { "Retry", "Cancel" }, { IDRETRY, IDCANCEL }, 2, 1 },
        { { "Cancel", "Try Again", "Continue" }, { IDCANCEL, 10, 11 }, 3, 0 },
    };
    UINT k = Type & MB_TYPEMASK;
    if (k >= ARRAYSIZE(kinds)) k = 0;
    r->Count = kinds[k].N;
    for (int i = 0; i < r->Count; i++) { r->Buttons[i] = kinds[k].B[i]; r->Ids[i] = kinds[k].Id[i]; }
    r->Cancel = kinds[k].Cancel;
    r->Default = (Type & MB_DEFMASK) == MB_DEFBUTTON2 ? 1 : (Type & MB_DEFMASK) == MB_DEFBUTTON3 ? 2 : 0;
    if (r->Default >= r->Count) r->Default = 0;
    r->Chosen = -1;
    r->Thread = W32CurrentThread();
    PW32_WND own = Owner ? W32WndNoErr(Owner) : NULL;
    if (!own && !Owner) own = W32GetActive();
    PW32_WND top = own ? W32TopOf(own) : NULL;
    r->Owner = top && top->Top && top->Top->Win.Open ? top->Top : NULL;
    W32LOG("W32: MessageBox \"%s\": %s\n", r->Title, r->Text);
    BOOLEAN reenable = FALSE;
    if (top && !(top->Style & WS_DISABLED) && r->Owner) { user32_EnableWindow(top->Handle, FALSE); reenable = TRUE; }
    W32OnDesktop(MsgBoxShow, r);
    /* a modal loop: the program's windows go on painting meanwhile */
    MSG m;
    while (!r->Done) {
        if (!r->Thread) { KeSleepMs(20); continue; }
        if (!W32GetMessage(&m, NULL, 0, 0, PM_REMOVE, TRUE, TRUE)) break;
        if (m.message == WM_QUIT) { r->Thread->QuitPosted = TRUE; r->Thread->QuitCode = (int)m.wParam; }
        if (m.message == WM_QUIT) break;
        BOOL WINAPI user32_TranslateMessage(const MSG *);
        LRESULT WINAPI user32_DispatchMessageW(const MSG *);
        /* input to the disabled owner is already dropped; paint, timers and the like go through */
        user32_TranslateMessage(&m);
        user32_DispatchMessageW(&m);
    }
    if (reenable && W32WndNoErr(top->Handle)) user32_EnableWindow(top->Handle, TRUE);
    int chosen = r->Chosen;
    int id;
    if (chosen >= 0 && chosen < r->Count) id = r->Ids[chosen];
    else id = r->Cancel >= 0 ? r->Ids[r->Cancel] : (r->Count == 1 ? IDOK : r->Ids[0]);
    /* the box may still be up if the loop ended for WM_QUIT: it answers into nothing then */
    if (r->Done) ExFreePool(r);
    if (top && W32WndNoErr(top->Handle)) W32Activate(top, TRUE);
    return id;
}

int WINAPI user32_MessageBoxW(HWND h, LPCWSTR Text, LPCWSTR Cap, UINT Type) { return W32MessageBox(h, Text, Cap, Type); }
int WINAPI user32_MessageBoxA(HWND h, LPCSTR Text, LPCSTR Cap, UINT Type)
{
    PWCHAR t = W32DupAtoW(Text), c = W32DupAtoW(Cap);
    int r = W32MessageBox(h, t, c, Type);
    if (t) W32Free(t);
    if (c) W32Free(c);
    return r;
}
int WINAPI user32_MessageBoxExW(HWND h, LPCWSTR t, LPCWSTR c, UINT f, WORD l) { UNREFERENCED_PARAMETER(l); return user32_MessageBoxW(h, t, c, f); }
int WINAPI user32_MessageBoxExA(HWND h, LPCSTR t, LPCSTR c, UINT f, WORD l) { UNREFERENCED_PARAMETER(l); return user32_MessageBoxA(h, t, c, f); }
typedef struct { UINT cbSize; HWND hwndOwner; HINSTANCE hInstance; LPCWSTR lpszText, lpszCaption; DWORD dwStyle; LPCWSTR lpszIcon; DWORD_PTR dwContextHelpId; PVOID lpfnMsgBoxCallback; DWORD dwLanguageId; } MSGBOXPARAMSW;
int WINAPI user32_MessageBoxIndirectW(const MSGBOXPARAMSW *p)
{
    if (!p) return 0;
    LPCWSTR text = p->lpszText, cap = p->lpszCaption;
    WCHAR tb[1024], cb[256];
    if ((ULONG_PTR)text < 0x10000 && text) { W32LoadString(p->hInstance, (UINT)(ULONG_PTR)text, tb, 1024, NULL); text = tb; }
    if ((ULONG_PTR)cap < 0x10000 && cap) { W32LoadString(p->hInstance, (UINT)(ULONG_PTR)cap, cb, 256, NULL); cap = cb; }
    return W32MessageBox(p->hwndOwner, text, cap, p->dwStyle);
}
int WINAPI user32_MessageBoxIndirectA(const MSGBOXPARAMSW *p)
{
    if (!p) return 0;
    MSGBOXPARAMSW w = *p;
    PWCHAR t = (ULONG_PTR)p->lpszText >= 0x10000 ? W32DupAtoW((LPCSTR)p->lpszText) : NULL;
    PWCHAR c = (ULONG_PTR)p->lpszCaption >= 0x10000 ? W32DupAtoW((LPCSTR)p->lpszCaption) : NULL;
    if (t) w.lpszText = t;
    if (c) w.lpszCaption = c;
    int r = user32_MessageBoxIndirectW(&w);
    if (t) W32Free(t);
    if (c) W32Free(c);
    return r;
}
int WINAPI user32_MessageBoxTimeoutW(HWND h, LPCWSTR t, LPCWSTR c, UINT f, WORD l, DWORD ms) { UNREFERENCED_PARAMETER(l); UNREFERENCED_PARAMETER(ms); return user32_MessageBoxW(h, t, c, f); }
int WINAPI user32_MessageBoxTimeoutA(HWND h, LPCSTR t, LPCSTR c, UINT f, WORD l, DWORD ms) { UNREFERENCED_PARAMETER(l); UNREFERENCED_PARAMETER(ms); return user32_MessageBoxA(h, t, c, f); }
