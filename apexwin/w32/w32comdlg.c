/*
 * w32comdlg.c - comdlg32 for Windows programs: Open and Save As are ApexOS's own file
 * dialog; Color and Font ask in a small box; Print is ApexOS's Print dialog (Milestone 38);
 * Find and Replace say they can't.
 *
 * The shell's dialogs answer through callbacks on the desktop thread; the program's
 * thread waits in a modal loop (its windows keep painting, input to the owner is off).
 */
#include "w32.h"

#define OFN_READONLY            0x00000001
#define OFN_OVERWRITEPROMPT     0x00000002
#define OFN_ALLOWMULTISELECT    0x00000200
#define OFN_FILEMUSTEXIST       0x00001000
#define OFN_EXPLORER            0x00080000
#define CDERR_GENERALCODES      0x0000
#define FNERR_BUFFERTOOSMALL    0x3003
#define PDERR_NODEFAULTPRN      0x1008

typedef struct {
    DWORD lStructSize; HWND hwndOwner; HINSTANCE hInstance;
    LPCWSTR lpstrFilter; LPWSTR lpstrCustomFilter; DWORD nMaxCustFilter, nFilterIndex;
    LPWSTR lpstrFile; DWORD nMaxFile; LPWSTR lpstrFileTitle; DWORD nMaxFileTitle;
    LPCWSTR lpstrInitialDir, lpstrTitle; DWORD Flags; WORD nFileOffset, nFileExtension;
    LPCWSTR lpstrDefExt; LPARAM lCustData; PVOID lpfnHook; LPCWSTR lpTemplateName;
} OPENFILENAMEW;
typedef struct {
    DWORD lStructSize; HWND hwndOwner; HINSTANCE hInstance;
    LPCSTR lpstrFilter; LPSTR lpstrCustomFilter; DWORD nMaxCustFilter, nFilterIndex;
    LPSTR lpstrFile; DWORD nMaxFile; LPSTR lpstrFileTitle; DWORD nMaxFileTitle;
    LPCSTR lpstrInitialDir, lpstrTitle; DWORD Flags; WORD nFileOffset, nFileExtension;
    LPCSTR lpstrDefExt; LPARAM lCustData; PVOID lpfnHook; LPCSTR lpTemplateName;
} OPENFILENAMEA;
typedef struct { DWORD lStructSize; HWND hwndOwner; HWND hInstance; COLORREF rgbResult; COLORREF *lpCustColors; DWORD Flags; LPARAM lCustData; PVOID lpfnHook; LPCWSTR lpTemplateName; } CHOOSECOLORW;
typedef struct { DWORD lStructSize; HWND hwndOwner; HDC hDC; PVOID lpLogFont; INT iPointSize; DWORD Flags; COLORREF rgbColors; LPARAM lCustData; PVOID lpfnHook; LPCWSTR lpTemplateName; HINSTANCE hInstance; LPWSTR lpszStyle; WORD nFontType, ___MISSING_ALIGNMENT__; INT nSizeMin, nSizeMax; } CHOOSEFONTW;

static DWORD LastError;
DWORD WINAPI comdlg32_CommDlgExtendedError(VOID) { return LastError; }

/* ------------------------------------------------------------ waiting for the shell's answer */
typedef struct {
    volatile BOOLEAN Done;
    WCHAR Path[MAX_PATH];
    BOOLEAN Ok;
    CHAR Text[128];
    PW32_THREAD Thread;
    /* the request */
    BOOLEAN Save;
    CHAR Title[96];
    WCHAR Folder[MAX_PATH], Name[MAX_PATH], DefExt[16];
    CHAR Hint[96], Prompt[128], Initial[64];
    W32_TOPWIN *Owner;
} DLGRQ;

static VOID Wake(DLGRQ *r) { r->Done = TRUE; if (r->Thread) W32PostThreadMessage(r->Thread, NULL, WM_W32_WAKE, 0, 0); }
static VOID FileDone(PVOID Ctx, PCWSTR Path)
{
    DLGRQ *r = Ctx;
    if (Path) { wcsncpy(r->Path, Path, MAX_PATH - 1); r->Ok = TRUE; }
    Wake(r);
}
static VOID InputDone(PVOID Ctx, PCSTR Text, BOOLEAN Checked)
{
    UNREFERENCED_PARAMETER(Checked);
    DLGRQ *r = Ctx;
    if (Text) { strncpy(r->Text, Text, sizeof(r->Text) - 1); r->Ok = TRUE; }
    Wake(r);
}
static VOID ShowFile(PVOID Ctx)
{
    DLGRQ *r = Ctx;
    ShFileDialogEx(r->Owner ? &r->Owner->Win : NULL, r->Save, r->Title, r->Folder, r->Name, r->DefExt, r->Hint, FileDone, r);
}
static VOID ShowInput(PVOID Ctx)
{
    DLGRQ *r = Ctx;
    ShInputBox(r->Owner ? &r->Owner->Win : NULL, r->Title, r->Prompt, r->Initial, "OK", NULL, FALSE, InputDone, r);
}

/* runs the dialog and waits; FALSE when cancelled */
static BOOLEAN RunModal(DLGRQ *r, HWND Owner, W32_DESKTOP_FN Show)
{
    r->Thread = W32CurrentThread();
    PW32_WND own = Owner ? W32WndNoErr(Owner) : W32GetActive();
    PW32_WND top = own ? W32TopOf(own) : NULL;
    r->Owner = top && top->Top && top->Top->Win.Open ? top->Top : NULL;
    BOOLEAN reenable = FALSE;
    if (top && !(top->Style & WS_DISABLED) && r->Owner) { user32_EnableWindow(top->Handle, FALSE); reenable = TRUE; }
    W32OnDesktop(Show, r);
    MSG m;
    while (!r->Done) {
        if (!r->Thread) { KeSleepMs(20); continue; }
        if (!W32GetMessage(&m, NULL, 0, 0, PM_REMOVE, TRUE, TRUE)) break;
        if (m.message == WM_QUIT) { r->Thread->QuitPosted = TRUE; r->Thread->QuitCode = (int)m.wParam; break; }
        BOOL WINAPI user32_TranslateMessage(const MSG *);
        LRESULT WINAPI user32_DispatchMessageW(const MSG *);
        user32_TranslateMessage(&m);
        user32_DispatchMessageW(&m);
    }
    if (reenable && W32WndNoErr(top->Handle)) user32_EnableWindow(top->Handle, TRUE);
    if (top && W32WndNoErr(top->Handle)) W32Activate(top, TRUE);
    return r->Done && r->Ok;
}

/* ------------------------------------------------------------ Open and Save As */
static BOOL FileDialog(OPENFILENAMEW *o, BOOLEAN Save)
{
    LastError = 0;
    if (!o || !o->lpstrFile || !o->nMaxFile) { LastError = CDERR_GENERALCODES + 2; return FALSE; }
    DLGRQ *r = ExAllocatePoolZero(NonPagedPool, sizeof(DLGRQ), 'dC23');
    if (!r) return FALSE;
    r->Save = Save;
    if (o->lpstrTitle) W32Utf8FromW(r->Title, sizeof(r->Title), o->lpstrTitle);
    else strcpy(r->Title, Save ? "Save As" : "Open");
    /* the start: a path in lpstrFile, or the initial folder */
    PCWSTR file = o->lpstrFile;
    PCWSTR slash = wcsrchr(file, L'\\');
    if (slash && file[0]) {
        ULONG n = (ULONG)MIN((ULONG)(slash - file), MAX_PATH - 1u);
        memcpy(r->Folder, file, n * 2);
        r->Folder[n] = 0;
        if (n == 2) wcscat(r->Folder, L"\\");
        wcsncpy(r->Name, slash + 1, MAX_PATH - 1);
    } else {
        if (o->lpstrInitialDir) W32FullPath(W32CurrentProcess(), o->lpstrInitialDir, r->Folder, MAX_PATH);
        else wcsncpy(r->Folder, W32CurrentProcess()->CurDir, MAX_PATH - 1);
        wcsncpy(r->Name, file, MAX_PATH - 1);
    }
    /* the chosen filter: its description is the hint, its first pattern the extension */
    if (o->lpstrFilter) {
        PCWSTR f = o->lpstrFilter;
        DWORD idx = o->nFilterIndex ? o->nFilterIndex : 1;
        for (DWORD i = 1; i < idx && *f; i++) { f += wcslen(f) + 1; if (*f) f += wcslen(f) + 1; }
        if (!*f) f = o->lpstrFilter;
        W32Utf8FromW(r->Hint, sizeof(r->Hint), f);
        PCWSTR pat = f + wcslen(f) + 1;
        PCWSTR dot = wcschr(pat, L'.');
        if (dot && dot[1] && dot[1] != L'*') {
            ULONG k = 0;
            for (PCWSTR p = dot + 1; *p && *p != L';' && k < 15; p++) r->DefExt[k++] = *p;
            r->DefExt[k] = 0;
        }
    }
    if (o->lpstrDefExt && !r->DefExt[0]) wcsncpy(r->DefExt, o->lpstrDefExt, 15);
    BOOLEAN ok = RunModal(r, o->hwndOwner, ShowFile);
    if (ok) {
        ULONG n = (ULONG)wcslen(r->Path);
        if (n + 2 > o->nMaxFile) {
            LastError = FNERR_BUFFERTOOSMALL;
            if (o->nMaxFile >= 2) *(PWORD)o->lpstrFile = (WORD)(n + 1);
            ok = FALSE;
        } else {
            memcpy(o->lpstrFile, r->Path, (n + 1) * 2);
            if (o->Flags & OFN_ALLOWMULTISELECT) o->lpstrFile[n + 1] = 0;     /* the list ends */
            PCWSTR leaf = wcsrchr(o->lpstrFile, L'\\');
            o->nFileOffset = (WORD)(leaf ? leaf - o->lpstrFile + 1 : 0);
            PCWSTR dot = wcsrchr(o->lpstrFile + o->nFileOffset, L'.');
            o->nFileExtension = (WORD)(dot ? (ULONG)(dot - o->lpstrFile + 1) : n);
            if (o->lpstrFileTitle && o->nMaxFileTitle) {
                wcsncpy(o->lpstrFileTitle, o->lpstrFile + o->nFileOffset, o->nMaxFileTitle - 1);
                o->lpstrFileTitle[o->nMaxFileTitle - 1] = 0;
            }
        }
    }
    ExFreePool(r);
    return ok;
}
BOOL WINAPI comdlg32_GetOpenFileNameW(OPENFILENAMEW *o) { return FileDialog(o, FALSE); }
BOOL WINAPI comdlg32_GetSaveFileNameW(OPENFILENAMEW *o) { return FileDialog(o, TRUE); }

/* the A versions: the strings go across and back */
static PWCHAR MultiAtoW(LPCSTR s)
{
    if (!s) return NULL;
    ULONG n = 0;
    while (s[n] || s[n + 1]) n++;
    n += 2;
    PWCHAR w = W32Alloc(n * 2);
    if (w) for (ULONG i = 0; i < n; i++) w[i] = (UCHAR)s[i];       /* the filter: ASCII in practice */
    return w;
}
static BOOL FileDialogA(OPENFILENAMEA *a, BOOLEAN Save)
{
    if (!a || !a->lpstrFile) return FALSE;
    OPENFILENAMEW w;
    memset(&w, 0, sizeof(w));
    w.lStructSize = sizeof(w);
    w.hwndOwner = a->hwndOwner;
    w.lpstrFilter = MultiAtoW(a->lpstrFilter);
    w.nFilterIndex = a->nFilterIndex;
    w.nMaxFile = MAX(a->nMaxFile, (DWORD)MAX_PATH);
    w.lpstrFile = W32Alloc(w.nMaxFile * 2);
    if (w.lpstrFile) W32AtoW(w.lpstrFile, w.nMaxFile, a->lpstrFile, -1);
    WCHAR title[128], dir[MAX_PATH], ext[16];
    if (a->lpstrTitle) { W32AtoW(title, 128, a->lpstrTitle, -1); w.lpstrTitle = title; }
    if (a->lpstrInitialDir) { W32AtoW(dir, MAX_PATH, a->lpstrInitialDir, -1); w.lpstrInitialDir = dir; }
    if (a->lpstrDefExt) { W32AtoW(ext, 16, a->lpstrDefExt, -1); w.lpstrDefExt = ext; }
    w.Flags = a->Flags & ~OFN_ALLOWMULTISELECT;
    BOOL ok = w.lpstrFile ? FileDialog(&w, Save) : FALSE;
    if (ok) {
        int n = W32WtoA(a->lpstrFile, a->nMaxFile, w.lpstrFile, -1);
        if (n <= 0) ok = FALSE;
        else {
            if (a->Flags & OFN_ALLOWMULTISELECT && (DWORD)n < a->nMaxFile) a->lpstrFile[n] = 0;
            PCHAR leaf = strrchr(a->lpstrFile, '\\');
            a->nFileOffset = (WORD)(leaf ? leaf - a->lpstrFile + 1 : 0);
            PCHAR dot = strrchr(a->lpstrFile + a->nFileOffset, '.');
            a->nFileExtension = (WORD)(dot ? (SIZE_T)(dot - a->lpstrFile + 1) : strlen(a->lpstrFile));
            if (a->lpstrFileTitle && a->nMaxFileTitle) {
                strncpy(a->lpstrFileTitle, a->lpstrFile + a->nFileOffset, a->nMaxFileTitle - 1);
                a->lpstrFileTitle[a->nMaxFileTitle - 1] = 0;
            }
            a->nFilterIndex = w.nFilterIndex;
        }
    }
    W32Free((PVOID)w.lpstrFilter);
    W32Free(w.lpstrFile);
    return ok;
}
BOOL WINAPI comdlg32_GetOpenFileNameA(OPENFILENAMEA *a) { return FileDialogA(a, FALSE); }
BOOL WINAPI comdlg32_GetSaveFileNameA(OPENFILENAMEA *a) { return FileDialogA(a, TRUE); }

short WINAPI comdlg32_GetFileTitleW(LPCWSTR File, LPWSTR Out, WORD n)
{
    PCWSTR leaf = wcsrchr(File, L'\\');
    leaf = leaf ? leaf + 1 : File;
    if (wcslen(leaf) + 1 > n) return (short)(wcslen(leaf) + 1);
    wcscpy(Out, leaf);
    return 0;
}
short WINAPI comdlg32_GetFileTitleA(LPCSTR File, LPSTR Out, WORD n)
{
    PCSTR leaf = strrchr(File, '\\');
    leaf = leaf ? leaf + 1 : File;
    if (strlen(leaf) + 1 > n) return (short)(strlen(leaf) + 1);
    strcpy(Out, leaf);
    return 0;
}

/* ------------------------------------------------------------ colour and font */
BOOL WINAPI comdlg32_ChooseColorW(CHOOSECOLORW *c)
{
    if (!c) return FALSE;
    DLGRQ *r = ExAllocatePoolZero(NonPagedPool, sizeof(DLGRQ), 'dC23');
    if (!r) return FALSE;
    strcpy(r->Title, "Color");
    strcpy(r->Prompt, "Type a colour as #RRGGBB (like #3080FF):");
    COLORREF cr = c->rgbResult;
    _snprintf(r->Initial, sizeof(r->Initial), "#%02X%02X%02X", cr & 0xFF, (cr >> 8) & 0xFF, (cr >> 16) & 0xFF);
    BOOLEAN ok = RunModal(r, c->hwndOwner, ShowInput);
    if (ok) {
        PCSTR t = r->Text;
        while (*t == ' ' || *t == '#') t++;
        ULONG v = 0, k = 0;
        for (; *t && k < 6; t++, k++) {
            CHAR ch = *t;
            ULONG d = ch >= '0' && ch <= '9' ? (ULONG)(ch - '0') : (ch | 32) >= 'a' && (ch | 32) <= 'f' ? (ULONG)((ch | 32) - 'a' + 10) : 99;
            if (d == 99) break;
            v = v * 16 + d;
        }
        if (k == 6) c->rgbResult = ((v >> 16) & 0xFF) | (v & 0xFF00) | ((v & 0xFF) << 16);
        else ok = FALSE;
    }
    ExFreePool(r);
    return ok;
}
BOOL WINAPI comdlg32_ChooseColorA(CHOOSECOLORW *c) { return comdlg32_ChooseColorW(c); }

static BOOL ChooseFontI(CHOOSEFONTW *c, BOOLEAN Wide)
{
    if (!c || !c->lpLogFont) return FALSE;
    LONG *lfHeight = (LONG *)c->lpLogFont;
    DLGRQ *r = ExAllocatePoolZero(NonPagedPool, sizeof(DLGRQ), 'dC23');
    if (!r) return FALSE;
    strcpy(r->Title, "Font");
    CHAR face[64] = "";
    if (Wide) W32Utf8FromW(face, sizeof(face), ((LOGFONTW *)c->lpLogFont)->lfFaceName);
    else strncpy(face, ((LOGFONTA *)c->lpLogFont)->lfFaceName, sizeof(face) - 1);
    LONG pts = *lfHeight ? (LONG)ABS(*lfHeight) * 72 / 96 : 10;
    _snprintf(r->Prompt, sizeof(r->Prompt), "Font size in points (%s):", face[0] ? face : "the current font");
    _snprintf(r->Initial, sizeof(r->Initial), "%d", pts);
    BOOLEAN ok = RunModal(r, c->hwndOwner, ShowInput);
    if (ok) {
        LONG v = 0;
        for (PCSTR t = r->Text; *t >= '0' && *t <= '9'; t++) v = v * 10 + (*t - '0');
        if (v < 4 || v > 200) ok = FALSE;
        else { *lfHeight = -(v * 96 / 72); c->iPointSize = v * 10; }
    }
    ExFreePool(r);
    return ok;
}
BOOL WINAPI comdlg32_ChooseFontW(CHOOSEFONTW *c) { return ChooseFontI(c, TRUE); }
BOOL WINAPI comdlg32_ChooseFontA(CHOOSEFONTW *c) { return ChooseFontI(c, FALSE); }

/* ------------------------------------------------------------ what isn't here */
HWND WINAPI comdlg32_FindTextW(PVOID f) { UNREFERENCED_PARAMETER(f); LastError = CDERR_GENERALCODES + 1; return NULL; }
HWND WINAPI comdlg32_FindTextA(PVOID f) { return comdlg32_FindTextW(f); }
HWND WINAPI comdlg32_ReplaceTextW(PVOID f) { return comdlg32_FindTextW(f); }
HWND WINAPI comdlg32_ReplaceTextA(PVOID f) { return comdlg32_FindTextW(f); }
/* ------------------------------------------------------------ Print (Milestone 38) */
/* PRINTDLG: packed on 32-bit Windows (66 bytes), natural on 64-bit (120) */
#if defined(__x86_64__) && !defined(APEX_WOW64)
typedef struct {
    DWORD lStructSize; HWND hwndOwner; HGLOBAL hDevMode, hDevNames; HDC hDC; DWORD Flags;
    WORD nFromPage, nToPage, nMinPage, nMaxPage, nCopies; HINSTANCE hInstance; LPARAM lCustData;
    PVOID lpfnPrintHook, lpfnSetupHook; LPCWSTR lpPrintTemplateName, lpSetupTemplateName; HGLOBAL hPrintTemplate, hSetupTemplate;
} PRINTDLGW_;
#else
#pragma pack(push, 1)
typedef struct {
    DWORD lStructSize; HWND hwndOwner; HGLOBAL hDevMode, hDevNames; HDC hDC; DWORD Flags;
    WORD nFromPage, nToPage, nMinPage, nMaxPage, nCopies; HINSTANCE hInstance; LPARAM lCustData;
    PVOID lpfnPrintHook, lpfnSetupHook; LPCWSTR lpPrintTemplateName, lpSetupTemplateName; HGLOBAL hPrintTemplate, hSetupTemplate;
} PRINTDLGW_;
#pragma pack(pop)
#endif
#define PD_RETURNDC 0x100
#define PD_RETURNIC 0x200
#define PD_RETURNDEFAULT 0x400
HGLOBAL W32PrinterDevNames(ULONG Printer, BOOLEAN Unicode);
LPVOID WINAPI kernel32_GlobalLock(HGLOBAL h);
BOOL WINAPI kernel32_GlobalUnlock(HGLOBAL h);
HGLOBAL W32PrinterDevMode(ULONG Printer, BOOLEAN Unicode);
HDC W32PrinterDcFor(ULONG Printer);

static VOID PrintDone(PVOID Ctx, LONG Printer)
{
    DLGRQ *r = Ctx;
    if (Printer >= 0) { r->Ok = TRUE; r->Text[0] = (CHAR)Printer; }
    Wake(r);
}
static VOID ShowPrint(PVOID Ctx)
{
    DLGRQ *r = Ctx;
    ShPrintDialog(r->Owner ? &r->Owner->Win : NULL, r->Title[0] ? r->Title : NULL, PrintDone, r);
}

/* the printer the old hDevNames named, if any */
static LONG FromDevNames(HGLOBAL g, BOOLEAN Unicode)
{
    PUCHAR d = g ? kernel32_GlobalLock(g) : NULL;
    if (!d) return -1;
    CHAR n[64];
    WORD off = ((WORD *)d)[1];
    if (Unicode) W32WtoA(n, sizeof(n), (LPCWSTR)d + off, -1); else { strncpy(n, (PCHAR)d + off, 63); n[63] = 0; }
    kernel32_GlobalUnlock(g);
    return PrnFind(n);
}

static BOOL PrintDlgI(PRINTDLGW_ *p, BOOLEAN Unicode)
{
    LastError = 0;
    if (!p) { LastError = CDERR_GENERALCODES + 2; return FALSE; }
    LONG printer = FromDevNames(p->hDevNames, Unicode);
    if (printer < 0) printer = (LONG)PrnDefault();
    if (!(p->Flags & PD_RETURNDEFAULT)) {
        DLGRQ *r = ExAllocatePoolZero(NonPagedPool, sizeof(DLGRQ), 'dC23');
        if (!r) return FALSE;
        CHAR name[64] = "";
        PW32_PROCESS P = W32CurrentProcess();
        if (P) strncpy(name, P->Name, sizeof(name) - 1);
        strncpy(r->Title, name, sizeof(r->Title) - 1);
        BOOLEAN ok = RunModal(r, p->hwndOwner, ShowPrint);
        printer = (UCHAR)r->Text[0];
        ExFreePool(r);
        if (!ok) return FALSE;                            /* cancelled: no extended error */
    } else if (p->hDevMode || p->hDevNames) { LastError = 0x1001 /* PDERR_RETDEFFAILURE */; return FALSE; }
    p->hDevNames = W32PrinterDevNames((ULONG)printer, Unicode);
    p->hDevMode = W32PrinterDevMode((ULONG)printer, Unicode);
    if (p->Flags & (PD_RETURNDC | PD_RETURNIC)) p->hDC = W32PrinterDcFor((ULONG)printer);
    p->nCopies = 1;
    if (!p->nFromPage) p->nFromPage = p->nMinPage ? p->nMinPage : 1;
    if (!p->nToPage) p->nToPage = p->nMaxPage ? p->nMaxPage : 1;
    return TRUE;
}
BOOL WINAPI comdlg32_PrintDlgW(PRINTDLGW_ *p) { return PrintDlgI(p, TRUE); }
BOOL WINAPI comdlg32_PrintDlgA(PRINTDLGW_ *p) { return PrintDlgI(p, FALSE); }

/* PRINTDLGEX (Vista's): the same questions, its own layout */
typedef struct {
    DWORD lStructSize; HWND hwndOwner; HGLOBAL hDevMode, hDevNames; HDC hDC; DWORD Flags, Flags2, ExclusionFlags, nPageRanges, nMaxPageRanges;
    PVOID lpPageRanges; DWORD nMinPage, nMaxPage, nCopies; HINSTANCE hInstance; LPCWSTR lpPrintTemplateName; PVOID lpCallback;
    DWORD nPropertyPages; PVOID lphPropertyPages; DWORD nStartPage, dwResultAction;
} PRINTDLGEXW_;
HRESULT WINAPI comdlg32_PrintDlgExW(PRINTDLGEXW_ *p)
{
    if (!p) return 0x80070057;
    PRINTDLGW_ d;
    memset(&d, 0, sizeof(d));
    d.lStructSize = sizeof(d);
    d.hwndOwner = p->hwndOwner;
    d.hDevNames = p->hDevNames;
    d.Flags = p->Flags & (PD_RETURNDC | PD_RETURNIC | PD_RETURNDEFAULT);
    BOOL ok = PrintDlgI(&d, TRUE);
    p->dwResultAction = ok ? 1 : 0;                      /* PD_RESULT_PRINT, PD_RESULT_CANCEL */
    if (ok) { p->hDevNames = d.hDevNames; p->hDevMode = d.hDevMode; p->hDC = d.hDC; p->nCopies = 1; }
    return LastError ? 0x80004005 : 0;
}
HRESULT WINAPI comdlg32_PrintDlgExA(PRINTDLGEXW_ *p) { return comdlg32_PrintDlgExW(p); }
/* Page Setup: Letter, with one-inch margins (in thousandths of an inch) */
BOOL WINAPI comdlg32_PageSetupDlgW(PVOID p)
{
    PUCHAR d = p;
    if (!d) return FALSE;
    ULONG ptr = sizeof(PVOID);
    HGLOBAL *devMode = (HGLOBAL *)(d + ptr * 2 + (ptr == 8 ? 0 : 0)), *devNames = devMode + 1;
    if (!*devNames) *devNames = W32PrinterDevNames(PrnDefault(), TRUE);
    if (!*devMode) *devMode = W32PrinterDevMode(PrnDefault(), TRUE);
    PUCHAR after = (PUCHAR)(devNames + 1);
    DWORD flags = *(DWORD *)after;
    LONG *pt = (LONG *)(after + 4);                       /* ptPaperSize, rtMinMargin, rtMargin */
    BOOLEAN mm = (flags & 8) != 0;                        /* PSD_INHUNDREDTHSOFMILLIMETERS */
    pt[0] = mm ? 21590 : 8500; pt[1] = mm ? 27940 : 11000;
    for (int i = 0; i < 4; i++) pt[2 + i] = 0;
    if (!(flags & 2)) for (int i = 0; i < 4; i++) pt[6 + i] = mm ? 2540 : 1000;   /* PSD_MARGINS: the program's own */
    return TRUE;
}
BOOL WINAPI comdlg32_PageSetupDlgA(PVOID p) { return comdlg32_PageSetupDlgW(p); }
