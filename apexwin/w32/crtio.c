/*
 * crtio.c - msvcrt: files. The low-level descriptors (_open, _read, _write...) on kernel32
 * handles with Windows' text mode (CR LF on disk, LF in the program), buffered FILE streams
 * on top of them, the printf and scanf families, the file system helpers (_stat, _findfirst,
 * _splitpath...), and console I/O (_getch, _kbhit...).
 */
#include "crt.h"

HANDLE WINAPI kernel32_CreateFileW(LPCWSTR, DWORD, DWORD, PVOID, DWORD, DWORD, HANDLE);
BOOL WINAPI kernel32_ReadFile(HANDLE, LPVOID, DWORD, LPDWORD, PVOID);
BOOL WINAPI kernel32_WriteFile(HANDLE, LPCVOID, DWORD, LPDWORD, PVOID);
BOOL WINAPI kernel32_CloseHandle(HANDLE);
DWORD WINAPI kernel32_SetFilePointer(HANDLE, LONG, PLONG, DWORD);
DWORD WINAPI kernel32_GetFileSize(HANDLE, LPDWORD);
BOOL WINAPI kernel32_SetEndOfFile(HANDLE);
DWORD WINAPI kernel32_GetFileType(HANDLE);
BOOL WINAPI kernel32_FlushFileBuffers(HANDLE);
DWORD WINAPI kernel32_GetLastError(VOID);
DWORD WINAPI kernel32_GetFileAttributesW(LPCWSTR);
BOOL WINAPI kernel32_SetFileAttributesW(LPCWSTR, DWORD);
BOOL WINAPI kernel32_DeleteFileW(LPCWSTR);
BOOL WINAPI kernel32_MoveFileW(LPCWSTR, LPCWSTR);
BOOL WINAPI kernel32_CreateDirectoryW(LPCWSTR, PVOID);
BOOL WINAPI kernel32_RemoveDirectoryW(LPCWSTR);
BOOL WINAPI kernel32_SetCurrentDirectoryW(LPCWSTR);
DWORD WINAPI kernel32_GetCurrentDirectoryW(DWORD, LPWSTR);
DWORD WINAPI kernel32_GetFullPathNameW(LPCWSTR, DWORD, LPWSTR, LPWSTR *);
HANDLE WINAPI kernel32_FindFirstFileW(LPCWSTR, PVOID);
BOOL WINAPI kernel32_FindNextFileW(HANDLE, PVOID);
BOOL WINAPI kernel32_FindClose(HANDLE);
BOOL WINAPI kernel32_GetFileTime(HANDLE, PVOID, PVOID, PVOID);
BOOL WINAPI kernel32_SetFileTime(HANDLE, const VOID *, const VOID *, const VOID *);
DWORD WINAPI kernel32_GetTempPathW(DWORD, LPWSTR);
BOOL WINAPI kernel32_DuplicateHandle(HANDLE, HANDLE, HANDLE, HANDLE *, DWORD, BOOL, DWORD);
HANDLE WINAPI kernel32_GetCurrentProcess(VOID);
BOOL WINAPI kernel32_ReadConsoleInputA(HANDLE, PVOID, DWORD, LPDWORD);
BOOL WINAPI kernel32_PeekConsoleInputA(HANDLE, PVOID, DWORD, LPDWORD);
BOOL WINAPI kernel32_GetNumberOfConsoleInputEvents(HANDLE, LPDWORD);
BOOL WINAPI kernel32_WriteConsoleA(HANDLE, const VOID *, DWORD, LPDWORD, LPVOID);
BOOL WINAPI kernel32_WriteConsoleW(HANDLE, const VOID *, DWORD, LPDWORD, LPVOID);
BOOL WINAPI kernel32_GetConsoleMode(HANDLE, LPDWORD);
BOOL WINAPI kernel32_SetConsoleMode(HANDLE, DWORD);
VOID WINAPI kernel32_Sleep(DWORD);

#define EOF (-1)
#define BUFSIZE 4096
#define FL_READING 0x10000
#define FL_WRITING 0x20000
#define FL_NOBUF 0x40000
#define FL_USED 0x80000

/* ------------------------------------------------------------ descriptors */
static CRTFD *Fd(int fd)
{
    if (fd < 0 || fd >= CRT_FDS) return NULL;
    CRTFD *f = &Crt()->Fd[fd];
    return (f->Flags & CRT_FOPEN) ? f : NULL;
}

static int NewFd(HANDLE h, UCHAR flags)
{
    CRT *c = Crt();
    for (int i = 3; i < CRT_FDS; i++)
        if (!(c->Fd[i].Flags & CRT_FOPEN)) {
            c->Fd[i].Handle = h;
            c->Fd[i].Flags = flags | CRT_FOPEN;
            c->Fd[i].HasPending = FALSE;
            return i;
        }
    c->Errno = CRT_EMFILE;
    return -1;
}

static BOOLEAN IsConsole(HANDLE h) { DWORD m; return h && kernel32_GetConsoleMode(h, &m); }

int __cdecl msvcrt__wsopen(const wchar_t *path, int oflag, int share, ...)
{
    DWORD access = (oflag & 3) == CRT_O_WRONLY ? GENERIC_WRITE : (oflag & 3) == CRT_O_RDWR ? GENERIC_READ | GENERIC_WRITE : GENERIC_READ;
    DWORD disp;
    if ((oflag & (CRT_O_CREAT | CRT_O_EXCL)) == (CRT_O_CREAT | CRT_O_EXCL)) disp = CREATE_NEW;
    else if ((oflag & (CRT_O_CREAT | CRT_O_TRUNC)) == (CRT_O_CREAT | CRT_O_TRUNC)) disp = CREATE_ALWAYS;
    else if (oflag & CRT_O_CREAT) disp = OPEN_ALWAYS;
    else if (oflag & CRT_O_TRUNC) disp = TRUNCATE_EXISTING;
    else disp = OPEN_EXISTING;
    DWORD sh = share == 0x10 ? 0 : share == 0x20 ? FILE_SHARE_READ : share == 0x30 ? FILE_SHARE_WRITE : FILE_SHARE_READ | FILE_SHARE_WRITE;
    HANDLE h = kernel32_CreateFileW(path, access, sh, NULL, disp, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) { CrtErrnoFromWin32(kernel32_GetLastError()); return -1; }
    UCHAR fl = 0;
    if (oflag & CRT_O_APPEND) fl |= CRT_FAPPEND;
    if (!(oflag & CRT_O_BINARY) && ((oflag & CRT_O_TEXT) || Crt()->Fmode != CRT_O_BINARY)) fl |= CRT_FTEXT;
    if (kernel32_GetFileType(h) == 2 /* FILE_TYPE_CHAR */) fl |= CRT_FDEV;
    int fd = NewFd(h, fl);
    if (fd < 0) kernel32_CloseHandle(h);
    return fd;
}
int __cdecl msvcrt__sopen(const char *path, int oflag, int share, ...)
{
    WCHAR w[MAX_PATH];
    W32AtoW(w, MAX_PATH, path, -1);
    return msvcrt__wsopen(w, oflag, share);
}
int __cdecl msvcrt__wopen(const wchar_t *path, int oflag, ...) { return msvcrt__wsopen(path, oflag, 0x40); }
int __cdecl msvcrt__open(const char *path, int oflag, ...) { return msvcrt__sopen(path, oflag, 0x40); }
int __cdecl msvcrt__creat(const char *path, int mode) { UNREFERENCED_PARAMETER(mode); return msvcrt__open(path, CRT_O_CREAT | CRT_O_TRUNC | CRT_O_RDWR); }
int __cdecl msvcrt__wcreat(const wchar_t *path, int mode) { UNREFERENCED_PARAMETER(mode); return msvcrt__wopen(path, CRT_O_CREAT | CRT_O_TRUNC | CRT_O_RDWR); }
int __cdecl msvcrt__sopen_s(int *fd, const char *p, int o, int s, int m) { UNREFERENCED_PARAMETER(m); *fd = msvcrt__sopen(p, o, s); return *fd < 0 ? Crt()->Errno : 0; }
int __cdecl msvcrt__wsopen_s(int *fd, const wchar_t *p, int o, int s, int m) { UNREFERENCED_PARAMETER(m); *fd = msvcrt__wsopen(p, o, s); return *fd < 0 ? Crt()->Errno : 0; }

int __cdecl msvcrt__close(int fd)
{
    CRTFD *f = Fd(fd);
    if (!f) { Crt()->Errno = CRT_EBADF; return -1; }
    if (fd > 2 || !IsConsole(f->Handle)) kernel32_CloseHandle(f->Handle);
    f->Flags = 0;
    f->Handle = NULL;
    return 0;
}

static int RawRead(CRTFD *f, void *buf, unsigned n)
{
    DWORD got = 0;
    if (!kernel32_ReadFile(f->Handle, buf, n, &got, NULL)) {
        DWORD e = kernel32_GetLastError();
        if (e == ERROR_BROKEN_PIPE || e == ERROR_HANDLE_EOF) return 0;
        CrtErrnoFromWin32(e);
        return -1;
    }
    return (int)got;
}

int __cdecl msvcrt__read(int fd, void *buf, unsigned n)
{
    CRTFD *f = Fd(fd);
    if (!f) { Crt()->Errno = CRT_EBADF; return -1; }
    if (!n) return 0;
    char *b = buf;
    unsigned k = 0;
    if (f->HasPending) { b[k++] = f->Pending; f->HasPending = FALSE; }
    if (k < n) {
        int r = RawRead(f, b + k, n - k);
        if (r < 0) return k ? (int)k : -1;
        k += r;
    }
    if (!(f->Flags & CRT_FTEXT) || !k) return (int)k;
    /* text: CR LF -> LF, and ^Z ends a file */
    unsigned o = 0;
    for (unsigned i = 0; i < k; i++) {
        char c = b[i];
        if (c == 0x1A && !(f->Flags & CRT_FDEV)) { f->Flags |= CRT_FEOF; break; }
        if (c == '\r') {
            if (i + 1 < k) { if (b[i + 1] == '\n') continue; }
            else {
                /* the CR is last: is a LF next? */
                char nx;
                int r = RawRead(f, &nx, 1);
                if (r == 1) {
                    if (nx == '\n') { b[o++] = '\n'; continue; }
                    f->Pending = nx;
                    f->HasPending = TRUE;
                }
            }
        }
        b[o++] = c;
    }
    return (int)o;
}

static int RawWrite(CRTFD *f, const void *buf, unsigned n)
{
    DWORD put = 0;
    if (f->Flags & CRT_FAPPEND) kernel32_SetFilePointer(f->Handle, 0, NULL, 2);
    if (!kernel32_WriteFile(f->Handle, buf, n, &put, NULL)) { CrtErrnoFromWin32(kernel32_GetLastError()); return -1; }
    return (int)put;
}

int __cdecl msvcrt__write(int fd, const void *buf, unsigned n)
{
    CRTFD *f = Fd(fd);
    if (!f) { Crt()->Errno = CRT_EBADF; return -1; }
    if (!(f->Flags & CRT_FTEXT)) return RawWrite(f, buf, n);
    /* text: LF -> CR LF, in pieces */
    const char *s = buf;
    char tmp[1024];
    unsigned i = 0;
    while (i < n) {
        unsigned k = 0;
        while (i < n && k < sizeof(tmp) - 2) {
            if (s[i] == '\n') tmp[k++] = '\r';
            tmp[k++] = s[i++];
        }
        if (RawWrite(f, tmp, k) < 0) return -1;
    }
    return (int)n;
}

CLONG __cdecl msvcrt__lseek(int fd, CLONG off, int org)
{
    CRTFD *f = Fd(fd);
    if (!f) { Crt()->Errno = CRT_EBADF; return -1; }
    if (org == 1 && f->HasPending) off--;
    f->HasPending = FALSE;
    DWORD r = kernel32_SetFilePointer(f->Handle, off, NULL, (DWORD)org);
    if (r == 0xFFFFFFFF) { CrtErrnoFromWin32(kernel32_GetLastError()); return -1; }
    f->Flags &= ~CRT_FEOF;
    return (CLONG)r;
}
LONGLONG __cdecl msvcrt__lseeki64(int fd, LONGLONG off, int org) { return msvcrt__lseek(fd, (CLONG)off, org); }
CLONG __cdecl msvcrt__tell(int fd) { return msvcrt__lseek(fd, 0, 1); }
LONGLONG __cdecl msvcrt__telli64(int fd) { return msvcrt__lseek(fd, 0, 1); }
CLONG __cdecl msvcrt__filelength(int fd)
{
    CRTFD *f = Fd(fd);
    if (!f) { Crt()->Errno = CRT_EBADF; return -1; }
    return (CLONG)kernel32_GetFileSize(f->Handle, NULL);
}
LONGLONG __cdecl msvcrt__filelengthi64(int fd) { return msvcrt__filelength(fd); }
int __cdecl msvcrt__eof(int fd)
{
    CRTFD *f = Fd(fd);
    if (!f) { Crt()->Errno = CRT_EBADF; return -1; }
    if (f->HasPending) return 0;
    DWORD pos = kernel32_SetFilePointer(f->Handle, 0, NULL, 1);
    return pos >= kernel32_GetFileSize(f->Handle, NULL);
}
int __cdecl msvcrt__chsize(int fd, CLONG size)
{
    CRTFD *f = Fd(fd);
    if (!f) { Crt()->Errno = CRT_EBADF; return -1; }
    DWORD pos = kernel32_SetFilePointer(f->Handle, 0, NULL, 1);
    kernel32_SetFilePointer(f->Handle, size, NULL, 0);
    BOOL ok = kernel32_SetEndOfFile(f->Handle);
    kernel32_SetFilePointer(f->Handle, (LONG)MIN(pos, (DWORD)size), NULL, 0);
    return ok ? 0 : -1;
}
int __cdecl msvcrt__chsize_s(int fd, LONGLONG size) { return msvcrt__chsize(fd, (CLONG)size) ? Crt()->Errno : 0; }
int __cdecl msvcrt__commit(int fd) { CRTFD *f = Fd(fd); if (!f) return -1; kernel32_FlushFileBuffers(f->Handle); return 0; }
int __cdecl msvcrt__setmode(int fd, int mode)
{
    CRTFD *f = Fd(fd);
    if (!f) { Crt()->Errno = CRT_EBADF; return -1; }
    int old = (f->Flags & CRT_FTEXT) ? CRT_O_TEXT : CRT_O_BINARY;
    if (mode == CRT_O_BINARY) f->Flags &= ~CRT_FTEXT; else f->Flags |= CRT_FTEXT;
    return old;
}
int __cdecl msvcrt__isatty(int fd) { CRTFD *f = Fd(fd); return f && (f->Flags & CRT_FDEV || IsConsole(f->Handle)) ? 0x40 : 0; }
intptr_t __cdecl msvcrt__get_osfhandle(int fd) { CRTFD *f = Fd(fd); if (!f) { Crt()->Errno = CRT_EBADF; return -1; } return (intptr_t)f->Handle; }
int __cdecl msvcrt__open_osfhandle(intptr_t h, int flags)
{
    UCHAR fl = 0;
    if (flags & CRT_O_APPEND) fl |= CRT_FAPPEND;
    if (flags & CRT_O_TEXT) fl |= CRT_FTEXT;
    if (IsConsole((HANDLE)h)) fl |= CRT_FDEV;
    return NewFd((HANDLE)h, fl);
}
int __cdecl msvcrt__dup(int fd)
{
    CRTFD *f = Fd(fd);
    if (!f) { Crt()->Errno = CRT_EBADF; return -1; }
    HANDLE h;
    if (!kernel32_DuplicateHandle(kernel32_GetCurrentProcess(), f->Handle, kernel32_GetCurrentProcess(), &h, 0, FALSE, 2)) h = f->Handle;
    return NewFd(h, f->Flags & ~CRT_FOPEN);
}
int __cdecl msvcrt__dup2(int a, int b)
{
    CRTFD *f = Fd(a);
    if (!f || b < 0 || b >= CRT_FDS) { Crt()->Errno = CRT_EBADF; return -1; }
    if (Fd(b)) msvcrt__close(b);
    CRTFD *d = &Crt()->Fd[b];
    HANDLE h;
    if (!kernel32_DuplicateHandle(kernel32_GetCurrentProcess(), f->Handle, kernel32_GetCurrentProcess(), &h, 0, FALSE, 2)) h = f->Handle;
    d->Handle = h;
    d->Flags = f->Flags;
    d->HasPending = FALSE;
    return 0;
}
int __cdecl msvcrt__locking(int fd, int m, CLONG n) { UNREFERENCED_PARAMETER(fd); UNREFERENCED_PARAMETER(m); UNREFERENCED_PARAMETER(n); return 0; }
int __cdecl msvcrt__umask(int m) { UNREFERENCED_PARAMETER(m); return 0; }
int __cdecl msvcrt__pipe(int *fds, unsigned size, int mode) { UNREFERENCED_PARAMETER(fds); UNREFERENCED_PARAMETER(size); UNREFERENCED_PARAMETER(mode); Crt()->Errno = CRT_EMFILE; return -1; }

/* ------------------------------------------------------------ paths and the file system */
static LPCWSTR WPath(const char *s, PWCHAR buf) { if (!s) return NULL; W32AtoW(buf, MAX_PATH, s, -1); return buf; }

int __cdecl msvcrt__waccess(const wchar_t *p, int mode)
{
    DWORD a = kernel32_GetFileAttributesW(p);
    if (a == INVALID_FILE_ATTRIBUTES) { CrtErrnoFromWin32(kernel32_GetLastError()); return -1; }
    if ((mode & 2) && (a & FILE_ATTRIBUTE_READONLY)) { Crt()->Errno = CRT_EACCES; return -1; }
    return 0;
}
int __cdecl msvcrt__access(const char *p, int mode) { WCHAR b[MAX_PATH]; return msvcrt__waccess(WPath(p, b), mode); }
int __cdecl msvcrt__access_s(const char *p, int mode) { return msvcrt__access(p, mode) ? Crt()->Errno : 0; }
int __cdecl msvcrt__wchmod(const wchar_t *p, int mode)
{
    DWORD a = kernel32_GetFileAttributesW(p);
    if (a == INVALID_FILE_ATTRIBUTES) { CrtErrnoFromWin32(kernel32_GetLastError()); return -1; }
    a = (mode & 0x80) ? (a & ~FILE_ATTRIBUTE_READONLY) : (a | FILE_ATTRIBUTE_READONLY);
    return kernel32_SetFileAttributesW(p, a) ? 0 : -1;
}
int __cdecl msvcrt__chmod(const char *p, int mode) { WCHAR b[MAX_PATH]; return msvcrt__wchmod(WPath(p, b), mode); }
int __cdecl msvcrt__wunlink(const wchar_t *p) { if (kernel32_DeleteFileW(p)) return 0; CrtErrnoFromWin32(kernel32_GetLastError()); return -1; }
int __cdecl msvcrt__unlink(const char *p) { WCHAR b[MAX_PATH]; return msvcrt__wunlink(WPath(p, b)); }
int __cdecl msvcrt_remove(const char *p) { return msvcrt__unlink(p); }
int __cdecl msvcrt__wremove(const wchar_t *p) { return msvcrt__wunlink(p); }
int __cdecl msvcrt__wrename(const wchar_t *a, const wchar_t *b) { if (kernel32_MoveFileW(a, b)) return 0; CrtErrnoFromWin32(kernel32_GetLastError()); return -1; }
int __cdecl msvcrt_rename(const char *a, const char *b) { WCHAR x[MAX_PATH], y[MAX_PATH]; return msvcrt__wrename(WPath(a, x), WPath(b, y)); }
int __cdecl msvcrt__wmkdir(const wchar_t *p) { if (kernel32_CreateDirectoryW(p, NULL)) return 0; CrtErrnoFromWin32(kernel32_GetLastError()); return -1; }
int __cdecl msvcrt__mkdir(const char *p) { WCHAR b[MAX_PATH]; return msvcrt__wmkdir(WPath(p, b)); }
int __cdecl msvcrt__wrmdir(const wchar_t *p) { if (kernel32_RemoveDirectoryW(p)) return 0; CrtErrnoFromWin32(kernel32_GetLastError()); return -1; }
int __cdecl msvcrt__rmdir(const char *p) { WCHAR b[MAX_PATH]; return msvcrt__wrmdir(WPath(p, b)); }
int __cdecl msvcrt__wchdir(const wchar_t *p) { if (kernel32_SetCurrentDirectoryW(p)) return 0; CrtErrnoFromWin32(kernel32_GetLastError()); return -1; }
int __cdecl msvcrt__chdir(const char *p) { WCHAR b[MAX_PATH]; return msvcrt__wchdir(WPath(p, b)); }
wchar_t *__cdecl msvcrt__wgetcwd(wchar_t *buf, int n)
{
    WCHAR tmp[MAX_PATH];
    DWORD l = kernel32_GetCurrentDirectoryW(MAX_PATH, tmp);
    if (!buf) { buf = msvcrt_malloc(MAX((ULONG)n, l + 1) * sizeof(WCHAR)); if (!buf) return NULL; n = (int)MAX((ULONG)n, l + 1); }
    if ((int)l >= n) { Crt()->Errno = CRT_ERANGE; return NULL; }
    memcpy(buf, tmp, (l + 1) * sizeof(WCHAR));
    return buf;
}
char *__cdecl msvcrt__getcwd(char *buf, int n)
{
    WCHAR tmp[MAX_PATH];
    DWORD l = kernel32_GetCurrentDirectoryW(MAX_PATH, tmp);
    if (!buf) { buf = msvcrt_malloc(MAX((ULONG)n, l + 1)); if (!buf) return NULL; n = (int)MAX((ULONG)n, l + 1); }
    if ((int)l >= n) { Crt()->Errno = CRT_ERANGE; return NULL; }
    W32WtoA(buf, n, tmp, -1);
    return buf;
}
char *__cdecl msvcrt__getdcwd(int d, char *buf, int n) { UNREFERENCED_PARAMETER(d); return msvcrt__getcwd(buf, n); }
wchar_t *__cdecl msvcrt__wgetdcwd(int d, wchar_t *buf, int n) { UNREFERENCED_PARAMETER(d); return msvcrt__wgetcwd(buf, n); }
int __cdecl msvcrt__getdrive(VOID)
{
    WCHAR tmp[MAX_PATH];
    kernel32_GetCurrentDirectoryW(MAX_PATH, tmp);
    WCHAR c = W32Upper(tmp[0]);
    return c >= L'A' && c <= L'Z' ? c - L'A' + 1 : 3;
}
int __cdecl msvcrt__chdrive(int d) { WCHAR p[4] = { (WCHAR)(L'A' + d - 1), L':', L'\\', 0 }; return msvcrt__wchdir(p); }
unsigned CLONG __cdecl msvcrt__getdrives(VOID) { DWORD WINAPI kernel32_GetLogicalDrives(VOID); return kernel32_GetLogicalDrives(); }
wchar_t *__cdecl msvcrt__wfullpath(wchar_t *out, const wchar_t *p, size_t n)
{
    WCHAR tmp[MAX_PATH];
    DWORD l = kernel32_GetFullPathNameW(p && *p ? p : L".", MAX_PATH, tmp, NULL);
    if (!l) return NULL;
    if (!out) { out = msvcrt_malloc((l + 1) * sizeof(WCHAR)); n = l + 1; }
    if (!out || l >= n) return NULL;
    memcpy(out, tmp, (l + 1) * sizeof(WCHAR));
    return out;
}
char *__cdecl msvcrt__fullpath(char *out, const char *p, size_t n)
{
    WCHAR wp[MAX_PATH], tmp[MAX_PATH];
    if (!msvcrt__wfullpath(tmp, p ? WPath(p, wp) : NULL, MAX_PATH)) return NULL;
    size_t l = wcslen(tmp);
    if (!out) { out = msvcrt_malloc(l + 1); n = l + 1; }
    if (!out || l >= n) return NULL;
    W32WtoA(out, (ULONG)n, tmp, -1);
    return out;
}
void __cdecl msvcrt__splitpath(const char *path, char *drive, char *dir, char *fname, char *ext)
{
    const char *p = path, *lastSlash = NULL, *dot = NULL;
    if (drive) drive[0] = 0;
    if (p[0] && p[1] == ':') { if (drive) { drive[0] = p[0]; drive[1] = ':'; drive[2] = 0; } p += 2; }
    for (const char *q = p; *q; q++) { if (*q == '\\' || *q == '/') lastSlash = q; }
    const char *name = lastSlash ? lastSlash + 1 : p;
    for (const char *q = name; *q; q++) if (*q == '.') dot = q;
    if (dir) { size_t l = name - p; memcpy(dir, p, l); dir[l] = 0; }
    if (!dot) dot = name + strlen(name);
    if (fname) { size_t l = dot - name; memcpy(fname, name, l); fname[l] = 0; }
    if (ext) strcpy(ext, dot);
}
void __cdecl msvcrt__wsplitpath(const wchar_t *path, wchar_t *drive, wchar_t *dir, wchar_t *fname, wchar_t *ext)
{
    const wchar_t *p = path, *lastSlash = NULL, *dot = NULL;
    if (drive) drive[0] = 0;
    if (p[0] && p[1] == L':') { if (drive) { drive[0] = p[0]; drive[1] = L':'; drive[2] = 0; } p += 2; }
    for (const wchar_t *q = p; *q; q++) { if (*q == L'\\' || *q == L'/') lastSlash = q; }
    const wchar_t *name = lastSlash ? lastSlash + 1 : p;
    for (const wchar_t *q = name; *q; q++) if (*q == L'.') dot = q;
    if (dir) { size_t l = name - p; memcpy(dir, p, l * 2); dir[l] = 0; }
    if (!dot) dot = name + wcslen(name);
    if (fname) { size_t l = dot - name; memcpy(fname, name, l * 2); fname[l] = 0; }
    if (ext) wcscpy(ext, dot);
}
int __cdecl msvcrt__splitpath_s(const char *p, char *d, size_t dn, char *di, size_t din, char *f, size_t fn, char *e, size_t en)
{
    UNREFERENCED_PARAMETER(dn); UNREFERENCED_PARAMETER(din); UNREFERENCED_PARAMETER(fn); UNREFERENCED_PARAMETER(en);
    msvcrt__splitpath(p, d, di, f, e);
    return 0;
}
void __cdecl msvcrt__makepath(char *out, const char *drive, const char *dir, const char *fname, const char *ext)
{
    out[0] = 0;
    if (drive && *drive) { out[0] = drive[0]; out[1] = ':'; out[2] = 0; }
    if (dir && *dir) { strcat(out, dir); char c = dir[strlen(dir) - 1]; if (c != '\\' && c != '/') strcat(out, "\\"); }
    if (fname) strcat(out, fname);
    if (ext && *ext) { if (*ext != '.') strcat(out, "."); strcat(out, ext); }
}
void __cdecl msvcrt__wmakepath(wchar_t *out, const wchar_t *drive, const wchar_t *dir, const wchar_t *fname, const wchar_t *ext)
{
    out[0] = 0;
    if (drive && *drive) { out[0] = drive[0]; out[1] = L':'; out[2] = 0; }
    if (dir && *dir) { wcscat(out, dir); wchar_t c = dir[wcslen(dir) - 1]; if (c != L'\\' && c != L'/') wcscat(out, L"\\"); }
    if (fname) wcscat(out, fname);
    if (ext && *ext) { if (*ext != L'.') wcscat(out, L"."); wcscat(out, ext); }
}
int __cdecl msvcrt__makepath_s(char *out, size_t n, const char *a, const char *b, const char *c, const char *d) { UNREFERENCED_PARAMETER(n); msvcrt__makepath(out, a, b, c, d); return 0; }

/* _stat */
typedef struct { unsigned int st_dev; unsigned short st_ino, st_mode; short st_nlink, st_uid, st_gid; unsigned int st_rdev; CLONG st_size; CLONG st_atime_, st_mtime_, st_ctime_; } CRTSTAT;
typedef struct { unsigned int st_dev; unsigned short st_ino, st_mode; short st_nlink, st_uid, st_gid; unsigned int st_rdev; LONGLONG st_size; CLONG st_atime_, st_mtime_, st_ctime_; } CRTSTATI64;
typedef struct { unsigned int st_dev; unsigned short st_ino, st_mode; short st_nlink, st_uid, st_gid; unsigned int st_rdev; LONGLONG st_size; LONGLONG st_atime_, st_mtime_, st_ctime_; } CRTSTAT64;
typedef struct { DWORD Attr; ULONGLONG Create, Access, Write; DWORD SizeHigh, SizeLow; DWORD r0, r1; WCHAR Name[MAX_PATH]; WCHAR Alt[14]; } FINDDATAW;

static BOOLEAN StatI(const wchar_t *p, CRTSTAT64 *s, int *drive)
{
    FINDDATAW fd;
    memset(s, 0, sizeof(*s));
    size_t l = wcslen(p);
    /* a drive root or a path ending in a separator: just the attributes */
    DWORD a = kernel32_GetFileAttributesW(p);
    if (a == INVALID_FILE_ATTRIBUTES) { CrtErrnoFromWin32(kernel32_GetLastError()); return FALSE; }
    HANDLE h = (l > 3 && p[l - 1] != L'\\' && p[l - 1] != L'/') ? kernel32_FindFirstFileW(p, &fd) : INVALID_HANDLE_VALUE;
    if (h != INVALID_HANDLE_VALUE) {
        kernel32_FindClose(h);
        s->st_size = ((LONGLONG)fd.SizeHigh << 32) | fd.SizeLow;
        s->st_mtime_ = CrtUnixFromFileTime(fd.Write);
        s->st_atime_ = fd.Access ? CrtUnixFromFileTime(fd.Access) : s->st_mtime_;
        s->st_ctime_ = fd.Create ? CrtUnixFromFileTime(fd.Create) : s->st_mtime_;
    }
    unsigned short mode = (a & FILE_ATTRIBUTE_DIRECTORY) ? 0x4000 | 0x40 : 0x8000;
    mode |= (a & FILE_ATTRIBUTE_READONLY) ? 0x124 : 0x1B6;
    if (!(a & FILE_ATTRIBUTE_DIRECTORY) && l > 4) {
        const wchar_t *ext = p + l - 4;
        if (!_wcsicmp(ext, L".exe") || !_wcsicmp(ext, L".com") || !_wcsicmp(ext, L".bat") || !_wcsicmp(ext, L".cmd")) mode |= 0x49;
    }
    s->st_mode = mode;
    s->st_nlink = 1;
    int d = p[1] == L':' ? W32Upper(p[0]) - L'A' : msvcrt__getdrive() - 1;
    s->st_dev = s->st_rdev = (unsigned)d;
    if (drive) *drive = d;
    return TRUE;
}
int __cdecl msvcrt__wstat64(const wchar_t *p, CRTSTAT64 *s) { return StatI(p, s, NULL) ? 0 : -1; }
int __cdecl msvcrt__wstat(const wchar_t *p, CRTSTAT *o)
{
    CRTSTAT64 s;
    if (!StatI(p, &s, NULL)) return -1;
    o->st_dev = s.st_dev; o->st_ino = 0; o->st_mode = s.st_mode; o->st_nlink = 1; o->st_uid = o->st_gid = 0; o->st_rdev = s.st_rdev;
    o->st_size = (CLONG)s.st_size; o->st_atime_ = (CLONG)s.st_atime_; o->st_mtime_ = (CLONG)s.st_mtime_; o->st_ctime_ = (CLONG)s.st_ctime_;
    return 0;
}
int __cdecl msvcrt__wstati64(const wchar_t *p, CRTSTATI64 *o)
{
    CRTSTAT64 s;
    if (!StatI(p, &s, NULL)) return -1;
    o->st_dev = s.st_dev; o->st_ino = 0; o->st_mode = s.st_mode; o->st_nlink = 1; o->st_uid = o->st_gid = 0; o->st_rdev = s.st_rdev;
    o->st_size = s.st_size; o->st_atime_ = (CLONG)s.st_atime_; o->st_mtime_ = (CLONG)s.st_mtime_; o->st_ctime_ = (CLONG)s.st_ctime_;
    return 0;
}
int __cdecl msvcrt__stat(const char *p, CRTSTAT *o) { WCHAR b[MAX_PATH]; return msvcrt__wstat(WPath(p, b), o); }
int __cdecl msvcrt__stati64(const char *p, CRTSTATI64 *o) { WCHAR b[MAX_PATH]; return msvcrt__wstati64(WPath(p, b), o); }
int __cdecl msvcrt__stat64(const char *p, CRTSTAT64 *o) { WCHAR b[MAX_PATH]; return msvcrt__wstat64(WPath(p, b), o); }
int __cdecl msvcrt__stat32(const char *p, CRTSTAT *o) { return msvcrt__stat(p, o); }
static VOID FStatI(CRTFD *f, CRTSTAT64 *s)
{
    memset(s, 0, sizeof(*s));
    if ((f->Flags & CRT_FDEV) || IsConsole(f->Handle)) { s->st_mode = 0x2000 | 0x1B6; s->st_nlink = 1; return; }
    s->st_size = kernel32_GetFileSize(f->Handle, NULL);
    ULONGLONG c = 0, a = 0, w = 0;
    kernel32_GetFileTime(f->Handle, &c, &a, &w);
    s->st_mtime_ = CrtUnixFromFileTime(w);
    s->st_atime_ = a ? CrtUnixFromFileTime(a) : s->st_mtime_;
    s->st_ctime_ = c ? CrtUnixFromFileTime(c) : s->st_mtime_;
    s->st_mode = 0x8000 | 0x1B6;
    s->st_nlink = 1;
}
int __cdecl msvcrt__fstat(int fd, CRTSTAT *o)
{
    CRTFD *f = Fd(fd);
    if (!f || !o) { Crt()->Errno = CRT_EBADF; return -1; }
    CRTSTAT64 s;
    FStatI(f, &s);
    memset(o, 0, sizeof(*o));
    o->st_mode = s.st_mode; o->st_nlink = 1; o->st_size = (CLONG)s.st_size;
    o->st_atime_ = (CLONG)s.st_atime_; o->st_mtime_ = (CLONG)s.st_mtime_; o->st_ctime_ = (CLONG)s.st_ctime_;
    return 0;
}
int __cdecl msvcrt__fstati64(int fd, CRTSTATI64 *o)
{
    CRTFD *f = Fd(fd);
    if (!f || !o) { Crt()->Errno = CRT_EBADF; return -1; }
    CRTSTAT64 s;
    FStatI(f, &s);
    memset(o, 0, sizeof(*o));
    o->st_mode = s.st_mode; o->st_nlink = 1; o->st_size = s.st_size;
    o->st_atime_ = (CLONG)s.st_atime_; o->st_mtime_ = (CLONG)s.st_mtime_; o->st_ctime_ = (CLONG)s.st_ctime_;
    return 0;
}
int __cdecl msvcrt__fstat64(int fd, CRTSTAT64 *o) { CRTFD *f = Fd(fd); if (!f || !o) return -1; FStatI(f, o); return 0; }
typedef struct { CLONG actime, modtime; } UTIMBUF;
int __cdecl msvcrt__wutime(const wchar_t *p, UTIMBUF *t)
{
    HANDLE h = kernel32_CreateFileW(p, GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) { CrtErrnoFromWin32(kernel32_GetLastError()); return -1; }
    LONGLONG m = t ? t->modtime : (LONGLONG)(KeQueryTickCount() / 1000);
    if (!t) { CLONG WINAPI_DUMMY = 0; UNREFERENCED_PARAMETER(WINAPI_DUMMY); CLONG __cdecl msvcrt_time(CLONG *); m = msvcrt_time(NULL); }
    ULONGLONG ft = (ULONGLONG)(m + 11644473600LL) * 10000000ULL;
    kernel32_SetFileTime(h, NULL, &ft, &ft);
    kernel32_CloseHandle(h);
    return 0;
}
int __cdecl msvcrt__utime(const char *p, UTIMBUF *t) { WCHAR b[MAX_PATH]; return msvcrt__wutime(WPath(p, b), t); }

/* _findfirst */
typedef struct { unsigned attrib; CLONG time_create, time_access, time_write; unsigned CLONG size; char name[260]; } FINDDATA;
typedef struct { unsigned attrib; CLONG time_create, time_access, time_write; unsigned CLONG size; wchar_t name[260]; } WFINDDATA;
typedef struct { unsigned attrib; CLONG time_create, time_access, time_write; LONGLONG size; char name[260]; } FINDDATAI64;
static VOID FillFind(const FINDDATAW *fd, unsigned *attrib, CLONG *tc, CLONG *ta, CLONG *tw, ULONGLONG *size)
{
    *attrib = fd->Attr & 0x37;
    *tw = (CLONG)CrtUnixFromFileTime(fd->Write);
    *tc = fd->Create ? (CLONG)CrtUnixFromFileTime(fd->Create) : *tw;
    *ta = fd->Access ? (CLONG)CrtUnixFromFileTime(fd->Access) : *tw;
    *size = ((ULONGLONG)fd->SizeHigh << 32) | fd->SizeLow;
}
intptr_t __cdecl msvcrt__wfindfirst(const wchar_t *spec, WFINDDATA *o)
{
    FINDDATAW fd;
    HANDLE h = kernel32_FindFirstFileW(spec, &fd);
    if (h == INVALID_HANDLE_VALUE) { CrtErrnoFromWin32(kernel32_GetLastError()); if (Crt()->Errno == CRT_EINVAL) Crt()->Errno = CRT_ENOENT; return -1; }
    ULONGLONG s;
    FillFind(&fd, &o->attrib, &o->time_create, &o->time_access, &o->time_write, &s);
    o->size = (unsigned CLONG)s;
    wcsncpy(o->name, fd.Name, 259);
    return (intptr_t)h;
}
int __cdecl msvcrt__wfindnext(intptr_t h, WFINDDATA *o)
{
    FINDDATAW fd;
    if (!kernel32_FindNextFileW((HANDLE)h, &fd)) { Crt()->Errno = CRT_ENOENT; return -1; }
    ULONGLONG s;
    FillFind(&fd, &o->attrib, &o->time_create, &o->time_access, &o->time_write, &s);
    o->size = (unsigned CLONG)s;
    wcsncpy(o->name, fd.Name, 259);
    return 0;
}
intptr_t __cdecl msvcrt__findfirst(const char *spec, FINDDATA *o)
{
    WCHAR b[MAX_PATH];
    WFINDDATA w;
    intptr_t h = msvcrt__wfindfirst(WPath(spec, b), &w);
    if (h == -1) return -1;
    memcpy(o, &w, FIELD_OFFSET(FINDDATA, name));
    W32WtoA(o->name, 260, w.name, -1);
    return h;
}
int __cdecl msvcrt__findnext(intptr_t h, FINDDATA *o)
{
    WFINDDATA w;
    if (msvcrt__wfindnext(h, &w)) return -1;
    memcpy(o, &w, FIELD_OFFSET(FINDDATA, name));
    W32WtoA(o->name, 260, w.name, -1);
    return 0;
}
intptr_t __cdecl msvcrt__findfirsti64(const char *spec, FINDDATAI64 *o)
{
    WCHAR b[MAX_PATH];
    FINDDATAW fd;
    HANDLE h = kernel32_FindFirstFileW(WPath(spec, b), &fd);
    if (h == INVALID_HANDLE_VALUE) { Crt()->Errno = CRT_ENOENT; return -1; }
    ULONGLONG s;
    FillFind(&fd, &o->attrib, &o->time_create, &o->time_access, &o->time_write, &s);
    o->size = (LONGLONG)s;
    W32WtoA(o->name, 260, fd.Name, -1);
    return (intptr_t)h;
}
int __cdecl msvcrt__findnexti64(intptr_t h, FINDDATAI64 *o)
{
    FINDDATAW fd;
    if (!kernel32_FindNextFileW((HANDLE)h, &fd)) { Crt()->Errno = CRT_ENOENT; return -1; }
    ULONGLONG s;
    FillFind(&fd, &o->attrib, &o->time_create, &o->time_access, &o->time_write, &s);
    o->size = (LONGLONG)s;
    W32WtoA(o->name, 260, fd.Name, -1);
    return 0;
}
int __cdecl msvcrt__findclose(intptr_t h) { return kernel32_FindClose((HANDLE)h) ? 0 : -1; }

/* temporary names */
char *__cdecl msvcrt__mktemp(char *t)
{
    size_t n = strlen(t);
    if (n < 6) return NULL;
    char *x = t + n - 6;
    for (int i = 0; i < 6; i++) if (x[i] != 'X') return NULL;
    unsigned pid = (unsigned)Crt() ^ (unsigned)KeQueryTickCount();
    for (char c = 'a'; c <= 'z'; c++) {
        W32Sprintf(x, 7, "%c%05u", c, pid % 100000);
        if (msvcrt__access(t, 0)) return t;
    }
    return NULL;
}
wchar_t *__cdecl msvcrt__wmktemp(wchar_t *t)
{
    char a[MAX_PATH];
    W32WtoA(a, MAX_PATH, t, -1);
    if (!msvcrt__mktemp(a)) return NULL;
    W32AtoW(t, (ULONG)wcslen(t) + 1, a, -1);
    return t;
}
static VOID TmpPath(char *out)
{
    WCHAR d[MAX_PATH];
    kernel32_GetTempPathW(MAX_PATH, d);
    W32WtoA(out, MAX_PATH, d, -1);
}
char *__cdecl msvcrt_tmpnam(char *buf)
{
    CRT *c = Crt();
    char dir[MAX_PATH];
    TmpPath(dir);
    char *o = buf ? buf : c->TmpName;
    for (;;) {
        char tmp[MAX_PATH];
        W32Sprintf(tmp, MAX_PATH, "%ss%x.%u", dir, (unsigned)(ULONG_PTR)c & 0xFFFF, ++c->TmpCount);
        if (msvcrt__access(tmp, 0)) {
            /* the static buffer is short; a caller's buffer gets the whole path */
            if (!buf && strlen(tmp) >= sizeof(c->TmpName)) { W32Sprintf(o, sizeof(c->TmpName), "s%x.%u", (unsigned)(ULONG_PTR)c & 0xFFFF, c->TmpCount); return o; }
            strcpy(o, tmp);
            return o;
        }
    }
}
char *__cdecl msvcrt__tempnam(const char *dir, const char *prefix)
{
    char d[MAX_PATH];
    if (dir && *dir && !msvcrt__access(dir, 0)) strcpy(d, dir); else TmpPath(d);
    size_t l = strlen(d);
    if (l && d[l - 1] != '\\') strcat(d, "\\");
    CRT *c = Crt();
    for (;;) {
        char tmp[MAX_PATH];
        W32Sprintf(tmp, MAX_PATH, "%s%s%x", d, prefix ? prefix : "", ++c->TmpCount + ((unsigned)KeQueryTickCount() & 0xFFF) * 16);
        if (msvcrt__access(tmp, 0)) return msvcrt__strdup(tmp);
    }
}

/* ------------------------------------------------------------ streams */
CRTFILE *CrtStream(int i)
{
    CRT *c = Crt();
    return i < CRT_IOB ? &c->Iob[i] : c->Streams[i - CRT_IOB];
}


static CRTFILE *NewStream(VOID)
{
    CRT *c = Crt();
    for (int i = 3; i < CRT_IOB; i++) if (!(c->Iob[i]._flag & (CRT_IOREAD | CRT_IOWRT | CRT_IORW | FL_USED))) { memset(&c->Iob[i], 0, sizeof(CRTFILE)); return &c->Iob[i]; }
    for (int i = 0; i < CRT_STREAMS; i++) {
        if (!c->Streams[i]) { c->Streams[i] = msvcrt_calloc(1, sizeof(CRTFILE)); if (!c->Streams[i]) return NULL; return c->Streams[i]; }
        if (!(c->Streams[i]->_flag & (CRT_IOREAD | CRT_IOWRT | CRT_IORW | FL_USED))) { memset(c->Streams[i], 0, sizeof(CRTFILE)); return c->Streams[i]; }
    }
    c->Errno = CRT_EMFILE;
    return NULL;
}

static BOOLEAN Valid(CRTFILE *f) { return f && (f->_flag & (CRT_IOREAD | CRT_IOWRT | CRT_IORW | CRT_IOSTRG)); }

static int FlushI(CRTFILE *f)
{
    if (!(f->_flag & FL_WRITING) || !f->_base) return 0;
    int n = (int)(f->_ptr - f->_base);
    f->_ptr = f->_base;
    f->_cnt = 0;
    f->_flag &= ~FL_WRITING;
    if (n > 0 && msvcrt__write(f->_file, f->_base, n) != n) { f->_flag |= CRT_IOERR; return EOF; }
    return 0;
}

/* a stream's buffer, when it gets one */
static BOOLEAN Buffer(CRTFILE *f)
{
    if (f->_base || (f->_flag & FL_NOBUF)) return f->_base != NULL;
    CRTFD *d = Fd(f->_file);
    /* the console and other devices go straight through */
    if (d && ((d->Flags & CRT_FDEV) || IsConsole(d->Handle))) { f->_flag |= FL_NOBUF; return FALSE; }
    f->_base = msvcrt_malloc(BUFSIZE);
    if (!f->_base) { f->_flag |= FL_NOBUF; return FALSE; }
    f->_bufsiz = BUFSIZE;
    f->_flag |= CRT_IOMYBUF;
    f->_ptr = f->_base;
    f->_cnt = 0;
    return TRUE;
}

/* drop read-ahead, putting the file position back */
static VOID DropRead(CRTFILE *f)
{
    if (!(f->_flag & FL_READING)) return;
    if (f->_cnt > 0) {
        CRTFD *d = Fd(f->_file);
        /* text mode removed CRs: count back by the raw bytes (approximately: the LFs left count twice) */
        CLONG back = f->_cnt;
        if (d && (d->Flags & CRT_FTEXT)) for (int i = 0; i < f->_cnt; i++) if (f->_ptr[i] == '\n') back++;
        msvcrt__lseek(f->_file, -back, 1);
    }
    f->_cnt = 0;
    f->_ptr = f->_base;
    f->_flag &= ~FL_READING;
}

int __cdecl msvcrt_fflush(CRTFILE *f)
{
    if (!f) { CrtFlushAll(); return 0; }
    if (!Valid(f)) return 0;
    int r = FlushI(f);
    if (f->_flag & FL_READING) DropRead(f);
    return r;
}
VOID CrtFlushAll(VOID)
{
    CRT *c = Crt();
    for (int i = 0; i < CRT_IOB + CRT_STREAMS; i++) {
        CRTFILE *f = i < CRT_IOB ? &c->Iob[i] : c->Streams[i - CRT_IOB];
        if (f && Valid(f)) FlushI(f);
    }
}
int __cdecl msvcrt__flushall(VOID) { CrtFlushAll(); return 0; }

/* the fill and flush the getc/putc macros of old headers call */
int __cdecl msvcrt__filbuf(CRTFILE *f)
{
    if (!Valid(f) || (f->_flag & CRT_IOSTRG)) return EOF;
    if (f->_flag & (CRT_IOEOF | CRT_IOERR)) return EOF;
    if (f->_flag & FL_WRITING) FlushI(f);
    if (!(f->_flag & (CRT_IOREAD | CRT_IORW))) { f->_flag |= CRT_IOERR; return EOF; }
    if (f->_charbuf) { int ch = f->_charbuf & 0xFF; f->_charbuf = 0; return ch; }
    if (!Buffer(f)) {
        UCHAR ch;
        int r = msvcrt__read(f->_file, &ch, 1);
        if (r <= 0) { f->_flag |= r ? CRT_IOERR : CRT_IOEOF; return EOF; }
        return ch;
    }
    int r = msvcrt__read(f->_file, f->_base, f->_bufsiz);
    if (r <= 0) { f->_flag |= r ? CRT_IOERR : CRT_IOEOF; f->_cnt = 0; return EOF; }
    f->_flag |= FL_READING;
    f->_ptr = f->_base + 1;
    f->_cnt = r - 1;
    return (UCHAR)f->_base[0];
}
int __cdecl msvcrt__flsbuf(int ch, CRTFILE *f)
{
    if (!Valid(f)) return EOF;
    if (f->_flag & CRT_IOSTRG) return EOF;
    if (!(f->_flag & (CRT_IOWRT | CRT_IORW))) { f->_flag |= CRT_IOERR; return EOF; }
    if (f->_flag & FL_READING) DropRead(f);
    if (!Buffer(f)) {
        char c = (char)ch;
        if (msvcrt__write(f->_file, &c, 1) != 1) { f->_flag |= CRT_IOERR; return EOF; }
        return (UCHAR)ch;
    }
    if (f->_ptr - f->_base >= f->_bufsiz && FlushI(f)) return EOF;
    f->_flag |= FL_WRITING;
    *f->_ptr++ = (char)ch;
    f->_cnt = 0;      /* the macros always come back here */
    return (UCHAR)ch;
}

int __cdecl msvcrt_fgetc(CRTFILE *f)
{
    if (!Valid(f)) return EOF;
    if (f->_flag & CRT_IOSTRG) { if (f->_cnt <= 0) { f->_flag |= CRT_IOEOF; return EOF; } f->_cnt--; return (UCHAR)*f->_ptr++; }
    if (f->_charbuf) { int ch = f->_charbuf & 0xFF; f->_charbuf = 0; return ch; }
    if ((f->_flag & FL_READING) && f->_cnt > 0) { f->_cnt--; return (UCHAR)*f->_ptr++; }
    return msvcrt__filbuf(f);
}
int __cdecl msvcrt_getc(CRTFILE *f) { return msvcrt_fgetc(f); }
int __cdecl msvcrt__fgetc_nolock(CRTFILE *f) { return msvcrt_fgetc(f); }
int __cdecl msvcrt_getchar(VOID) { return msvcrt_fgetc(&Crt()->Iob[0]); }
int __cdecl msvcrt__fgetchar(VOID) { return msvcrt_getchar(); }
int __cdecl msvcrt_ungetc(int ch, CRTFILE *f)
{
    if (ch == EOF || !Valid(f)) return EOF;
    f->_flag &= ~CRT_IOEOF;
    if ((f->_flag & (FL_READING | CRT_IOSTRG)) && f->_ptr > f->_base) { f->_ptr--; f->_cnt++; *f->_ptr = (char)ch; return (UCHAR)ch; }
    f->_charbuf = 0x100 | (UCHAR)ch;
    return (UCHAR)ch;
}
int __cdecl msvcrt_fputc(int ch, CRTFILE *f)
{
    if (!Valid(f)) return EOF;
    if (f->_flag & CRT_IOSTRG) { if (f->_cnt <= 0) return EOF; f->_cnt--; *f->_ptr++ = (char)ch; return (UCHAR)ch; }
    if ((f->_flag & FL_WRITING) && f->_base && f->_ptr - f->_base < f->_bufsiz) { *f->_ptr++ = (char)ch; return (UCHAR)ch; }
    return msvcrt__flsbuf(ch, f);
}
int __cdecl msvcrt_putc(int ch, CRTFILE *f) { return msvcrt_fputc(ch, f); }
int __cdecl msvcrt__fputc_nolock(int ch, CRTFILE *f) { return msvcrt_fputc(ch, f); }
int __cdecl msvcrt_putchar(int ch) { return msvcrt_fputc(ch, &Crt()->Iob[1]); }
int __cdecl msvcrt__fputchar(int ch) { return msvcrt_putchar(ch); }

size_t __cdecl msvcrt_fwrite(const void *buf, size_t size, size_t n, CRTFILE *f)
{
    size_t total = size * n;
    if (!total || !Valid(f)) return 0;
    const char *p = buf;
    if (f->_flag & FL_READING) DropRead(f);
    if (!(f->_flag & (CRT_IOWRT | CRT_IORW))) { f->_flag |= CRT_IOERR; return 0; }
    if (!Buffer(f) || total >= (size_t)f->_bufsiz) {
        if (FlushI(f)) return 0;
        int r = msvcrt__write(f->_file, p, (unsigned)total);
        if (r < 0) { f->_flag |= CRT_IOERR; return 0; }
        return (size_t)r / size;
    }
    for (size_t i = 0; i < total; i++) if (msvcrt_fputc((UCHAR)p[i], f) == EOF) return i / size;
    return n;
}
size_t __cdecl msvcrt_fread(void *buf, size_t size, size_t n, CRTFILE *f)
{
    size_t total = size * n, got = 0;
    if (!total || !Valid(f)) return 0;
    char *p = buf;
    if (f->_flag & FL_WRITING) FlushI(f);
    if (f->_charbuf) { p[got++] = (char)f->_charbuf; f->_charbuf = 0; }
    if ((f->_flag & (FL_READING | CRT_IOSTRG)) && f->_cnt > 0) {
        size_t k = MIN((size_t)f->_cnt, total - got);
        memcpy(p + got, f->_ptr, k);
        f->_ptr += k;
        f->_cnt -= (int)k;
        got += k;
    }
    if (f->_flag & CRT_IOSTRG) return got / size;
    /* big reads straight into the caller's buffer */
    while (total - got >= (size_t)MAX(f->_bufsiz, 1) || (got < total && !Buffer(f))) {
        int r = msvcrt__read(f->_file, p + got, (unsigned)(total - got));
        if (r <= 0) { f->_flag |= r ? CRT_IOERR : CRT_IOEOF; return got / size; }
        got += r;
    }
    while (got < total) {
        int ch = msvcrt__filbuf(f);
        if (ch == EOF) break;
        p[got++] = (char)ch;
        size_t k = MIN((size_t)f->_cnt, total - got);
        memcpy(p + got, f->_ptr, k);
        f->_ptr += k;
        f->_cnt -= (int)k;
        got += k;
    }
    return got / size;
}
char *__cdecl msvcrt_fgets(char *s, int n, CRTFILE *f)
{
    if (n <= 0 || !Valid(f)) return NULL;
    int i = 0;
    while (i < n - 1) {
        int c = msvcrt_fgetc(f);
        if (c == EOF) break;
        s[i++] = (char)c;
        if (c == '\n') break;
    }
    if (!i) return NULL;
    s[i] = 0;
    return s;
}
char *__cdecl msvcrt_gets(char *s)
{
    int i = 0;
    for (;;) {
        int c = msvcrt_getchar();
        if (c == EOF) { if (!i) return NULL; break; }
        if (c == '\n') break;
        s[i++] = (char)c;
    }
    s[i] = 0;
    return s;
}
int __cdecl msvcrt_fputs(const char *s, CRTFILE *f)
{
    size_t n = strlen(s);
    if (msvcrt_fwrite(s, 1, n, f) != n) return EOF;
    if (f->_flag & FL_NOBUF) {}
    return 0;
}
int __cdecl msvcrt_puts(const char *s)
{
    CRTFILE *f = &Crt()->Iob[1];
    if (msvcrt_fputs(s, f) == EOF || msvcrt_fputc('\n', f) == EOF) return EOF;
    return 0;
}
/* the wide ones: text is converted to the code page */
unsigned short __cdecl msvcrt_fgetwc(CRTFILE *f)
{
    int c = msvcrt_fgetc(f);
    if (c == EOF) return 0xFFFF;
    CHAR a = (CHAR)c;
    WCHAR w;
    W32AtoW(&w, 1, &a, 1);
    return w;
}
unsigned short __cdecl msvcrt_getwc(CRTFILE *f) { return msvcrt_fgetwc(f); }
unsigned short __cdecl msvcrt_getwchar(VOID) { return msvcrt_fgetwc(&Crt()->Iob[0]); }
unsigned short __cdecl msvcrt__fgetwchar(VOID) { return msvcrt_getwchar(); }
unsigned short __cdecl msvcrt_fputwc(unsigned short w, CRTFILE *f)
{
    WCHAR c = w;
    CHAR a;
    W32WtoA(&a, 1, &c, 1);
    return msvcrt_fputc((UCHAR)a, f) == EOF ? 0xFFFF : w;
}
unsigned short __cdecl msvcrt_putwc(unsigned short w, CRTFILE *f) { return msvcrt_fputwc(w, f); }
unsigned short __cdecl msvcrt_putwchar(unsigned short w) { return msvcrt_fputwc(w, &Crt()->Iob[1]); }
unsigned short __cdecl msvcrt__fputwchar(unsigned short w) { return msvcrt_putwchar(w); }
unsigned short __cdecl msvcrt_ungetwc(unsigned short w, CRTFILE *f) { WCHAR c = w; CHAR a; W32WtoA(&a, 1, &c, 1); return msvcrt_ungetc((UCHAR)a, f) == EOF ? 0xFFFF : w; }
wchar_t *__cdecl msvcrt_fgetws(wchar_t *s, int n, CRTFILE *f)
{
    if (n <= 0) return NULL;
    char *a = msvcrt_malloc(n);
    if (!a) return NULL;
    char *r = msvcrt_fgets(a, n, f);
    if (r) W32AtoW(s, n, a, -1);
    msvcrt_free(a);
    return r ? s : NULL;
}
int __cdecl msvcrt_fputws(const wchar_t *s, CRTFILE *f)
{
    for (; *s; s++) if (msvcrt_fputwc(*s, f) == 0xFFFF) return EOF;
    return 0;
}
wchar_t *__cdecl msvcrt__getws(wchar_t *s)
{
    char buf[1024];
    if (!msvcrt_gets(buf)) return NULL;
    W32AtoW(s, 1024, buf, -1);
    return s;
}
int __cdecl msvcrt__putws(const wchar_t *s) { if (msvcrt_fputws(s, &Crt()->Iob[1]) == EOF) return EOF; return msvcrt_fputc('\n', &Crt()->Iob[1]) == EOF ? EOF : 0; }
int __cdecl msvcrt__getw(CRTFILE *f) { int v; return msvcrt_fread(&v, 4, 1, f) == 1 ? v : EOF; }
int __cdecl msvcrt__putw(int v, CRTFILE *f) { return msvcrt_fwrite(&v, 4, 1, f) == 1 ? v : EOF; }

/* opening */
static int ParseMode(const char *m, int *flag)
{
    int o;
    switch (m[0]) {
    case 'r': o = CRT_O_RDONLY; *flag = CRT_IOREAD; break;
    case 'w': o = CRT_O_WRONLY | CRT_O_CREAT | CRT_O_TRUNC; *flag = CRT_IOWRT; break;
    case 'a': o = CRT_O_WRONLY | CRT_O_CREAT | CRT_O_APPEND; *flag = CRT_IOWRT; break;
    default: return -1;
    }
    for (const char *p = m + 1; *p; p++) {
        switch (*p) {
        case '+': o = (o & ~3) | CRT_O_RDWR; *flag = CRT_IORW; break;
        case 'b': o |= CRT_O_BINARY; break;
        case 't': o |= CRT_O_TEXT; break;
        case ',': p = p + strlen(p) - 1; break;      /* ccs=... */
        default: break;
        }
    }
    return o;
}
static CRTFILE *Attach(CRTFILE *f, int fd, int flag)
{
    f->_file = fd;
    f->_flag = flag | FL_USED;
    f->_ptr = f->_base = NULL;
    f->_cnt = 0;
    f->_charbuf = 0;
    f->_bufsiz = 0;
    return f;
}
CRTFILE *__cdecl msvcrt__wfsopen(const wchar_t *path, const wchar_t *mode, int share)
{
    char m[16];
    W32WtoA(m, 16, mode, -1);
    int flag, o = ParseMode(m, &flag);
    if (o < 0) { Crt()->Errno = CRT_EINVAL; return NULL; }
    CRTFILE *f = NewStream();
    if (!f) return NULL;
    int fd = msvcrt__wsopen(path, o, share);
    if (fd < 0) return NULL;
    return Attach(f, fd, flag);
}
CRTFILE *__cdecl msvcrt__wfopen(const wchar_t *p, const wchar_t *m) { return msvcrt__wfsopen(p, m, 0x40); }
CRTFILE *__cdecl msvcrt__fsopen(const char *path, const char *mode, int share)
{
    WCHAR p[MAX_PATH], m[16];
    W32AtoW(p, MAX_PATH, path, -1);
    W32AtoW(m, 16, mode, -1);
    return msvcrt__wfsopen(p, m, share);
}
CRTFILE *__cdecl msvcrt_fopen(const char *p, const char *m) { return msvcrt__fsopen(p, m, 0x40); }
int __cdecl msvcrt_fopen_s(CRTFILE **o, const char *p, const char *m) { *o = msvcrt_fopen(p, m); return *o ? 0 : Crt()->Errno; }
int __cdecl msvcrt__wfopen_s(CRTFILE **o, const wchar_t *p, const wchar_t *m) { *o = msvcrt__wfopen(p, m); return *o ? 0 : Crt()->Errno; }
CRTFILE *__cdecl msvcrt__fdopen(int fd, const char *mode)
{
    int flag;
    if (ParseMode(mode, &flag) < 0 || !Fd(fd)) { Crt()->Errno = CRT_EINVAL; return NULL; }
    CRTFILE *f = NewStream();
    return f ? Attach(f, fd, flag) : NULL;
}
CRTFILE *__cdecl msvcrt__wfdopen(int fd, const wchar_t *mode) { char m[16]; W32WtoA(m, 16, mode, -1); return msvcrt__fdopen(fd, m); }
int __cdecl msvcrt_fclose(CRTFILE *f)
{
    if (!Valid(f)) { Crt()->Errno = CRT_EINVAL; return EOF; }
    int r = FlushI(f);
    if (msvcrt__close(f->_file)) r = EOF;
    if ((f->_flag & CRT_IOMYBUF) && f->_base) msvcrt_free(f->_base);
    if (f->_tmpfname) { msvcrt__unlink(f->_tmpfname); msvcrt_free(f->_tmpfname); }
    memset(f, 0, sizeof(*f));
    return r;
}
int __cdecl msvcrt__fcloseall(VOID)
{
    CRT *c = Crt();
    int n = 0;
    for (int i = 3; i < CRT_IOB + CRT_STREAMS; i++) {
        CRTFILE *f = i < CRT_IOB ? &c->Iob[i] : c->Streams[i - CRT_IOB];
        if (f && Valid(f)) { msvcrt_fclose(f); n++; }
    }
    return n;
}
CRTFILE *__cdecl msvcrt__wfreopen(const wchar_t *p, const wchar_t *m, CRTFILE *f)
{
    if (Valid(f)) msvcrt_fclose(f);
    char ma[16];
    W32WtoA(ma, 16, m, -1);
    int flag, o = ParseMode(ma, &flag);
    if (o < 0) return NULL;
    int fd = msvcrt__wsopen(p, o, 0x40);
    if (fd < 0) return NULL;
    return Attach(f, fd, flag);
}
CRTFILE *__cdecl msvcrt_freopen(const char *p, const char *m, CRTFILE *f)
{
    WCHAR pw[MAX_PATH], mw[16];
    W32AtoW(pw, MAX_PATH, p, -1);
    W32AtoW(mw, 16, m, -1);
    return msvcrt__wfreopen(pw, mw, f);
}
CRTFILE *__cdecl msvcrt_tmpfile(VOID)
{
    char name[MAX_PATH];
    msvcrt_tmpnam(name);
    if (!strchr(name, '\\')) { char d[MAX_PATH]; TmpPath(d); strcat(d, name); strcpy(name, d); }
    CRTFILE *f = msvcrt_fopen(name, "w+bD");
    if (f) f->_tmpfname = msvcrt__strdup(name);
    return f;
}
int __cdecl msvcrt__rmtmp(VOID) { return 0; }
int __cdecl msvcrt_fseek(CRTFILE *f, CLONG off, int org)
{
    if (!Valid(f)) { Crt()->Errno = CRT_EINVAL; return -1; }
    FlushI(f);
    if (org == 1 && (f->_flag & FL_READING)) off -= f->_cnt;
    f->_cnt = 0;
    f->_ptr = f->_base;
    f->_flag &= ~(FL_READING | CRT_IOEOF);
    f->_charbuf = 0;
    return msvcrt__lseek(f->_file, off, org) < 0 ? -1 : 0;
}
int __cdecl msvcrt__fseeki64(CRTFILE *f, LONGLONG off, int org) { return msvcrt_fseek(f, (CLONG)off, org); }
CLONG __cdecl msvcrt_ftell(CRTFILE *f)
{
    if (!Valid(f)) { Crt()->Errno = CRT_EINVAL; return -1; }
    CLONG pos = msvcrt__tell(f->_file);
    if (pos < 0) return -1;
    if (f->_flag & FL_READING) {
        pos -= f->_cnt;
        CRTFD *d = Fd(f->_file);
        if (d && (d->Flags & CRT_FTEXT)) for (int i = 0; i < f->_cnt; i++) if (f->_ptr[i] == '\n') pos--;
    }
    if (f->_flag & FL_WRITING) {
        CLONG pending = (CLONG)(f->_ptr - f->_base);
        pos += pending;
        CRTFD *d = Fd(f->_file);
        if (d && (d->Flags & CRT_FTEXT)) for (char *q = f->_base; q < f->_ptr; q++) if (*q == '\n') pos++;
    }
    if (f->_charbuf) pos--;
    return pos;
}
LONGLONG __cdecl msvcrt__ftelli64(CRTFILE *f) { return msvcrt_ftell(f); }
void __cdecl msvcrt_rewind(CRTFILE *f) { msvcrt_fseek(f, 0, 0); if (f) f->_flag &= ~CRT_IOERR; }
int __cdecl msvcrt_fgetpos(CRTFILE *f, LONGLONG *p) { CLONG v = msvcrt_ftell(f); if (v < 0) return -1; *p = v; return 0; }
int __cdecl msvcrt_fsetpos(CRTFILE *f, const LONGLONG *p) { return msvcrt_fseek(f, (CLONG)*p, 0); }
int __cdecl msvcrt_feof(CRTFILE *f) { return f && (f->_flag & CRT_IOEOF) ? 1 : 0; }
int __cdecl msvcrt_ferror(CRTFILE *f) { return f && (f->_flag & CRT_IOERR) ? 1 : 0; }
void __cdecl msvcrt_clearerr(CRTFILE *f) { if (f) f->_flag &= ~(CRT_IOEOF | CRT_IOERR); }
int __cdecl msvcrt__fileno(CRTFILE *f) { return f ? f->_file : -1; }
int __cdecl msvcrt_setvbuf(CRTFILE *f, char *buf, int mode, size_t size)
{
    if (!Valid(f)) return -1;
    FlushI(f);
    if ((f->_flag & CRT_IOMYBUF) && f->_base) msvcrt_free(f->_base);
    f->_base = f->_ptr = NULL;
    f->_cnt = 0;
    f->_flag &= ~(CRT_IOMYBUF | FL_NOBUF | FL_READING | FL_WRITING);
    if (mode == 4 /* _IONBF */) { f->_flag |= FL_NOBUF; return 0; }
    if (buf && size >= 2) { f->_base = f->_ptr = buf; f->_bufsiz = (int)size; }
    return 0;
}
void __cdecl msvcrt_setbuf(CRTFILE *f, char *buf) { msvcrt_setvbuf(f, buf, buf ? 0 : 4, 512); }
void __cdecl msvcrt_perror(const char *s)
{
    CRTFILE *e = &Crt()->Iob[2];
    if (s && *s) { msvcrt_fputs(s, e); msvcrt_fputs(": ", e); }
    msvcrt_fputs(Crt()->SysErrlist[MIN(MAX(Crt()->Errno, 0), 43)], e);
    msvcrt_fputc('\n', e);
}
void __cdecl msvcrt__wperror(const wchar_t *s) { char a[256]; if (s) W32WtoA(a, 256, s, -1); msvcrt_perror(s ? a : NULL); }

/* ------------------------------------------------------------ printf */
/* unbuffered streams (the console) get the text in pieces, like msvcrt's _stbuf, not a character at a time */
typedef struct { CRTFILE *F; int N; BOOLEAN Err; int Used; char Tmp[512]; } FSINK;
static VOID SinkFlush(FSINK *s)
{
    if (s->Used && msvcrt_fwrite(s->Tmp, 1, s->Used, s->F) != (size_t)s->Used) s->Err = TRUE;
    s->Used = 0;
}
static VOID ToFile(PVOID c, WCHAR ch)
{
    FSINK *s = c;
    CHAR a;
    W32WtoA(&a, 1, &ch, 1);
    s->N++;
    if (s->F->_flag & FL_NOBUF) {
        s->Tmp[s->Used++] = a;
        if (s->Used == sizeof(s->Tmp)) SinkFlush(s);
        return;
    }
    if (msvcrt_fputc((UCHAR)a, s->F) == EOF) s->Err = TRUE;
}
static int VFPrintf(CRTFILE *f, BOOLEAN Wide, const void *fmt, va_list ap)
{
    if (!Valid(f)) return -1;
    FSINK s;
    s.F = f; s.N = 0; s.Err = FALSE; s.Used = 0;
    if (f->_flag & (CRT_IOWRT | CRT_IORW)) Buffer(f);
    W32FormatToSink(ToFile, &s, Wide, fmt, ap);
    SinkFlush(&s);
    /* the console sees whole lines at once */
    if (f->_flag & FL_NOBUF) {} else if (f == &Crt()->Iob[1] || f == &Crt()->Iob[2]) FlushI(f);
    return s.Err ? -1 : s.N;
}
int __cdecl msvcrt_vfprintf(CRTFILE *f, const char *fmt, va_list ap) { return VFPrintf(f, FALSE, fmt, ap); }
int __cdecl msvcrt_vfwprintf(CRTFILE *f, const wchar_t *fmt, va_list ap) { return VFPrintf(f, TRUE, fmt, ap); }
int __cdecl msvcrt_vprintf(const char *fmt, va_list ap) { return VFPrintf(&Crt()->Iob[1], FALSE, fmt, ap); }
int __cdecl msvcrt_vwprintf(const wchar_t *fmt, va_list ap) { return VFPrintf(&Crt()->Iob[1], TRUE, fmt, ap); }
int __cdecl msvcrt_fprintf(CRTFILE *f, const char *fmt, ...) { va_list ap; va_start(ap, fmt); int r = VFPrintf(f, FALSE, fmt, ap); va_end(ap); return r; }
int __cdecl msvcrt_fwprintf(CRTFILE *f, const wchar_t *fmt, ...) { va_list ap; va_start(ap, fmt); int r = VFPrintf(f, TRUE, fmt, ap); va_end(ap); return r; }
int __cdecl msvcrt_printf(const char *fmt, ...) { va_list ap; va_start(ap, fmt); int r = VFPrintf(&Crt()->Iob[1], FALSE, fmt, ap); va_end(ap); return r; }
int __cdecl msvcrt_wprintf(const wchar_t *fmt, ...) { va_list ap; va_start(ap, fmt); int r = VFPrintf(&Crt()->Iob[1], TRUE, fmt, ap); va_end(ap); return r; }
int __cdecl msvcrt_printf_s(const char *fmt, ...) { va_list ap; va_start(ap, fmt); int r = VFPrintf(&Crt()->Iob[1], FALSE, fmt, ap); va_end(ap); return r; }
int __cdecl msvcrt_fprintf_s(CRTFILE *f, const char *fmt, ...) { va_list ap; va_start(ap, fmt); int r = VFPrintf(f, FALSE, fmt, ap); va_end(ap); return r; }

/* to memory: sprintf has no limit; _snprintf returns -1 when the text didn't fit (and doesn't end it) */
#define NOLIMIT 0x7FFFFFFF
static int VSnA(char *buf, size_t count, const char *fmt, va_list ap, BOOLEAN Ms)
{
    va_list a2;
    va_copy(a2, ap);
    int n = W32FormatV(NULL, NULL, 0, FALSE, fmt, a2, FALSE);
    va_end(a2);
    if (count == NOLIMIT || (size_t)n < count) return W32FormatV(NULL, buf, n + 1, FALSE, fmt, ap, FALSE);
    if (!count) return Ms ? -1 : n;
    /* doesn't fit: count characters, no end */
    char *tmp = msvcrt_malloc(n + 1);
    if (!tmp) return -1;
    W32FormatV(NULL, tmp, n + 1, FALSE, fmt, ap, FALSE);
    memcpy(buf, tmp, count);
    msvcrt_free(tmp);
    if (!Ms) { buf[count - 1] = 0; return n; }
    return (size_t)n == count ? n : -1;
}
static int VSnW(wchar_t *buf, size_t count, const wchar_t *fmt, va_list ap, BOOLEAN Ms)
{
    va_list a2;
    va_copy(a2, ap);
    int n = W32FormatV(NULL, NULL, 0, TRUE, fmt, a2, FALSE);
    va_end(a2);
    if (count == NOLIMIT || (size_t)n < count) return W32FormatV(buf, NULL, n + 1, TRUE, fmt, ap, FALSE);
    if (!count) return Ms ? -1 : n;
    wchar_t *tmp = msvcrt_malloc((n + 1) * 2);
    if (!tmp) return -1;
    W32FormatV(tmp, NULL, n + 1, TRUE, fmt, ap, FALSE);
    memcpy(buf, tmp, count * 2);
    msvcrt_free(tmp);
    if (!Ms) { buf[count - 1] = 0; return n; }
    return (size_t)n == count ? n : -1;
}
int __cdecl msvcrt_vsprintf(char *b, const char *f, va_list ap) { return VSnA(b, NOLIMIT, f, ap, TRUE); }
int __cdecl msvcrt__vsnprintf(char *b, size_t n, const char *f, va_list ap) { return VSnA(b, n, f, ap, TRUE); }
int __cdecl msvcrt_vsnprintf(char *b, size_t n, const char *f, va_list ap) { return VSnA(b, n, f, ap, FALSE); }
int __cdecl msvcrt_sprintf(char *b, const char *f, ...) { va_list ap; va_start(ap, f); int r = VSnA(b, NOLIMIT, f, ap, TRUE); va_end(ap); return r; }
int __cdecl msvcrt__snprintf(char *b, size_t n, const char *f, ...) { va_list ap; va_start(ap, f); int r = VSnA(b, n, f, ap, TRUE); va_end(ap); return r; }
int __cdecl msvcrt_snprintf(char *b, size_t n, const char *f, ...) { va_list ap; va_start(ap, f); int r = VSnA(b, n, f, ap, FALSE); va_end(ap); return r; }
int __cdecl msvcrt_sprintf_s(char *b, size_t n, const char *f, ...) { va_list ap; va_start(ap, f); int r = VSnA(b, n, f, ap, FALSE); va_end(ap); return r; }
int __cdecl msvcrt_vsprintf_s(char *b, size_t n, const char *f, va_list ap) { return VSnA(b, n, f, ap, FALSE); }
int __cdecl msvcrt__snprintf_s(char *b, size_t n, size_t c, const char *f, ...) { va_list ap; va_start(ap, f); int r = VSnA(b, MIN(n, c == (size_t)-1 ? n : c + 1), f, ap, FALSE); va_end(ap); return r; }
int __cdecl msvcrt__vsnprintf_s(char *b, size_t n, size_t c, const char *f, va_list ap) { return VSnA(b, MIN(n, c == (size_t)-1 ? n : c + 1), f, ap, FALSE); }
int __cdecl msvcrt__scprintf(const char *f, ...) { va_list ap; va_start(ap, f); int r = W32FormatV(NULL, NULL, 0, FALSE, f, ap, FALSE); va_end(ap); return r; }
int __cdecl msvcrt__vscprintf(const char *f, va_list ap) { return W32FormatV(NULL, NULL, 0, FALSE, f, ap, FALSE); }
/* old msvcrt's swprintf has no count */
int __cdecl msvcrt_swprintf(wchar_t *b, const wchar_t *f, ...) { va_list ap; va_start(ap, f); int r = VSnW(b, NOLIMIT, f, ap, TRUE); va_end(ap); return r; }
int __cdecl msvcrt_vswprintf(wchar_t *b, const wchar_t *f, va_list ap) { return VSnW(b, NOLIMIT, f, ap, TRUE); }
int __cdecl msvcrt__swprintf(wchar_t *b, const wchar_t *f, ...) { va_list ap; va_start(ap, f); int r = VSnW(b, NOLIMIT, f, ap, TRUE); va_end(ap); return r; }
int __cdecl msvcrt__snwprintf(wchar_t *b, size_t n, const wchar_t *f, ...) { va_list ap; va_start(ap, f); int r = VSnW(b, n, f, ap, TRUE); va_end(ap); return r; }
int __cdecl msvcrt__vsnwprintf(wchar_t *b, size_t n, const wchar_t *f, va_list ap) { return VSnW(b, n, f, ap, TRUE); }
int __cdecl msvcrt_swprintf_s(wchar_t *b, size_t n, const wchar_t *f, ...) { va_list ap; va_start(ap, f); int r = VSnW(b, n, f, ap, FALSE); va_end(ap); return r; }
int __cdecl msvcrt_vswprintf_s(wchar_t *b, size_t n, const wchar_t *f, va_list ap) { return VSnW(b, n, f, ap, FALSE); }
int __cdecl msvcrt__snwprintf_s(wchar_t *b, size_t n, size_t c, const wchar_t *f, ...) { va_list ap; va_start(ap, f); int r = VSnW(b, MIN(n, c == (size_t)-1 ? n : c + 1), f, ap, FALSE); va_end(ap); return r; }
int __cdecl msvcrt__vsnwprintf_s(wchar_t *b, size_t n, size_t c, const wchar_t *f, va_list ap) { return VSnW(b, MIN(n, c == (size_t)-1 ? n : c + 1), f, ap, FALSE); }
int __cdecl msvcrt__scwprintf(const wchar_t *f, ...) { va_list ap; va_start(ap, f); int r = W32FormatV(NULL, NULL, 0, TRUE, f, ap, FALSE); va_end(ap); return r; }
int __cdecl msvcrt__vscwprintf(const wchar_t *f, va_list ap) { return W32FormatV(NULL, NULL, 0, TRUE, f, ap, FALSE); }

/* ------------------------------------------------------------ scanf */
static WCHAR GetF(PVOID c) { int ch = msvcrt_fgetc(c); if (ch == EOF) return 0xFFFF; CHAR a = (CHAR)ch; WCHAR w; W32AtoW(&w, 1, &a, 1); return w; }
static VOID UngetF(PVOID c, WCHAR w) { if (w == 0xFFFF) return; CHAR a; W32WtoA(&a, 1, &w, 1); msvcrt_ungetc((UCHAR)a, c); }
int __cdecl msvcrt_vfscanf(CRTFILE *f, const char *fmt, va_list ap) { return W32ScanFromSource(GetF, UngetF, f, FALSE, fmt, ap); }
int __cdecl msvcrt_fscanf(CRTFILE *f, const char *fmt, ...) { va_list ap; va_start(ap, fmt); int r = W32ScanFromSource(GetF, UngetF, f, FALSE, fmt, ap); va_end(ap); return r; }
int __cdecl msvcrt_fwscanf(CRTFILE *f, const wchar_t *fmt, ...) { va_list ap; va_start(ap, fmt); int r = W32ScanFromSource(GetF, UngetF, f, TRUE, fmt, ap); va_end(ap); return r; }
int __cdecl msvcrt_scanf(const char *fmt, ...) { va_list ap; va_start(ap, fmt); int r = W32ScanFromSource(GetF, UngetF, &Crt()->Iob[0], FALSE, fmt, ap); va_end(ap); return r; }
int __cdecl msvcrt_wscanf(const wchar_t *fmt, ...) { va_list ap; va_start(ap, fmt); int r = W32ScanFromSource(GetF, UngetF, &Crt()->Iob[0], TRUE, fmt, ap); va_end(ap); return r; }
int __cdecl msvcrt_sscanf(const char *s, const char *fmt, ...) { va_list ap; va_start(ap, fmt); int r = W32ScanV(s, FALSE, FALSE, fmt, ap); va_end(ap); return r; }
int __cdecl msvcrt_swscanf(const wchar_t *s, const wchar_t *fmt, ...) { va_list ap; va_start(ap, fmt); int r = W32ScanV(s, TRUE, TRUE, fmt, ap); va_end(ap); return r; }
int __cdecl msvcrt_vsscanf(const char *s, const char *fmt, va_list ap) { return W32ScanV(s, FALSE, FALSE, fmt, ap); }
int __cdecl msvcrt_vswscanf(const wchar_t *s, const wchar_t *fmt, va_list ap) { return W32ScanV(s, TRUE, TRUE, fmt, ap); }
int __cdecl msvcrt_sscanf_s(const char *s, const char *fmt, ...) { va_list ap; va_start(ap, fmt); int r = W32ScanV(s, FALSE, FALSE, fmt, ap); va_end(ap); return r; }
int __cdecl msvcrt_scanf_s(const char *fmt, ...) { va_list ap; va_start(ap, fmt); int r = W32ScanFromSource(GetF, UngetF, &Crt()->Iob[0], FALSE, fmt, ap); va_end(ap); return r; }
int __cdecl msvcrt_fscanf_s(CRTFILE *f, const char *fmt, ...) { va_list ap; va_start(ap, fmt); int r = W32ScanFromSource(GetF, UngetF, f, FALSE, fmt, ap); va_end(ap); return r; }

/* ------------------------------------------------------------ the console directly */
typedef struct { WORD EventType; WORD Pad; BOOL bKeyDown; WORD wRepeatCount, wVirtualKeyCode, wVirtualScanCode; union { WCHAR U; CHAR A; } uChar; DWORD dwControlKeyState; } KEYREC;
static HANDLE ConIn(VOID) { PW32_PROCESS P = W32CurrentProcess(); return P ? P->StdIn : NULL; }
static HANDLE ConOut(VOID) { PW32_PROCESS P = W32CurrentProcess(); return P ? P->StdOut : NULL; }
static int Ungot = -1;

/* the next key press with a character (extended keys come as 0 or 0xE0, then their scan code) */
static int ReadKey(BOOLEAN Wait)
{
    static int pendingScan = -1;
    if (Ungot >= 0) { int c = Ungot; Ungot = -1; return c; }
    if (pendingScan >= 0) { int c = pendingScan; pendingScan = -1; return c; }
    HANDLE h = ConIn();
    if (!IsConsole(h)) return msvcrt_getchar();
    for (;;) {
        DWORD n = 0;
        if (!Wait) { kernel32_GetNumberOfConsoleInputEvents(h, &n); if (!n) return -1; }
        KEYREC r;
        DWORD got = 0;
        if (!kernel32_ReadConsoleInputA(h, &r, 1, &got) || !got) { if (!Wait) return -1; kernel32_Sleep(10); continue; }
        if (r.EventType != 1 || !r.bKeyDown) continue;
        UCHAR ch = (UCHAR)r.uChar.A;
        if (ch) return ch;
        WORD vk = r.wVirtualKeyCode;
        if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU || vk == VK_CAPITAL || vk == VK_NUMLOCK || vk == VK_SCROLL) continue;
        pendingScan = r.wVirtualScanCode;
        return (vk >= VK_PRIOR && vk <= VK_DELETE) ? 0xE0 : 0;
    }
}
int __cdecl msvcrt__getch(VOID) { return ReadKey(TRUE); }
int __cdecl msvcrt__getche(VOID)
{
    int c = ReadKey(TRUE);
    if (c > 0 && c != 0xE0) { char a = (char)c; DWORD w; kernel32_WriteConsoleA(ConOut(), &a, 1, &w, NULL); }
    return c;
}
unsigned short __cdecl msvcrt__getwch(VOID) { int c = msvcrt__getch(); CHAR a = (CHAR)c; WCHAR w; W32AtoW(&w, 1, &a, 1); return w; }
unsigned short __cdecl msvcrt__getwche(VOID) { int c = msvcrt__getche(); CHAR a = (CHAR)c; WCHAR w; W32AtoW(&w, 1, &a, 1); return w; }
int __cdecl msvcrt__kbhit(VOID)
{
    if (Ungot >= 0) return 1;
    HANDLE h = ConIn();
    if (!IsConsole(h)) return 0;
    KEYREC r[16];
    DWORD n = 0;
    if (!kernel32_PeekConsoleInputA(h, r, 16, &n)) return 0;
    for (DWORD i = 0; i < n; i++) {
        if (r[i].EventType != 1 || !r[i].bKeyDown) continue;
        WORD vk = r[i].wVirtualKeyCode;
        if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU || vk == VK_CAPITAL) continue;
        return 1;
    }
    /* key releases and the like: let them go so _kbhit doesn't see them forever */
    if (n) { KEYREC x; DWORD got; kernel32_ReadConsoleInputA(h, &x, 1, &got); }
    kernel32_Sleep(0);
    return 0;
}
int __cdecl msvcrt__ungetch(int c) { Ungot = c; return c; }
int __cdecl msvcrt__putch(int c) { char a = (char)c; DWORD w; kernel32_WriteConsoleA(ConOut(), &a, 1, &w, NULL); return c; }
unsigned short __cdecl msvcrt__putwch(unsigned short c) { DWORD w; kernel32_WriteConsoleW(ConOut(), &c, 1, &w, NULL); return c; }
int __cdecl msvcrt__cputs(const char *s) { DWORD w; return kernel32_WriteConsoleA(ConOut(), s, (DWORD)strlen(s), &w, NULL) ? 0 : -1; }
int __cdecl msvcrt__cputws(const wchar_t *s) { DWORD w; return kernel32_WriteConsoleW(ConOut(), s, (DWORD)wcslen(s), &w, NULL) ? 0 : -1; }
static VOID ToCon(PVOID c, WCHAR ch) { DWORD w; kernel32_WriteConsoleW(ConOut(), &ch, 1, &w, NULL); (*(int *)c)++; }
int __cdecl msvcrt__cprintf(const char *f, ...) { int n = 0; va_list ap; va_start(ap, f); W32FormatToSink(ToCon, &n, FALSE, f, ap); va_end(ap); return n; }
int __cdecl msvcrt__cwprintf(const wchar_t *f, ...) { int n = 0; va_list ap; va_start(ap, f); W32FormatToSink(ToCon, &n, TRUE, f, ap); va_end(ap); return n; }
char *__cdecl msvcrt__cgets(char *b)
{
    /* b[0]: room; b[1]: length read; the text from b + 2 */
    BOOL WINAPI kernel32_ReadConsoleA(HANDLE, LPVOID, DWORD, LPDWORD, PVOID);
    int room = (UCHAR)b[0];
    char tmp[260];
    DWORD got = 0;
    kernel32_ReadConsoleA(ConIn(), tmp, MIN(room + 2, 259), &got, NULL);
    while (got && (tmp[got - 1] == '\n' || tmp[got - 1] == '\r')) got--;
    got = MIN(got, (DWORD)(room ? room - 1 : 0));
    memcpy(b + 2, tmp, got);
    b[2 + got] = 0;
    b[1] = (char)got;
    return b + 2;
}
int __cdecl msvcrt__cscanf(const char *f, ...) { UNREFERENCED_PARAMETER(f); return 0; }

/* ------------------------------------------------------------ the Universal CRT's stdio (Visual C++ 2015 and later)
   printf and friends are inline functions in the UCRT's headers; they all come here, with options
   (bit 1: the C99 snprintf behaviour) and a locale that ApexOS doesn't use. */
#define UCRT_STANDARD_SNPRINTF  0x0002ULL
CRTFILE *__cdecl msvcrt___acrt_iob_func(unsigned i) { return &Crt()->Iob[i < 3 ? i : 0]; }
int __cdecl msvcrt___stdio_common_vfprintf(ULONGLONG o, CRTFILE *f, const char *fmt, PVOID loc, va_list ap)
{ UNREFERENCED_PARAMETER(o); UNREFERENCED_PARAMETER(loc); return VFPrintf(f, FALSE, fmt, ap); }
int __cdecl msvcrt___stdio_common_vfwprintf(ULONGLONG o, CRTFILE *f, const wchar_t *fmt, PVOID loc, va_list ap)
{ UNREFERENCED_PARAMETER(o); UNREFERENCED_PARAMETER(loc); return VFPrintf(f, TRUE, fmt, ap); }
int __cdecl msvcrt___stdio_common_vfprintf_s(ULONGLONG o, CRTFILE *f, const char *fmt, PVOID loc, va_list ap) { return msvcrt___stdio_common_vfprintf(o, f, fmt, loc, ap); }
int __cdecl msvcrt___stdio_common_vfwprintf_s(ULONGLONG o, CRTFILE *f, const wchar_t *fmt, PVOID loc, va_list ap) { return msvcrt___stdio_common_vfwprintf(o, f, fmt, loc, ap); }
int __cdecl msvcrt___stdio_common_vfprintf_p(ULONGLONG o, CRTFILE *f, const char *fmt, PVOID loc, va_list ap) { return msvcrt___stdio_common_vfprintf(o, f, fmt, loc, ap); }
int __cdecl msvcrt___stdio_common_vsprintf(ULONGLONG o, char *b, size_t n, const char *fmt, PVOID loc, va_list ap)
{
    UNREFERENCED_PARAMETER(loc);
    if (!b && !n) return W32FormatV(NULL, NULL, 0, FALSE, fmt, ap, FALSE);       /* how long it would be */
    return VSnA(b, n, fmt, ap, !(o & UCRT_STANDARD_SNPRINTF));
}
int __cdecl msvcrt___stdio_common_vswprintf(ULONGLONG o, wchar_t *b, size_t n, const wchar_t *fmt, PVOID loc, va_list ap)
{
    UNREFERENCED_PARAMETER(loc);
    if (!b && !n) return W32FormatV(NULL, NULL, 0, TRUE, fmt, ap, FALSE);
    return VSnW(b, n, fmt, ap, !(o & UCRT_STANDARD_SNPRINTF));
}
/* sprintf_s: too long is an error, and the buffer ends up empty */
int __cdecl msvcrt___stdio_common_vsprintf_s(ULONGLONG o, char *b, size_t n, const char *fmt, PVOID loc, va_list ap)
{
    UNREFERENCED_PARAMETER(o); UNREFERENCED_PARAMETER(loc);
    va_list a2;
    va_copy(a2, ap);
    int need = W32FormatV(NULL, NULL, 0, FALSE, fmt, a2, FALSE);
    va_end(a2);
    if (!b || !n) return -1;
    if ((size_t)need >= n) { b[0] = 0; Crt()->Errno = CRT_ERANGE; return -1; }
    return W32FormatV(NULL, b, need + 1, FALSE, fmt, ap, FALSE);
}
int __cdecl msvcrt___stdio_common_vswprintf_s(ULONGLONG o, wchar_t *b, size_t n, const wchar_t *fmt, PVOID loc, va_list ap)
{
    UNREFERENCED_PARAMETER(o); UNREFERENCED_PARAMETER(loc);
    va_list a2;
    va_copy(a2, ap);
    int need = W32FormatV(NULL, NULL, 0, TRUE, fmt, a2, FALSE);
    va_end(a2);
    if (!b || !n) return -1;
    if ((size_t)need >= n) { b[0] = 0; Crt()->Errno = CRT_ERANGE; return -1; }
    return W32FormatV(b, NULL, need + 1, TRUE, fmt, ap, FALSE);
}
int __cdecl msvcrt___stdio_common_vsnprintf_s(ULONGLONG o, char *b, size_t n, size_t c, const char *fmt, PVOID loc, va_list ap)
{ UNREFERENCED_PARAMETER(o); UNREFERENCED_PARAMETER(loc); return msvcrt__vsnprintf_s(b, n, c, fmt, ap); }
int __cdecl msvcrt___stdio_common_vsnwprintf_s(ULONGLONG o, wchar_t *b, size_t n, size_t c, const wchar_t *fmt, PVOID loc, va_list ap)
{ UNREFERENCED_PARAMETER(o); UNREFERENCED_PARAMETER(loc); return msvcrt__vsnwprintf_s(b, n, c, fmt, ap); }
int __cdecl msvcrt___stdio_common_vsprintf_p(ULONGLONG o, char *b, size_t n, const char *fmt, PVOID loc, va_list ap) { return msvcrt___stdio_common_vsprintf(o | UCRT_STANDARD_SNPRINTF, b, n, fmt, loc, ap); }
int __cdecl msvcrt___stdio_common_vsscanf(ULONGLONG o, const char *s, size_t n, const char *fmt, PVOID loc, va_list ap)
{ UNREFERENCED_PARAMETER(o); UNREFERENCED_PARAMETER(n); UNREFERENCED_PARAMETER(loc); return W32ScanV(s, FALSE, FALSE, fmt, ap); }
int __cdecl msvcrt___stdio_common_vswscanf(ULONGLONG o, const wchar_t *s, size_t n, const wchar_t *fmt, PVOID loc, va_list ap)
{ UNREFERENCED_PARAMETER(o); UNREFERENCED_PARAMETER(n); UNREFERENCED_PARAMETER(loc); return W32ScanV(s, TRUE, TRUE, fmt, ap); }
int __cdecl msvcrt___stdio_common_vfscanf(ULONGLONG o, CRTFILE *f, const char *fmt, PVOID loc, va_list ap)
{ UNREFERENCED_PARAMETER(o); UNREFERENCED_PARAMETER(loc); return W32ScanFromSource(GetF, UngetF, f, FALSE, fmt, ap); }
int __cdecl msvcrt___stdio_common_vfwscanf(ULONGLONG o, CRTFILE *f, const wchar_t *fmt, PVOID loc, va_list ap)
{ UNREFERENCED_PARAMETER(o); UNREFERENCED_PARAMETER(loc); return W32ScanFromSource(GetF, UngetF, f, TRUE, fmt, ap); }
