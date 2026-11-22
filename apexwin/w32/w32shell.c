/*
 * w32shell.c - shell32, ole32, oleaut32 and version for Windows programs.
 *
 * shell32 hands the work to the ApexOS shell (opening things, special folders, the tray);
 * ole32 is the part of COM that programs use without needing real components: initialisation,
 * task memory, GUID strings, drag and drop registration, and "class not registered" for
 * CoCreateInstance; oleaut32 is BSTRs and VARIANTs; version reads VS_VERSIONINFO.
 */
#include "w32.h"

typedef LONG HRESULT;
#define S_OK 0
#define S_FALSE 1
#define E_NOTIMPL ((HRESULT)0x80004001)
#define E_NOINTERFACE ((HRESULT)0x80004002)
#define E_POINTER ((HRESULT)0x80004003)
#define E_FAIL ((HRESULT)0x80004005)
#define E_OUTOFMEMORY ((HRESULT)0x8007000E)
#define E_INVALIDARG ((HRESULT)0x80070057)
#define REGDB_E_CLASSNOTREG ((HRESULT)0x80040154)
#define CO_E_CLASSSTRING ((HRESULT)0x800401F3)
#define RPC_E_CHANGED_MODE ((HRESULT)0x80010106)
#define DRAGDROP_E_ALREADYREGISTERED ((HRESULT)0x80040101)
#define DRAGDROP_E_NOTREGISTERED ((HRESULT)0x80040100)
#define DRAGDROP_S_CANCEL ((HRESULT)0x00040101)

typedef struct { DWORD Data1; WORD Data2, Data3; BYTE Data4[8]; } GUID;
typedef const GUID *REFGUID;

BOOL WINAPI kernel32_CopyFileW(LPCWSTR a, LPCWSTR b, BOOL f);
BOOL WINAPI kernel32_MoveFileExW(LPCWSTR a, LPCWSTR b, DWORD f);
BOOL WINAPI kernel32_DeleteFileW(LPCWSTR a);
BOOL WINAPI kernel32_CreateDirectoryW(LPCWSTR a, PVOID sa);
BOOL WINAPI kernel32_RemoveDirectoryW(LPCWSTR a);
DWORD WINAPI kernel32_GetFileAttributesW(LPCWSTR a);
HGLOBAL WINAPI kernel32_GlobalAlloc(UINT f, SIZE_T n);
LPVOID WINAPI kernel32_GlobalLock(HGLOBAL h);
BOOL WINAPI kernel32_GlobalUnlock(HGLOBAL h);
HGLOBAL WINAPI kernel32_GlobalFree(HGLOBAL h);
DWORD WINAPI kernel32_ExpandEnvironmentStringsW(LPCWSTR Src, LPWSTR Dst, DWORD Size);
int WINAPI user32_MessageBoxW(HWND h, LPCWSTR t, LPCWSTR c, UINT f);

VOID W32ProcessSentMessages(VOID);
static PWCHAR WideOf(LPCSTR s) { return s ? W32DupAtoW(s) : NULL; }

typedef struct {
    DWORD dwFileAttributes; FILETIME ftCreationTime, ftLastAccessTime, ftLastWriteTime; DWORD nFileSizeHigh, nFileSizeLow,
    dwReserved0, dwReserved1; WCHAR cFileName[MAX_PATH]; WCHAR cAlternateFileName[14];
} W32_FIND_DATAW;
HANDLE WINAPI kernel32_FindFirstFileW(LPCWSTR p, W32_FIND_DATAW *d);
BOOL WINAPI kernel32_FindNextFileW(HANDLE h, W32_FIND_DATAW *d);
BOOL WINAPI kernel32_FindClose(HANDLE h);
int WINAPI user32_GetSystemMetrics(int i);

static VOID RtlUtf8ToUnicode(PWCHAR Out, ULONG Max, PCSTR In)
{
    ULONG n = 0;
    const UCHAR *p = (const UCHAR *)In;
    while (*p && n + 1 < Max) {
        ULONG c = *p++;
        if (c >= 0xC0 && c < 0xE0 && (*p & 0xC0) == 0x80) c = ((c & 0x1F) << 6) | (*p++ & 0x3F);
        else if (c >= 0xE0 && c < 0xF0 && (p[0] & 0xC0) == 0x80 && (p[1] & 0xC0) == 0x80) { c = ((c & 0x0F) << 12) | ((p[0] & 0x3F) << 6) | (p[1] & 0x3F); p += 2; }
        else if (c >= 0x80) c = L'?';
        Out[n++] = (WCHAR)c;
    }
    Out[n] = 0;
}
static VOID _wcsupr(PWCHAR s) { for (; *s; s++) if (*s >= L'a' && *s <= L'z') *s -= 32; }

/* the desktop thread does these; the argument is copied so the caller can go on */
typedef struct { W32_DESKTOP_FN Fn; UCHAR Data[1]; } ASYNCCOPY;
static VOID RunCopy(PVOID Ctx) { ASYNCCOPY *a = Ctx; a->Fn(a->Data); ExFreePool(a); }
static VOID W32OnDesktopAsyncCopy(W32_DESKTOP_FN Fn, const VOID *Data, ULONG Size)
{
    ASYNCCOPY *a = ExAllocatePoolZero(NonPagedPool, sizeof(ASYNCCOPY) + Size, 'cA23');
    if (!a) return;
    a->Fn = Fn;
    memcpy(a->Data, Data, Size);
    W32OnDesktopAsync(RunCopy, a);
}
typedef struct { PCSTR Cmd; BOOLEAN Ok; } LAUNCHRQ;
static VOID LaunchOnDesktop(PVOID Ctx) { LAUNCHRQ *l = Ctx; l->Ok = ShLaunch(l->Cmd); }
static VOID W32OnDesktopBool(PVOID Fn, PCSTR Cmd, BOOLEAN *Ok)
{
    UNREFERENCED_PARAMETER(Fn);
    LAUNCHRQ l = { Cmd, FALSE };
    W32OnDesktop(LaunchOnDesktop, &l);
    *Ok = l.Ok;
}
static VOID ShOpenPathNoOwner(PVOID Path) { ShOpenPath(NULL, Path); }
static VOID ShFilesChangedFn(PVOID Ctx) { UNREFERENCED_PARAMETER(Ctx); ShFilesChanged(); }
static RECT ShTaskbarRect(VOID)
{
    LONG w = user32_GetSystemMetrics(0), h = user32_GetSystemMetrics(1);
    RECT r = { 0, h - TASKBAR_H, w, h };
    return r;
}
static VOID ToA(LPCWSTR w, LPSTR a, ULONG n) { if (a && n) W32WtoA(a, n, w, -1); }

/* run Fn on the desktop thread, then wait (answering sent messages) until *Done */
typedef struct { volatile BOOLEAN Done; } MODAL;
static VOID WaitModal(MODAL *m)
{
    while (!m->Done) {
        W32ProcessSentMessages();
        KeSleepMs(15);
        W32CheckExit();
    }
}

static PSHWINDOW OwnerShell(HWND h)
{
    PW32_WND w = h ? W32WndNoErr(h) : NULL;
    PW32_WND top = w ? W32TopOf(w) : NULL;
    return top && top->Top ? &top->Top->Win : NULL;
}

/* ============================================================ special folders */
#define CSIDL_DESKTOP 0x0000
#define CSIDL_PROGRAMS 0x0002
#define CSIDL_PERSONAL 0x0005
#define CSIDL_FAVORITES 0x0006
#define CSIDL_STARTUP 0x0007
#define CSIDL_RECENT 0x0008
#define CSIDL_SENDTO 0x0009
#define CSIDL_STARTMENU 0x000B
#define CSIDL_MYMUSIC 0x000D
#define CSIDL_MYVIDEO 0x000E
#define CSIDL_DESKTOPDIRECTORY 0x0010
#define CSIDL_DRIVES 0x0011
#define CSIDL_FONTS 0x0014
#define CSIDL_TEMPLATES 0x0015
#define CSIDL_COMMON_STARTMENU 0x0016
#define CSIDL_COMMON_PROGRAMS 0x0017
#define CSIDL_COMMON_STARTUP 0x0018
#define CSIDL_COMMON_DESKTOPDIRECTORY 0x0019
#define CSIDL_APPDATA 0x001A
#define CSIDL_LOCAL_APPDATA 0x001C
#define CSIDL_COMMON_FAVORITES 0x001F
#define CSIDL_INTERNET_CACHE 0x0020
#define CSIDL_COOKIES 0x0021
#define CSIDL_HISTORY 0x0022
#define CSIDL_COMMON_APPDATA 0x0023
#define CSIDL_WINDOWS 0x0024
#define CSIDL_SYSTEM 0x0025
#define CSIDL_PROGRAM_FILES 0x0026
#define CSIDL_MYPICTURES 0x0027
#define CSIDL_PROFILE 0x0028
#define CSIDL_SYSTEMX86 0x0029
#define CSIDL_PROGRAM_FILES_COMMON 0x002B
#define CSIDL_COMMON_TEMPLATES 0x002D
#define CSIDL_COMMON_DOCUMENTS 0x002E
#define CSIDL_COMMON_ADMINTOOLS 0x002F
#define CSIDL_ADMINTOOLS 0x0030
#define CSIDL_COMMON_MUSIC 0x0035
#define CSIDL_COMMON_PICTURES 0x0036
#define CSIDL_RESOURCES 0x0038
#define CSIDL_FLAG_CREATE 0x8000

static VOID CreateTree(LPCWSTR Path)
{
    WCHAR p[MAX_PATH];
    wcsncpy(p, Path, MAX_PATH - 1);
    p[MAX_PATH - 1] = 0;
    for (PWCHAR s = p + 3; *s; s++) {
        if (*s != L'\\') continue;
        *s = 0;
        kernel32_CreateDirectoryW(p, NULL);
        *s = L'\\';
    }
    kernel32_CreateDirectoryW(p, NULL);
}

BOOLEAN W32SpecialFolder(int Csidl, PWCHAR Out, BOOLEAN Create)
{
    WCHAR u[64];
    RtlAnsiToUnicode(u, ARRAYSIZE(u), ShUserName[0] ? ShUserName : "User");
    LPCWSTR sub = NULL;
    BOOLEAN user = TRUE;
    switch (Csidl & 0xFF) {
    case CSIDL_DESKTOP: case CSIDL_DESKTOPDIRECTORY: sub = L"Desktop"; break;
    case CSIDL_PERSONAL: sub = L"Documents"; break;
    case CSIDL_MYMUSIC: sub = L"Music"; break;
    case CSIDL_MYVIDEO: sub = L"Videos"; break;
    case CSIDL_MYPICTURES: sub = L"Pictures"; break;
    case CSIDL_FAVORITES: sub = L"Favorites"; break;
    case CSIDL_APPDATA: sub = L"AppData\\Roaming"; break;
    case CSIDL_LOCAL_APPDATA: sub = L"AppData\\Local"; break;
    case CSIDL_INTERNET_CACHE: sub = L"AppData\\Local\\Temporary Internet Files"; break;
    case CSIDL_COOKIES: sub = L"AppData\\Roaming\\Cookies"; break;
    case CSIDL_HISTORY: sub = L"AppData\\Local\\History"; break;
    case CSIDL_RECENT: sub = L"AppData\\Roaming\\Recent"; break;
    case CSIDL_SENDTO: sub = L"AppData\\Roaming\\SendTo"; break;
    case CSIDL_TEMPLATES: sub = L"AppData\\Roaming\\Templates"; break;
    case CSIDL_STARTMENU: sub = L"Start Menu"; break;
    case CSIDL_PROGRAMS: sub = L"Start Menu\\Programs"; break;
    case CSIDL_STARTUP: sub = L"Start Menu\\Programs\\Startup"; break;
    case CSIDL_ADMINTOOLS: sub = L"Start Menu\\Programs\\Administrative Tools"; break;
    case CSIDL_PROFILE: sub = L""; break;
    default: user = FALSE;
    }
    if (user) {
        if (*sub) W32Swprintf(Out, MAX_PATH, L"C:\\Users\\%s\\%s", u, sub);
        else W32Swprintf(Out, MAX_PATH, L"C:\\Users\\%s", u);
    } else {
        LPCWSTR p = NULL;
        switch (Csidl & 0xFF) {
        case CSIDL_WINDOWS: p = L"C:\\ApexOS"; break;
        case CSIDL_SYSTEM: case CSIDL_SYSTEMX86: p = L"C:\\ApexOS\\System32"; break;
        case CSIDL_FONTS: p = L"C:\\ApexOS\\Fonts"; break;
        case CSIDL_RESOURCES: p = L"C:\\ApexOS\\Resources"; break;
        case CSIDL_PROGRAM_FILES: p = L"C:\\Program Files"; break;
        case CSIDL_PROGRAM_FILES_COMMON: p = L"C:\\Program Files\\Common Files"; break;
        case CSIDL_COMMON_APPDATA: p = L"C:\\ProgramData"; break;
        case CSIDL_COMMON_DOCUMENTS: p = L"C:\\Users\\Public\\Documents"; break;
        case CSIDL_COMMON_MUSIC: p = L"C:\\Users\\Public\\Music"; break;
        case CSIDL_COMMON_PICTURES: p = L"C:\\Users\\Public\\Pictures"; break;
        case CSIDL_COMMON_DESKTOPDIRECTORY: p = L"C:\\Users\\Public\\Desktop"; break;
        case CSIDL_COMMON_STARTMENU: p = L"C:\\ProgramData\\Start Menu"; break;
        case CSIDL_COMMON_PROGRAMS: p = L"C:\\ProgramData\\Start Menu\\Programs"; break;
        case CSIDL_COMMON_STARTUP: p = L"C:\\ProgramData\\Start Menu\\Programs\\Startup"; break;
        case CSIDL_COMMON_ADMINTOOLS: p = L"C:\\ProgramData\\Start Menu\\Programs\\Administrative Tools"; break;
        case CSIDL_COMMON_TEMPLATES: p = L"C:\\ProgramData\\Templates"; break;
        case CSIDL_COMMON_FAVORITES: p = L"C:\\Users\\Public\\Favorites"; break;
        default: return FALSE;
        }
        wcscpy(Out, p);
    }
    if (Create || (Csidl & CSIDL_FLAG_CREATE) || kernel32_GetFileAttributesW(Out) == 0xFFFFFFFF) CreateTree(Out);
    return TRUE;
}

HRESULT WINAPI shell32_SHGetFolderPathW(HWND h, int Csidl, HANDLE Tok, DWORD Flags, LPWSTR Out)
{
    UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(Tok); UNREFERENCED_PARAMETER(Flags);
    if (!Out) return E_INVALIDARG;
    WCHAR p[MAX_PATH];
    if (!W32SpecialFolder(Csidl, p, FALSE)) { Out[0] = 0; return E_INVALIDARG; }
    wcscpy(Out, p);
    return S_OK;
}
HRESULT WINAPI shell32_SHGetFolderPathA(HWND h, int Csidl, HANDLE Tok, DWORD Flags, LPSTR Out)
{
    WCHAR w[MAX_PATH];
    HRESULT r = shell32_SHGetFolderPathW(h, Csidl, Tok, Flags, w);
    if (r == S_OK) ToA(w, Out, MAX_PATH); else if (Out) Out[0] = 0;
    return r;
}
BOOL WINAPI shell32_SHGetSpecialFolderPathW(HWND h, LPWSTR Out, int Csidl, BOOL Create)
{
    UNREFERENCED_PARAMETER(h);
    WCHAR p[MAX_PATH];
    if (!Out || !W32SpecialFolder(Csidl, p, (BOOLEAN)Create)) return FALSE;
    wcscpy(Out, p);
    return TRUE;
}
BOOL WINAPI shell32_SHGetSpecialFolderPathA(HWND h, LPSTR Out, int Csidl, BOOL Create)
{
    WCHAR w[MAX_PATH];
    if (!shell32_SHGetSpecialFolderPathW(h, w, Csidl, Create)) return FALSE;
    ToA(w, Out, MAX_PATH);
    return TRUE;
}

/* ============================================================ item id lists: one item, the path */
typedef struct { USHORT cb; USHORT Sig; WCHAR Path[1]; } APEXITEM;
#define ITEM_SIG 0xA9E5

PVOID WINAPI shell32_SHAlloc(ULONG n);
VOID WINAPI shell32_SHFree(PVOID p);

static PVOID PidlFromPath(LPCWSTR Path)
{
    ULONG n = wcslen(Path);
    ULONG cb = 4 + (n + 1) * 2;
    PUCHAR p = shell32_SHAlloc(cb + 2);
    if (!p) return NULL;
    APEXITEM *it = (APEXITEM *)p;
    it->cb = (USHORT)cb;
    it->Sig = ITEM_SIG;
    memcpy(it->Path, Path, (n + 1) * 2);
    *(PUSHORT)(p + cb) = 0;
    return p;
}
static BOOLEAN PathFromPidl(LPCVOID Pidl, PWCHAR Out)
{
    const APEXITEM *it = Pidl;
    if (!it) return FALSE;
    if (!it->cb) { wcscpy(Out, L"C:\\Users\\Public\\Desktop"); return TRUE; }   /* the desktop */
    if (it->Sig != ITEM_SIG || it->cb < 6) return FALSE;
    wcsncpy(Out, it->Path, MAX_PATH - 1);
    Out[MAX_PATH - 1] = 0;
    return TRUE;
}
static ULONG PidlSize(LPCVOID Pidl)
{
    const UCHAR *p = Pidl;
    ULONG n = 0;
    if (!p) return 0;
    while (*(const USHORT *)(p + n)) n += *(const USHORT *)(p + n);
    return n + 2;
}

HRESULT WINAPI shell32_SHGetSpecialFolderLocation(HWND h, int Csidl, PVOID *Out)
{
    UNREFERENCED_PARAMETER(h);
    if (!Out) return E_INVALIDARG;
    *Out = NULL;
    WCHAR p[MAX_PATH];
    if ((Csidl & 0xFF) == CSIDL_DRIVES) wcscpy(p, L"::Computer");
    else if (!W32SpecialFolder(Csidl, p, FALSE)) return E_INVALIDARG;
    *Out = PidlFromPath(p);
    return *Out ? S_OK : E_OUTOFMEMORY;
}
HRESULT WINAPI shell32_SHGetFolderLocation(HWND h, int Csidl, HANDLE t, DWORD r, PVOID *Out)
{
    UNREFERENCED_PARAMETER(t); UNREFERENCED_PARAMETER(r);
    return shell32_SHGetSpecialFolderLocation(h, Csidl, Out);
}
BOOL WINAPI shell32_SHGetPathFromIDListW(LPCVOID Pidl, LPWSTR Out)
{
    WCHAR p[MAX_PATH];
    if (!Out) return FALSE;
    if (!PathFromPidl(Pidl, p) || p[0] == L':') { Out[0] = 0; return FALSE; }
    wcscpy(Out, p);
    return TRUE;
}
BOOL WINAPI shell32_SHGetPathFromIDListA(LPCVOID Pidl, LPSTR Out)
{
    WCHAR w[MAX_PATH];
    if (!shell32_SHGetPathFromIDListW(Pidl, w)) { if (Out) Out[0] = 0; return FALSE; }
    ToA(w, Out, MAX_PATH);
    return TRUE;
}
PVOID WINAPI shell32_SHSimpleIDListFromPath(LPCWSTR Path) { return Path ? PidlFromPath(Path) : NULL; }
HRESULT WINAPI shell32_SHILCreateFromPath(LPCWSTR Path, PVOID *Out, DWORD *Attr)
{
    if (Attr) *Attr = 0;
    if (!Out || !Path) return E_INVALIDARG;
    *Out = PidlFromPath(Path);
    return *Out ? S_OK : E_OUTOFMEMORY;
}
HRESULT WINAPI shell32_SHParseDisplayName(LPCWSTR Name, PVOID Ctx, PVOID *Out, ULONG In, ULONG *Attr)
{
    UNREFERENCED_PARAMETER(Ctx); UNREFERENCED_PARAMETER(In);
    return shell32_SHILCreateFromPath(Name, Out, (DWORD *)Attr);
}
VOID WINAPI shell32_ILFree(PVOID p) { shell32_SHFree(p); }
PVOID WINAPI shell32_ILClone(LPCVOID p)
{
    ULONG n = PidlSize(p);
    if (!n) return NULL;
    PVOID c = shell32_SHAlloc(n);
    if (c) memcpy(c, p, n);
    return c;
}
UINT WINAPI shell32_ILGetSize(LPCVOID p) { return PidlSize(p); }
BOOL WINAPI shell32_ILIsEqual(LPCVOID a, LPCVOID b) { WCHAR x[MAX_PATH], y[MAX_PATH]; return PathFromPidl(a, x) && PathFromPidl(b, y) && !_wcsicmp(x, y); }
PVOID WINAPI shell32_ILCreateFromPathW(LPCWSTR p) { return p ? PidlFromPath(p) : NULL; }
PVOID WINAPI shell32_ILCreateFromPathA(LPCSTR p) { PWCHAR w = WideOf(p); PVOID r = w ? PidlFromPath(w) : NULL; W32Free(w); return r; }
PVOID WINAPI shell32_ILFindLastID(LPCVOID p) { return (PVOID)p; }
BOOL WINAPI shell32_ILRemoveLastID(PVOID p)
{
    APEXITEM *it = p;
    if (!it || it->Sig != ITEM_SIG) return FALSE;
    PWCHAR s = wcsrchr(it->Path, L'\\');
    if (!s || s == it->Path + 2) return FALSE;
    *s = 0;
    return TRUE;
}

/* SHBrowseForFolder: a folder name, asked for in a box */
typedef struct { HWND Owner; PVOID Root; LPWSTR Display; LPCWSTR Title; UINT Flags; PVOID Fn; LPARAM Param; int Image; } BROWSEINFOW;
typedef struct { HWND Owner; PVOID Root; LPSTR Display; LPCSTR Title; UINT Flags; PVOID Fn; LPARAM Param; int Image; } BROWSEINFOA;
typedef struct { MODAL M; PSHWINDOW Owner; CHAR Title[160]; CHAR Initial[MAX_PATH]; CHAR Result[MAX_PATH]; BOOLEAN Ok; } FOLDERASK;
static VOID FolderAnswer(PVOID Ctx, PCSTR Text, BOOLEAN Checked)
{
    UNREFERENCED_PARAMETER(Checked);
    FOLDERASK *f = Ctx;
    if (Text) { strncpy(f->Result, Text, MAX_PATH - 1); f->Ok = TRUE; }
    f->M.Done = TRUE;
}
static VOID FolderAsk(PVOID Ctx)
{
    FOLDERASK *f = Ctx;
    ShInputBox(f->Owner, "Browse for Folder", f->Title[0] ? f->Title : "Type the folder to use:", f->Initial, "OK", NULL, FALSE, FolderAnswer, f);
}
PVOID WINAPI shell32_SHBrowseForFolderW(BROWSEINFOW *bi)
{
    if (!bi) return NULL;
    FOLDERASK *f = ExAllocatePoolZero(NonPagedPool, sizeof(FOLDERASK), 'fB23');
    if (!f) return NULL;
    f->Owner = OwnerShell(bi->Owner);
    if (bi->Title) W32Utf8FromW(f->Title, sizeof(f->Title), bi->Title);
    WCHAR init[MAX_PATH];
    if (!bi->Root || !PathFromPidl(bi->Root, init) || init[0] == L':') wcscpy(init, L"C:\\");
    W32Utf8FromW(f->Initial, sizeof(f->Initial), init);
    W32OnDesktop(FolderAsk, f);
    WaitModal(&f->M);
    PVOID r = NULL;
    if (f->Ok && f->Result[0]) {
        WCHAR w[MAX_PATH];
        RtlUtf8ToUnicode(w, MAX_PATH, f->Result);
        ULONG n = wcslen(w);
        while (n > 3 && w[n - 1] == L'\\') w[--n] = 0;
        DWORD a = kernel32_GetFileAttributesW(w);
        if (a != 0xFFFFFFFF && (a & 0x10)) {
            r = PidlFromPath(w);
            if (bi->Display) { PWCHAR s = wcsrchr(w, L'\\'); wcscpy(bi->Display, s && s[1] ? s + 1 : w); }
        } else {
            user32_MessageBoxW(bi->Owner, L"That folder doesn't exist.", L"Browse for Folder", 0x30);
        }
    }
    ExFreePool(f);
    return r;
}
PVOID WINAPI shell32_SHBrowseForFolderA(BROWSEINFOA *bi)
{
    if (!bi) return NULL;
    BROWSEINFOW w;
    memcpy(&w, bi, sizeof(w));
    WCHAR disp[MAX_PATH] = { 0 };
    PWCHAR title = WideOf(bi->Title);
    w.Title = title;
    w.Display = disp;
    PVOID r = shell32_SHBrowseForFolderW(&w);
    if (r && bi->Display) ToA(disp, bi->Display, MAX_PATH);
    W32Free(title);
    return r;
}

/* ============================================================ IMalloc */
typedef struct _IMALLOC { const struct _IMALLOCVT *Vt; } IMALLOC;
typedef struct _IMALLOCVT {
    HRESULT (WINAPI *QueryInterface)(IMALLOC *, REFGUID, PVOID *);
    ULONG (WINAPI *AddRef)(IMALLOC *);
    ULONG (WINAPI *Release)(IMALLOC *);
    PVOID (WINAPI *Alloc)(IMALLOC *, SIZE_T);
    PVOID (WINAPI *Realloc)(IMALLOC *, PVOID, SIZE_T);
    VOID (WINAPI *Free)(IMALLOC *, PVOID);
    SIZE_T (WINAPI *GetSize)(IMALLOC *, PVOID);
    int (WINAPI *DidAlloc)(IMALLOC *, PVOID);
    VOID (WINAPI *HeapMinimize)(IMALLOC *);
} IMALLOCVT;

PVOID WINAPI ole32_CoTaskMemAlloc(SIZE_T n);
PVOID WINAPI ole32_CoTaskMemRealloc(PVOID p, SIZE_T n);
VOID WINAPI ole32_CoTaskMemFree(PVOID p);

static HRESULT WINAPI MQi(IMALLOC *m, REFGUID g, PVOID *o) { UNREFERENCED_PARAMETER(g); if (o) *o = m; return S_OK; }
static ULONG WINAPI MRef(IMALLOC *m) { UNREFERENCED_PARAMETER(m); return 1; }
static PVOID WINAPI MAlloc(IMALLOC *m, SIZE_T n) { UNREFERENCED_PARAMETER(m); return ole32_CoTaskMemAlloc(n); }
static PVOID WINAPI MRealloc(IMALLOC *m, PVOID p, SIZE_T n) { UNREFERENCED_PARAMETER(m); return ole32_CoTaskMemRealloc(p, n); }
static VOID WINAPI MFree(IMALLOC *m, PVOID p) { UNREFERENCED_PARAMETER(m); ole32_CoTaskMemFree(p); }
static SIZE_T WINAPI MSize(IMALLOC *m, PVOID p) { UNREFERENCED_PARAMETER(m); return p ? ((PULONG)p)[-1] : (SIZE_T)-1; }
static int WINAPI MDid(IMALLOC *m, PVOID p) { UNREFERENCED_PARAMETER(m); return p ? 1 : -1; }
static VOID WINAPI MMin(IMALLOC *m) { UNREFERENCED_PARAMETER(m); }
static const IMALLOCVT MallocVt = { MQi, MRef, MRef, MAlloc, MRealloc, MFree, MSize, MDid, MMin };
static IMALLOC Malloc = { &MallocVt };

HRESULT WINAPI shell32_SHGetMalloc(IMALLOC **Out) { if (!Out) return E_INVALIDARG; *Out = &Malloc; return S_OK; }
HRESULT WINAPI ole32_CoGetMalloc(DWORD c, IMALLOC **Out) { UNREFERENCED_PARAMETER(c); if (!Out) return E_INVALIDARG; *Out = &Malloc; return S_OK; }

/* task memory: the process heap, with the size kept in front */
PVOID WINAPI ole32_CoTaskMemAlloc(SIZE_T n)
{
    PULONG p = W32Alloc(n + 8);
    if (!p) return NULL;
    p[1] = n;
    return p + 2;
}
VOID WINAPI ole32_CoTaskMemFree(PVOID p) { if (p) W32Free((PULONG)p - 2); }
PVOID WINAPI ole32_CoTaskMemRealloc(PVOID p, SIZE_T n)
{
    if (!p) return ole32_CoTaskMemAlloc(n);
    if (!n) { ole32_CoTaskMemFree(p); return NULL; }
    PVOID q = ole32_CoTaskMemAlloc(n);
    if (!q) return NULL;
    memcpy(q, p, MIN(n, ((PULONG)p)[-1]));
    ole32_CoTaskMemFree(p);
    return q;
}
PVOID WINAPI shell32_SHAlloc(ULONG n) { return ole32_CoTaskMemAlloc(n); }
VOID WINAPI shell32_SHFree(PVOID p) { ole32_CoTaskMemFree(p); }

/* ============================================================ ShellExecute */
#define SE_ERR_FNF 2
#define SE_ERR_NOASSOC 31

int WINAPIV W32Swprintf(PWCHAR Out, ULONG Max, LPCWSTR Fmt, ...);
NTSTATUS ShRunProgramArgs(PCWSTR Path, PCWSTR Args, PCWSTR Document);

static HINSTANCE Execute(HWND Owner, LPCWSTR Verb, LPCWSTR File, LPCWSTR Params, LPCWSTR Dir, int Show, PDWORD Pid)
{
    UNREFERENCED_PARAMETER(Show);
    if (Pid) *Pid = 0;
    if (!File || !*File) return (HINSTANCE)SE_ERR_FNF;
    /* web addresses and mail */
    if (!_wcsnicmp(File, L"http://", 7) || !_wcsnicmp(File, L"https://", 8) || !_wcsnicmp(File, L"www.", 4)) {
        CHAR u[512];
        W32Utf8FromW(u, sizeof(u), File);
        W32OnDesktopAsyncCopy((W32_DESKTOP_FN)BrowserOpenUrl, u, strlen(u) + 1);
        return (HINSTANCE)33;
    }
    if (!_wcsnicmp(File, L"mailto:", 7)) return (HINSTANCE)SE_ERR_NOASSOC;
    WCHAR full[MAX_PATH], tmp[MAX_PATH];
    kernel32_ExpandEnvironmentStringsW(File, tmp, MAX_PATH);
    /* relative names: the directory given, the current one, then System32 */
    if (tmp[0] && tmp[1] == L':') wcscpy(full, tmp);
    else {
        BOOLEAN found = FALSE;
        if (Dir && *Dir) {
            W32Swprintf(full, MAX_PATH, L"%s\\%s", Dir, tmp);
            found = kernel32_GetFileAttributesW(full) != 0xFFFFFFFF;
        }
        if (!found) {
            PW32_PROCESS P = W32CurrentProcess();
            W32Swprintf(full, MAX_PATH, L"%s\\%s", P ? P->CurDir : L"C:", tmp);
            found = kernel32_GetFileAttributesW(full) != 0xFFFFFFFF;
        }
        if (!found) {
            W32Swprintf(full, MAX_PATH, L"C:\\ApexOS\\System32\\%s", tmp);
            found = kernel32_GetFileAttributesW(full) != 0xFFFFFFFF;
        }
        if (!found) {
            /* a program ApexOS knows by name ("notepad", "calc") */
            CHAR n[MAX_PATH];
            W32Utf8FromW(n, sizeof(n), tmp);
            if (Params && *Params) { strncat(n, " ", sizeof(n) - strlen(n) - 1); W32Utf8FromW(n + strlen(n), sizeof(n) - strlen(n), Params); }
            BOOLEAN ok = FALSE;
            W32OnDesktopBool((PVOID)ShLaunch, n, &ok);
            return (HINSTANCE)(ok ? 33 : SE_ERR_FNF);
        }
    }
    DWORD a = kernel32_GetFileAttributesW(full);
    if (a == 0xFFFFFFFF) return (HINSTANCE)SE_ERR_FNF;
    ULONG n = wcslen(full);
    BOOLEAN exe = n > 4 && (!_wcsicmp(full + n - 4, L".exe") || !_wcsicmp(full + n - 4, L".com"));
    if (exe && (!Verb || !_wcsicmp(Verb, L"open") || !_wcsicmp(Verb, L"runas"))) {
        if (W32IsWindowsProgram(full)) {
            WCHAR cmd[MAX_PATH * 2 + 8], dir[MAX_PATH];
            if (Params && *Params) W32Swprintf(cmd, ARRAYSIZE(cmd), L"\"%s\" %s", full, Params);
            else W32Swprintf(cmd, ARRAYSIZE(cmd), L"\"%s\"", full);
            if (Dir && *Dir) wcscpy(dir, Dir);
            else { wcscpy(dir, full); PWCHAR s = wcsrchr(dir, L'\\'); if (s) { if (s == dir + 2) s[1] = 0; else *s = 0; } }
            ULONG pid = 0;
            NTSTATUS st = W32StartProcess(full, cmd, dir, FALSE, &pid, TRUE);
            if (Pid) *Pid = pid;
            return (HINSTANCE)(NT_SUCCESS(st) ? 33 : SE_ERR_FNF);
        }
        ShRunProgramArgs(full, Params, Params);
        return (HINSTANCE)33;
    }
    /* a folder or a document: as if double-clicked */
    W32OnDesktopAsyncCopy((W32_DESKTOP_FN)ShOpenPathNoOwner, full, (wcslen(full) + 1) * 2);
    UNREFERENCED_PARAMETER(Owner);
    return (HINSTANCE)42;
}

HINSTANCE WINAPI shell32_ShellExecuteW(HWND h, LPCWSTR Verb, LPCWSTR File, LPCWSTR Params, LPCWSTR Dir, int Show)
{
    return Execute(h, Verb, File, Params, Dir, Show, NULL);
}
HINSTANCE WINAPI shell32_ShellExecuteA(HWND h, LPCSTR Verb, LPCSTR File, LPCSTR Params, LPCSTR Dir, int Show)
{
    PWCHAR v = WideOf(Verb), f = WideOf(File), p = WideOf(Params), d = WideOf(Dir);
    HINSTANCE r = Execute(h, v, f, p, d, Show, NULL);
    W32Free(v); W32Free(f); W32Free(p); W32Free(d);
    return r;
}

typedef struct {
    DWORD cbSize, fMask;
    HWND hwnd;
    LPCWSTR lpVerb, lpFile, lpParameters, lpDirectory;
    int nShow;
    HINSTANCE hInstApp;
    PVOID lpIDList;
    LPCWSTR lpClass;
    HKEY hkeyClass;
    DWORD dwHotKey;
    HANDLE hIcon;
    HANDLE hProcess;
} SHELLEXECUTEINFOW;
#define SEE_MASK_NOCLOSEPROCESS 0x40
#define SEE_MASK_IDLIST 0x04
HANDLE WINAPI kernel32_OpenProcess(DWORD a, BOOL i, DWORD pid);

static BOOL ExecuteEx(SHELLEXECUTEINFOW *e)
{
    WCHAR path[MAX_PATH];
    LPCWSTR file = e->lpFile;
    if ((e->fMask & SEE_MASK_IDLIST) && e->lpIDList && PathFromPidl(e->lpIDList, path)) file = path;
    DWORD pid = 0;
    e->hInstApp = Execute(e->hwnd, e->lpVerb, file, e->lpParameters, e->lpDirectory, e->nShow, &pid);
    e->hProcess = NULL;
    if ((ULONG_PTR)e->hInstApp <= 32) { W32SetLastError((ULONG_PTR)e->hInstApp == SE_ERR_FNF ? ERROR_FILE_NOT_FOUND : 1155); return FALSE; }
    if ((e->fMask & SEE_MASK_NOCLOSEPROCESS) && pid) e->hProcess = kernel32_OpenProcess(0x1F0FFF, FALSE, pid);
    return TRUE;
}
BOOL WINAPI shell32_ShellExecuteExW(SHELLEXECUTEINFOW *e) { return e ? ExecuteEx(e) : FALSE; }
BOOL WINAPI shell32_ShellExecuteExA(SHELLEXECUTEINFOW *a)
{
    if (!a) return FALSE;
    SHELLEXECUTEINFOW w = *a;
    w.lpVerb = WideOf((LPCSTR)a->lpVerb);
    w.lpFile = WideOf((LPCSTR)a->lpFile);
    w.lpParameters = WideOf((LPCSTR)a->lpParameters);
    w.lpDirectory = WideOf((LPCSTR)a->lpDirectory);
    BOOL r = ExecuteEx(&w);
    a->hInstApp = w.hInstApp;
    a->hProcess = w.hProcess;
    W32Free((PVOID)w.lpVerb); W32Free((PVOID)w.lpFile); W32Free((PVOID)w.lpParameters); W32Free((PVOID)w.lpDirectory);
    return r;
}
HINSTANCE WINAPI shell32_FindExecutableW(LPCWSTR File, LPCWSTR Dir, LPWSTR Out)
{
    UNREFERENCED_PARAMETER(Dir);
    if (!File || !Out) return (HINSTANCE)SE_ERR_FNF;
    ULONG n = wcslen(File);
    if (n > 4 && !_wcsicmp(File + n - 4, L".exe")) { wcscpy(Out, File); return (HINSTANCE)33; }
    Out[0] = 0;
    return (HINSTANCE)SE_ERR_NOASSOC;
}
HINSTANCE WINAPI shell32_FindExecutableA(LPCSTR File, LPCSTR Dir, LPSTR Out)
{
    PWCHAR f = WideOf(File);
    WCHAR o[MAX_PATH];
    HINSTANCE r = shell32_FindExecutableW(f, NULL, o);
    UNREFERENCED_PARAMETER(Dir);
    if ((ULONG_PTR)r > 32) ToA(o, Out, MAX_PATH); else if (Out) Out[0] = 0;
    W32Free(f);
    return r;
}

/* ============================================================ SHFileOperation */
typedef struct { HWND hwnd; UINT wFunc; LPCWSTR pFrom, pTo; USHORT fFlags; BOOL fAnyOperationsAborted; PVOID hNameMappings; LPCWSTR lpszProgressTitle; } SHFILEOPSTRUCTW;
#define FO_MOVE_ 1
#define FO_COPY_ 2
#define FO_DELETE_ 3
#define FO_RENAME_ 4
#define FOF_MULTIDESTFILES 0x1
#define FOF_NOCONFIRMMKDIR 0x200

static BOOLEAN CopyTree(LPCWSTR From, LPCWSTR To, BOOLEAN Move)
{
    DWORD a = kernel32_GetFileAttributesW(From);
    if (a == 0xFFFFFFFF) return FALSE;
    if (!(a & 0x10)) {
        if (Move) return kernel32_MoveFileExW(From, To, 3 /* replace, copy allowed */);
        return kernel32_CopyFileW(From, To, FALSE);
    }
    if (Move && kernel32_MoveFileExW(From, To, 0)) return TRUE;
    kernel32_CreateDirectoryW(To, NULL);
    HANDLE h;
    WCHAR pat[MAX_PATH];
    W32Swprintf(pat, MAX_PATH, L"%s\\*", From);
    W32_FIND_DATAW fd;
    h = kernel32_FindFirstFileW(pat, &fd);
    BOOLEAN ok = TRUE;
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            WCHAR a2[MAX_PATH], b2[MAX_PATH];
            W32Swprintf(a2, MAX_PATH, L"%s\\%s", From, fd.cFileName);
            W32Swprintf(b2, MAX_PATH, L"%s\\%s", To, fd.cFileName);
            if (!CopyTree(a2, b2, Move)) ok = FALSE;
        } while (kernel32_FindNextFileW(h, &fd));
        kernel32_FindClose(h);
    }
    if (Move && ok) kernel32_RemoveDirectoryW(From);
    return ok;
}

static int FileOp(SHFILEOPSTRUCTW *op)
{
    if (!op || !op->pFrom) return 0x7C;     /* DE_INVALIDFILES */
    op->fAnyOperationsAborted = FALSE;
    int err = 0;
    LPCWSTR to = op->pTo;
    for (LPCWSTR f = op->pFrom; *f; f += wcslen(f) + 1) {
        WCHAR dst[MAX_PATH];
        LPCWSTR name = wcsrchr(f, L'\\');
        name = name ? name + 1 : f;
        switch (op->wFunc) {
        case FO_DELETE_: {
            DWORD a = kernel32_GetFileAttributesW(f);
            if (a == 0xFFFFFFFF) { err = 2; break; }
            BOOLEAN ok = (a & 0x10) ? NT_SUCCESS(ShDeleteTree(f)) : kernel32_DeleteFileW(f);
            if (!ok) err = 0x78;
            break;
        }
        case FO_COPY_: case FO_MOVE_: case FO_RENAME_:
            if (!to || !*to) { err = 0x7C; break; }
            if (op->wFunc == FO_RENAME_ || (op->fFlags & FOF_MULTIDESTFILES)) wcscpy(dst, to);
            else {
                DWORD a = kernel32_GetFileAttributesW(to);
                if (a != 0xFFFFFFFF && (a & 0x10)) W32Swprintf(dst, MAX_PATH, L"%s\\%s", to, name);
                else if (f[wcslen(f) + 1]) { CreateTree(to); W32Swprintf(dst, MAX_PATH, L"%s\\%s", to, name); }
                else wcscpy(dst, to);
            }
            if (op->wFunc == FO_RENAME_) { if (!kernel32_MoveFileExW(f, dst, 0)) err = 0x7C; }
            else if (!CopyTree(f, dst, op->wFunc == FO_MOVE_)) err = 0x75;
            if (op->fFlags & FOF_MULTIDESTFILES) to += wcslen(to) + 1;
            break;
        default:
            return 0x7C;
        }
    }
    W32OnDesktopAsync((W32_DESKTOP_FN)ShFilesChangedFn, NULL);
    return err;
}
int WINAPI shell32_SHFileOperationW(SHFILEOPSTRUCTW *op) { return FileOp(op); }

static PWCHAR WideMulti(LPCSTR s)
{
    if (!s) return NULL;
    ULONG n = 0;
    while (s[n]) n += strlen(s + n) + 1;
    n++;
    PWCHAR w = W32Alloc(n * 2 + 2);
    if (w) W32AtoW(w, n + 1, s, n);
    return w;
}
int WINAPI shell32_SHFileOperationA(SHFILEOPSTRUCTW *a)
{
    if (!a) return 0x7C;
    SHFILEOPSTRUCTW w = *a;
    w.pFrom = WideMulti((LPCSTR)a->pFrom);
    w.pTo = WideMulti((LPCSTR)a->pTo);
    int r = FileOp(&w);
    a->fAnyOperationsAborted = w.fAnyOperationsAborted;
    W32Free((PVOID)w.pFrom); W32Free((PVOID)w.pTo);
    return r;
}
int WINAPI shell32_SHCreateDirectoryExW(HWND h, LPCWSTR p, PVOID sa)
{
    UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(sa);
    if (!p) return ERROR_INVALID_PARAMETER;
    if (kernel32_GetFileAttributesW(p) != 0xFFFFFFFF) return 183;   /* ERROR_ALREADY_EXISTS */
    CreateTree(p);
    return kernel32_GetFileAttributesW(p) != 0xFFFFFFFF ? 0 : 3;
}
int WINAPI shell32_SHCreateDirectoryExA(HWND h, LPCSTR p, PVOID sa) { PWCHAR w = WideOf(p); int r = shell32_SHCreateDirectoryExW(h, w, sa); W32Free(w); return r; }
int WINAPI shell32_SHCreateDirectory(HWND h, LPCWSTR p) { return shell32_SHCreateDirectoryExW(h, p, NULL); }
VOID WINAPI shell32_SHChangeNotify(LONG e, UINT f, LPCVOID a, LPCVOID b)
{
    UNREFERENCED_PARAMETER(e); UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(b);
    W32OnDesktopAsync((W32_DESKTOP_FN)ShFilesChangedFn, NULL);
}
VOID WINAPI shell32_SHAddToRecentDocs(UINT f, LPCVOID p) { UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(p); }
HRESULT WINAPI shell32_SHEmptyRecycleBinW(HWND h, LPCWSTR r, DWORD f) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(r); UNREFERENCED_PARAMETER(f); return S_OK; }
HRESULT WINAPI shell32_SHEmptyRecycleBinA(HWND h, LPCSTR r, DWORD f) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(r); UNREFERENCED_PARAMETER(f); return S_OK; }

/* ============================================================ file information and icons */
typedef struct { HANDLE hIcon; int iIcon; DWORD dwAttributes; WCHAR szDisplayName[MAX_PATH]; WCHAR szTypeName[80]; } SHFILEINFOW;
typedef struct { HANDLE hIcon; int iIcon; DWORD dwAttributes; CHAR szDisplayName[MAX_PATH]; CHAR szTypeName[80]; } SHFILEINFOA;
#define SHGFI_ICON 0x100
#define SHGFI_DISPLAYNAME 0x200
#define SHGFI_TYPENAME 0x400
#define SHGFI_ATTRIBUTES 0x800
#define SHGFI_SYSICONINDEX 0x4000
#define SHGFI_USEFILEATTRIBUTES 0x10
#define SHGFI_PIDL 0x8
HICON W32StockIcon(int Which);   /* u32res.c: 0 application, 1 document, 2 folder */

static DWORD_PTR FileInfo(LPCWSTR Path, DWORD Attr, SHFILEINFOW *fi, UINT Flags)
{
    WCHAR p[MAX_PATH];
    if (Flags & SHGFI_PIDL) { if (!PathFromPidl(Path, p)) return 0; }
    else { if (!Path) return 0; wcsncpy(p, Path, MAX_PATH - 1); p[MAX_PATH - 1] = 0; }
    DWORD a = (Flags & SHGFI_USEFILEATTRIBUTES) ? Attr : kernel32_GetFileAttributesW(p);
    if (a == 0xFFFFFFFF) return 0;
    BOOLEAN dir = (a & 0x10) != 0;
    ULONG n = wcslen(p);
    BOOLEAN exe = n > 4 && !_wcsicmp(p + n - 4, L".exe");
    if (!fi) return 1;
    if (Flags & SHGFI_DISPLAYNAME) {
        LPCWSTR s = wcsrchr(p, L'\\');
        wcscpy(fi->szDisplayName, s && s[1] ? s + 1 : p);
    }
    if (Flags & SHGFI_TYPENAME) {
        LPCWSTR dot = wcsrchr(p, L'.');
        if (dir) wcscpy(fi->szTypeName, L"File Folder");
        else if (exe) wcscpy(fi->szTypeName, L"Application");
        else if (dot && wcslen(dot) < 12) { W32Swprintf(fi->szTypeName, 80, L"%s File", dot + 1); _wcsupr(fi->szTypeName); wcscpy(fi->szTypeName + wcslen(dot + 1), L" File"); }
        else wcscpy(fi->szTypeName, L"File");
    }
    if (Flags & SHGFI_ATTRIBUTES) fi->dwAttributes = dir ? 0x20000000 | 0x80000000 : 0x40000000;
    int idx = dir ? 2 : exe ? 0 : 1;
    if (Flags & SHGFI_ICON) fi->hIcon = W32StockIcon(idx);
    fi->iIcon = idx;
    return (Flags & SHGFI_SYSICONINDEX) ? (DWORD_PTR)0x5A1C0000 : 1;   /* a "system image list" nobody draws from */
}
DWORD_PTR WINAPI shell32_SHGetFileInfoW(LPCWSTR Path, DWORD Attr, SHFILEINFOW *fi, UINT Size, UINT Flags)
{
    UNREFERENCED_PARAMETER(Size);
    return FileInfo(Path, Attr, fi, Flags);
}
DWORD_PTR WINAPI shell32_SHGetFileInfoA(LPCSTR Path, DWORD Attr, SHFILEINFOA *fi, UINT Size, UINT Flags)
{
    UNREFERENCED_PARAMETER(Size);
    SHFILEINFOW w;
    memset(&w, 0, sizeof(w));
    PWCHAR p = (Flags & SHGFI_PIDL) ? (PWCHAR)Path : WideOf(Path);
    DWORD_PTR r = FileInfo(p, Attr, fi ? &w : NULL, Flags);
    if (!(Flags & SHGFI_PIDL)) W32Free(p);
    if (fi && r) {
        fi->hIcon = w.hIcon; fi->iIcon = w.iIcon; fi->dwAttributes = w.dwAttributes;
        ToA(w.szDisplayName, fi->szDisplayName, MAX_PATH);
        ToA(w.szTypeName, fi->szTypeName, 80);
    }
    return r;
}

HICON W32IconFromFile(LPCWSTR Path, int Index, BOOLEAN Small);   /* u32res.c */
HICON WINAPI shell32_ExtractIconW(HINSTANCE h, LPCWSTR File, UINT i)
{
    UNREFERENCED_PARAMETER(h);
    if (!File) return NULL;
    if (i == 0xFFFFFFFF) return (HICON)(ULONG_PTR)(W32IconFromFile(File, 0, FALSE) ? 1 : 0);
    return W32IconFromFile(File, (int)i, FALSE);
}
HICON WINAPI shell32_ExtractIconA(HINSTANCE h, LPCSTR File, UINT i) { PWCHAR w = WideOf(File); HICON r = shell32_ExtractIconW(h, w, i); W32Free(w); return r; }
UINT WINAPI shell32_ExtractIconExW(LPCWSTR File, int i, HICON *Large, HICON *Small, UINT n)
{
    if (!File) return 0;
    if (i == -1) return W32IconFromFile(File, 0, FALSE) ? 1 : 0;
    UINT got = 0;
    if (Large && n) { Large[0] = W32IconFromFile(File, i, FALSE); if (Large[0]) got = 1; }
    if (Small && n) { Small[0] = W32IconFromFile(File, i, TRUE); if (Small[0]) got = 1; }
    return got;
}
UINT WINAPI shell32_ExtractIconExA(LPCSTR File, int i, HICON *L, HICON *S, UINT n) { PWCHAR w = WideOf(File); UINT r = shell32_ExtractIconExW(w, i, L, S, n); W32Free(w); return r; }
HICON WINAPI shell32_ExtractAssociatedIconW(HINSTANCE h, LPWSTR File, PWORD i)
{
    HICON r = shell32_ExtractIconW(h, File, i ? *i : 0);
    return r ? r : W32StockIcon(1);
}
HICON WINAPI shell32_ExtractAssociatedIconA(HINSTANCE h, LPSTR File, PWORD i) { PWCHAR w = WideOf(File); HICON r = shell32_ExtractAssociatedIconW(h, w, i); W32Free(w); return r; }

/* ============================================================ dropped files: HDROP is a DROPFILES block */
typedef struct { DWORD pFiles; POINT pt; BOOL fNC, fWide; } DROPFILES;

/* for ApexOS: build an HDROP holding these paths (Explorer and host drag and drop) */
HGLOBAL W32MakeHDrop(PCWSTR const *Paths, ULONG Count, POINT Pt)
{
    ULONG chars = 1;
    for (ULONG i = 0; i < Count; i++) chars += wcslen(Paths[i]) + 1;
    HGLOBAL g = kernel32_GlobalAlloc(0x42, sizeof(DROPFILES) + chars * 2);
    if (!g) return NULL;
    DROPFILES *d = kernel32_GlobalLock(g);
    d->pFiles = sizeof(DROPFILES);
    d->pt = Pt;
    d->fWide = TRUE;
    PWCHAR o = (PWCHAR)(d + 1);
    for (ULONG i = 0; i < Count; i++) { ULONG n = wcslen(Paths[i]) + 1; memcpy(o, Paths[i], n * 2); o += n; }
    *o = 0;
    kernel32_GlobalUnlock(g);
    return g;
}
static UINT QueryFile(HANDLE h, UINT i, PVOID Out, UINT n, BOOLEAN Ansi)
{
    DROPFILES *d = kernel32_GlobalLock(h);
    if (!d) return 0;
    UINT count = 0, r = 0;
    PUCHAR base = (PUCHAR)d + d->pFiles;
    for (UINT k = 0;; k++) {
        ULONG len;
        if (d->fWide) { PWCHAR s = (PWCHAR)base; if (!*s) break; len = wcslen(s); }
        else { PCHAR s = (PCHAR)base; if (!*s) break; len = strlen(s); }
        if (k == i) {
            if (d->fWide) {
                PWCHAR s = (PWCHAR)base;
                if (Ansi) { CHAR a[MAX_PATH]; W32WtoA(a, MAX_PATH, s, -1); r = strlen(a); if (Out && n) { strncpy(Out, a, n - 1); ((PCHAR)Out)[n - 1] = 0; r = MIN(r, n - 1); } }
                else { r = len; if (Out && n) { wcsncpy(Out, s, n - 1); ((PWCHAR)Out)[n - 1] = 0; r = MIN(r, n - 1); } }
            } else {
                PCHAR s = (PCHAR)base;
                if (Ansi) { r = len; if (Out && n) { strncpy(Out, s, n - 1); ((PCHAR)Out)[n - 1] = 0; r = MIN(r, n - 1); } }
                else { WCHAR w[MAX_PATH]; W32AtoW(w, MAX_PATH, s, -1); r = wcslen(w); if (Out && n) { wcsncpy(Out, w, n - 1); ((PWCHAR)Out)[n - 1] = 0; r = MIN(r, n - 1); } }
            }
        }
        base += (len + 1) * (d->fWide ? 2 : 1);
        count++;
    }
    kernel32_GlobalUnlock(h);
    return i == 0xFFFFFFFF ? count : r;
}
UINT WINAPI shell32_DragQueryFileW(HANDLE h, UINT i, LPWSTR Out, UINT n) { return QueryFile(h, i, Out, n, FALSE); }
UINT WINAPI shell32_DragQueryFileA(HANDLE h, UINT i, LPSTR Out, UINT n) { return QueryFile(h, i, Out, n, TRUE); }
UINT WINAPI shell32_DragQueryFile(HANDLE h, UINT i, LPSTR Out, UINT n) { return QueryFile(h, i, Out, n, TRUE); }
BOOL WINAPI shell32_DragQueryPoint(HANDLE h, POINT *p)
{
    DROPFILES *d = kernel32_GlobalLock(h);
    if (!d) return FALSE;
    if (p) *p = d->pt;
    BOOL nc = d->fNC;
    kernel32_GlobalUnlock(h);
    return !nc;
}
VOID WINAPI shell32_DragFinish(HANDLE h) { kernel32_GlobalFree(h); }
VOID WINAPI shell32_DragAcceptFiles(HWND h, BOOL Accept)
{
    PW32_WND w = W32WndNoErr(h);
    if (!w) return;
    if (Accept) w->ExStyle |= 0x10; else w->ExStyle &= ~0x10u;   /* WS_EX_ACCEPTFILES */
}

/* ============================================================ the tray */
typedef struct { DWORD cbSize; HWND hWnd; UINT uID, uFlags, uCallbackMessage; HICON hIcon; WCHAR szTip[128]; DWORD dwState, dwStateMask; WCHAR szInfo[256]; UINT uTimeout; WCHAR szInfoTitle[64]; DWORD dwInfoFlags; } NOTIFYICONDATAW;
typedef struct { DWORD cbSize; HWND hWnd; UINT uID, uFlags, uCallbackMessage; HICON hIcon; CHAR szTip[128]; DWORD dwState, dwStateMask; CHAR szInfo[256]; UINT uTimeout; CHAR szInfoTitle[64]; DWORD dwInfoFlags; } NOTIFYICONDATAA;
BOOL W32TrayIcon(DWORD Msg, HWND h, UINT Id, UINT Flags, UINT Callback, HICON Icon, LPCWSTR Tip, LPCWSTR InfoTitle, LPCWSTR Info);   /* u32tray.c */

BOOL WINAPI shell32_Shell_NotifyIconW(DWORD Msg, NOTIFYICONDATAW *d)
{
    if (!d) return FALSE;
    /* the old structure (Windows 95) ends after a 64-character tip */
    BOOLEAN big = d->cbSize >= 488;
    return W32TrayIcon(Msg, d->hWnd, d->uID, d->uFlags, d->uCallbackMessage, d->hIcon, d->szTip,
                       big ? d->szInfoTitle : NULL, big ? d->szInfo : NULL);
}
BOOL WINAPI shell32_Shell_NotifyIconA(DWORD Msg, NOTIFYICONDATAA *d)
{
    if (!d) return FALSE;
    BOOLEAN big = d->cbSize >= 360;
    WCHAR tip[128], title[64], info[256];
    W32AtoW(tip, ARRAYSIZE(tip), d->szTip, -1);
    if (big) { W32AtoW(title, 64, d->szInfoTitle, -1); W32AtoW(info, 256, d->szInfo, -1); }
    return W32TrayIcon(Msg, d->hWnd, d->uID, d->uFlags, d->uCallbackMessage, d->hIcon, tip, big ? title : NULL, big ? info : NULL);
}
BOOL WINAPI shell32_Shell_NotifyIcon(DWORD Msg, NOTIFYICONDATAA *d) { return shell32_Shell_NotifyIconA(Msg, d); }

typedef struct { DWORD cbSize; HWND hWnd; UINT uCallbackMessage, uEdge; RECT rc; LPARAM lParam; } APPBARDATA;
UINT_PTR WINAPI shell32_SHAppBarMessage(DWORD Msg, APPBARDATA *d)
{
    if (Msg == 5 /* ABM_GETTASKBARPOS */ && d) {
        RECT r = ShTaskbarRect();
        d->rc = r;
        d->uEdge = 3;   /* bottom */
        return TRUE;
    }
    if (Msg == 4 /* ABM_GETSTATE */) return 2;   /* ABS_ALWAYSONTOP */
    return 0;
}

/* ============================================================ odds and ends */
LPWSTR *WINAPI shell32_CommandLineToArgvW(LPCWSTR Cmd, int *Argc)
{
    if (!Argc) return NULL;
    if (!Cmd || !*Cmd) {
        PW32_PROCESS P = W32CurrentProcess();
        Cmd = P ? P->ImagePath : L"";
    }
    /* the program name: up to the next space, or a quoted run (no escapes there) */
    ULONG len = wcslen(Cmd);
    int n = 0;
    PWCHAR buf = W32Alloc((len + 2) * 2);
    LPWSTR args[256];
    if (!buf) return NULL;
    PWCHAR o = buf;
    LPCWSTR p = Cmd;
    args[n++] = o;
    if (*p == L'"') { p++; while (*p && *p != L'"') *o++ = *p++; if (*p) p++; }
    else while (*p && *p != L' ' && *p != L'\t') *o++ = *p++;
    *o++ = 0;
    for (;;) {
        while (*p == L' ' || *p == L'\t') p++;
        if (!*p || n >= 255) break;
        args[n++] = o;
        BOOLEAN q = FALSE;
        while (*p && (q || (*p != L' ' && *p != L'\t'))) {
            int bs = 0;
            while (*p == L'\\') { bs++; p++; }
            if (*p == L'"') {
                for (int i = 0; i < bs / 2; i++) *o++ = L'\\';
                if (bs & 1) { *o++ = L'"'; p++; continue; }
                if (q && p[1] == L'"') { *o++ = L'"'; p += 2; continue; }
                q = !q; p++;
                continue;
            }
            for (int i = 0; i < bs; i++) *o++ = L'\\';
            if (*p && (q || (*p != L' ' && *p != L'\t'))) *o++ = *p++;
        }
        *o++ = 0;
    }
    /* one LocalAlloc block: the pointers, then the strings */
    ULONG used = (ULONG)(o - buf);
    LPWSTR *r = (LPWSTR *)kernel32_GlobalAlloc(0x40, (n + 1) * sizeof(LPWSTR) + used * 2);
    if (r) {
        PWCHAR s = (PWCHAR)(r + n + 1);
        memcpy(s, buf, used * 2);
        for (int i = 0; i < n; i++) r[i] = s + (args[i] - buf);
        r[n] = NULL;
        *Argc = n;
    }
    W32Free(buf);
    return r;
}

int WINAPI shell32_ShellAboutW(HWND h, LPCWSTR App, LPCWSTR Other, HICON Icon)
{
    UNREFERENCED_PARAMETER(Icon);
    WCHAR t[160], m[600];
    LPCWSTR hash = App ? wcschr(App, L'#') : NULL;
    if (hash) { ULONG n = MIN((ULONG)(hash - App), 150u); memcpy(t, App, n * 2); t[n] = 0; }
    else W32Swprintf(t, ARRAYSIZE(t), L"About %s", App ? App : L"ApexOS");
    W32Swprintf(m, ARRAYSIZE(m), L"%s\nApexOS - Milestone %d\n\n%s", hash ? hash + 1 : (App ? App : L"ApexOS"), APEX_MILESTONE, Other ? Other : L"");
    user32_MessageBoxW(h, m, t, 0x40);
    return TRUE;
}
int WINAPI shell32_ShellAboutA(HWND h, LPCSTR App, LPCSTR Other, HICON Icon)
{
    PWCHAR a = WideOf(App), o = WideOf(Other);
    int r = shell32_ShellAboutW(h, a, o, Icon);
    W32Free(a); W32Free(o);
    return r;
}
BOOL WINAPI shell32_IsUserAnAdmin(VOID) { return TRUE; }
VOID WINAPI shell32_SHGetSettings(PDWORD s, DWORD m) { UNREFERENCED_PARAMETER(m); if (s) *s = 0; }
HRESULT WINAPI shell32_SHGetDesktopFolder(PVOID *o) { if (o) *o = NULL; return E_NOTIMPL; }
HRESULT WINAPI shell32_SHGetInstanceExplorer(PVOID *o) { if (o) *o = NULL; return E_FAIL; }
int WINAPI shell32_RestartDialog(HWND h, LPCWSTR p, DWORD f) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(f); return 7; /* IDNO */ }
HRESULT WINAPI shell32_SHQueryRecycleBinW(LPCWSTR r, PVOID q) { UNREFERENCED_PARAMETER(r); if (q) memset((PUCHAR)q + 4, 0, 16); return S_OK; }
HRESULT WINAPI shell32_SHQueryRecycleBinA(LPCSTR r, PVOID q) { UNREFERENCED_PARAMETER(r); if (q) memset((PUCHAR)q + 4, 0, 16); return S_OK; }
int WINAPI shell32_SHHandleUpdateImage(PVOID p) { UNREFERENCED_PARAMETER(p); return -1; }
BOOL WINAPI shell32_SHObjectProperties(HWND h, DWORD t, LPCWSTR o, LPCWSTR p) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(t); UNREFERENCED_PARAMETER(o); UNREFERENCED_PARAMETER(p); return FALSE; }

/* ============================================================ ole32 */
HRESULT WINAPI ole32_CoInitializeEx(PVOID r, DWORD m)
{
    UNREFERENCED_PARAMETER(r);
    PW32_THREAD t = W32CurrentThread();
    if (!t) return E_FAIL;
    if (t->ComInit++) return S_FALSE;
    t->ComMode = (UCHAR)(m & 2);
    return S_OK;
}
HRESULT WINAPI ole32_CoInitialize(PVOID r) { return ole32_CoInitializeEx(r, 2); }
VOID WINAPI ole32_CoUninitialize(VOID) { PW32_THREAD t = W32CurrentThread(); if (t && t->ComInit) t->ComInit--; }
HRESULT WINAPI ole32_OleInitialize(PVOID r) { HRESULT h = ole32_CoInitializeEx(r, 2); return h == S_FALSE ? S_FALSE : S_OK; }
VOID WINAPI ole32_OleUninitialize(VOID) { ole32_CoUninitialize(); }
HRESULT WINAPI ole32_CoInitializeSecurity(PVOID a, LONG b, PVOID c, PVOID d, DWORD e, DWORD f, PVOID g, DWORD h, PVOID i)
{
    UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(b); UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(d); UNREFERENCED_PARAMETER(e);
    UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(g); UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(i);
    return S_OK;
}

static VOID GuidText(REFGUID g, PWCHAR o)
{
    W32Swprintf(o, 39, L"{%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}", g->Data1, g->Data2, g->Data3, g->Data4[0], g->Data4[1],
                g->Data4[2], g->Data4[3], g->Data4[4], g->Data4[5], g->Data4[6], g->Data4[7]);
}

HRESULT WINAPI ole32_CoCreateInstance(REFGUID Clsid, PVOID Outer, DWORD Ctx, REFGUID Iid, PVOID *Out)
{
    UNREFERENCED_PARAMETER(Outer); UNREFERENCED_PARAMETER(Ctx); UNREFERENCED_PARAMETER(Iid);
    if (Out) *Out = NULL;
    if (!Clsid || !Out) return E_POINTER;
    LONG W32SapiCreate(const VOID *Clsid, const VOID *Iid, PVOID *Out);
    HRESULT hr = W32SapiCreate(Clsid, Iid, Out);        /* the Speech API's objects (sapi.c) */
    if (hr != REGDB_E_CLASSNOTREG) return hr;
    WCHAR g[40];
    GuidText(Clsid, g);
    PW32_PROCESS P = W32CurrentProcess();
    DbgPrint("W32: %s asked COM for %S, which ApexOS doesn't have\n", P ? P->Name : "?", g);
    return REGDB_E_CLASSNOTREG;
}
HRESULT WINAPI ole32_CoCreateInstanceEx(REFGUID Clsid, PVOID Outer, DWORD Ctx, PVOID Server, DWORD n, PVOID Results)
{
    UNREFERENCED_PARAMETER(Server);
    typedef struct { REFGUID Iid; PVOID Itf; HRESULT hr; } MQI;
    MQI *r = Results;
    PVOID o;
    HRESULT hr = ole32_CoCreateInstance(Clsid, Outer, Ctx, NULL, &o);
    for (DWORD i = 0; r && i < n; i++) { r[i].Itf = NULL; r[i].hr = hr; }
    if (hr) return hr;
    /* each interface asked for from the one object (QueryInterface), then our own reference let go */
    HRESULT (WINAPI *qi)(PVOID, REFGUID, PVOID *) = (*(PVOID **)o)[0];
    ULONG (WINAPI *rel)(PVOID) = (*(PVOID **)o)[2];
    DWORD got = 0;
    for (DWORD i = 0; r && i < n; i++) { r[i].hr = qi(o, r[i].Iid, &r[i].Itf); if (!r[i].hr) got++; }
    rel(o);
    return got == n ? S_OK : got ? 0x00080012 /* CO_S_NOTALLINTERFACES */ : E_NOINTERFACE;
}
HRESULT WINAPI ole32_CoGetClassObject(REFGUID Clsid, DWORD Ctx, PVOID Info, REFGUID Iid, PVOID *Out)
{
    UNREFERENCED_PARAMETER(Info);
    return ole32_CoCreateInstance(Clsid, NULL, Ctx, Iid, Out);
}
HRESULT WINAPI ole32_CoRegisterClassObject(REFGUID c, PVOID u, DWORD x, DWORD f, PDWORD reg) { UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(u); UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(f); if (reg) *reg = 1; return S_OK; }
HRESULT WINAPI ole32_CoRevokeClassObject(DWORD r) { UNREFERENCED_PARAMETER(r); return S_OK; }
HRESULT WINAPI ole32_CoLockObjectExternal(PVOID u, BOOL l, BOOL r) { UNREFERENCED_PARAMETER(u); UNREFERENCED_PARAMETER(l); UNREFERENCED_PARAMETER(r); return S_OK; }
VOID WINAPI ole32_CoFreeUnusedLibraries(VOID) {}
VOID WINAPI ole32_CoFreeUnusedLibrariesEx(DWORD d, DWORD r) { UNREFERENCED_PARAMETER(d); UNREFERENCED_PARAMETER(r); }
HRESULT WINAPI ole32_CoSetProxyBlanket(PVOID a, DWORD b, DWORD c, PVOID d, DWORD e, DWORD f, PVOID g, DWORD h)
{
    UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(b); UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(d);
    UNREFERENCED_PARAMETER(e); UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(g); UNREFERENCED_PARAMETER(h);
    return S_OK;
}
HRESULT WINAPI ole32_CoCreateGuid(GUID *g)
{
    BOOL WINAPI advapi32_CryptGenRandom(ULONG_PTR p, DWORD n, LPBYTE b);
    if (!g) return E_INVALIDARG;
    advapi32_CryptGenRandom(1, sizeof(GUID), (LPBYTE)g);
    g->Data3 = (g->Data3 & 0x0FFF) | 0x4000;
    g->Data4[0] = (g->Data4[0] & 0x3F) | 0x80;
    return S_OK;
}
int WINAPI ole32_StringFromGUID2(REFGUID g, LPWSTR o, int n)
{
    if (!g || !o || n < 39) return 0;
    GuidText(g, o);
    return 39;
}
HRESULT WINAPI ole32_StringFromCLSID(REFGUID g, LPWSTR *o)
{
    if (!o) return E_INVALIDARG;
    *o = ole32_CoTaskMemAlloc(39 * 2);
    if (!*o) return E_OUTOFMEMORY;
    GuidText(g, *o);
    return S_OK;
}
HRESULT WINAPI ole32_StringFromIID(REFGUID g, LPWSTR *o) { return ole32_StringFromCLSID(g, o); }
static int Hex(WCHAR c) { return c >= L'0' && c <= L'9' ? c - L'0' : (c | 0x20) >= L'a' && (c | 0x20) <= L'f' ? (c | 0x20) - L'a' + 10 : -1; }
static BOOLEAN HexRun(LPCWSTR s, int n, ULONG *v) { *v = 0; for (int i = 0; i < n; i++) { int h = Hex(s[i]); if (h < 0) return FALSE; *v = *v * 16 + h; } return TRUE; }
HRESULT WINAPI ole32_CLSIDFromString(LPCWSTR s, GUID *g)
{
    if (!g) return E_INVALIDARG;
    memset(g, 0, sizeof(*g));
    if (!s) return S_OK;
    ULONG v;
    if (wcslen(s) != 38 || s[0] != L'{' || s[37] != L'}' || s[9] != L'-' || s[14] != L'-' || s[19] != L'-' || s[24] != L'-') return CO_E_CLASSSTRING;
    if (!HexRun(s + 1, 8, &v)) return CO_E_CLASSSTRING;
    g->Data1 = v;
    if (!HexRun(s + 10, 4, &v)) return CO_E_CLASSSTRING;
    g->Data2 = (WORD)v;
    if (!HexRun(s + 15, 4, &v)) return CO_E_CLASSSTRING;
    g->Data3 = (WORD)v;
    if (!HexRun(s + 20, 2, &v)) return CO_E_CLASSSTRING;
    g->Data4[0] = (BYTE)v;
    if (!HexRun(s + 22, 2, &v)) return CO_E_CLASSSTRING;
    g->Data4[1] = (BYTE)v;
    for (int i = 0; i < 6; i++) { if (!HexRun(s + 25 + i * 2, 2, &v)) return CO_E_CLASSSTRING; g->Data4[2 + i] = (BYTE)v; }
    return S_OK;
}
HRESULT WINAPI ole32_IIDFromString(LPCWSTR s, GUID *g) { return ole32_CLSIDFromString(s, g); }
HRESULT WINAPI ole32_CLSIDFromProgID(LPCWSTR p, GUID *g)
{
    BOOLEAN W32SapiProgId(LPCWSTR ProgId, VOID *Clsid);
    if (g && W32SapiProgId(p, g)) return S_OK;
    if (g) memset(g, 0, sizeof(*g));
    return CO_E_CLASSSTRING;
}
BOOL WINAPI ole32_IsEqualGUID(REFGUID a, REFGUID b) { return !memcmp(a, b, sizeof(GUID)); }

/* drag and drop targets: kept per window; the shell offers drops to them (W32DropFiles) */
#define MAX_DROPTARGETS 32
static struct { HWND Wnd; PVOID Target; } DropTargets[MAX_DROPTARGETS];
HRESULT WINAPI ole32_RegisterDragDrop(HWND h, PVOID Target)
{
    if (!W32WndNoErr(h)) return E_INVALIDARG;
    if (!Target) return E_INVALIDARG;
    ULONG f = KiDisableInterrupts();
    HRESULT r = E_OUTOFMEMORY;
    for (int i = 0; i < MAX_DROPTARGETS; i++) if (DropTargets[i].Wnd == h) { r = DRAGDROP_E_ALREADYREGISTERED; goto out; }
    for (int i = 0; i < MAX_DROPTARGETS; i++)
        if (!DropTargets[i].Wnd || !W32WndNoErr(DropTargets[i].Wnd)) { DropTargets[i].Wnd = h; DropTargets[i].Target = Target; r = S_OK; break; }
out:
    KiRestoreInterrupts(f);
    if (r == S_OK) { ULONG (WINAPI **vt)(PVOID) = *(PVOID *)Target; vt[1](Target); }   /* AddRef */
    return r;
}
HRESULT WINAPI ole32_RevokeDragDrop(HWND h)
{
    PVOID t = NULL;
    ULONG f = KiDisableInterrupts();
    for (int i = 0; i < MAX_DROPTARGETS; i++) if (DropTargets[i].Wnd == h) { t = DropTargets[i].Target; DropTargets[i].Wnd = NULL; break; }
    KiRestoreInterrupts(f);
    if (!t) return DRAGDROP_E_NOTREGISTERED;
    ULONG (WINAPI **vt)(PVOID) = *(PVOID *)t;
    vt[2](t);   /* Release */
    return S_OK;
}
PVOID W32DropTargetOf(HWND h)
{
    for (int i = 0; i < MAX_DROPTARGETS; i++) if (DropTargets[i].Wnd == h) return DropTargets[i].Target;
    return NULL;
}
HRESULT WINAPI ole32_DoDragDrop(PVOID Data, PVOID Source, DWORD Ok, PDWORD Effect)
{
    UNREFERENCED_PARAMETER(Data); UNREFERENCED_PARAMETER(Source); UNREFERENCED_PARAMETER(Ok);
    if (Effect) *Effect = 0;
    return DRAGDROP_S_CANCEL;
}
HRESULT WINAPI ole32_OleSetClipboard(PVOID d) { UNREFERENCED_PARAMETER(d); return E_NOTIMPL; }
HRESULT WINAPI ole32_OleGetClipboard(PVOID *d) { if (d) *d = NULL; return E_NOTIMPL; }
HRESULT WINAPI ole32_OleFlushClipboard(VOID) { return S_OK; }
HRESULT WINAPI ole32_OleIsCurrentClipboard(PVOID d) { UNREFERENCED_PARAMETER(d); return S_FALSE; }
typedef struct { DWORD tymed; PVOID Data; PVOID Release; } STGMEDIUM;
VOID WINAPI ole32_ReleaseStgMedium(STGMEDIUM *m)
{
    if (!m) return;
    if (m->Release) { ULONG (WINAPI **vt)(PVOID) = *(PVOID *)m->Release; vt[2](m->Release); }
    else if (m->tymed == 1 && m->Data) kernel32_GlobalFree(m->Data);
    memset(m, 0, sizeof(*m));
}
HRESULT WINAPI ole32_CreateStreamOnHGlobal(HGLOBAL h, BOOL d, PVOID *s) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(d); if (s) *s = NULL; return E_NOTIMPL; }
HRESULT WINAPI ole32_CreateBindCtx(DWORD r, PVOID *b) { UNREFERENCED_PARAMETER(r); if (b) *b = NULL; return E_NOTIMPL; }
HRESULT WINAPI ole32_PropVariantClear(PVOID p) { if (p) memset(p, 0, 16); return S_OK; }
HRESULT WINAPI ole32_OleLoadPicture(PVOID s, LONG n, BOOL r, REFGUID i, PVOID *o) { UNREFERENCED_PARAMETER(s); UNREFERENCED_PARAMETER(n); UNREFERENCED_PARAMETER(r); UNREFERENCED_PARAMETER(i); if (o) *o = NULL; return E_NOTIMPL; }
HRESULT WINAPI ole32_StgCreateDocfile(LPCWSTR n, DWORD m, DWORD r, PVOID *o) { UNREFERENCED_PARAMETER(n); UNREFERENCED_PARAMETER(m); UNREFERENCED_PARAMETER(r); if (o) *o = NULL; return E_NOTIMPL; }
HRESULT WINAPI ole32_StgOpenStorage(LPCWSTR n, PVOID p, DWORD m, PVOID e, DWORD r, PVOID *o) { UNREFERENCED_PARAMETER(n); UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(m); UNREFERENCED_PARAMETER(e); UNREFERENCED_PARAMETER(r); if (o) *o = NULL; return E_NOTIMPL; }

/* ============================================================ oleaut32: BSTRs */
typedef PWCHAR BSTR;
BSTR WINAPI oleaut32_SysAllocStringByteLen(LPCSTR s, UINT n)
{
    PULONG p = W32Alloc(n + 4 + 2);
    if (!p) return NULL;
    p[0] = n;
    if (s) memcpy(p + 1, s, n);
    ((PUCHAR)(p + 1))[n] = 0;
    ((PUCHAR)(p + 1))[n + 1] = 0;
    return (BSTR)(p + 1);
}
BSTR WINAPI oleaut32_SysAllocStringLen(LPCWSTR s, UINT n)
{
    BSTR b = oleaut32_SysAllocStringByteLen(NULL, n * 2);
    if (b && s) memcpy(b, s, n * 2);
    return b;
}
BSTR WINAPI oleaut32_SysAllocString(LPCWSTR s) { return s ? oleaut32_SysAllocStringLen(s, wcslen(s)) : NULL; }
VOID WINAPI oleaut32_SysFreeString(BSTR b) { if (b) W32Free((PULONG)b - 1); }
UINT WINAPI oleaut32_SysStringLen(BSTR b) { return b ? ((PULONG)b)[-1] / 2 : 0; }
UINT WINAPI oleaut32_SysStringByteLen(BSTR b) { return b ? ((PULONG)b)[-1] : 0; }
int WINAPI oleaut32_SysReAllocStringLen(BSTR *b, LPCWSTR s, UINT n)
{
    if (!b) return FALSE;
    BSTR nb = oleaut32_SysAllocStringLen(s, n);
    if (!nb) return FALSE;
    oleaut32_SysFreeString(*b);
    *b = nb;
    return TRUE;
}
int WINAPI oleaut32_SysReAllocString(BSTR *b, LPCWSTR s) { return oleaut32_SysReAllocStringLen(b, s, s ? wcslen(s) : 0); }

/* VARIANTs: the plain kinds */
typedef struct { USHORT vt, r1, r2, r3; union { LONGLONG ll; LONG l; double d; BSTR bstr; PVOID p; } u; } VARIANT;
#define VT_EMPTY 0
#define VT_I4 3
#define VT_BSTR 8
#define VT_DISPATCH 9
#define VT_UNKNOWN 13
#define VT_BYREF 0x4000
#define VT_ARRAY 0x2000
#define DISP_E_TYPEMISMATCH ((HRESULT)0x80020005)
VOID WINAPI oleaut32_VariantInit(VARIANT *v) { if (v) { v->vt = VT_EMPTY; v->r1 = v->r2 = v->r3 = 0; } }
HRESULT WINAPI oleaut32_VariantClear(VARIANT *v)
{
    if (!v) return E_INVALIDARG;
    if (!(v->vt & VT_BYREF)) {
        if (v->vt == VT_BSTR) oleaut32_SysFreeString(v->u.bstr);
        else if ((v->vt == VT_DISPATCH || v->vt == VT_UNKNOWN) && v->u.p) { ULONG (WINAPI **vt)(PVOID) = *(PVOID *)v->u.p; vt[2](v->u.p); }
    }
    v->vt = VT_EMPTY;
    return S_OK;
}
HRESULT WINAPI oleaut32_VariantCopy(VARIANT *d, const VARIANT *s)
{
    if (!d || !s) return E_INVALIDARG;
    if (d != s) oleaut32_VariantClear(d);
    *d = *s;
    if (s->vt == VT_BSTR) d->u.bstr = oleaut32_SysAllocStringByteLen((LPCSTR)s->u.bstr, oleaut32_SysStringByteLen(s->u.bstr));
    else if ((s->vt == VT_DISPATCH || s->vt == VT_UNKNOWN) && s->u.p) { ULONG (WINAPI **vt)(PVOID) = *(PVOID *)s->u.p; vt[1](s->u.p); }
    return S_OK;
}
HRESULT WINAPI oleaut32_VariantChangeType(VARIANT *d, const VARIANT *s, USHORT f, USHORT vt)
{
    UNREFERENCED_PARAMETER(f);
    if (!d || !s) return E_INVALIDARG;
    if (s->vt == vt) return oleaut32_VariantCopy(d, s);
    if (vt == VT_BSTR && s->vt == VT_I4) {
        WCHAR t[16];
        W32Swprintf(t, 16, L"%d", s->u.l);
        VARIANT r = { VT_BSTR, 0, 0, 0, { 0 } };
        r.u.bstr = oleaut32_SysAllocString(t);
        if (d == s) oleaut32_VariantClear(d);
        *d = r;
        return S_OK;
    }
    if (vt == VT_I4 && s->vt == VT_BSTR) {
        LONG v = 0;
        for (PWCHAR p = s->u.bstr; p && *p >= L'0' && *p <= L'9'; p++) v = v * 10 + (*p - L'0');
        if (d == s) oleaut32_VariantClear(d);
        d->vt = VT_I4;
        d->u.l = v;
        return S_OK;
    }
    return DISP_E_TYPEMISMATCH;
}
HRESULT WINAPI oleaut32_VariantChangeTypeEx(VARIANT *d, const VARIANT *s, DWORD l, USHORT f, USHORT vt) { UNREFERENCED_PARAMETER(l); return oleaut32_VariantChangeType(d, s, f, vt); }
HRESULT WINAPI oleaut32_LoadTypeLib(LPCWSTR f, PVOID *o) { UNREFERENCED_PARAMETER(f); if (o) *o = NULL; return E_NOTIMPL; }
HRESULT WINAPI oleaut32_LoadRegTypeLib(REFGUID g, WORD a, WORD b, DWORD l, PVOID *o) { UNREFERENCED_PARAMETER(g); UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(b); UNREFERENCED_PARAMETER(l); if (o) *o = NULL; return E_NOTIMPL; }
HRESULT WINAPI oleaut32_RegisterTypeLib(PVOID t, LPCWSTR p, LPCWSTR h) { UNREFERENCED_PARAMETER(t); UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(h); return S_OK; }
HRESULT WINAPI oleaut32_GetErrorInfo(DWORD r, PVOID *o) { UNREFERENCED_PARAMETER(r); if (o) *o = NULL; return S_FALSE; }
HRESULT WINAPI oleaut32_SetErrorInfo(DWORD r, PVOID o) { UNREFERENCED_PARAMETER(r); UNREFERENCED_PARAMETER(o); return S_OK; }
HRESULT WINAPI oleaut32_CreateErrorInfo(PVOID *o) { if (o) *o = NULL; return E_NOTIMPL; }
HRESULT WINAPI oleaut32_OleLoadPicture(PVOID s, LONG n, BOOL r, REFGUID i, PVOID *o) { return ole32_OleLoadPicture(s, n, r, i, o); }

/* ============================================================ version */
typedef struct { USHORT wLength, wValueLength, wType; WCHAR szKey[1]; } VSBLOCK;
#define ALIGN4(p) ((PUCHAR)(((ULONG_PTR)(p) + 3) & ~(ULONG_PTR)3))

DWORD WINAPI version_GetFileVersionInfoSizeW(LPCWSTR File, LPDWORD Handle)
{
    if (Handle) *Handle = 0;
    ULONG size;
    PVOID r = File ? W32FileResource(File, (LPCWSTR)1, (LPCWSTR)16, &size) : NULL;
    if (!r) { W32SetLastError(1812 /* ERROR_RESOURCE_DATA_NOT_FOUND */); return 0; }
    W32Free(r);
    /* room for the ANSI copies VerQueryValueA makes, as Windows does */
    return size * 3;
}
DWORD WINAPI version_GetFileVersionInfoSizeA(LPCSTR File, LPDWORD Handle) { PWCHAR w = WideOf(File); DWORD r = version_GetFileVersionInfoSizeW(w, Handle); W32Free(w); return r; }
BOOL WINAPI version_GetFileVersionInfoW(LPCWSTR File, DWORD Handle, DWORD Len, PVOID Data)
{
    UNREFERENCED_PARAMETER(Handle);
    ULONG size;
    PVOID r = File ? W32FileResource(File, (LPCWSTR)1, (LPCWSTR)16, &size) : NULL;
    if (!r || !Data) { W32Free(r); W32SetLastError(1812); return FALSE; }
    memset(Data, 0, Len);
    memcpy(Data, r, MIN(size, Len));
    W32Free(r);
    return TRUE;
}
BOOL WINAPI version_GetFileVersionInfoA(LPCSTR File, DWORD Handle, DWORD Len, PVOID Data) { PWCHAR w = WideOf(File); BOOL r = version_GetFileVersionInfoW(w, Handle, Len, Data); W32Free(w); return r; }
DWORD WINAPI version_GetFileVersionInfoSizeExW(DWORD f, LPCWSTR File, LPDWORD h) { UNREFERENCED_PARAMETER(f); return version_GetFileVersionInfoSizeW(File, h); }
BOOL WINAPI version_GetFileVersionInfoExW(DWORD f, LPCWSTR File, DWORD h, DWORD l, PVOID d) { UNREFERENCED_PARAMETER(f); return version_GetFileVersionInfoW(File, h, l, d); }

/* "\", "\VarFileInfo\Translation", "\StringFileInfo\040904b0\ProductName" */
static BOOLEAN VerFind(PUCHAR Block, LPCWSTR Path, PVOID *Out, UINT *Len, PUCHAR End)
{
    while (*Path == L'\\') Path++;
    VSBLOCK *b = (VSBLOCK *)Block;
    if (!*Path) {
        PUCHAR v = ALIGN4((PUCHAR)b->szKey + (wcslen(b->szKey) + 1) * 2);
        *Out = v;
        *Len = b->wValueLength;
        return TRUE;
    }
    LPCWSTR e = Path;
    while (*e && *e != L'\\') e++;
    ULONG n = (ULONG)(e - Path);
    PUCHAR v = ALIGN4((PUCHAR)b->szKey + (wcslen(b->szKey) + 1) * 2);
    PUCHAR child = ALIGN4(v + (b->wType ? b->wValueLength * 2 : b->wValueLength));
    PUCHAR blockEnd = MIN(Block + b->wLength, End);
    while (child + 6 < blockEnd) {
        VSBLOCK *c = (VSBLOCK *)child;
        if (!c->wLength) break;
        if (wcslen(c->szKey) == n && !_wcsnicmp(c->szKey, Path, n)) return VerFind(child, e, Out, Len, End);
        child = ALIGN4(child + c->wLength);
    }
    return FALSE;
}
BOOL WINAPI version_VerQueryValueW(LPCVOID Data, LPCWSTR Sub, PVOID *Out, PUINT Len)
{
    if (!Data || !Sub || !Out) return FALSE;
    UINT l;
    VSBLOCK *root = (VSBLOCK *)Data;
    if (!VerFind((PUCHAR)Data, Sub, Out, &l, (PUCHAR)Data + root->wLength)) { *Out = NULL; if (Len) *Len = 0; return FALSE; }
    if (Len) *Len = l;
    return TRUE;
}
BOOL WINAPI version_VerQueryValueA(LPCVOID Data, LPCSTR Sub, PVOID *Out, PUINT Len)
{
    if (!Data || !Sub || !Out) return FALSE;
    WCHAR w[256];
    W32AtoW(w, ARRAYSIZE(w), Sub, -1);
    UINT l;
    if (!version_VerQueryValueW(Data, w, Out, &l)) return FALSE;
    /* strings come back ANSI: converted into the spare room after the block */
    if (!_wcsnicmp(w, L"\\StringFileInfo", 15) && *Out) {
        VSBLOCK *root = (VSBLOCK *)Data;
        PCHAR spare = (PCHAR)Data + root->wLength + ((PUCHAR)*Out - (PUCHAR)Data) / 2;
        int n = W32WtoA(spare, l * 2 + 1, *Out, l ? (LONG)l : -1);
        if (l && spare[n - 1]) spare[n] = 0;
        *Out = spare;
        l = strlen(spare) + 1;
    }
    if (Len) *Len = l;
    return TRUE;
}
DWORD WINAPI version_VerLanguageNameW(DWORD l, LPWSTR o, DWORD n) { UNREFERENCED_PARAMETER(l); if (o && n > 16) { wcscpy(o, L"English (United States)"); return 23; } return 0; }
DWORD WINAPI version_VerLanguageNameA(DWORD l, LPSTR o, DWORD n) { UNREFERENCED_PARAMETER(l); if (o && n > 24) { strcpy(o, "English (United States)"); return 23; } return 0; }
DWORD WINAPI version_VerFindFileA(DWORD f, LPSTR a, LPSTR b, LPSTR c, LPSTR d, PUINT e, LPSTR g, PUINT h)
{
    UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(b); UNREFERENCED_PARAMETER(c);
    if (d && e && *e) { d[0] = 0; *e = 1; }
    if (g && h && *h) { g[0] = 0; *h = 1; }
    return 0;
}
DWORD WINAPI version_VerInstallFileA(DWORD f, LPSTR a, LPSTR b, LPSTR c, LPSTR d, LPSTR e, LPSTR g, PUINT h)
{
    UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(e); UNREFERENCED_PARAMETER(g); UNREFERENCED_PARAMETER(h);
    WCHAR s[MAX_PATH], t[MAX_PATH], x[MAX_PATH];
    W32AtoW(x, MAX_PATH, c, -1);
    W32Swprintf(s, MAX_PATH, L"%S\\%S", c, a);
    W32Swprintf(t, MAX_PATH, L"%S\\%S", d, b);
    UNREFERENCED_PARAMETER(x);
    return kernel32_CopyFileW(s, t, FALSE) ? 0 : 0x4;
}
