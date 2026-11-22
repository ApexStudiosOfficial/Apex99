/*
 * k32file.c - kernel32: files, folders, drives, file mappings and INI files.
 */
#include "w32.h"

#define GENERIC_READ        0x80000000
#define GENERIC_WRITE       0x40000000
#define CREATE_NEW          1
#define CREATE_ALWAYS       2
#define OPEN_EXISTING       3
#define OPEN_ALWAYS         4
#define TRUNCATE_EXISTING   5
#define FILE_FLAG_BACKUP_SEMANTICS 0x02000000
#define FILE_FLAG_DELETE_ON_CLOSE  0x04000000
#define FILE_TYPE_UNKNOWN   0
#define FILE_TYPE_DISK      1
#define FILE_TYPE_CHAR      2
#define FILE_BEGIN          0
#define FILE_CURRENT        1
#define FILE_END            2
#define INVALID_FILE_ATTRIBUTES 0xFFFFFFFF
#define INVALID_SET_FILE_POINTER 0xFFFFFFFF
#define INVALID_FILE_SIZE   0xFFFFFFFF
#define W32_FILE_ATTRIBUTE_TEMPORARY 0x100

typedef struct {
    DWORD dwFileAttributes; FILETIME ftCreationTime, ftLastAccessTime, ftLastWriteTime; DWORD nFileSizeHigh, nFileSizeLow,
    dwReserved0, dwReserved1; WCHAR cFileName[MAX_PATH]; WCHAR cAlternateFileName[14];
} WIN32_FIND_DATAW;
typedef struct {
    DWORD dwFileAttributes; FILETIME ftCreationTime, ftLastAccessTime, ftLastWriteTime; DWORD nFileSizeHigh, nFileSizeLow,
    dwReserved0, dwReserved1; CHAR cFileName[MAX_PATH]; CHAR cAlternateFileName[14];
} WIN32_FIND_DATAA;
typedef struct { DWORD dwFileAttributes; FILETIME ftCreationTime, ftLastAccessTime, ftLastWriteTime; DWORD nFileSizeHigh, nFileSizeLow; } WIN32_FILE_ATTRIBUTE_DATA;
typedef struct {
    DWORD dwFileAttributes; FILETIME ftCreationTime, ftLastAccessTime, ftLastWriteTime; DWORD dwVolumeSerialNumber, nFileSizeHigh,
    nFileSizeLow, nNumberOfLinks, nFileIndexHigh, nFileIndexLow;
} BY_HANDLE_FILE_INFORMATION;

HANDLE W32ConsoleHandle(DWORD Which);           /* w32con.c */
BOOL   W32ConsoleWriteHandle(PW32_OBJECT o, LPCVOID Buf, DWORD n, LPDWORD Written, BOOLEAN Unicode);
BOOL   W32ConsoleReadHandle(PW32_OBJECT o, LPVOID Buf, DWORD n, LPDWORD Read, BOOLEAN Unicode);

static PW32_PROCESS Proc(VOID) { return W32CurrentProcess(); }

static BOOLEAN Full(LPCWSTR In, PWCHAR Out)
{
    if (!In) { W32SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    return W32FullPath(Proc(), In, Out, MAX_PATH);
}

/* ------------------------------------------------------------ opening */
HANDLE WINAPI kernel32_CreateFileW(LPCWSTR Name, DWORD Access, DWORD Share, LPSECURITY_ATTRIBUTES sa, DWORD Disp, DWORD Flags, HANDLE Template)
{
    UNREFERENCED_PARAMETER(Share); UNREFERENCED_PARAMETER(sa); UNREFERENCED_PARAMETER(Template);
    if (!Name || !*Name) { W32SetLastError(ERROR_PATH_NOT_FOUND); return INVALID_HANDLE_VALUE; }
    /* devices */
    LPCWSTR dev = Name;
    if (!wcsncmp(dev, L"\\\\.\\", 4)) dev += 4;
    if (!_wcsicmp(dev, L"CONIN$") || (!_wcsicmp(dev, L"CON") && !(Access & GENERIC_WRITE))) return W32ConsoleHandle((DWORD)-10);
    if (!_wcsicmp(dev, L"CONOUT$") || !_wcsicmp(dev, L"CON")) return W32ConsoleHandle((DWORD)-11);
    if (!_wcsicmp(dev, L"NUL")) {
        PW32_OBJECT o = W32NewObject(W32H_CONSOLE_OUT);
        if (!o) return INVALID_HANDLE_VALUE;
        wcscpy(o->Name, L"NUL");
        return W32NewHandle(o) ?: INVALID_HANDLE_VALUE;
    }
    if (Name != dev) {           /* \\.\PhysicalDrive0 and friends */
        W32SetLastError(ERROR_ACCESS_DENIED);
        return INVALID_HANDLE_VALUE;
    }
    WCHAR path[MAX_PATH];
    if (!Full(Name, path)) return INVALID_HANDLE_VALUE;
    ULONG disp;
    switch (Disp) {
    case CREATE_NEW: disp = FILE_CREATE; break;
    case CREATE_ALWAYS: disp = FILE_OVERWRITE_IF; break;
    case OPEN_EXISTING: disp = FILE_OPEN; break;
    case OPEN_ALWAYS: disp = FILE_OPEN_IF; break;
    case TRUNCATE_EXISTING: disp = FILE_OVERWRITE; break;
    default: W32SetLastError(ERROR_INVALID_PARAMETER); return INVALID_HANDLE_VALUE;
    }
    HANDLE h;
    IO_STATUS_BLOCK io;
    memset(&io, 0, sizeof(io));
    ULONG opts = (Flags & FILE_FLAG_BACKUP_SEMANTICS) ? 0 : FILE_NON_DIRECTORY_FILE;
    ULONG attrs = (Flags & 0xFFFF) ? (Flags & 0x27) | FILE_ATTRIBUTE_ARCHIVE : FILE_ATTRIBUTE_ARCHIVE;
    NTSTATUS st = ZwCreateFile(&h, path, disp, opts, attrs, &io);
    if (!NT_SUCCESS(st)) {
        DWORD e = W32ErrorFromStatus(st);
        if (st == STATUS_OBJECT_NAME_COLLISION) e = ERROR_FILE_EXISTS;
        W32SetLastError(e);
        W32LOG("W32: CreateFile(%S, %x, %u): %x\n", path, Access, Disp, st);
        return INVALID_HANDLE_VALUE;
    }
    PW32_OBJECT o = W32NewObject(W32H_FILE);
    if (!o) { ZwClose(h); W32SetLastError(ERROR_NOT_ENOUGH_MEMORY); return INVALID_HANDLE_VALUE; }
    o->File.Zw = h;
    o->File.Access = Access;
    o->File.DeleteOnClose = (Flags & FILE_FLAG_DELETE_ON_CLOSE) != 0;
    wcscpy(o->File.Path, path);
    FILE_STANDARD_INFORMATION si;
    if (NT_SUCCESS(ZwQueryInformationFile(h, &si, sizeof(si), FileStandardInformation))) o->File.Dir = si.Directory;
    HANDLE r = W32NewHandle(o);
    if (!r) return INVALID_HANDLE_VALUE;
    /* CREATE_ALWAYS and OPEN_ALWAYS say whether the file was there */
    W32SetLastError(((Disp == CREATE_ALWAYS || Disp == OPEN_ALWAYS) && io.Information != FILE_CREATED) ? ERROR_ALREADY_EXISTS : 0);
    return r;
}
HANDLE WINAPI kernel32_CreateFileA(LPCSTR Name, DWORD Access, DWORD Share, LPSECURITY_ATTRIBUTES sa, DWORD Disp, DWORD Flags, HANDLE Template)
{
    WCHAR w[MAX_PATH];
    if (!Name) { W32SetLastError(ERROR_PATH_NOT_FOUND); return INVALID_HANDLE_VALUE; }
    W32AtoW(w, MAX_PATH, Name, -1);
    return kernel32_CreateFileW(w, Access, Share, sa, Disp, Flags, Template);
}

/* the old 16-bit-style calls */
#define OF_READ         0x0000
#define OF_WRITE        0x0001
#define OF_READWRITE    0x0002
#define OF_CREATE       0x1000
#define OF_EXIST        0x4000
#define OF_DELETE       0x0200
typedef struct { BYTE cBytes, fFixedDisk; WORD nErrCode, Reserved1, Reserved2; CHAR szPathName[128]; } OFSTRUCT;
HANDLE WINAPI kernel32_OpenFile(LPCSTR Name, OFSTRUCT *of, UINT Style)
{
    if (of) { memset(of, 0, sizeof(*of)); of->cBytes = sizeof(*of); strncpy(of->szPathName, Name, 127); }
    if (Style & OF_DELETE) {
        WCHAR w[MAX_PATH], p[MAX_PATH];
        W32AtoW(w, MAX_PATH, Name, -1);
        if (!Full(w, p) || !NT_SUCCESS(ZwDeleteFile(p))) return (HANDLE)(LONG_PTR)-1;
        return (HANDLE)1;
    }
    DWORD acc = (Style & 3) == OF_WRITE ? GENERIC_WRITE : (Style & 3) == OF_READWRITE ? GENERIC_READ | GENERIC_WRITE : GENERIC_READ;
    HANDLE h = kernel32_CreateFileA(Name, acc, 3, NULL, (Style & OF_CREATE) ? CREATE_ALWAYS : OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) { if (of) of->nErrCode = (WORD)W32GetLastError(); return (HANDLE)(LONG_PTR)-1; }
    if (Style & OF_EXIST) { W32CloseHandle(h); return (HANDLE)1; }
    return h;
}
int WINAPI kernel32__lopen(LPCSTR Name, int Mode) { HANDLE h = kernel32_OpenFile(Name, NULL, Mode); return (int)(LONG_PTR)h; }
int WINAPI kernel32__lcreat(LPCSTR Name, int Attr) { UNREFERENCED_PARAMETER(Attr); HANDLE h = kernel32_CreateFileA(Name, GENERIC_READ | GENERIC_WRITE, 3, NULL, CREATE_ALWAYS, 0, NULL); return (int)(LONG_PTR)h; }

static PW32_OBJECT FileObj(HANDLE h)
{
    PW32_OBJECT o = W32Ref(h, W32H_FREE);
    if (o && o->Type != W32H_FILE && o->Type != W32H_CONSOLE_IN && o->Type != W32H_CONSOLE_OUT) {
        W32DerefObject(o);
        W32SetLastError(ERROR_INVALID_HANDLE);
        return NULL;
    }
    return o;
}

/* ------------------------------------------------------------ reading and writing */
#define BOUNCE 0x10000
BOOL WINAPI kernel32_ReadFile(HANDLE h, LPVOID Buf, DWORD n, LPDWORD Read, LPOVERLAPPED ov)
{
    if (Read) *Read = 0;
    PW32_OBJECT o = FileObj(h);
    if (!o) return FALSE;
    if (o->Type == W32H_CONSOLE_IN) { BOOL r = W32ConsoleReadHandle(o, Buf, n, Read, FALSE); W32DerefObject(o); return r; }
    if (o->Type == W32H_CONSOLE_OUT) { W32DerefObject(o); return TRUE; }
    if (o->File.Dir) { W32DerefObject(o); W32SetLastError(ERROR_ACCESS_DENIED); return FALSE; }
    LONGLONG pos = ov ? ((LONGLONG)ov->OffsetHigh << 32 | ov->Offset) : o->File.Pos;
    /* through a bounce buffer: the disk drivers want memory they can find physically */
    PUCHAR bounce = ExAllocatePoolWithTag(NonPagedPool, MIN(n, (DWORD)BOUNCE) + 16, 'nB23');
    DWORD total = 0;
    BOOL ok = TRUE;
    while (bounce && total < n) {
        ULONG chunk = MIN(n - total, (DWORD)BOUNCE), got = 0;
        LARGE_INTEGER off;
        off.QuadPart = pos + total;
        NTSTATUS st = ZwReadFile(o->File.Zw, bounce, chunk, &off, &got);
        if (st == STATUS_END_OF_FILE) break;
        if (!NT_SUCCESS(st)) { W32SetLastError(W32ErrorFromStatus(st)); ok = FALSE; break; }
        memcpy((PUCHAR)Buf + total, bounce, got);
        total += got;
        if (got < chunk) break;
    }
    if (!bounce) { ok = FALSE; W32SetLastError(ERROR_NOT_ENOUGH_MEMORY); }
    if (bounce) ExFreePool(bounce);
    if (!ov) o->File.Pos = pos + total;
    else { ov->Internal = 0; ov->InternalHigh = total; if (ov->hEvent) { PW32_OBJECT e = W32Ref(ov->hEvent, W32H_EVENT); if (e) { KeSetEvent(&e->Event.Event, 0, FALSE); W32DerefObject(e); } } }
    if (Read) *Read = total;
    W32DerefObject(o);
    return ok;
}

BOOL WINAPI kernel32_WriteFile(HANDLE h, LPCVOID Buf, DWORD n, LPDWORD Written, LPOVERLAPPED ov)
{
    if (Written) *Written = 0;
    PW32_OBJECT o = FileObj(h);
    if (!o) return FALSE;
    if (o->Type == W32H_CONSOLE_OUT) {
        BOOL r = !wcscmp(o->Name, L"NUL") ? TRUE : W32ConsoleWriteHandle(o, Buf, n, Written, FALSE);
        if (Written && !wcscmp(o->Name, L"NUL")) *Written = n;
        W32DerefObject(o);
        return r;
    }
    if (o->Type == W32H_CONSOLE_IN || o->File.Dir) { W32DerefObject(o); W32SetLastError(ERROR_ACCESS_DENIED); return FALSE; }
    LONGLONG pos = ov ? ((LONGLONG)ov->OffsetHigh << 32 | ov->Offset) : o->File.Pos;
    if (o->File.Append && !ov) {
        FILE_STANDARD_INFORMATION si;
        if (NT_SUCCESS(ZwQueryInformationFile(o->File.Zw, &si, sizeof(si), FileStandardInformation))) pos = si.EndOfFile.QuadPart;
    }
    PUCHAR bounce = ExAllocatePoolWithTag(NonPagedPool, MIN(n, (DWORD)BOUNCE) + 16, 'nB23');
    DWORD total = 0;
    BOOL ok = bounce != NULL;
    while (bounce && total < n) {
        ULONG chunk = MIN(n - total, (DWORD)BOUNCE), done = 0;
        memcpy(bounce, (const UCHAR *)Buf + total, chunk);
        LARGE_INTEGER off;
        off.QuadPart = pos + total;
        NTSTATUS st = ZwWriteFile(o->File.Zw, bounce, chunk, &off, &done);
        if (!NT_SUCCESS(st)) { W32SetLastError(W32ErrorFromStatus(st)); ok = FALSE; break; }
        total += done;
        if (done < chunk) { W32SetLastError(ERROR_DISK_FULL); ok = FALSE; break; }
    }
    if (bounce) ExFreePool(bounce);
    else W32SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    if (!ov) o->File.Pos = pos + total;
    if (Written) *Written = total;
    W32DerefObject(o);
    return ok;
}
BOOL WINAPI kernel32_ReadFileEx(HANDLE h, LPVOID b, DWORD n, LPOVERLAPPED ov, PVOID cb)
{
    DWORD got;
    BOOL r = kernel32_ReadFile(h, b, n, &got, ov);
    if (cb) ((VOID (WINAPI *)(DWORD, DWORD, LPOVERLAPPED))cb)(r ? 0 : W32GetLastError(), got, ov);
    return r;
}
BOOL WINAPI kernel32_WriteFileEx(HANDLE h, LPCVOID b, DWORD n, LPOVERLAPPED ov, PVOID cb)
{
    DWORD done;
    BOOL r = kernel32_WriteFile(h, b, n, &done, ov);
    if (cb) ((VOID (WINAPI *)(DWORD, DWORD, LPOVERLAPPED))cb)(r ? 0 : W32GetLastError(), done, ov);
    return r;
}
BOOL WINAPI kernel32_GetOverlappedResult(HANDLE h, LPOVERLAPPED ov, LPDWORD n, BOOL w) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(w); *n = ov->InternalHigh; return TRUE; }
BOOL WINAPI kernel32_CancelIo(HANDLE h) { UNREFERENCED_PARAMETER(h); return TRUE; }
LONG WINAPI kernel32__lread(HANDLE h, LPVOID b, UINT n) { DWORD got; return kernel32_ReadFile(h, b, n, &got, NULL) ? (LONG)got : -1; }
UINT WINAPI kernel32__lwrite(HANDLE h, LPCSTR b, UINT n) { DWORD done; return kernel32_WriteFile(h, b, n, &done, NULL) ? done : (UINT)-1; }
LONG WINAPI kernel32__hread(HANDLE h, LPVOID b, LONG n) { return kernel32__lread(h, b, n); }
LONG WINAPI kernel32__hwrite(HANDLE h, LPCSTR b, LONG n) { return kernel32__lwrite(h, b, n); }
HANDLE WINAPI kernel32__lclose(HANDLE h) { return W32CloseHandle(h) ? NULL : (HANDLE)(LONG_PTR)-1; }

static LONGLONG FileSize(PW32_OBJECT o)
{
    FILE_STANDARD_INFORMATION si;
    if (!NT_SUCCESS(ZwQueryInformationFile(o->File.Zw, &si, sizeof(si), FileStandardInformation))) return -1;
    return si.EndOfFile.QuadPart;
}

BOOL WINAPI kernel32_SetFilePointerEx(HANDLE h, LARGE_INTEGER Move, LARGE_INTEGER *New, DWORD Method)
{
    PW32_OBJECT o = FileObj(h);
    if (!o) return FALSE;
    if (o->Type != W32H_FILE) { W32DerefObject(o); if (New) New->QuadPart = 0; return TRUE; }
    LONGLONG base = Method == FILE_BEGIN ? 0 : Method == FILE_CURRENT ? o->File.Pos : FileSize(o);
    LONGLONG pos = base + Move.QuadPart;
    if (pos < 0) { W32DerefObject(o); W32SetLastError(131); return FALSE; }    /* ERROR_NEGATIVE_SEEK */
    o->File.Pos = pos;
    if (New) New->QuadPart = pos;
    W32DerefObject(o);
    return TRUE;
}
DWORD WINAPI kernel32_SetFilePointer(HANDLE h, LONG Low, PLONG High, DWORD Method)
{
    LARGE_INTEGER m, n;
    m.QuadPart = High ? ((LONGLONG)*High << 32) | (ULONG)Low : Low;
    if (!kernel32_SetFilePointerEx(h, m, &n, Method)) return INVALID_SET_FILE_POINTER;
    if (High) *High = n.HighPart;
    W32SetLastError(0);
    return n.LowPart;
}
LONG WINAPI kernel32__llseek(HANDLE h, LONG Off, int Origin) { return (LONG)kernel32_SetFilePointer(h, Off, NULL, Origin); }
BOOL WINAPI kernel32_GetFileSizeEx(HANDLE h, LARGE_INTEGER *Size)
{
    PW32_OBJECT o = FileObj(h);
    if (!o) return FALSE;
    Size->QuadPart = o->Type == W32H_FILE ? FileSize(o) : 0;
    W32DerefObject(o);
    return Size->QuadPart >= 0;
}
DWORD WINAPI kernel32_GetFileSize(HANDLE h, LPDWORD High)
{
    LARGE_INTEGER s;
    if (!kernel32_GetFileSizeEx(h, &s)) return INVALID_FILE_SIZE;
    if (High) *High = s.HighPart;
    W32SetLastError(0);
    return s.LowPart;
}
BOOL WINAPI kernel32_SetEndOfFile(HANDLE h)
{
    PW32_OBJECT o = FileObj(h);
    if (!o) return FALSE;
    FILE_END_OF_FILE_INFORMATION e;
    e.EndOfFile.QuadPart = o->File.Pos;
    NTSTATUS st = o->Type == W32H_FILE ? ZwSetInformationFile(o->File.Zw, &e, sizeof(e), FileEndOfFileInformation) : STATUS_SUCCESS;
    W32DerefObject(o);
    if (!NT_SUCCESS(st)) { W32SetLastError(W32ErrorFromStatus(st)); return FALSE; }
    return TRUE;
}
BOOL WINAPI kernel32_FlushFileBuffers(HANDLE h)
{
    PW32_OBJECT o = FileObj(h);
    if (!o) return FALSE;
    if (o->Type == W32H_FILE) ZwFlushBuffersFile(o->File.Zw);
    W32DerefObject(o);
    return TRUE;
}
DWORD WINAPI kernel32_GetFileType(HANDLE h)
{
    PW32_OBJECT o = W32Ref(h, W32H_FREE);
    if (!o) return FILE_TYPE_UNKNOWN;
    DWORD t = o->Type == W32H_FILE ? FILE_TYPE_DISK : (o->Type == W32H_CONSOLE_IN || o->Type == W32H_CONSOLE_OUT) ? FILE_TYPE_CHAR : FILE_TYPE_UNKNOWN;
    W32DerefObject(o);
    W32SetLastError(0);
    return t;
}
BOOL WINAPI kernel32_LockFile(HANDLE h, DWORD a, DWORD b, DWORD c, DWORD d) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(b); UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(d); return TRUE; }
BOOL WINAPI kernel32_UnlockFile(HANDLE h, DWORD a, DWORD b, DWORD c, DWORD d) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(b); UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(d); return TRUE; }
BOOL WINAPI kernel32_LockFileEx(HANDLE h, DWORD f, DWORD r, DWORD l, DWORD hi, LPOVERLAPPED o) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(r); UNREFERENCED_PARAMETER(l); UNREFERENCED_PARAMETER(hi); UNREFERENCED_PARAMETER(o); return TRUE; }
BOOL WINAPI kernel32_UnlockFileEx(HANDLE h, DWORD r, DWORD l, DWORD hi, LPOVERLAPPED o) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(r); UNREFERENCED_PARAMETER(l); UNREFERENCED_PARAMETER(hi); UNREFERENCED_PARAMETER(o); return TRUE; }
BOOL WINAPI kernel32_DeviceIoControl(HANDLE h, DWORD c, LPVOID i, DWORD in, LPVOID o, DWORD on, LPDWORD r, LPOVERLAPPED ov)
{
    UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(in);
    UNREFERENCED_PARAMETER(o); UNREFERENCED_PARAMETER(on); UNREFERENCED_PARAMETER(ov);
    if (r) *r = 0;
    W32SetLastError(ERROR_NOT_SUPPORTED);
    return FALSE;
}

static BOOL FileTimes(HANDLE h, LPFILETIME c, LPFILETIME a, LPFILETIME w, BOOLEAN Set)
{
    PW32_OBJECT o = FileObj(h);
    if (!o) return FALSE;
    if (o->Type != W32H_FILE) { W32DerefObject(o); return FALSE; }
    FILE_BASIC_INFORMATION bi;
    NTSTATUS st = ZwQueryInformationFile(o->File.Zw, &bi, sizeof(bi), FileBasicInformation);
    if (NT_SUCCESS(st)) {
        if (!Set) {
            if (c) W32FileTimeFromNt(bi.CreationTime, c);
            if (a) W32FileTimeFromNt(bi.LastAccessTime, a);
            if (w) W32FileTimeFromNt(bi.LastWriteTime, w);
        } else {
            if (c) bi.CreationTime.QuadPart = W32NtFromFileTime(c);
            if (a) bi.LastAccessTime.QuadPart = W32NtFromFileTime(a);
            if (w) bi.LastWriteTime.QuadPart = W32NtFromFileTime(w);
            st = ZwSetInformationFile(o->File.Zw, &bi, sizeof(bi), FileBasicInformation);
        }
    }
    W32DerefObject(o);
    if (!NT_SUCCESS(st)) { W32SetLastError(W32ErrorFromStatus(st)); return FALSE; }
    return TRUE;
}
BOOL WINAPI kernel32_GetFileTime(HANDLE h, LPFILETIME c, LPFILETIME a, LPFILETIME w) { return FileTimes(h, c, a, w, FALSE); }
BOOL WINAPI kernel32_SetFileTime(HANDLE h, const FILETIME *c, const FILETIME *a, const FILETIME *w) { return FileTimes(h, (LPFILETIME)c, (LPFILETIME)a, (LPFILETIME)w, TRUE); }
BOOL WINAPI kernel32_GetFileInformationByHandle(HANDLE h, BY_HANDLE_FILE_INFORMATION *i)
{
    PW32_OBJECT o = FileObj(h);
    if (!o) return FALSE;
    memset(i, 0, sizeof(*i));
    if (o->Type == W32H_FILE) {
        FILE_BASIC_INFORMATION bi;
        FILE_STANDARD_INFORMATION si;
        if (NT_SUCCESS(ZwQueryInformationFile(o->File.Zw, &bi, sizeof(bi), FileBasicInformation))) {
            i->dwFileAttributes = bi.FileAttributes ? bi.FileAttributes : FILE_ATTRIBUTE_NORMAL;
            W32FileTimeFromNt(bi.CreationTime, &i->ftCreationTime);
            W32FileTimeFromNt(bi.LastAccessTime, &i->ftLastAccessTime);
            W32FileTimeFromNt(bi.LastWriteTime, &i->ftLastWriteTime);
        }
        if (NT_SUCCESS(ZwQueryInformationFile(o->File.Zw, &si, sizeof(si), FileStandardInformation))) {
            i->nFileSizeLow = si.EndOfFile.LowPart;
            i->nFileSizeHigh = si.EndOfFile.HighPart;
        }
        i->nNumberOfLinks = 1;
        i->dwVolumeSerialNumber = 0x1A2B3C4D;
        ULONG hash = 0;
        for (PWCHAR c = o->File.Path; *c; c++) hash = hash * 31 + W32Upper(*c);
        i->nFileIndexLow = hash;
    }
    W32DerefObject(o);
    return TRUE;
}

/* ------------------------------------------------------------ attributes */
DWORD WINAPI kernel32_GetFileAttributesW(LPCWSTR Name)
{
    WCHAR p[MAX_PATH];
    if (!Full(Name, p)) return INVALID_FILE_ATTRIBUTES;
    if (wcslen(p) == 3 && p[1] == L':') {     /* "C:\" */
        HANDLE h;
        if (NT_SUCCESS(ZwOpenFile(&h, p, FILE_DIRECTORY_FILE))) { ZwClose(h); return FILE_ATTRIBUTE_DIRECTORY; }
        W32SetLastError(ERROR_PATH_NOT_FOUND);
        return INVALID_FILE_ATTRIBUTES;
    }
    HANDLE h;
    NTSTATUS st = ZwOpenFile(&h, p, 0);
    if (!NT_SUCCESS(st)) { W32SetLastError(W32ErrorFromStatus(st)); return INVALID_FILE_ATTRIBUTES; }
    FILE_BASIC_INFORMATION bi;
    DWORD a = FILE_ATTRIBUTE_NORMAL;
    if (NT_SUCCESS(ZwQueryInformationFile(h, &bi, sizeof(bi), FileBasicInformation))) a = bi.FileAttributes ? bi.FileAttributes : FILE_ATTRIBUTE_NORMAL;
    FILE_STANDARD_INFORMATION si;
    if (NT_SUCCESS(ZwQueryInformationFile(h, &si, sizeof(si), FileStandardInformation)) && si.Directory) a |= FILE_ATTRIBUTE_DIRECTORY;
    if (a != FILE_ATTRIBUTE_NORMAL) a &= ~FILE_ATTRIBUTE_NORMAL;
    ZwClose(h);
    return a;
}
DWORD WINAPI kernel32_GetFileAttributesA(LPCSTR Name) { WCHAR w[MAX_PATH]; if (!Name) return INVALID_FILE_ATTRIBUTES; W32AtoW(w, MAX_PATH, Name, -1); return kernel32_GetFileAttributesW(w); }
BOOL WINAPI kernel32_GetFileAttributesExW(LPCWSTR Name, int Level, WIN32_FILE_ATTRIBUTE_DATA *d)
{
    UNREFERENCED_PARAMETER(Level);
    WCHAR p[MAX_PATH];
    if (!Full(Name, p)) return FALSE;
    HANDLE h;
    NTSTATUS st = ZwOpenFile(&h, p, 0);
    if (!NT_SUCCESS(st)) { W32SetLastError(W32ErrorFromStatus(st)); return FALSE; }
    memset(d, 0, sizeof(*d));
    FILE_BASIC_INFORMATION bi;
    FILE_STANDARD_INFORMATION si;
    if (NT_SUCCESS(ZwQueryInformationFile(h, &bi, sizeof(bi), FileBasicInformation))) {
        d->dwFileAttributes = bi.FileAttributes ? bi.FileAttributes : FILE_ATTRIBUTE_NORMAL;
        W32FileTimeFromNt(bi.CreationTime, &d->ftCreationTime);
        W32FileTimeFromNt(bi.LastAccessTime, &d->ftLastAccessTime);
        W32FileTimeFromNt(bi.LastWriteTime, &d->ftLastWriteTime);
    }
    if (NT_SUCCESS(ZwQueryInformationFile(h, &si, sizeof(si), FileStandardInformation))) {
        d->nFileSizeLow = si.EndOfFile.LowPart;
        d->nFileSizeHigh = si.EndOfFile.HighPart;
        if (si.Directory) d->dwFileAttributes = (d->dwFileAttributes & ~FILE_ATTRIBUTE_NORMAL) | FILE_ATTRIBUTE_DIRECTORY;
    }
    ZwClose(h);
    return TRUE;
}
BOOL WINAPI kernel32_GetFileAttributesExA(LPCSTR Name, int Level, WIN32_FILE_ATTRIBUTE_DATA *d) { WCHAR w[MAX_PATH]; W32AtoW(w, MAX_PATH, Name, -1); return kernel32_GetFileAttributesExW(w, Level, d); }
BOOL WINAPI kernel32_SetFileAttributesW(LPCWSTR Name, DWORD Attr)
{
    WCHAR p[MAX_PATH];
    if (!Full(Name, p)) return FALSE;
    HANDLE h;
    NTSTATUS st = ZwOpenFile(&h, p, 0);
    if (!NT_SUCCESS(st)) { W32SetLastError(W32ErrorFromStatus(st)); return FALSE; }
    FILE_BASIC_INFORMATION bi;
    if (NT_SUCCESS(ZwQueryInformationFile(h, &bi, sizeof(bi), FileBasicInformation))) {
        bi.FileAttributes = (bi.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) | (Attr & 0x27);
        st = ZwSetInformationFile(h, &bi, sizeof(bi), FileBasicInformation);
    }
    ZwClose(h);
    return TRUE;
}
BOOL WINAPI kernel32_SetFileAttributesA(LPCSTR Name, DWORD a) { WCHAR w[MAX_PATH]; W32AtoW(w, MAX_PATH, Name, -1); return kernel32_SetFileAttributesW(w, a); }

/* ------------------------------------------------------------ files and folders */
BOOL WINAPI kernel32_DeleteFileW(LPCWSTR Name)
{
    WCHAR p[MAX_PATH];
    if (!Full(Name, p)) return FALSE;
    NTSTATUS st = ZwDeleteFile(p);
    if (!NT_SUCCESS(st)) { W32SetLastError(W32ErrorFromStatus(st)); return FALSE; }
    return TRUE;
}
BOOL WINAPI kernel32_DeleteFileA(LPCSTR Name) { WCHAR w[MAX_PATH]; W32AtoW(w, MAX_PATH, Name, -1); return kernel32_DeleteFileW(w); }

BOOL WINAPI kernel32_CreateDirectoryW(LPCWSTR Name, LPSECURITY_ATTRIBUTES sa)
{
    UNREFERENCED_PARAMETER(sa);
    WCHAR p[MAX_PATH];
    if (!Full(Name, p)) return FALSE;
    HANDLE h;
    NTSTATUS st = ZwCreateFile(&h, p, FILE_CREATE, FILE_DIRECTORY_FILE, 0, NULL);
    if (!NT_SUCCESS(st)) { W32SetLastError(st == STATUS_OBJECT_NAME_COLLISION ? ERROR_ALREADY_EXISTS : W32ErrorFromStatus(st)); return FALSE; }
    ZwClose(h);
    return TRUE;
}
BOOL WINAPI kernel32_CreateDirectoryA(LPCSTR Name, LPSECURITY_ATTRIBUTES sa) { WCHAR w[MAX_PATH]; W32AtoW(w, MAX_PATH, Name, -1); return kernel32_CreateDirectoryW(w, sa); }
BOOL WINAPI kernel32_CreateDirectoryExW(LPCWSTR t, LPCWSTR Name, LPSECURITY_ATTRIBUTES sa) { UNREFERENCED_PARAMETER(t); return kernel32_CreateDirectoryW(Name, sa); }
BOOL WINAPI kernel32_RemoveDirectoryW(LPCWSTR Name)
{
    WCHAR p[MAX_PATH];
    if (!Full(Name, p)) return FALSE;
    HANDLE h;
    NTSTATUS st = ZwOpenFile(&h, p, FILE_DIRECTORY_FILE);
    if (NT_SUCCESS(st)) {
        FILE_DISPOSITION_INFORMATION d = { TRUE };
        st = ZwSetInformationFile(h, &d, sizeof(d), FileDispositionInformation);
        ZwClose(h);
    }
    if (!NT_SUCCESS(st)) { W32SetLastError(W32ErrorFromStatus(st)); return FALSE; }
    return TRUE;
}
BOOL WINAPI kernel32_RemoveDirectoryA(LPCSTR Name) { WCHAR w[MAX_PATH]; W32AtoW(w, MAX_PATH, Name, -1); return kernel32_RemoveDirectoryW(w); }

static BOOLEAN SameFolder(PCWSTR a, PCWSTR b)
{
    PCWSTR sa = wcsrchr(a, L'\\'), sb = wcsrchr(b, L'\\');
    return sa && sb && sa - a == sb - b && !_wcsnicmp(a, b, sa - a);
}

static BOOL CopyOne(PCWSTR From, PCWSTR To, BOOL FailIfExists)
{
    PUCHAR data;
    ULONG size;
    NTSTATUS st = IoReadWholeFile(From, (PVOID *)&data, &size);
    if (!NT_SUCCESS(st)) { W32SetLastError(W32ErrorFromStatus(st)); return FALSE; }
    HANDLE h;
    if (FailIfExists && NT_SUCCESS(ZwOpenFile(&h, To, 0))) { ZwClose(h); ExFreePool(data); W32SetLastError(ERROR_FILE_EXISTS); return FALSE; }
    st = IoWriteWholeFile(To, data, size);
    ExFreePool(data);
    if (!NT_SUCCESS(st)) { W32SetLastError(W32ErrorFromStatus(st)); return FALSE; }
    return TRUE;
}

BOOL WINAPI kernel32_CopyFileW(LPCWSTR From, LPCWSTR To, BOOL FailIfExists)
{
    WCHAR f[MAX_PATH], t[MAX_PATH];
    if (!Full(From, f) || !Full(To, t)) return FALSE;
    return CopyOne(f, t, FailIfExists);
}
BOOL WINAPI kernel32_CopyFileA(LPCSTR From, LPCSTR To, BOOL Fail) { WCHAR a[MAX_PATH], b[MAX_PATH]; W32AtoW(a, MAX_PATH, From, -1); W32AtoW(b, MAX_PATH, To, -1); return kernel32_CopyFileW(a, b, Fail); }
BOOL WINAPI kernel32_CopyFileExW(LPCWSTR From, LPCWSTR To, PVOID p, LPVOID d, LPBOOL c, DWORD f) { UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(d); UNREFERENCED_PARAMETER(c); return kernel32_CopyFileW(From, To, f & 1); }

#define MOVEFILE_REPLACE_EXISTING 1
#define MOVEFILE_COPY_ALLOWED     2
BOOL WINAPI kernel32_MoveFileExW(LPCWSTR From, LPCWSTR To, DWORD Flags)
{
    WCHAR f[MAX_PATH], t[MAX_PATH];
    if (!Full(From, f)) return FALSE;
    if (!To) return kernel32_DeleteFileW(f);              /* "delete at reboot": now */
    if (!Full(To, t)) return FALSE;
    HANDLE h;
    if (NT_SUCCESS(ZwOpenFile(&h, t, 0))) {
        ZwClose(h);
        if (!(Flags & MOVEFILE_REPLACE_EXISTING)) { W32SetLastError(ERROR_ALREADY_EXISTS); return FALSE; }
        ZwDeleteFile(t);
    }
    if (SameFolder(f, t)) {
        NTSTATUS st = ZwOpenFile(&h, f, 0);
        if (NT_SUCCESS(st)) {
            PCWSTR leaf = wcsrchr(t, L'\\') + 1;
            ULONG n = (ULONG)wcslen(leaf);
            UCHAR buf[sizeof(FILE_RENAME_INFORMATION) + MAX_PATH * 2];
            FILE_RENAME_INFORMATION *ri = (FILE_RENAME_INFORMATION *)buf;
            memset(buf, 0, sizeof(buf));
            ri->ReplaceIfExists = TRUE;
            ri->FileNameLength = n * 2;
            memcpy(ri->FileName, leaf, n * 2);
            st = ZwSetInformationFile(h, ri, sizeof(FILE_RENAME_INFORMATION) + n * 2, FileRenameInformation);
            ZwClose(h);
        }
        if (NT_SUCCESS(st)) return TRUE;
        W32SetLastError(W32ErrorFromStatus(st));
        return FALSE;
    }
    /* to another folder: copy, then delete */
    if (!CopyOne(f, t, FALSE)) return FALSE;
    ZwDeleteFile(f);
    return TRUE;
}
BOOL WINAPI kernel32_MoveFileW(LPCWSTR From, LPCWSTR To) { return kernel32_MoveFileExW(From, To, MOVEFILE_COPY_ALLOWED); }
BOOL WINAPI kernel32_MoveFileA(LPCSTR From, LPCSTR To) { WCHAR a[MAX_PATH], b[MAX_PATH]; W32AtoW(a, MAX_PATH, From, -1); W32AtoW(b, MAX_PATH, To, -1); return kernel32_MoveFileW(a, b); }
BOOL WINAPI kernel32_MoveFileExA(LPCSTR From, LPCSTR To, DWORD f) { WCHAR a[MAX_PATH], b[MAX_PATH]; W32AtoW(a, MAX_PATH, From, -1); if (To) W32AtoW(b, MAX_PATH, To, -1); return kernel32_MoveFileExW(a, To ? b : NULL, f); }
BOOL WINAPI kernel32_ReplaceFileW(LPCWSTR Old, LPCWSTR New, LPCWSTR Backup, DWORD f, LPVOID a, LPVOID b) { UNREFERENCED_PARAMETER(Backup); UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(b); return kernel32_MoveFileExW(New, Old, MOVEFILE_REPLACE_EXISTING); }

/* ------------------------------------------------------------ finding files */
static BOOLEAN Match(PCWSTR Pat, PCWSTR Name)
{
    /* * and ? (case-insensitive), with "*.*" matching names without a dot too */
    if (!wcscmp(Pat, L"*.*") || !wcscmp(Pat, L"*")) return TRUE;
    PCWSTR p = Pat, n = Name, star = NULL, back = NULL;
    while (*n) {
        if (*p == L'*') { star = p++; back = n; continue; }
        if (*p == L'?' || W32Upper(*p) == W32Upper(*n)) { p++; n++; continue; }
        if (star) { p = star + 1; n = ++back; continue; }
        return FALSE;
    }
    while (*p == L'*' || (*p == L'.' && p[1] == L'*')) p += *p == L'*' ? 1 : 1;
    if (*p == L'.' && !p[1]) p++;
    return *p == 0;
}

static BOOLEAN FindNext(PW32_OBJECT o, WIN32_FIND_DATAW *d)
{
    for (;;) {
        if (o->Find.Pos >= o->Find.Len) {
            if (o->Find.Done) return FALSE;
            ULONG got = 0;
            NTSTATUS st = ZwQueryDirectoryFile(o->Find.Zw, o->Find.Buf, 0x4000, FALSE, FALSE, &got);
            if (!NT_SUCCESS(st) || !got) { o->Find.Done = TRUE; return FALSE; }
            o->Find.Len = got;
            o->Find.Pos = 0;
        }
        PFILE_DIRECTORY_INFORMATION e = (PFILE_DIRECTORY_INFORMATION)(o->Find.Buf + o->Find.Pos);
        o->Find.Pos = e->NextEntryOffset ? o->Find.Pos + e->NextEntryOffset : o->Find.Len;
        WCHAR name[MAX_PATH];
        ULONG n = MIN(e->FileNameLength / 2, (ULONG)MAX_PATH - 1);
        memcpy(name, e->FileName, n * 2);
        name[n] = 0;
        if (!Match(o->Find.Pattern, name)) continue;
        memset(d, 0, sizeof(*d));
        d->dwFileAttributes = e->FileAttributes ? e->FileAttributes : FILE_ATTRIBUTE_NORMAL;
        W32FileTimeFromNt(e->CreationTime, &d->ftCreationTime);
        W32FileTimeFromNt(e->LastAccessTime, &d->ftLastAccessTime);
        W32FileTimeFromNt(e->LastWriteTime, &d->ftLastWriteTime);
        d->nFileSizeLow = e->EndOfFile.LowPart;
        d->nFileSizeHigh = e->EndOfFile.HighPart;
        wcscpy(d->cFileName, name);
        return TRUE;
    }
}

HANDLE WINAPI kernel32_FindFirstFileW(LPCWSTR Pattern, WIN32_FIND_DATAW *d)
{
    WCHAR p[MAX_PATH];
    if (!Full(Pattern, p)) return INVALID_HANDLE_VALUE;
    PWCHAR s = wcsrchr(p, L'\\');
    if (!s) { W32SetLastError(ERROR_PATH_NOT_FOUND); return INVALID_HANDLE_VALUE; }
    PW32_OBJECT o = W32NewObject(W32H_FIND);
    if (!o) return INVALID_HANDLE_VALUE;
    wcsncpy(o->Find.Pattern, s + 1, MAX_PATH - 1);
    if (!o->Find.Pattern[0]) wcscpy(o->Find.Pattern, L"*");
    *s = 0;
    if (wcslen(p) == 2) wcscat(p, L"\\");
    wcscpy(o->Find.Dir, p);
    NTSTATUS st = ZwOpenFile(&o->Find.Zw, p, FILE_DIRECTORY_FILE);
    o->Find.Buf = ExAllocatePoolWithTag(NonPagedPool, 0x4000, 'dF23');
    if (!NT_SUCCESS(st) || !o->Find.Buf) {
        W32DerefObject(o);
        W32SetLastError(NT_SUCCESS(st) ? ERROR_NOT_ENOUGH_MEMORY : ERROR_PATH_NOT_FOUND);
        return INVALID_HANDLE_VALUE;
    }
    /* "." and ".." first, like Windows (not in a drive's root) */
    if (!FindNext(o, d)) { W32DerefObject(o); W32SetLastError(ERROR_FILE_NOT_FOUND); return INVALID_HANDLE_VALUE; }
    HANDLE h = W32NewHandle(o);
    return h ? h : INVALID_HANDLE_VALUE;
}
BOOL WINAPI kernel32_FindNextFileW(HANDLE h, WIN32_FIND_DATAW *d)
{
    PW32_OBJECT o = W32Ref(h, W32H_FIND);
    if (!o) return FALSE;
    BOOLEAN ok = FindNext(o, d);
    W32DerefObject(o);
    if (!ok) W32SetLastError(ERROR_NO_MORE_FILES);
    return ok;
}
static VOID FindWtoA(const WIN32_FIND_DATAW *w, WIN32_FIND_DATAA *a)
{
    memcpy(a, w, FIELD_OFFSET(WIN32_FIND_DATAA, cFileName));
    W32WtoA(a->cFileName, MAX_PATH, w->cFileName, -1);
    W32WtoA(a->cAlternateFileName, 14, w->cAlternateFileName, -1);
}
HANDLE WINAPI kernel32_FindFirstFileA(LPCSTR Pattern, WIN32_FIND_DATAA *d)
{
    WCHAR p[MAX_PATH];
    WIN32_FIND_DATAW w;
    W32AtoW(p, MAX_PATH, Pattern, -1);
    HANDLE h = kernel32_FindFirstFileW(p, &w);
    if (h != INVALID_HANDLE_VALUE) FindWtoA(&w, d);
    return h;
}
BOOL WINAPI kernel32_FindNextFileA(HANDLE h, WIN32_FIND_DATAA *d)
{
    WIN32_FIND_DATAW w;
    if (!kernel32_FindNextFileW(h, &w)) return FALSE;
    FindWtoA(&w, d);
    return TRUE;
}
HANDLE WINAPI kernel32_FindFirstFileExW(LPCWSTR p, int l, LPVOID d, int s, LPVOID f, DWORD fl)
{
    UNREFERENCED_PARAMETER(l); UNREFERENCED_PARAMETER(s); UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(fl);
    return kernel32_FindFirstFileW(p, d);
}
HANDLE WINAPI kernel32_FindFirstFileExA(LPCSTR p, int l, LPVOID d, int s, LPVOID f, DWORD fl)
{
    UNREFERENCED_PARAMETER(l); UNREFERENCED_PARAMETER(s); UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(fl);
    return kernel32_FindFirstFileA(p, d);
}
BOOL WINAPI kernel32_FindClose(HANDLE h) { return W32CloseHandle(h); }
HANDLE WINAPI kernel32_FindFirstChangeNotificationW(LPCWSTR p, BOOL s, DWORD f)
{
    UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(s); UNREFERENCED_PARAMETER(f);
    PW32_OBJECT o = W32NewObject(W32H_EVENT);
    if (!o) return INVALID_HANDLE_VALUE;
    KeInitializeEvent(&o->Event.Event, NotificationEvent, FALSE);
    return W32NewHandle(o);
}
HANDLE WINAPI kernel32_FindFirstChangeNotificationA(LPCSTR p, BOOL s, DWORD f) { UNREFERENCED_PARAMETER(p); return kernel32_FindFirstChangeNotificationW(NULL, s, f); }
BOOL WINAPI kernel32_FindNextChangeNotification(HANDLE h) { UNREFERENCED_PARAMETER(h); return TRUE; }
BOOL WINAPI kernel32_FindCloseChangeNotification(HANDLE h) { return W32CloseHandle(h); }

/* ------------------------------------------------------------ paths */
DWORD WINAPI kernel32_GetFullPathNameW(LPCWSTR Name, DWORD Size, LPWSTR Buf, LPWSTR *File)
{
    WCHAR p[MAX_PATH];
    if (!Full(Name, p)) return 0;
    DWORD n = (DWORD)wcslen(p);
    if (!Buf || Size <= n) return n + 1;
    wcscpy(Buf, p);
    if (File) { PWCHAR s = wcsrchr(Buf, L'\\'); *File = s && s[1] ? s + 1 : NULL; }
    return n;
}
DWORD WINAPI kernel32_GetFullPathNameA(LPCSTR Name, DWORD Size, LPSTR Buf, LPSTR *File)
{
    WCHAR w[MAX_PATH], p[MAX_PATH];
    W32AtoW(w, MAX_PATH, Name, -1);
    if (!Full(w, p)) return 0;
    DWORD n = (DWORD)wcslen(p);
    if (!Buf || Size <= n) return n + 1;
    W32WtoA(Buf, Size, p, -1);
    if (File) { PCHAR s = strrchr(Buf, '\\'); *File = s && s[1] ? s + 1 : NULL; }
    return n;
}
DWORD WINAPI kernel32_GetLongPathNameW(LPCWSTR s, LPWSTR b, DWORD n) { DWORD l = (DWORD)wcslen(s); if (!b || n <= l) return l + 1; if (b != s) wcscpy(b, s); return l; }
DWORD WINAPI kernel32_GetLongPathNameA(LPCSTR s, LPSTR b, DWORD n) { DWORD l = (DWORD)strlen(s); if (!b || n <= l) return l + 1; if (b != s) strcpy(b, s); return l; }
DWORD WINAPI kernel32_GetShortPathNameW(LPCWSTR s, LPWSTR b, DWORD n) { return kernel32_GetLongPathNameW(s, b, n); }
DWORD WINAPI kernel32_GetShortPathNameA(LPCSTR s, LPSTR b, DWORD n) { return kernel32_GetLongPathNameA(s, b, n); }
DWORD WINAPI kernel32_GetCurrentDirectoryW(DWORD Size, LPWSTR Buf)
{
    PW32_PROCESS P = Proc();
    if (!P) return 0;
    DWORD n = (DWORD)wcslen(P->CurDir);
    if (!Buf || Size <= n) return n + 1;
    wcscpy(Buf, P->CurDir);
    return n;
}
DWORD WINAPI kernel32_GetCurrentDirectoryA(DWORD Size, LPSTR Buf)
{
    PW32_PROCESS P = Proc();
    if (!P) return 0;
    DWORD n = (DWORD)wcslen(P->CurDir);
    if (!Buf || Size <= n) return n + 1;
    W32WtoA(Buf, Size, P->CurDir, -1);
    return n;
}
BOOL WINAPI kernel32_SetCurrentDirectoryW(LPCWSTR Dir)
{
    PW32_PROCESS P = Proc();
    WCHAR p[MAX_PATH];
    if (!P || !Full(Dir, p)) return FALSE;
    HANDLE h;
    if (!NT_SUCCESS(ZwOpenFile(&h, p, FILE_DIRECTORY_FILE))) { W32SetLastError(ERROR_PATH_NOT_FOUND); return FALSE; }
    ZwClose(h);
    wcscpy(P->CurDir, p);
    return TRUE;
}
BOOL WINAPI kernel32_SetCurrentDirectoryA(LPCSTR Dir) { WCHAR w[MAX_PATH]; W32AtoW(w, MAX_PATH, Dir, -1); return kernel32_SetCurrentDirectoryW(w); }
DWORD WINAPI kernel32_GetTempPathW(DWORD Size, LPWSTR Buf)
{
    HANDLE h;
    PCWSTR t = L"C:\\ApexOS\\Temp\\";
    if (NT_SUCCESS(ZwOpenFile(&h, L"C:\\ApexOS\\Temp", FILE_DIRECTORY_FILE))) ZwClose(h);
    else if (NT_SUCCESS(ZwCreateFile(&h, L"C:\\ApexOS\\Temp", FILE_OPEN_IF, FILE_DIRECTORY_FILE, 0, NULL))) ZwClose(h);
    else t = L"C:\\";
    DWORD n = (DWORD)wcslen(t);
    if (!Buf || Size <= n) return n + 1;
    wcscpy(Buf, t);
    return n;
}
DWORD WINAPI kernel32_GetTempPathA(DWORD Size, LPSTR Buf)
{
    WCHAR w[MAX_PATH];
    DWORD n = kernel32_GetTempPathW(MAX_PATH, w);
    if (!Buf || Size <= n) return n + 1;
    W32WtoA(Buf, Size, w, -1);
    return n;
}
UINT WINAPI kernel32_GetTempFileNameW(LPCWSTR Dir, LPCWSTR Prefix, UINT Unique, LPWSTR Out)
{
    static UINT counter;
    WCHAR pre[4] = { 0 };
    if (Prefix) wcsncpy(pre, Prefix, 3);
    for (int tries = 0; tries < 1000; tries++) {
        UINT u = Unique ? Unique : ((UINT)KeQueryTickCount() + ++counter) & 0xFFFF;
        if (!u) u = 1;
        WCHAR n[MAX_PATH];
        W32Swprintf(n, MAX_PATH, L"%s%s%s%X.tmp", Dir, Dir[0] && Dir[wcslen(Dir) - 1] == L'\\' ? L"" : L"\\", pre, u);
        WCHAR p[MAX_PATH];
        if (!Full(n, p)) return 0;
        if (Unique) { wcscpy(Out, p); return u; }
        HANDLE h;
        NTSTATUS st = ZwCreateFile(&h, p, FILE_CREATE, FILE_NON_DIRECTORY_FILE, FILE_ATTRIBUTE_ARCHIVE, NULL);
        if (NT_SUCCESS(st)) { ZwClose(h); wcscpy(Out, p); return u; }
        if (st != STATUS_OBJECT_NAME_COLLISION) { W32SetLastError(W32ErrorFromStatus(st)); return 0; }
    }
    return 0;
}
UINT WINAPI kernel32_GetTempFileNameA(LPCSTR Dir, LPCSTR Prefix, UINT Unique, LPSTR Out)
{
    WCHAR d[MAX_PATH], p[8], o[MAX_PATH];
    W32AtoW(d, MAX_PATH, Dir, -1);
    W32AtoW(p, 8, Prefix ? Prefix : "", -1);
    UINT r = kernel32_GetTempFileNameW(d, p, Unique, o);
    if (r) W32WtoA(Out, MAX_PATH, o, -1);
    return r;
}
DWORD WINAPI kernel32_SearchPathW(LPCWSTR Path, LPCWSTR File, LPCWSTR Ext, DWORD Size, LPWSTR Buf, LPWSTR *Part)
{
    PW32_PROCESS P = Proc();
    if (!P || !File) return 0;
    WCHAR dirs[4][MAX_PATH];
    ULONG n = 0;
    if (Path) wcsncpy(dirs[n++], Path, MAX_PATH - 1);
    else {
        wcsncpy(dirs[n], P->ImagePath, MAX_PATH - 1);
        PWCHAR s = wcsrchr(dirs[n], L'\\');
        if (s) { *s = 0; n++; }
        wcscpy(dirs[n++], P->CurDir);
        wcscpy(dirs[n++], L"C:\\ApexOS\\System32");
        wcscpy(dirs[n++], L"C:\\ApexOS");
    }
    for (ULONG i = 0; i < n; i++) {
        WCHAR t[MAX_PATH], p[MAX_PATH];
        W32Swprintf(t, MAX_PATH, L"%s\\%s%s", dirs[i], File, Ext && !wcschr(File, L'.') ? Ext : L"");
        if (!Full(t, p)) continue;
        HANDLE h;
        if (NT_SUCCESS(ZwOpenFile(&h, p, 0))) {
            ZwClose(h);
            DWORD len = (DWORD)wcslen(p);
            if (!Buf || Size <= len) return len + 1;
            wcscpy(Buf, p);
            if (Part) *Part = wcsrchr(Buf, L'\\') + 1;
            return len;
        }
    }
    W32SetLastError(ERROR_FILE_NOT_FOUND);
    return 0;
}
DWORD WINAPI kernel32_SearchPathA(LPCSTR Path, LPCSTR File, LPCSTR Ext, DWORD Size, LPSTR Buf, LPSTR *Part)
{
    PWCHAR p = W32DupAtoW(Path), f = W32DupAtoW(File), e = W32DupAtoW(Ext);
    WCHAR out[MAX_PATH];
    DWORD r = kernel32_SearchPathW(p, f, e, MAX_PATH, out, NULL);
    W32Free(p); W32Free(f); W32Free(e);
    if (!r || r >= MAX_PATH) return r;
    if (!Buf || Size <= r) return r + 1;
    W32WtoA(Buf, Size, out, -1);
    if (Part) *Part = strrchr(Buf, '\\') + 1;
    return r;
}

/* ------------------------------------------------------------ drives */
#define DRIVE_UNKNOWN 0
#define DRIVE_NO_ROOT_DIR 1
#define DRIVE_REMOVABLE 2
#define DRIVE_FIXED 3
#define DRIVE_CDROM 5
UINT WINAPI kernel32_GetDriveTypeW(LPCWSTR Root)
{
    PW32_PROCESS P = Proc();
    WCHAR l = Root && Root[0] ? W32Upper(Root[0]) : (P ? P->CurDir[0] : L'C');
    switch (IoQueryDriveKind(l)) {
    case DRIVE_KIND_FIXED: return DRIVE_FIXED;
    case DRIVE_KIND_CDROM: return DRIVE_CDROM;
    case DRIVE_KIND_FLOPPY: case DRIVE_KIND_REMOVABLE: return DRIVE_REMOVABLE;
    }
    return DRIVE_NO_ROOT_DIR;
}
UINT WINAPI kernel32_GetDriveTypeA(LPCSTR Root) { WCHAR w[8] = { 0 }; if (Root) W32AtoW(w, 8, Root, -1); return kernel32_GetDriveTypeW(Root ? w : NULL); }
DWORD WINAPI kernel32_GetLogicalDrives(VOID)
{
    DWORD m = 0;
    for (WCHAR l = L'A'; l <= L'Z'; l++) if (IoQueryDriveKind(l) != DRIVE_KIND_NONE) m |= 1u << (l - L'A');
    return m;
}
DWORD WINAPI kernel32_GetLogicalDriveStringsW(DWORD Size, LPWSTR Buf)
{
    DWORD m = kernel32_GetLogicalDrives(), n = 0;
    for (int i = 0; i < 26; i++) if (m & (1u << i)) n += 4;
    if (!Buf || Size < n + 1) return n + 1;
    DWORD o = 0;
    for (int i = 0; i < 26; i++) if (m & (1u << i)) { Buf[o++] = L'A' + i; Buf[o++] = L':'; Buf[o++] = L'\\'; Buf[o++] = 0; }
    Buf[o] = 0;
    return n;
}
DWORD WINAPI kernel32_GetLogicalDriveStringsA(DWORD Size, LPSTR Buf)
{
    WCHAR w[128];
    DWORD n = kernel32_GetLogicalDriveStringsW(128, w);
    if (!Buf || Size < n + 1) return n + 1;
    for (DWORD i = 0; i <= n; i++) Buf[i] = (CHAR)w[i];
    return n;
}
static BOOL VolumeSize(LPCWSTR Root, PULONGLONG Total, PULONGLONG Free, PULONG Cluster)
{
    WCHAR r[8] = L"C:\\";
    PW32_PROCESS P = Proc();
    r[0] = Root && Root[0] ? W32Upper(Root[0]) : (P ? P->CurDir[0] : L'C');
    HANDLE h;
    NTSTATUS st = ZwOpenFile(&h, r, FILE_DIRECTORY_FILE);
    if (!NT_SUCCESS(st)) { W32SetLastError(W32ErrorFromStatus(st)); return FALSE; }
    FILE_FS_SIZE_INFORMATION si;
    st = ZwQueryVolumeInformationFile(h, &si, sizeof(si), FileFsSizeInformation);
    ZwClose(h);
    if (!NT_SUCCESS(st)) { W32SetLastError(W32ErrorFromStatus(st)); return FALSE; }
    ULONG cl = si.SectorsPerAllocationUnit * si.BytesPerSector;
    *Total = (ULONGLONG)si.TotalAllocationUnits.QuadPart * cl;
    *Free = (ULONGLONG)si.AvailableAllocationUnits.QuadPart * cl;
    *Cluster = cl;
    return TRUE;
}
BOOL WINAPI kernel32_GetDiskFreeSpaceExW(LPCWSTR Root, ULARGE_INTEGER *Avail, ULARGE_INTEGER *Total, ULARGE_INTEGER *Free)
{
    ULONGLONG t, f;
    ULONG c;
    if (!VolumeSize(Root, &t, &f, &c)) return FALSE;
    if (Avail) Avail->QuadPart = f;
    if (Total) Total->QuadPart = t;
    if (Free) Free->QuadPart = f;
    return TRUE;
}
BOOL WINAPI kernel32_GetDiskFreeSpaceExA(LPCSTR Root, ULARGE_INTEGER *a, ULARGE_INTEGER *t, ULARGE_INTEGER *f)
{
    WCHAR w[MAX_PATH];
    if (Root) W32AtoW(w, MAX_PATH, Root, -1);
    return kernel32_GetDiskFreeSpaceExW(Root ? w : NULL, a, t, f);
}
BOOL WINAPI kernel32_GetDiskFreeSpaceW(LPCWSTR Root, LPDWORD Spc, LPDWORD Bps, LPDWORD Free, LPDWORD Total)
{
    ULONGLONG t, f;
    ULONG c;
    if (!VolumeSize(Root, &t, &f, &c)) return FALSE;
    if (!c) c = 4096;
    /* old programs think in 2 GB at most */
    ULONGLONG cap = 0x7FFF8000ULL;
    if (Bps) *Bps = 512;
    if (Spc) *Spc = c / 512;
    if (Free) *Free = (DWORD)(MIN(f, cap) / c);
    if (Total) *Total = (DWORD)(MIN(t, cap) / c);
    return TRUE;
}
BOOL WINAPI kernel32_GetDiskFreeSpaceA(LPCSTR Root, LPDWORD a, LPDWORD b, LPDWORD c, LPDWORD d)
{
    WCHAR w[MAX_PATH];
    if (Root) W32AtoW(w, MAX_PATH, Root, -1);
    return kernel32_GetDiskFreeSpaceW(Root ? w : NULL, a, b, c, d);
}
BOOL WINAPI kernel32_GetVolumeInformationW(LPCWSTR Root, LPWSTR Label, DWORD LabelSize, LPDWORD Serial, LPDWORD MaxName,
                                           LPDWORD Flags, LPWSTR Fs, DWORD FsSize)
{
    WCHAR r[8] = L"C:\\";
    PW32_PROCESS P = Proc();
    r[0] = Root && Root[0] ? W32Upper(Root[0]) : (P ? P->CurDir[0] : L'C');
    HANDLE h;
    NTSTATUS st = ZwOpenFile(&h, r, FILE_DIRECTORY_FILE);
    if (!NT_SUCCESS(st)) { W32SetLastError(W32ErrorFromStatus(st)); return FALSE; }
    FILE_FS_VOLUME_INFORMATION vi;
    FILE_FS_ATTRIBUTE_INFORMATION ai;
    memset(&vi, 0, sizeof(vi));
    memset(&ai, 0, sizeof(ai));
    ZwQueryVolumeInformationFile(h, &vi, sizeof(vi), FileFsVolumeInformation);
    ZwQueryVolumeInformationFile(h, &ai, sizeof(ai), FileFsAttributeInformation);
    ZwClose(h);
    if (Label && LabelSize) {
        ULONG n = MIN(vi.VolumeLabelLength / 2, LabelSize - 1);
        memcpy(Label, vi.VolumeLabel, n * 2);
        Label[n] = 0;
    }
    if (Serial) *Serial = vi.VolumeSerialNumber ? vi.VolumeSerialNumber : 0x1A2B3C4D;
    if (MaxName) *MaxName = 255;
    if (Flags) *Flags = ai.FileSystemAttributes | FILE_CASE_PRESERVED_NAMES | FILE_UNICODE_ON_DISK;
    if (Fs && FsSize) {
        ULONG n = MIN(ai.FileSystemNameLength / 2, FsSize - 1);
        memcpy(Fs, ai.FileSystemName, n * 2);
        Fs[n] = 0;
        if (!n) wcsncpy(Fs, L"FAT32", FsSize - 1);
    }
    return TRUE;
}
BOOL WINAPI kernel32_GetVolumeInformationA(LPCSTR Root, LPSTR Label, DWORD LabelSize, LPDWORD Serial, LPDWORD MaxName,
                                           LPDWORD Flags, LPSTR Fs, DWORD FsSize)
{
    WCHAR r[MAX_PATH], l[64], f[32];
    if (Root) W32AtoW(r, MAX_PATH, Root, -1);
    if (!kernel32_GetVolumeInformationW(Root ? r : NULL, l, 64, Serial, MaxName, Flags, f, 32)) return FALSE;
    if (Label && LabelSize) W32WtoA(Label, LabelSize, l, -1);
    if (Fs && FsSize) W32WtoA(Fs, FsSize, f, -1);
    return TRUE;
}
BOOL WINAPI kernel32_SetVolumeLabelW(LPCWSTR r, LPCWSTR l) { UNREFERENCED_PARAMETER(r); UNREFERENCED_PARAMETER(l); W32SetLastError(ERROR_ACCESS_DENIED); return FALSE; }
DWORD WINAPI kernel32_QueryDosDeviceW(LPCWSTR d, LPWSTR b, DWORD n) { UNREFERENCED_PARAMETER(d); UNREFERENCED_PARAMETER(b); UNREFERENCED_PARAMETER(n); W32SetLastError(ERROR_FILE_NOT_FOUND); return 0; }
BOOL WINAPI kernel32_AreFileApisANSI(VOID) { return TRUE; }
VOID WINAPI kernel32_SetFileApisToOEM(VOID) {}
VOID WINAPI kernel32_SetFileApisToANSI(VOID) {}

/* ------------------------------------------------------------ file mappings: the file read into memory */
#define FILE_MAP_WRITE 2
HANDLE WINAPI kernel32_CreateFileMappingW(HANDLE File, LPSECURITY_ATTRIBUTES sa, DWORD Protect, DWORD SizeHigh, DWORD SizeLow, LPCWSTR Name)
{
    UNREFERENCED_PARAMETER(sa); UNREFERENCED_PARAMETER(SizeHigh);
    PW32_OBJECT o = W32NewObject(W32H_MAPPING);
    if (!o) return NULL;
    if (Name) wcsncpy(o->Name, Name, 63);
    ULONG size = SizeLow;
    if (File && File != INVALID_HANDLE_VALUE) {
        PW32_OBJECT f = W32Ref(File, W32H_FILE);
        if (!f) { W32DerefObject(o); return NULL; }
        LONGLONG fs = FileSize(f);
        if (!size) size = (ULONG)fs;
        o->Mapping.File = File;
        wcscpy(o->Mapping.Path, f->File.Path);
        o->Mapping.Dirty = (Protect & 0x0C) != 0;       /* PAGE_READWRITE / WRITECOPY: write back */
        W32DerefObject(f);
    }
    if (!size) { W32DerefObject(o); W32SetLastError(1006); return NULL; }      /* ERROR_FILE_INVALID */
    o->Mapping.Size = size;
    return W32NewHandle(o);
}
HANDLE WINAPI kernel32_CreateFileMappingA(HANDLE f, LPSECURITY_ATTRIBUTES sa, DWORD p, DWORD h, DWORD l, LPCSTR n)
{
    WCHAR w[64];
    if (n) W32AtoW(w, 64, n, -1);
    return kernel32_CreateFileMappingW(f, sa, p, h, l, n ? w : NULL);
}
HANDLE WINAPI kernel32_OpenFileMappingW(DWORD a, BOOL i, LPCWSTR n) { UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(n); W32SetLastError(ERROR_FILE_NOT_FOUND); return NULL; }
HANDLE WINAPI kernel32_OpenFileMappingA(DWORD a, BOOL i, LPCSTR n) { UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(n); W32SetLastError(ERROR_FILE_NOT_FOUND); return NULL; }

typedef struct _VIEW { struct _VIEW *Next; PUCHAR Base; ULONG Size, Offset; PW32_OBJECT Map; BOOLEAN Write; } VIEW;
static VIEW *Views;

LPVOID WINAPI kernel32_MapViewOfFileEx(HANDLE h, DWORD Access, DWORD OffHigh, DWORD OffLow, SIZE_T Bytes, LPVOID Base)
{
    UNREFERENCED_PARAMETER(OffHigh);
    PW32_OBJECT o = W32Ref(h, W32H_MAPPING);
    if (!o) return NULL;
    ULONG size = Bytes ? Bytes : o->Mapping.Size - OffLow;
    PUCHAR mem = W32VirtualAlloc(W32CurrentProcess(), (ULONG)Base, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!mem) { W32DerefObject(o); return NULL; }
    if (o->Mapping.Path[0]) {
        HANDLE f;
        if (NT_SUCCESS(ZwOpenFile(&f, o->Mapping.Path, FILE_NON_DIRECTORY_FILE))) {
            PUCHAR bounce = ExAllocatePoolWithTag(NonPagedPool, BOUNCE, 'nB23');
            for (ULONG done = 0; bounce && done < size;) {
                ULONG chunk = MIN(size - done, (ULONG)BOUNCE), got = 0;
                LARGE_INTEGER off;
                off.QuadPart = OffLow + done;
                if (!NT_SUCCESS(ZwReadFile(f, bounce, chunk, &off, &got)) || !got) break;
                memcpy(mem + done, bounce, got);
                done += got;
            }
            if (bounce) ExFreePool(bounce);
            ZwClose(f);
        }
    }
    VIEW *v = ExAllocatePoolZero(NonPagedPool, sizeof(VIEW), 'wV23');
    if (v) {
        v->Base = mem; v->Size = size; v->Offset = OffLow; v->Map = o;
        v->Write = (Access & FILE_MAP_WRITE) && o->Mapping.Dirty;
        ULONG f = KiDisableInterrupts();
        v->Next = Views;
        Views = v;
        KiRestoreInterrupts(f);
    } else W32DerefObject(o);
    return mem;
}
LPVOID WINAPI kernel32_MapViewOfFile(HANDLE h, DWORD a, DWORD oh, DWORD ol, SIZE_T n) { return kernel32_MapViewOfFileEx(h, a, oh, ol, n, NULL); }
BOOL WINAPI kernel32_FlushViewOfFile(LPCVOID b, SIZE_T n)
{
    UNREFERENCED_PARAMETER(n);
    for (VIEW *v = Views; v; v = v->Next)
        if (v->Base == b && v->Write && v->Map->Mapping.Path[0]) {
            HANDLE f;
            if (NT_SUCCESS(ZwOpenFile(&f, v->Map->Mapping.Path, FILE_NON_DIRECTORY_FILE))) {
                PUCHAR bounce = ExAllocatePoolWithTag(NonPagedPool, BOUNCE, 'nB23');
                for (ULONG done = 0; bounce && done < v->Size;) {
                    ULONG chunk = MIN(v->Size - done, (ULONG)BOUNCE), wrote = 0;
                    memcpy(bounce, v->Base + done, chunk);
                    LARGE_INTEGER off;
                    off.QuadPart = v->Offset + done;
                    if (!NT_SUCCESS(ZwWriteFile(f, bounce, chunk, &off, &wrote))) break;
                    done += chunk;
                }
                if (bounce) ExFreePool(bounce);
                ZwClose(f);
            }
        }
    return TRUE;
}
BOOL WINAPI kernel32_UnmapViewOfFile(LPCVOID b)
{
    kernel32_FlushViewOfFile(b, 0);
    ULONG f = KiDisableInterrupts();
    VIEW *found = NULL;
    for (VIEW **pp = &Views; *pp; pp = &(*pp)->Next)
        if ((*pp)->Base == b) { found = *pp; *pp = found->Next; break; }
    KiRestoreInterrupts(f);
    if (!found) { W32SetLastError(ERROR_INVALID_ADDRESS); return FALSE; }
    W32VirtualFree(W32CurrentProcess(), (ULONG)found->Base, 0, MEM_RELEASE);
    W32DerefObject(found->Map);
    ExFreePool(found);
    return TRUE;
}

/* ------------------------------------------------------------ INI files */
static VOID IniPath(LPCWSTR File, PWCHAR Out)
{
    if (!File) { wcscpy(Out, L"C:\\ApexOS\\win.ini"); return; }
    if (!wcschr(File, L'\\') && !wcschr(File, L'/')) { W32Swprintf(Out, MAX_PATH, L"C:\\ApexOS\\%s", File); return; }
    if (!W32FullPath(Proc(), File, Out, MAX_PATH)) wcscpy(Out, L"C:\\ApexOS\\win.ini");
}

/* the file as wide text (the files themselves are ANSI) */
static PWCHAR IniLoad(PCWSTR Path, PULONG Chars)
{
    PUCHAR data;
    ULONG size;
    *Chars = 0;
    if (!NT_SUCCESS(IoReadWholeFile(Path, (PVOID *)&data, &size))) return NULL;
    PWCHAR w = ExAllocatePoolWithTag(NonPagedPool, (size + 2) * 2, 'iI23');
    if (w) {
        BOOLEAN uni = size >= 2 && data[0] == 0xFF && data[1] == 0xFE;
        if (uni) { memcpy(w, data + 2, size - 2); *Chars = (size - 2) / 2; }
        else *Chars = W32AtoW(w, size + 1, (PCSTR)data, (LONG)size);
        w[*Chars] = 0;
    }
    ExFreePool(data);
    return w;
}

static BOOLEAN IniLine(PWCHAR *p, PWCHAR End, PWCHAR *LineStart, PWCHAR *LineEnd)
{
    if (*p >= End) return FALSE;
    *LineStart = *p;
    while (*p < End && **p != L'\n') (*p)++;
    *LineEnd = *p;
    if (*LineEnd > *LineStart && (*LineEnd)[-1] == L'\r') (*LineEnd)--;
    if (*p < End) (*p)++;
    return TRUE;
}

static VOID Trim(PWCHAR *s, PWCHAR *e)
{
    while (*s < *e && (**s == L' ' || **s == L'\t')) (*s)++;
    while (*e > *s && ((*e)[-1] == L' ' || (*e)[-1] == L'\t')) (*e)--;
}

/* sections: Section NULL lists them; Key NULL lists a section's keys */
static DWORD IniGet(LPCWSTR Section, LPCWSTR Key, LPCWSTR Default, LPWSTR Out, DWORD Size, LPCWSTR File)
{
    if (!Out || !Size) return 0;
    WCHAR path[MAX_PATH];
    IniPath(File, path);
    ULONG n;
    PWCHAR text = IniLoad(path, &n);
    DWORD o = 0;
    BOOLEAN list = !Section || !Key, found = FALSE, in = FALSE;
    PWCHAR p = text, end = text ? text + n : NULL, ls, le;
    while (text && IniLine(&p, end, &ls, &le)) {
        Trim(&ls, &le);
        if (ls < le && *ls == L'[') {
            PWCHAR c = ls + 1, ce = c;
            while (ce < le && *ce != L']') ce++;
            in = Section && (ULONG)(ce - c) == wcslen(Section) && !_wcsnicmp(c, Section, ce - c);
            if (!Section) {
                for (PWCHAR x = c; x < ce && o + 2 < Size; x++) Out[o++] = *x;
                if (o + 1 < Size) Out[o++] = 0;
            }
            continue;
        }
        if (!in || ls >= le || *ls == L';') continue;
        PWCHAR eq = ls;
        while (eq < le && *eq != L'=') eq++;
        PWCHAR ks = ls, ke = eq;
        Trim(&ks, &ke);
        if (list) {
            for (PWCHAR x = ks; x < ke && o + 2 < Size; x++) Out[o++] = *x;
            if (o + 1 < Size) Out[o++] = 0;
            continue;
        }
        if ((ULONG)(ke - ks) == wcslen(Key) && !_wcsnicmp(ks, Key, ke - ks) && eq < le) {
            PWCHAR vs = eq + 1, ve = le;
            Trim(&vs, &ve);
            if (ve - vs >= 2 && (*vs == L'"' || *vs == L'\'') && ve[-1] == *vs) { vs++; ve--; }
            for (PWCHAR x = vs; x < ve && o + 1 < Size; x++) Out[o++] = *x;
            Out[o] = 0;
            found = TRUE;
            break;
        }
    }
    if (text) ExFreePool(text);
    if (list) {
        if (o + 1 > Size) o = Size - 1;
        Out[o] = 0;
        return o ? o - 0 : 0;
    }
    if (!found) {
        o = 0;
        if (Default) {
            /* trailing blanks are dropped from the default too */
            LPCWSTR ds = Default, de = Default + wcslen(Default);
            while (de > ds && de[-1] == L' ') de--;
            for (LPCWSTR x = ds; x < de && o + 1 < Size; x++) Out[o++] = *x;
        }
        Out[o] = 0;
    }
    return o;
}

static BOOL IniSet(LPCWSTR Section, LPCWSTR Key, LPCWSTR Value, LPCWSTR File)
{
    if (!Section) return FALSE;
    WCHAR path[MAX_PATH];
    IniPath(File, path);
    ULONG n;
    PWCHAR text = IniLoad(path, &n);
    PWCHAR out = ExAllocatePoolWithTag(NonPagedPool, (n + 1024) * 2, 'iI23');
    if (!out) { if (text) ExFreePool(text); return FALSE; }
    ULONG o = 0;
    BOOLEAN in = FALSE, done = FALSE, seenSection = FALSE;
#define PUT(s, e) do { for (PCWSTR _x = (s); _x < (e); _x++) out[o++] = *_x; } while (0)
#define PUTS(s) do { for (PCWSTR _x = (s); *_x; _x++) out[o++] = *_x; } while (0)
    PWCHAR p = text, end = text ? text + n : NULL, ls, le;
    while (text && IniLine(&p, end, &ls, &le)) {
        PWCHAR ts = ls, te = le;
        Trim(&ts, &te);
        if (ts < te && *ts == L'[') {
            if (in && !done && Key && Value) { PUTS(Key); out[o++] = L'='; PUTS(Value); PUTS(L"\r\n"); done = TRUE; }
            PWCHAR c = ts + 1, ce = c;
            while (ce < te && *ce != L']') ce++;
            in = (ULONG)(ce - c) == wcslen(Section) && !_wcsnicmp(c, Section, ce - c);
            if (in) seenSection = TRUE;
            if (in && !Key) continue;                  /* deleting the section */
        } else if (in) {
            if (!Key) continue;
            PWCHAR eq = ts;
            while (eq < te && *eq != L'=') eq++;
            PWCHAR ks = ts, ke = eq;
            Trim(&ks, &ke);
            if (eq < te && (ULONG)(ke - ks) == wcslen(Key) && !_wcsnicmp(ks, Key, ke - ks)) {
                if (Value && !done) { PUTS(Key); out[o++] = L'='; PUTS(Value); PUTS(L"\r\n"); }
                done = TRUE;
                continue;
            }
            if (ts == te && !done && Value) { PUTS(Key); out[o++] = L'='; PUTS(Value); PUTS(L"\r\n"); done = TRUE; }
        }
        PUT(ls, le);
        PUTS(L"\r\n");
        if (o > n + 900) break;
    }
    if (!done && Key && Value) {
        if (!seenSection) { PUTS(L"["); PUTS(Section); PUTS(L"]\r\n"); }
        else if (!in) { /* the section was earlier in the file, already closed: add it again (rare) */ PUTS(L"["); PUTS(Section); PUTS(L"]\r\n"); }
        PUTS(Key); out[o++] = L'='; PUTS(Value); PUTS(L"\r\n");
    }
#undef PUT
#undef PUTS
    PCHAR a = ExAllocatePoolWithTag(NonPagedPool, o + 1, 'iI23');
    BOOL ok = FALSE;
    if (a) {
        W32WtoA(a, o + 1, out, (LONG)o);
        ok = NT_SUCCESS(IoWriteWholeFile(path, a, o));
        ExFreePool(a);
    }
    ExFreePool(out);
    if (text) ExFreePool(text);
    return ok;
}

DWORD WINAPI kernel32_GetPrivateProfileStringW(LPCWSTR s, LPCWSTR k, LPCWSTR d, LPWSTR o, DWORD n, LPCWSTR f) { return IniGet(s, k, d, o, n, f); }
DWORD WINAPI kernel32_GetPrivateProfileStringA(LPCSTR s, LPCSTR k, LPCSTR d, LPSTR o, DWORD n, LPCSTR f)
{
    PWCHAR ws = W32DupAtoW(s), wk = W32DupAtoW(k), wd = W32DupAtoW(d), wf = W32DupAtoW(f);
    PWCHAR out = W32Alloc((n + 1) * 2);
    DWORD r = out ? IniGet(ws, wk, wd, out, n, wf) : 0;
    if (out && o && n) { W32WtoA(o, n, out, (LONG)(s && k ? r + 1 : MIN(r + 2, n))); if (s && k) o[MIN(r, n - 1)] = 0; }
    W32Free(ws); W32Free(wk); W32Free(wd); W32Free(wf); W32Free(out);
    return r;
}
UINT WINAPI kernel32_GetPrivateProfileIntW(LPCWSTR s, LPCWSTR k, INT d, LPCWSTR f)
{
    WCHAR b[32];
    if (!IniGet(s, k, NULL, b, 32, f)) return d;
    LONG v = 0, sign = 1;
    PWCHAR p = b;
    if (*p == L'-') { sign = -1; p++; }
    if (*p < L'0' || *p > L'9') return d == 0 ? 0 : (UINT)d * 0;
    while (*p >= L'0' && *p <= L'9') v = v * 10 + (*p++ - L'0');
    return (UINT)(v * sign);
}
UINT WINAPI kernel32_GetPrivateProfileIntA(LPCSTR s, LPCSTR k, INT d, LPCSTR f)
{
    PWCHAR ws = W32DupAtoW(s), wk = W32DupAtoW(k), wf = W32DupAtoW(f);
    UINT r = kernel32_GetPrivateProfileIntW(ws, wk, d, wf);
    W32Free(ws); W32Free(wk); W32Free(wf);
    return r;
}
BOOL WINAPI kernel32_WritePrivateProfileStringW(LPCWSTR s, LPCWSTR k, LPCWSTR v, LPCWSTR f) { return IniSet(s, k, v, f); }
BOOL WINAPI kernel32_WritePrivateProfileStringA(LPCSTR s, LPCSTR k, LPCSTR v, LPCSTR f)
{
    PWCHAR ws = W32DupAtoW(s), wk = W32DupAtoW(k), wv = W32DupAtoW(v), wf = W32DupAtoW(f);
    BOOL r = IniSet(ws, wk, wv, wf);
    W32Free(ws); W32Free(wk); W32Free(wv); W32Free(wf);
    return r;
}
DWORD WINAPI kernel32_GetPrivateProfileSectionW(LPCWSTR s, LPWSTR o, DWORD n, LPCWSTR f)
{
    /* "key=value\0key=value\0\0" */
    WCHAR keys[4096];
    DWORD kn = IniGet(s, NULL, NULL, keys, 4096, f), oo = 0;
    for (PWCHAR k = keys; k < keys + kn && *k; k += wcslen(k) + 1) {
        WCHAR v[1024];
        IniGet(s, k, L"", v, 1024, f);
        ULONG need = (ULONG)(wcslen(k) + wcslen(v) + 2);
        if (oo + need + 1 >= n) break;
        oo += W32Swprintf(o + oo, n - oo, L"%s=%s", k, v) + 1;
    }
    if (n) o[oo] = 0;
    return oo;
}
DWORD WINAPI kernel32_GetPrivateProfileSectionA(LPCSTR s, LPSTR o, DWORD n, LPCSTR f)
{
    PWCHAR ws = W32DupAtoW(s), wf = W32DupAtoW(f);
    PWCHAR out = W32Alloc((n + 1) * 2);
    DWORD r = out ? kernel32_GetPrivateProfileSectionW(ws, out, n, wf) : 0;
    if (out) W32WtoA(o, n, out, (LONG)MIN(r + 1, n));
    W32Free(ws); W32Free(wf); W32Free(out);
    return r;
}
DWORD WINAPI kernel32_GetPrivateProfileSectionNamesW(LPWSTR o, DWORD n, LPCWSTR f) { return IniGet(NULL, NULL, NULL, o, n, f); }
DWORD WINAPI kernel32_GetPrivateProfileSectionNamesA(LPSTR o, DWORD n, LPCSTR f)
{
    PWCHAR wf = W32DupAtoW(f), out = W32Alloc((n + 1) * 2);
    DWORD r = out ? IniGet(NULL, NULL, NULL, out, n, wf) : 0;
    if (out) W32WtoA(o, n, out, (LONG)MIN(r + 1, n));
    W32Free(wf); W32Free(out);
    return r;
}
BOOL WINAPI kernel32_WritePrivateProfileSectionW(LPCWSTR s, LPCWSTR data, LPCWSTR f)
{
    IniSet(s, NULL, NULL, f);
    for (LPCWSTR p = data; p && *p; p += wcslen(p) + 1) {
        WCHAR k[256];
        LPCWSTR eq = wcschr(p, L'=');
        if (!eq) continue;
        ULONG kl = MIN((ULONG)(eq - p), 255u);
        memcpy(k, p, kl * 2);
        k[kl] = 0;
        IniSet(s, k, eq + 1, f);
    }
    return TRUE;
}
BOOL WINAPI kernel32_GetPrivateProfileStructW(LPCWSTR s, LPCWSTR k, LPVOID b, UINT n, LPCWSTR f)
{
    WCHAR hex[1024];
    DWORD l = IniGet(s, k, NULL, hex, 1024, f);
    if (l != n * 2 + 2) return FALSE;
    BYTE sum = 0;
    for (UINT i = 0; i <= n; i++) {
        BYTE v = 0;
        for (int j = 0; j < 2; j++) {
            WCHAR c = hex[i * 2 + j];
            v = (BYTE)(v * 16 + (c >= L'0' && c <= L'9' ? c - L'0' : (c | 0x20) - L'a' + 10));
        }
        if (i < n) { ((PBYTE)b)[i] = v; sum += v; }
        else if (v != sum) return FALSE;
    }
    return TRUE;
}
BOOL WINAPI kernel32_WritePrivateProfileStructW(LPCWSTR s, LPCWSTR k, LPVOID b, UINT n, LPCWSTR f)
{
    PWCHAR hex = W32Alloc((n * 2 + 4) * 2);
    if (!hex) return FALSE;
    BYTE sum = 0;
    for (UINT i = 0; i < n; i++) { W32Swprintf(hex + i * 2, 3, L"%02X", ((PBYTE)b)[i]); sum += ((PBYTE)b)[i]; }
    W32Swprintf(hex + n * 2, 3, L"%02X", sum);
    BOOL r = IniSet(s, k, hex, f);
    W32Free(hex);
    return r;
}
BOOL WINAPI kernel32_GetPrivateProfileStructA(LPCSTR s, LPCSTR k, LPVOID b, UINT n, LPCSTR f)
{
    PWCHAR ws = W32DupAtoW(s), wk = W32DupAtoW(k), wf = W32DupAtoW(f);
    BOOL r = kernel32_GetPrivateProfileStructW(ws, wk, b, n, wf);
    W32Free(ws); W32Free(wk); W32Free(wf);
    return r;
}
BOOL WINAPI kernel32_WritePrivateProfileStructA(LPCSTR s, LPCSTR k, LPVOID b, UINT n, LPCSTR f)
{
    PWCHAR ws = W32DupAtoW(s), wk = W32DupAtoW(k), wf = W32DupAtoW(f);
    BOOL r = kernel32_WritePrivateProfileStructW(ws, wk, b, n, wf);
    W32Free(ws); W32Free(wk); W32Free(wf);
    return r;
}
DWORD WINAPI kernel32_GetProfileStringW(LPCWSTR s, LPCWSTR k, LPCWSTR d, LPWSTR o, DWORD n) { return IniGet(s, k, d, o, n, NULL); }
DWORD WINAPI kernel32_GetProfileStringA(LPCSTR s, LPCSTR k, LPCSTR d, LPSTR o, DWORD n) { return kernel32_GetPrivateProfileStringA(s, k, d, o, n, NULL); }
UINT WINAPI kernel32_GetProfileIntW(LPCWSTR s, LPCWSTR k, INT d) { return kernel32_GetPrivateProfileIntW(s, k, d, NULL); }
UINT WINAPI kernel32_GetProfileIntA(LPCSTR s, LPCSTR k, INT d) { return kernel32_GetPrivateProfileIntA(s, k, d, NULL); }
BOOL WINAPI kernel32_WriteProfileStringW(LPCWSTR s, LPCWSTR k, LPCWSTR v) { return IniSet(s, k, v, NULL); }
BOOL WINAPI kernel32_WriteProfileStringA(LPCSTR s, LPCSTR k, LPCSTR v) { return kernel32_WritePrivateProfileStringA(s, k, v, NULL); }
DWORD WINAPI kernel32_GetProfileSectionW(LPCWSTR s, LPWSTR o, DWORD n) { return kernel32_GetPrivateProfileSectionW(s, o, n, NULL); }
