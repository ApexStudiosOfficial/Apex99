/*
 * crtmain.c - msvcrt: each program's runtime state, startup and exit, memory, the
 * environment, threads, errno, signals, sorting, random numbers and time.
 *
 * msvcrt.dll is shared, but its data (stdin/stdout, __argc, _environ, errno...) belongs to
 * each program. The data exports here are templates: when a program imports one, the binder
 * asks W32ProcessData for that program's copy, which lives in its CRT block. Code in msvcrt
 * reaches the same block through Crt().
 */
#include "crt.h"

/* ------------------------------------------------------------ the data exports (templates) */
CRTFILE msvcrt__iob[CRT_IOB];
int msvcrt___argc;
char **msvcrt___argv;
wchar_t **msvcrt___wargv;
char **msvcrt__environ;
wchar_t **msvcrt__wenviron;
char **msvcrt___initenv;
wchar_t **msvcrt___winitenv;
char *msvcrt__acmdln;
wchar_t *msvcrt__wcmdln;
int msvcrt__commode;
int msvcrt__fmode;
char *msvcrt__pgmptr;
wchar_t *msvcrt__wpgmptr;
const unsigned short *msvcrt__pctype;
const unsigned short *msvcrt__pwctype;
int msvcrt___mb_cur_max;
unsigned char msvcrt__mbctype[257];
unsigned int msvcrt__osver;
unsigned int msvcrt__winver;
unsigned int msvcrt__winmajor;
unsigned int msvcrt__winminor;
unsigned int msvcrt__osplatform;
double msvcrt__HUGE;
CLONG msvcrt__timezone;
int msvcrt__daylight;
char *msvcrt__tzname[2];
int msvcrt__sys_nerr;
char *msvcrt__sys_errlist[44];
int msvcrt__adjust_fdiv;
unsigned int msvcrt___lc_codepage;
unsigned int msvcrt___lc_collate_cp;
int msvcrt___setlc_active;
int msvcrt___unguarded_readlc_active;
char msvcrt__mbcasemap[256];

#define DATA(sym, field) { (PVOID)&sym, FIELD_OFFSET(CRT, field) }
static const struct { PVOID Template; ULONG Offset; } DataMap[] = {
    DATA(msvcrt__iob, Iob), DATA(msvcrt___argc, Argc), DATA(msvcrt___argv, Argv), DATA(msvcrt___wargv, Wargv),
    DATA(msvcrt__environ, Environ), DATA(msvcrt__wenviron, Wenviron), DATA(msvcrt___initenv, InitEnv),
    DATA(msvcrt___winitenv, WinitEnv), DATA(msvcrt__acmdln, Acmdln), DATA(msvcrt__wcmdln, Wcmdln),
    DATA(msvcrt__commode, Commode), DATA(msvcrt__fmode, Fmode), DATA(msvcrt__pgmptr, Pgmptr), DATA(msvcrt__wpgmptr, Wpgmptr),
    DATA(msvcrt__pctype, Pctype), DATA(msvcrt__pwctype, Pwctype), DATA(msvcrt___mb_cur_max, MbCurMax),
    DATA(msvcrt__mbctype, Mbctype), DATA(msvcrt__osver, Osver), DATA(msvcrt__winver, Winver),
    DATA(msvcrt__winmajor, Winmajor), DATA(msvcrt__winminor, Winminor), DATA(msvcrt__osplatform, Osplatform),
    DATA(msvcrt__HUGE, Huge), DATA(msvcrt__timezone, Timezone), DATA(msvcrt__daylight, Daylight),
    DATA(msvcrt__tzname, Tzname), DATA(msvcrt__sys_nerr, SysNerr), DATA(msvcrt__sys_errlist, SysErrlist),
    DATA(msvcrt__adjust_fdiv, AdjustFdiv), DATA(msvcrt___lc_codepage, LcCodepage), DATA(msvcrt___lc_collate_cp, LcCollateCp),
    DATA(msvcrt___setlc_active, SetlcActive), DATA(msvcrt___unguarded_readlc_active, UnguardedReadlc),
    DATA(msvcrt__mbcasemap, Mbcasemap),
};

/* ------------------------------------------------------------ the character classes */
#define U _UPPER
#define L _LOWER
#define D _DIGIT
#define S _SPACE
#define P _PUNCT
#define C _CONTROL
#define B _BLANK
#define X _HEX
static const unsigned short CType[257] = { 0,
    C, C, C, C, C, C, C, C, C, S | C, S | C, S | C, S | C, S | C, C, C,
    C, C, C, C, C, C, C, C, C, C, C, C, C, C, C, C,
    S | B, P, P, P, P, P, P, P, P, P, P, P, P, P, P, P,
    D | X, D | X, D | X, D | X, D | X, D | X, D | X, D | X, D | X, D | X, P, P, P, P, P, P,
    P, U | X, U | X, U | X, U | X, U | X, U | X, U, U, U, U, U, U, U, U, U,
    U, U, U, U, U, U, U, U, U, U, U, P, P, P, P, P,
    P, L | X, L | X, L | X, L | X, L | X, L | X, L, L, L, L, L, L, L, L, L,
    L, L, L, L, L, L, L, L, L, L, L, P, P, P, P, C,
    /* 0x80-0xFF: Windows-1252 */
    P, 0, P, P, P, P, P, P, P, P, U, P, U, 0, U, 0,
    0, P, P, P, P, P, P, P, P, P, L, P, L, 0, L, U,
    S | B, P, P, P, P, P, P, P, P, P, L, P, P, P, P, P,
    P, P, D | P, D | P, P, L, P, P, P, D | P, L, P, P, P, P, P,
    U, U, U, U, U, U, U, U, U, U, U, U, U, U, U, U,
    U, U, U, U, U, U, U, P, U, U, U, U, U, U, U, L,
    L, L, L, L, L, L, L, L, L, L, L, L, L, L, L, L,
    L, L, L, L, L, L, L, P, L, L, L, L, L, L, L, L,
};
#undef U
#undef L
#undef D
#undef S
#undef P
#undef C
#undef B
#undef X
const unsigned short *CrtCType = CType + 1;

static const char *const ErrList[44] = {
    "No error", "Operation not permitted", "No such file or directory", "No such process", "Interrupted function call",
    "Input/output error", "No such device or address", "Arg list too long", "Exec format error", "Bad file descriptor",
    "No child processes", "Resource temporarily unavailable", "Not enough space", "Permission denied", "Bad address",
    "Unknown error", "Resource device", "File exists", "Improper link", "No such device", "Not a directory",
    "Is a directory", "Invalid argument", "Too many open files in system", "Too many open files",
    "Inappropriate I/O control operation", "Unknown error", "File too large", "No space left on device", "Invalid seek",
    "Read-only file system", "Too many links", "Broken pipe", "Domain error", "Result too large", "Unknown error",
    "Resource deadlock avoided", "Unknown error", "Filename too long", "No locks available", "Function not implemented",
    "Directory not empty", "Illegal byte sequence", "Unknown error" };

/* ------------------------------------------------------------ the block */
static CRT Spare;          /* for a caller with no program (never expected) */

static VOID CrtInit(PW32_PROCESS P, CRT *c)
{
    c->Pctype = CrtCType;
    c->Pwctype = CrtCType;
    c->MbCurMax = 1;
    c->Osver = 2600;
    c->Winver = 0x0501;
    c->Winmajor = 5;
    c->Winminor = 1;
    c->Osplatform = 2;
    c->Huge = __builtin_huge_val();
    c->Tzname[0] = c->TzStd;
    c->Tzname[1] = c->TzDst;
    strcpy(c->TzStd, "UTC");
    strcpy(c->TzDst, "UTC");
    c->SysNerr = 43;
    for (int i = 0; i < 44; i++) c->SysErrlist[i] = (char *)ErrList[i];
    c->LcCodepage = 1252;
    c->Fmode = CRT_O_TEXT;
    c->Rand = 1;
    c->StartTick = KeQueryTickCount();
    /* the standard streams on the program's standard handles */
    for (int i = 0; i < 3; i++) {
        c->Fd[i].Handle = i == 0 ? P->StdIn : i == 1 ? P->StdOut : P->StdErr;
        c->Fd[i].Flags = CRT_FOPEN | CRT_FTEXT | CRT_FDEV;
        c->Iob[i]._file = i;
        c->Iob[i]._flag = i == 0 ? CRT_IOREAD : CRT_IOWRT;
    }
    c->Pgmptr = P->ExeNameA;
    c->Wpgmptr = P->ImagePath;
}

CRT *CrtOf(PW32_PROCESS P)
{
    if (!P) return &Spare;
    if (!P->CrtData) {
        /* in the program's memory: it reads and writes this */
        CRT *c = W32VirtualAlloc(P, 0, ALIGN_UP(sizeof(CRT), PAGE_SIZE), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!c) return &Spare;
        memset(c, 0, sizeof(*c));
        if (!P->ExeNameA[0]) W32WtoA(P->ExeNameA, sizeof(P->ExeNameA), P->ImagePath, -1);
        CrtInit(P, c);
        ULONG f = KiDisableInterrupts();
        BOOLEAN lost = P->CrtData != NULL;
        if (!lost) P->CrtData = c;
        KiRestoreInterrupts(f);
        if (lost) W32VirtualFree(P, (ULONG)c, 0, MEM_RELEASE);
    }
    return P->CrtData;
}

CRT *Crt(VOID) { return CrtOf(W32CurrentProcess()); }

/* the binder: a data export of a built-in DLL, for this program */
PVOID W32ProcessData(PW32_PROCESS P, PVOID Address)
{
    for (ULONG i = 0; i < ARRAYSIZE(DataMap); i++)
        if (DataMap[i].Template == Address) return (PUCHAR)CrtOf(P) + DataMap[i].Offset;
    return Address;
}

/* errno */
int *__cdecl msvcrt__errno(VOID) { return &Crt()->Errno; }
unsigned CLONG *__cdecl msvcrt___doserrno(VOID) { return &Crt()->Doserrno; }
int __cdecl msvcrt__get_errno(int *v) { if (v) *v = Crt()->Errno; return 0; }
int __cdecl msvcrt__set_errno(int v) { Crt()->Errno = v; return 0; }
VOID CrtErrnoFromWin32(DWORD e)
{
    CRT *c = Crt();
    c->Doserrno = e;
    switch (e) {
    case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: case ERROR_INVALID_DRIVE: case 53: case 161:
        c->Errno = CRT_ENOENT; break;
    case ERROR_ACCESS_DENIED: case ERROR_SHARING_VIOLATION: case 33: case ERROR_WRITE_PROTECT:
        c->Errno = CRT_EACCES; break;
    case ERROR_FILE_EXISTS: case ERROR_ALREADY_EXISTS: c->Errno = CRT_EEXIST; break;
    case ERROR_INVALID_HANDLE: c->Errno = CRT_EBADF; break;
    case ERROR_NOT_ENOUGH_MEMORY: case ERROR_OUTOFMEMORY: c->Errno = CRT_ENOMEM; break;
    case ERROR_DISK_FULL: c->Errno = CRT_ENOSPC; break;
    case ERROR_DIR_NOT_EMPTY: c->Errno = CRT_ENOTEMPTY; break;
    case ERROR_TOO_MANY_OPEN_FILES: c->Errno = CRT_EMFILE; break;
    default: c->Errno = CRT_EINVAL; break;
    }
}

/* the accessors older programs use */
int *__cdecl msvcrt___p___argc(VOID) { return &Crt()->Argc; }
char ***__cdecl msvcrt___p___argv(VOID) { return &Crt()->Argv; }
wchar_t ***__cdecl msvcrt___p___wargv(VOID) { return &Crt()->Wargv; }
char ***__cdecl msvcrt___p__environ(VOID) { return &Crt()->Environ; }
wchar_t ***__cdecl msvcrt___p__wenviron(VOID) { return &Crt()->Wenviron; }
char ***__cdecl msvcrt___p___initenv(VOID) { return &Crt()->InitEnv; }
wchar_t ***__cdecl msvcrt___p___winitenv(VOID) { return &Crt()->WinitEnv; }
char **__cdecl msvcrt___p__acmdln(VOID) { return &Crt()->Acmdln; }
wchar_t **__cdecl msvcrt___p__wcmdln(VOID) { return &Crt()->Wcmdln; }
int *__cdecl msvcrt___p__commode(VOID) { return &Crt()->Commode; }
int *__cdecl msvcrt___p__fmode(VOID) { return &Crt()->Fmode; }
char **__cdecl msvcrt___p__pgmptr(VOID) { return &Crt()->Pgmptr; }
wchar_t **__cdecl msvcrt___p__wpgmptr(VOID) { return &Crt()->Wpgmptr; }
CRTFILE *__cdecl msvcrt___p__iob(VOID) { return Crt()->Iob; }
CRTFILE *__cdecl msvcrt___iob_func(VOID) { return Crt()->Iob; }
int *__cdecl msvcrt___p___mb_cur_max(VOID) { return &Crt()->MbCurMax; }
int __cdecl msvcrt____mb_cur_max_func(VOID) { return 1; }
const unsigned short **__cdecl msvcrt___p__pctype(VOID) { return &Crt()->Pctype; }
const unsigned short *__cdecl msvcrt___pctype_func(VOID) { return CrtCType; }
const unsigned short *__cdecl msvcrt___pwctype_func(VOID) { return CrtCType; }
unsigned char *__cdecl msvcrt___p__mbctype(VOID) { return Crt()->Mbctype; }
unsigned int *__cdecl msvcrt___p__osver(VOID) { return &Crt()->Osver; }
unsigned int *__cdecl msvcrt___p__winver(VOID) { return &Crt()->Winver; }
unsigned int *__cdecl msvcrt___p__winmajor(VOID) { return &Crt()->Winmajor; }
unsigned int *__cdecl msvcrt___p__winminor(VOID) { return &Crt()->Winminor; }
CLONG *__cdecl msvcrt___p__timezone(VOID) { return &Crt()->Timezone; }
int *__cdecl msvcrt___p__daylight(VOID) { return &Crt()->Daylight; }
char **__cdecl msvcrt___p__tzname(VOID) { return Crt()->Tzname; }
unsigned int __cdecl msvcrt____lc_codepage_func(VOID) { return 1252; }
unsigned int __cdecl msvcrt____lc_collate_cp_func(VOID) { return 1252; }
int __cdecl msvcrt__get_osplatform(unsigned *v) { if (v) *v = 2; return 0; }
int __cdecl msvcrt__get_winver(unsigned *v) { if (v) *v = 0x501; return 0; }
int __cdecl msvcrt__get_osver(unsigned *v) { if (v) *v = 2600; return 0; }
int __cdecl msvcrt__get_winmajor(unsigned *v) { if (v) *v = 5; return 0; }
int __cdecl msvcrt__get_winminor(unsigned *v) { if (v) *v = 1; return 0; }
int __cdecl msvcrt__get_pgmptr(char **v) { if (v) *v = Crt()->Pgmptr; return 0; }
int __cdecl msvcrt__get_wpgmptr(wchar_t **v) { if (v) *v = Crt()->Wpgmptr; return 0; }
int __cdecl msvcrt__get_fmode(int *v) { if (v) *v = Crt()->Fmode; return 0; }
int __cdecl msvcrt__set_fmode(int v) { Crt()->Fmode = v; return 0; }

/* ------------------------------------------------------------ memory */
static HANDLE Heap(VOID) { PW32_PROCESS P = W32CurrentProcess(); return P ? P->ProcessHeap : NULL; }

static int CallNewHandler(size_t n)
{
    CRT *c = Crt();
    if (!c->NewHandler) return 0;
    return ((int (__cdecl *)(size_t))c->NewHandler)(n);
}

void *__cdecl msvcrt_malloc(size_t n)
{
    for (;;) {
        void *p = W32HeapAlloc(Heap(), 0, n ? (ULONG)n : 1);
        if (p) return p;
        if (!Crt()->NewMode || !CallNewHandler(n)) { Crt()->Errno = CRT_ENOMEM; return NULL; }
    }
}
void __cdecl msvcrt_free(void *p) { if (p) W32HeapFree(Heap(), 0, p); }
void *__cdecl msvcrt_calloc(size_t n, size_t s)
{
    ULONGLONG t = (ULONGLONG)n * s;
    if (t > 0x7FFFFFFF) { Crt()->Errno = CRT_ENOMEM; return NULL; }
    void *p = W32HeapAlloc(Heap(), 8 /* HEAP_ZERO_MEMORY */, t ? (ULONG)t : 1);
    if (!p) Crt()->Errno = CRT_ENOMEM;
    return p;
}
void *__cdecl msvcrt_realloc(void *p, size_t n)
{
    if (!p) return msvcrt_malloc(n);
    if (!n) { msvcrt_free(p); return NULL; }
    void *r = W32HeapReAlloc(Heap(), 0, p, (ULONG)n);
    if (!r) Crt()->Errno = CRT_ENOMEM;
    return r;
}
size_t __cdecl msvcrt__msize(void *p) { return p ? W32HeapSize(Heap(), 0, p) : (size_t)-1; }
void *__cdecl msvcrt__expand(void *p, size_t n) { return n <= msvcrt__msize(p) ? p : NULL; }
void *__cdecl msvcrt__recalloc(void *p, size_t n, size_t s)
{
    size_t old = p ? msvcrt__msize(p) : 0, t = n * s;
    void *r = msvcrt_realloc(p, t);
    if (r && t > old) memset((char *)r + old, 0, t - old);
    return r;
}
int __cdecl msvcrt__heapchk(VOID) { return -2; /* _HEAPOK */ }
int __cdecl msvcrt__heapmin(VOID) { return 0; }
int __cdecl msvcrt__heapset(unsigned v) { UNREFERENCED_PARAMETER(v); return -2; }
int __cdecl msvcrt__heapwalk(PVOID e) { UNREFERENCED_PARAMETER(e); return -5; /* _HEAPEND */ }
HANDLE __cdecl msvcrt__get_heap_handle(VOID) { return Heap(); }
void *__cdecl msvcrt__aligned_malloc(size_t n, size_t a)
{
    if (a < sizeof(void *)) a = sizeof(void *);
    char *raw = msvcrt_malloc(n + a + sizeof(void *));
    if (!raw) return NULL;
    char *p = (char *)(((ULONG_PTR)raw + sizeof(void *) + a - 1) & ~(a - 1));
    ((void **)p)[-1] = raw;
    return p;
}
void __cdecl msvcrt__aligned_free(void *p) { if (p) msvcrt_free(((void **)p)[-1]); }
void *__cdecl msvcrt__aligned_realloc(void *p, size_t n, size_t a)
{
    if (!p) return msvcrt__aligned_malloc(n, a);
    void *q = msvcrt__aligned_malloc(n, a);
    if (!q) return NULL;
    size_t old = msvcrt__msize(((void **)p)[-1]) - ((char *)p - (char *)((void **)p)[-1]);
    memcpy(q, p, MIN(old, n));
    msvcrt__aligned_free(p);
    return q;
}

/* C++ memory: operator new and delete */
void *__cdecl msvcrt_operator_new(size_t n)
{
    for (;;) {
        void *p = W32HeapAlloc(Heap(), 0, n ? (ULONG)n : 1);
        if (p) return p;
        if (!CallNewHandler(n)) return NULL;     /* old VC: new returns NULL */
    }
}
void __cdecl msvcrt_operator_delete(void *p) { msvcrt_free(p); }
void *__cdecl msvcrt_operator_new_array(size_t n) { return msvcrt_operator_new(n); }
void __cdecl msvcrt_operator_delete_array(void *p) { msvcrt_free(p); }
PVOID __cdecl msvcrt_set_new_handler(PVOID h) { CRT *c = Crt(); PVOID o = c->NewHandler; c->NewHandler = h; return o; }
PVOID __cdecl msvcrt_query_new_handler(VOID) { return Crt()->NewHandler; }
int __cdecl msvcrt__set_new_mode(int m) { CRT *c = Crt(); int o = c->NewMode; c->NewMode = m; return o; }
int __cdecl msvcrt__query_new_mode(VOID) { return Crt()->NewMode; }
int __cdecl msvcrt__callnewh(size_t n) { return CallNewHandler(n); }

/* ------------------------------------------------------------ the command line and environment */
static int SplitArgs(const char *cl, char **argv, char *buf)
{
    /* Microsoft's rules: quotes group, \" is a quote, 2n backslashes before a quote are n */
    int argc = 0;
    const char *p = cl;
    char *o = buf;
    for (;;) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        if (argv) argv[argc] = o;
        BOOLEAN q = FALSE;
        while (*p && (q || (*p != ' ' && *p != '\t'))) {
            int bs = 0;
            while (*p == '\\') { bs++; p++; }
            if (*p == '"') {
                for (int i = 0; i < bs / 2; i++) if (o) *o++ = '\\';
                if (bs & 1) { if (o) *o++ = '"'; p++; continue; }
                if (q && p[1] == '"') { if (o) *o++ = '"'; p += 2; continue; }
                q = !q;
                p++;
                continue;
            }
            for (int i = 0; i < bs; i++) if (o) *o++ = '\\';
            if (*p && (q || (*p != ' ' && *p != '\t'))) { if (o) *o++ = *p; p++; }
        }
        if (o) *o++ = 0;
        argc++;
    }
    if (argv) argv[argc] = NULL;
    return argc;
}

static VOID BuildArgs(CRT *c)
{
    if (c->Argv) return;
    PW32_PROCESS P = W32CurrentProcess();
    const char *cl = P && P->CmdLineA ? P->CmdLineA : "";
    c->Acmdln = (char *)cl;
    c->Wcmdln = P && P->CmdLineW ? P->CmdLineW : (wchar_t *)L"";
    size_t len = strlen(cl);
    char *buf = msvcrt_malloc(len + 2);
    int n = SplitArgs(cl, NULL, NULL);
    char **argv = msvcrt_malloc((n + 1) * sizeof(char *));
    if (!buf || !argv) return;
    SplitArgs(cl, argv, buf);
    c->Argc = n;
    c->Argv = argv;
    wchar_t **wargv = msvcrt_malloc((n + 1) * sizeof(wchar_t *));
    if (wargv) {
        for (int i = 0; i < n; i++) wargv[i] = W32DupAtoW(argv[i]);
        wargv[n] = NULL;
        c->Wargv = wargv;
    }
}

/* _environ from the process's block (rebuilt after _putenv) */
VOID CrtBuildEnviron(CRT *c)
{
    PW32_PROCESS P = W32CurrentProcess();
    PWCHAR e = P ? P->EnvW : NULL;
    int n = 0;
    for (PWCHAR p = e; p && *p; p += wcslen(p) + 1) if (*p != L'=') n++;
    char **env = msvcrt_malloc((n + 1) * sizeof(char *));
    wchar_t **wenv = msvcrt_malloc((n + 1) * sizeof(wchar_t *));
    if (!env || !wenv) return;
    int k = 0;
    for (PWCHAR p = e; p && *p; p += wcslen(p) + 1) {
        if (*p == L'=') continue;
        env[k] = W32DupWtoA(p);
        wenv[k] = W32DupW(p);
        k++;
    }
    env[k] = NULL;
    wenv[k] = NULL;
    c->Environ = env;
    c->Wenviron = wenv;
    if (!c->InitEnv) { c->InitEnv = env; c->WinitEnv = wenv; }
}

typedef struct { int newmode; } STARTUPINFO_CRT;
int __cdecl msvcrt___getmainargs(int *argc, char ***argv, char ***env, int wild, STARTUPINFO_CRT *si)
{
    UNREFERENCED_PARAMETER(wild);
    CRT *c = Crt();
    BuildArgs(c);
    if (!c->Environ) CrtBuildEnviron(c);
    if (si) c->NewMode = si->newmode;
    if (argc) *argc = c->Argc;
    if (argv) *argv = c->Argv;
    if (env) *env = c->Environ;
    return 0;
}
int __cdecl msvcrt___wgetmainargs(int *argc, wchar_t ***argv, wchar_t ***env, int wild, STARTUPINFO_CRT *si)
{
    UNREFERENCED_PARAMETER(wild);
    CRT *c = Crt();
    BuildArgs(c);
    if (!c->Environ) CrtBuildEnviron(c);
    if (si) c->NewMode = si->newmode;
    if (argc) *argc = c->Argc;
    if (argv) *argv = c->Wargv;
    if (env) *env = c->Wenviron;
    return 0;
}

char *__cdecl msvcrt_getenv(const char *name)
{
    CRT *c = Crt();
    if (!c->Environ) CrtBuildEnviron(c);
    if (!name || !c->Environ) return NULL;
    size_t n = strlen(name);
    for (char **e = c->Environ; *e; e++)
        if (!_strnicmp(*e, name, n) && (*e)[n] == '=') return *e + n + 1;
    return NULL;
}
wchar_t *__cdecl msvcrt__wgetenv(const wchar_t *name)
{
    CRT *c = Crt();
    if (!c->Environ) CrtBuildEnviron(c);
    if (!name || !c->Wenviron) return NULL;
    size_t n = wcslen(name);
    for (wchar_t **e = c->Wenviron; *e; e++)
        if (!_wcsnicmp(*e, name, n) && (*e)[n] == L'=') return *e + n + 1;
    return NULL;
}
BOOL WINAPI kernel32_SetEnvironmentVariableW(LPCWSTR n, LPCWSTR v);
int __cdecl msvcrt__wputenv(const wchar_t *s)
{
    if (!s) return -1;
    const wchar_t *eq = wcschr(s, L'=');
    if (!eq || eq == s) return -1;
    WCHAR name[260];
    size_t n = MIN((size_t)(eq - s), (size_t)259);
    memcpy(name, s, n * sizeof(WCHAR));
    name[n] = 0;
    kernel32_SetEnvironmentVariableW(name, eq[1] ? eq + 1 : NULL);
    CrtBuildEnviron(Crt());
    return 0;
}
int __cdecl msvcrt__putenv(const char *s)
{
    if (!s) return -1;
    PWCHAR w = W32DupAtoW(s);
    int r = msvcrt__wputenv(w);
    W32Free(w);
    return r;
}
int __cdecl msvcrt__putenv_s(const char *n, const char *v)
{
    char buf[1024];
    W32Sprintf(buf, sizeof(buf), "%s=%s", n, v);
    return msvcrt__putenv(buf);
}
int __cdecl msvcrt_getenv_s(size_t *len, char *buf, size_t n, const char *name)
{
    char *v = msvcrt_getenv(name);
    if (!v) { if (len) *len = 0; if (buf && n) buf[0] = 0; return 0; }
    size_t l = strlen(v) + 1;
    if (len) *len = l;
    if (buf && n >= l) memcpy(buf, v, l);
    return buf && n < l ? CRT_ERANGE : 0;
}
int __cdecl msvcrt__dupenv_s(char **out, size_t *len, const char *name)
{
    char *v = msvcrt_getenv(name);
    if (!v) { *out = NULL; if (len) *len = 0; return 0; }
    size_t l = strlen(v) + 1;
    *out = msvcrt_malloc(l);
    if (*out) memcpy(*out, v, l);
    if (len) *len = l;
    return 0;
}
void __cdecl msvcrt__searchenv(const char *file, const char *var, char *out)
{
    DWORD WINAPI kernel32_SearchPathA(LPCSTR, LPCSTR, LPCSTR, DWORD, LPSTR, LPSTR *);
    out[0] = 0;
    char *path = msvcrt_getenv(var);
    if (kernel32_SearchPathA(NULL, file, NULL, 260, out, NULL)) return;
    if (path) kernel32_SearchPathA(path, file, NULL, 260, out, NULL);
}

/* ------------------------------------------------------------ starting and ending */
void __cdecl msvcrt___set_app_type(int t) { Crt()->AppType = t; }
void __cdecl msvcrt___setusermatherr(PVOID f) { Crt()->MathErr = f; }
int __cdecl msvcrt__set_error_mode(int m) { CRT *c = Crt(); int o = c->ErrorMode; if (m >= 0) c->ErrorMode = m; return o; }
void __cdecl msvcrt__initterm(void (__cdecl **b)(void), void (__cdecl **e)(void))
{
    for (; b < e; b++) if (*b) (*b)();
}
int __cdecl msvcrt__initterm_e(int (__cdecl **b)(void), int (__cdecl **e)(void))
{
    for (; b < e; b++) if (*b) { int r = (*b)(); if (r) return r; }
    return 0;
}
int __cdecl msvcrt__XcptFilter(unsigned CLONG code, PVOID ptrs) { UNREFERENCED_PARAMETER(code); UNREFERENCED_PARAMETER(ptrs); return 0; /* EXCEPTION_CONTINUE_SEARCH */ }
int __cdecl msvcrt__configthreadlocale(int m) { UNREFERENCED_PARAMETER(m); return 2; }
void __cdecl msvcrt__lock(int n) { UNREFERENCED_PARAMETER(n); }
void __cdecl msvcrt__unlock(int n) { UNREFERENCED_PARAMETER(n); }
void __cdecl msvcrt__mlock(int n) { UNREFERENCED_PARAMETER(n); }
void __cdecl msvcrt__munlock(int n) { UNREFERENCED_PARAMETER(n); }

typedef void (__cdecl *ATEXITFN)(void);
static int AddExit(CRT *c, PVOID f)
{
    if (c->AtExitCount == c->AtExitCap) {
        int cap = c->AtExitCap ? c->AtExitCap * 2 : 32;
        PVOID *n = msvcrt_realloc(c->AtExit, cap * sizeof(PVOID));
        if (!n) return -1;
        c->AtExit = n;
        c->AtExitCap = cap;
    }
    c->AtExit[c->AtExitCount++] = f;
    return 0;
}
int __cdecl msvcrt_atexit(ATEXITFN f) { return AddExit(Crt(), (PVOID)f); }
PVOID __cdecl msvcrt__onexit(PVOID f) { return AddExit(Crt(), f) ? NULL : f; }
/* a DLL's own exit list */
PVOID __cdecl msvcrt___dllonexit(PVOID f, PVOID **begin, PVOID **end)
{
    if (!begin || !end) return NULL;
    size_t n = *end - *begin, cap = *begin ? msvcrt__msize(*begin) / sizeof(PVOID) : 0;
    if (n + 1 > cap) {
        PVOID *nb = msvcrt_realloc(*begin, (n + 16) * sizeof(PVOID));
        if (!nb) return NULL;
        *begin = nb;
    }
    (*begin)[n] = f;
    *end = *begin + n + 1;
    return f;
}

VOID CrtFlushAll(VOID);
static VOID RunExits(CRT *c)
{
    while (c->AtExitCount > 0) {
        ATEXITFN f = (ATEXITFN)c->AtExit[--c->AtExitCount];
        if (f) f();
    }
}
void __cdecl msvcrt__cexit(VOID) { RunExits(Crt()); CrtFlushAll(); }
void __cdecl msvcrt__c_exit(VOID) { CrtFlushAll(); }
void __cdecl msvcrt_exit(int code)
{
    CRT *c = Crt();
    if (!c->Exiting) { c->Exiting = TRUE; RunExits(c); }
    CrtFlushAll();
    W32ExitProcess((DWORD)code);
}
void __cdecl msvcrt__exit(int code) { CrtFlushAll(); W32ExitProcess((DWORD)code); }

/* ------------------------------------------------------------ the Universal CRT's startup (ucrtbase.dll,
   api-ms-win-crt-runtime-l1-1-0.dll): what Visual C++ 2015 and later puts in front of main */
typedef struct { PVOID *First, *Last, *End; } ONEXIT_TABLE;
int __cdecl msvcrt__initialize_onexit_table(ONEXIT_TABLE *t)
{
    if (!t) return -1;
    if (!t->First) t->First = t->Last = t->End = NULL;
    return 0;
}
int __cdecl msvcrt__register_onexit_function(ONEXIT_TABLE *t, PVOID f)
{
    if (!t) return -1;
    if (t->Last == t->End) {
        size_t n = (size_t)(t->Last - t->First), cap = n ? n * 2 : 32;
        PVOID *nb = msvcrt_realloc(t->First, cap * sizeof(PVOID));
        if (!nb) return -1;
        t->First = nb;
        t->Last = nb + n;
        t->End = nb + cap;
    }
    *t->Last++ = f;
    return 0;
}
int __cdecl msvcrt__execute_onexit_table(ONEXIT_TABLE *t)
{
    if (!t || !t->First) return 0;
    PVOID *first = t->First, *last = t->Last;
    t->First = t->Last = t->End = NULL;          /* a function that registers more doesn't run them twice */
    while (last > first) { ATEXITFN f = (ATEXITFN)*--last; if (f) f(); }
    msvcrt_free(first);
    return 0;
}
int __cdecl msvcrt__crt_atexit(ATEXITFN f) { return AddExit(Crt(), (PVOID)f); }
int __cdecl msvcrt__crt_at_quick_exit(ATEXITFN f) { UNREFERENCED_PARAMETER(f); return 0; }
int __cdecl msvcrt_at_quick_exit(ATEXITFN f) { UNREFERENCED_PARAMETER(f); return 0; }
int __cdecl msvcrt__configure_narrow_argv(int mode) { UNREFERENCED_PARAMETER(mode); BuildArgs(Crt()); return 0; }
int __cdecl msvcrt__configure_wide_argv(int mode) { UNREFERENCED_PARAMETER(mode); BuildArgs(Crt()); return 0; }
int __cdecl msvcrt__initialize_narrow_environment(VOID) { CRT *c = Crt(); if (!c->Environ) CrtBuildEnviron(c); return 0; }
int __cdecl msvcrt__initialize_wide_environment(VOID) { CRT *c = Crt(); if (!c->Environ) CrtBuildEnviron(c); return 0; }
char **__cdecl msvcrt__get_initial_narrow_environment(VOID) { CRT *c = Crt(); if (!c->Environ) CrtBuildEnviron(c); return c->InitEnv; }
WCHAR **__cdecl msvcrt__get_initial_wide_environment(VOID) { CRT *c = Crt(); if (!c->Environ) CrtBuildEnviron(c); return c->WinitEnv; }
void __cdecl msvcrt__set_app_type(int t) { Crt()->AppType = t; }
/* the program's command line after its own name, for WinMain */
char *__cdecl msvcrt__get_narrow_winmain_command_line(VOID)
{
    CRT *c = Crt();
    BuildArgs(c);
    const char *p = c->Acmdln ? c->Acmdln : "";
    BOOLEAN q = FALSE;
    while (*p && (q || (*p != ' ' && *p != '\t'))) { if (*p == '"') q = !q; p++; }
    while (*p == ' ' || *p == '\t') p++;
    return (char *)p;
}
WCHAR *__cdecl msvcrt__get_wide_winmain_command_line(VOID)
{
    CRT *c = Crt();
    BuildArgs(c);
    const WCHAR *p = c->Wcmdln ? c->Wcmdln : L"";
    BOOLEAN q = FALSE;
    while (*p && (q || (*p != L' ' && *p != L'\t'))) { if (*p == L'"') q = !q; p++; }
    while (*p == L' ' || *p == L'\t') p++;
    return (WCHAR *)p;
}
int __cdecl msvcrt__seh_filter_exe(unsigned CLONG code, PVOID ptrs) { UNREFERENCED_PARAMETER(code); UNREFERENCED_PARAMETER(ptrs); return 0; }
int __cdecl msvcrt__seh_filter_dll(unsigned CLONG code, PVOID ptrs) { UNREFERENCED_PARAMETER(code); UNREFERENCED_PARAMETER(ptrs); return 0; }
void __cdecl msvcrt__register_thread_local_exe_atexit_callback(PVOID f) { UNREFERENCED_PARAMETER(f); }
void __cdecl msvcrt__Exit(int code) { msvcrt__exit(code); }
void __cdecl msvcrt_quick_exit(int code) { msvcrt__exit(code); }

int WINAPI user32_MessageBoxA(HWND h, LPCSTR t, LPCSTR c, UINT f);
static VOID Fatal(const char *msg)
{
    char title[300];
    W32Sprintf(title, sizeof(title), "Microsoft Visual C++ Runtime Library");
    PW32_PROCESS P = W32CurrentProcess();
    char text[700];
    W32Sprintf(text, sizeof(text), "Program: %s\n\n%s", P ? P->ExeNameA : "?", msg);
    if (P && P->Console) {
        CRTFILE *f = &Crt()->Iob[2];
        int __cdecl msvcrt_fputs(const char *, CRTFILE *);
        msvcrt_fputs(msg, f);
        msvcrt_fputs("\n", f);
    } else user32_MessageBoxA(NULL, text, title, 0x10 | 0x2000);
}
void __cdecl msvcrt_abort(VOID)
{
    int __cdecl msvcrt_raise(int);
    if (Crt()->Signals[22]) msvcrt_raise(22);
    Fatal("This application has requested the Runtime to terminate it in an unusual way.");
    msvcrt__exit(3);
}
void __cdecl msvcrt__amsg_exit(int n)
{
    char buf[80];
    W32Sprintf(buf, sizeof(buf), "Runtime error R60%02d", n);
    Fatal(buf);
    msvcrt__exit(255);
}
void __cdecl msvcrt__assert(const char *expr, const char *file, unsigned line)
{
    char buf[600];
    W32Sprintf(buf, sizeof(buf), "Assertion failed!\n\nFile: %s\nLine: %u\n\nExpression: %s", file, line, expr);
    Fatal(buf);
    msvcrt__exit(3);
}
void __cdecl msvcrt__wassert(const wchar_t *expr, const wchar_t *file, unsigned line)
{
    char buf[600];
    W32Sprintf(buf, sizeof(buf), "Assertion failed!\n\nFile: %S\nLine: %u\n\nExpression: %S", file, line, expr);
    Fatal(buf);
    msvcrt__exit(3);
}
void __cdecl msvcrt__purecall(VOID) { Fatal("R6025\n- pure virtual function call"); msvcrt__exit(255); }
void __cdecl msvcrt__invalid_parameter(const wchar_t *a, const wchar_t *b, const wchar_t *c, unsigned d, ULONG_PTR e) { UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(b); UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(d); UNREFERENCED_PARAMETER(e); }
PVOID __cdecl msvcrt__set_invalid_parameter_handler(PVOID h) { UNREFERENCED_PARAMETER(h); return NULL; }
PVOID __cdecl msvcrt__set_purecall_handler(PVOID h) { UNREFERENCED_PARAMETER(h); return NULL; }
unsigned __cdecl msvcrt__set_abort_behavior(unsigned a, unsigned b) { UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(b); return 0; }

/* signals */
typedef void (__cdecl *SIGFN)(int);
PVOID __cdecl msvcrt_signal(int sig, PVOID fn)
{
    if (sig < 0 || sig >= 32) { Crt()->Errno = CRT_EINVAL; return (PVOID)-1; }
    CRT *c = Crt();
    PVOID o = c->Signals[sig];
    c->Signals[sig] = fn;
    return o;
}
int __cdecl msvcrt_raise(int sig)
{
    if (sig < 0 || sig >= 32) return -1;
    CRT *c = Crt();
    PVOID fn = c->Signals[sig];
    if (fn == (PVOID)1) return 0;                    /* SIG_IGN */
    if (!fn) {                                       /* SIG_DFL */
        if (sig == 2 || sig == 21) msvcrt__exit(3);  /* SIGINT, SIGBREAK */
        if (sig != 22) msvcrt__exit(3);
        return 0;
    }
    if (sig != 8) c->Signals[sig] = NULL;            /* reset, except SIGFPE keeps it like VC */
    ((SIGFN)fn)(sig);
    return 0;
}
PVOID __cdecl msvcrt___pxcptinfoptrs(VOID) { return &Crt()->XcptPtrs; }
int *__cdecl msvcrt___fpecode(VOID) { return &Crt()->FpeCode; }

/* ------------------------------------------------------------ threads */
typedef struct { void (__cdecl *Start)(void *); void *Arg; } THUNK;
static DWORD WINAPI BeginThunk(PVOID p)
{
    THUNK t = *(THUNK *)p;
    msvcrt_free(p);
    t.Start(t.Arg);
    return 0;
}
HANDLE WINAPI kernel32_CreateThread(PVOID sa, SIZE_T Stack, PVOID Start, LPVOID Param, DWORD Flags, LPDWORD Tid);
VOID WINAPI kernel32_ExitThread(DWORD c);
ULONG_PTR __cdecl msvcrt__beginthread(void (__cdecl *start)(void *), unsigned stack, void *arg)
{
    THUNK *t = msvcrt_malloc(sizeof(THUNK));
    if (!t) return (ULONG_PTR)-1;
    t->Start = start;
    t->Arg = arg;
    HANDLE h = kernel32_CreateThread(NULL, stack, (PVOID)BeginThunk, t, 0, NULL);
    if (!h) { msvcrt_free(t); return (ULONG_PTR)-1; }
    return (ULONG_PTR)h;
}
ULONG_PTR __cdecl msvcrt__beginthreadex(PVOID sa, unsigned stack, PVOID start, void *arg, unsigned flags, unsigned *tid)
{
    return (ULONG_PTR)kernel32_CreateThread(sa, stack, start, arg, flags, (LPDWORD)tid);
}
void __cdecl msvcrt__endthread(VOID) { kernel32_ExitThread(0); }
void __cdecl msvcrt__endthreadex(unsigned c) { kernel32_ExitThread(c); }
int __cdecl msvcrt__getpid(VOID) { PW32_PROCESS P = W32CurrentProcess(); return P ? (int)P->Pid : 0; }
VOID WINAPI kernel32_Sleep(DWORD ms);
void __cdecl msvcrt__sleep(unsigned CLONG ms) { kernel32_Sleep(ms); }
int __cdecl msvcrt_system(const char *cmd)
{
    /* there is no command interpreter for Windows programs */
    if (!cmd) return 0;
    Crt()->Errno = CRT_ENOENT;
    return -1;
}
int __cdecl msvcrt__wsystem(const wchar_t *cmd) { if (!cmd) return 0; Crt()->Errno = CRT_ENOENT; return -1; }

/* _spawn / _exec: start the program; P_WAIT waits for it */
BOOL WINAPI kernel32_CreateProcessA(LPCSTR, LPSTR, PVOID, PVOID, BOOL, DWORD, PVOID, LPCSTR, PVOID, PVOID);
DWORD WINAPI kernel32_WaitForSingleObject(HANDLE, DWORD);
BOOL WINAPI kernel32_GetExitCodeProcess(HANDLE, LPDWORD);
BOOL WINAPI kernel32_CloseHandle(HANDLE);
static intptr_t SpawnV(int mode, const char *path, const char *const *argv)
{
    char cl[1024];
    size_t k = 0;
    for (int i = 0; argv && argv[i] && k < sizeof(cl) - 4; i++) {
        BOOLEAN q = strchr(argv[i], ' ') != NULL;
        if (i) cl[k++] = ' ';
        if (q) cl[k++] = '"';
        for (const char *p = argv[i]; *p && k < sizeof(cl) - 3; p++) cl[k++] = *p;
        if (q) cl[k++] = '"';
    }
    cl[k] = 0;
    BYTE si[68] = { 68 }, pi[16];
    if (!kernel32_CreateProcessA(path, cl, NULL, NULL, FALSE, 0, NULL, NULL, si, pi)) { Crt()->Errno = CRT_ENOENT; return -1; }
    HANDLE ph = *(HANDLE *)pi, th = ((HANDLE *)pi)[1];
    kernel32_CloseHandle(th);
    if (mode == 0 /* _P_WAIT */) {
        DWORD code = 0;
        kernel32_WaitForSingleObject(ph, INFINITE);
        kernel32_GetExitCodeProcess(ph, &code);
        kernel32_CloseHandle(ph);
        return (intptr_t)code;
    }
    if (mode == 2 /* _P_OVERLAY */) msvcrt_exit(0);
    return (intptr_t)ph;
}
intptr_t __cdecl msvcrt__spawnv(int m, const char *p, const char *const *a) { return SpawnV(m, p, a); }
intptr_t __cdecl msvcrt__spawnvp(int m, const char *p, const char *const *a) { return SpawnV(m, p, a); }
intptr_t __cdecl msvcrt__spawnve(int m, const char *p, const char *const *a, const char *const *e) { UNREFERENCED_PARAMETER(e); return SpawnV(m, p, a); }
intptr_t __cdecl msvcrt__spawnl(int m, const char *p, const char *a0, ...) { const char *v[64]; va_list ap; va_start(ap, a0); v[0] = a0; for (int i = 1; i < 63 && v[i - 1]; i++) v[i] = va_arg(ap, const char *); v[63] = NULL; va_end(ap); return SpawnV(m, p, v); }
intptr_t __cdecl msvcrt__spawnlp(int m, const char *p, const char *a0, ...) { const char *v[64]; va_list ap; va_start(ap, a0); v[0] = a0; for (int i = 1; i < 63 && v[i - 1]; i++) v[i] = va_arg(ap, const char *); v[63] = NULL; va_end(ap); return SpawnV(m, p, v); }
intptr_t __cdecl msvcrt__execv(const char *p, const char *const *a) { return SpawnV(2, p, a); }
intptr_t __cdecl msvcrt__execvp(const char *p, const char *const *a) { return SpawnV(2, p, a); }
intptr_t __cdecl msvcrt__execl(const char *p, const char *a0, ...) { const char *v[64]; va_list ap; va_start(ap, a0); v[0] = a0; for (int i = 1; i < 63 && v[i - 1]; i++) v[i] = va_arg(ap, const char *); v[63] = NULL; va_end(ap); return SpawnV(2, p, v); }
intptr_t __cdecl msvcrt__cwait(int *st, intptr_t h, int a)
{
    UNREFERENCED_PARAMETER(a);
    DWORD code = 0;
    kernel32_WaitForSingleObject((HANDLE)h, INFINITE);
    kernel32_GetExitCodeProcess((HANDLE)h, &code);
    if (st) *st = (int)code;
    kernel32_CloseHandle((HANDLE)h);
    return h;
}

/* ------------------------------------------------------------ sorting and searching */
typedef int (__cdecl *CMPFN)(const void *, const void *);
static VOID Swap(char *a, char *b, size_t n) { while (n--) { char t = *a; *a++ = *b; *b++ = t; } }
static VOID QSort(char *base, size_t n, size_t w, CMPFN cmp)
{
    while (n > 8) {
        /* median of three, then partition */
        char *lo = base, *mid = base + (n / 2) * w, *hi = base + (n - 1) * w;
        if (cmp(mid, lo) < 0) Swap(mid, lo, w);
        if (cmp(hi, lo) < 0) Swap(hi, lo, w);
        if (cmp(hi, mid) < 0) Swap(hi, mid, w);
        Swap(mid, hi - w, w);
        char *piv = hi - w, *i = lo, *j = piv;
        for (;;) {
            do i += w; while (cmp(i, piv) < 0);
            do j -= w; while (j > lo && cmp(piv, j) < 0);
            if (i >= j) break;
            Swap(i, j, w);
        }
        Swap(i, piv, w);
        size_t left = (i - base) / w, right = n - left - 1;
        /* the smaller side first, the larger by looping */
        if (left < right) { QSort(base, left, w, cmp); base = i + w; n = right; }
        else { QSort(i + w, right, w, cmp); n = left; }
    }
    for (size_t a = 1; a < n; a++)
        for (size_t b = a; b > 0 && cmp(base + (b - 1) * w, base + b * w) > 0; b--) Swap(base + (b - 1) * w, base + b * w, w);
}
void __cdecl msvcrt_qsort(void *base, size_t n, size_t w, CMPFN cmp) { if (base && w && n > 1) QSort(base, n, w, cmp); }
void *__cdecl msvcrt_bsearch(const void *key, const void *base, size_t n, size_t w, CMPFN cmp)
{
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t m = (lo + hi) / 2;
        const char *p = (const char *)base + m * w;
        int r = cmp(key, p);
        if (!r) return (void *)p;
        if (r < 0) hi = m; else lo = m + 1;
    }
    return NULL;
}
void *__cdecl msvcrt__lfind(const void *key, const void *base, unsigned *n, unsigned w, CMPFN cmp)
{
    for (unsigned i = 0; i < *n; i++) if (!cmp(key, (const char *)base + i * w)) return (char *)base + i * w;
    return NULL;
}
void *__cdecl msvcrt__lsearch(const void *key, void *base, unsigned *n, unsigned w, CMPFN cmp)
{
    void *r = msvcrt__lfind(key, base, n, w, cmp);
    if (r) return r;
    memcpy((char *)base + *n * w, key, w);
    return (char *)base + (*n)++ * w;
}

/* ------------------------------------------------------------ numbers */
int __cdecl msvcrt_abs(int v) { return v < 0 ? -v : v; }
CLONG __cdecl msvcrt_labs(CLONG v) { return v < 0 ? -v : v; }
LONGLONG __cdecl msvcrt__abs64(LONGLONG v) { return v < 0 ? -v : v; }
LONGLONG __cdecl msvcrt_llabs(LONGLONG v) { return v < 0 ? -v : v; }
typedef struct { int quot, rem; } DIVT;
typedef struct { CLONG quot, rem; } LDIVT;
ULONGLONG __cdecl msvcrt_div(int a, int b) { DIVT d = { a / b, a % b }; ULONGLONG r; memcpy(&r, &d, 8); return r; }
ULONGLONG __cdecl msvcrt_ldiv(CLONG a, CLONG b) { LDIVT d = { a / b, a % b }; ULONGLONG r; memcpy(&r, &d, 8); return r; }
unsigned __cdecl msvcrt__rotl(unsigned v, int s) { s &= 31; return (v << s) | (v >> ((32 - s) & 31)); }
unsigned __cdecl msvcrt__rotr(unsigned v, int s) { s &= 31; return (v >> s) | (v << ((32 - s) & 31)); }
unsigned CLONG __cdecl msvcrt__lrotl(unsigned CLONG v, int s) { return msvcrt__rotl(v, s); }
unsigned CLONG __cdecl msvcrt__lrotr(unsigned CLONG v, int s) { return msvcrt__rotr(v, s); }
ULONGLONG __cdecl msvcrt__rotl64(ULONGLONG v, int s) { s &= 63; return s ? (v << s) | (v >> (64 - s)) : v; }
ULONGLONG __cdecl msvcrt__rotr64(ULONGLONG v, int s) { s &= 63; return s ? (v >> s) | (v << (64 - s)) : v; }
unsigned short __cdecl msvcrt__byteswap_ushort(unsigned short v) { return (unsigned short)((v >> 8) | (v << 8)); }
unsigned CLONG __cdecl msvcrt__byteswap_ulong(unsigned CLONG v) { return __builtin_bswap32(v); }
ULONGLONG __cdecl msvcrt__byteswap_uint64(ULONGLONG v) { return __builtin_bswap64(v); }

int __cdecl msvcrt_rand(VOID)
{
    CRT *c = Crt();
    c->Rand = c->Rand * 214013 + 2531011;
    return (c->Rand >> 16) & 0x7FFF;
}
void __cdecl msvcrt_srand(unsigned s) { Crt()->Rand = s; }
int __cdecl msvcrt_rand_s(unsigned *v)
{
    if (!v) return CRT_EINVAL;
    ULONGLONG t = KeQueryTickCount() * 2654435761u ^ (ULONG_PTR)v;
    *v = (unsigned)(t ^ (t >> 32) ^ ((unsigned)msvcrt_rand() << 15));
    return 0;
}

/* ------------------------------------------------------------ time: local time is UTC on ApexOS */
typedef CRTTM_ CRTTM;
VOID WINAPI kernel32_GetSystemTimeAsFileTime(PVOID ft);
static LONGLONG UnixNow(VOID)
{
    ULONGLONG ft;
    kernel32_GetSystemTimeAsFileTime(&ft);
    return (LONGLONG)(ft / 10000000ULL) - 11644473600LL;
}
LONGLONG CrtUnixFromFileTime(ULONGLONG ft) { return (LONGLONG)(ft / 10000000ULL) - 11644473600LL; }
CLONG __cdecl msvcrt_time(CLONG *t) { CLONG v = (CLONG)UnixNow(); if (t) *t = v; return v; }
LONGLONG __cdecl msvcrt__time64(LONGLONG *t) { LONGLONG v = UnixNow(); if (t) *t = v; return v; }
CLONG __cdecl msvcrt__time32(CLONG *t) { return msvcrt_time(t); }

static BOOLEAN Leap(LONG y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }
static const int MonthDays[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };

static VOID Breakdown(LONGLONG t, CRTTM *tm)
{
    LONGLONG days = t / 86400, rem = t % 86400;
    if (rem < 0) { rem += 86400; days--; }
    tm->tm_hour = (int)(rem / 3600);
    tm->tm_min = (int)(rem % 3600 / 60);
    tm->tm_sec = (int)(rem % 60);
    tm->tm_wday = (int)((4 + days) % 7);
    if (tm->tm_wday < 0) tm->tm_wday += 7;
    LONG y = 1970;
    while (days < 0) { y--; days += Leap(y) ? 366 : 365; }
    while (days >= (Leap(y) ? 366 : 365)) { days -= Leap(y) ? 366 : 365; y++; }
    tm->tm_year = y - 1900;
    tm->tm_yday = (int)days;
    int m = 0;
    while (m < 11) {
        int md = MonthDays[m] + (m == 1 && Leap(y) ? 1 : 0);
        if (days < md) break;
        days -= md;
        m++;
    }
    tm->tm_mon = m;
    tm->tm_mday = (int)days + 1;
    tm->tm_isdst = 0;
}
CRTTM *__cdecl msvcrt__gmtime64(const LONGLONG *t)
{
    if (!t || *t < 0) return NULL;
    CRTTM *tm = &Crt()->Tm;
    Breakdown(*t, tm);
    return tm;
}
CRTTM *__cdecl msvcrt_gmtime(const CLONG *t) { if (!t) return NULL; LONGLONG v = *t; return msvcrt__gmtime64(&v); }
CRTTM *__cdecl msvcrt__gmtime32(const CLONG *t) { return msvcrt_gmtime(t); }
CRTTM *__cdecl msvcrt_localtime(const CLONG *t) { return msvcrt_gmtime(t); }
CRTTM *__cdecl msvcrt__localtime32(const CLONG *t) { return msvcrt_gmtime(t); }
CRTTM *__cdecl msvcrt__localtime64(const LONGLONG *t) { return msvcrt__gmtime64(t); }
int __cdecl msvcrt__localtime64_s(CRTTM *o, const LONGLONG *t) { CRTTM *r = msvcrt__gmtime64(t); if (!r || !o) return CRT_EINVAL; *o = *r; return 0; }
int __cdecl msvcrt__gmtime64_s(CRTTM *o, const LONGLONG *t) { return msvcrt__localtime64_s(o, t); }
int __cdecl msvcrt__localtime32_s(CRTTM *o, const CLONG *t) { LONGLONG v = t ? *t : 0; return msvcrt__localtime64_s(o, t ? &v : NULL); }
LONGLONG __cdecl msvcrt__mktime64(CRTTM *tm)
{
    if (!tm) return -1;
    /* normalise the fields, then count */
    LONGLONG y = tm->tm_year + 1900, mon = tm->tm_mon;
    y += mon / 12;
    mon %= 12;
    if (mon < 0) { mon += 12; y--; }
    LONGLONG days = 0;
    for (LONG k = 1970; k < y; k++) days += Leap(k) ? 366 : 365;
    for (LONG k = (LONG)y; k < 1970; k++) days -= Leap(k) ? 366 : 365;
    for (int m = 0; m < mon; m++) days += MonthDays[m] + (m == 1 && Leap((LONG)y) ? 1 : 0);
    days += tm->tm_mday - 1;
    LONGLONG t = days * 86400 + (LONGLONG)tm->tm_hour * 3600 + tm->tm_min * 60 + tm->tm_sec;
    if (t < 0) return -1;
    Breakdown(t, tm);
    return t;
}
CLONG __cdecl msvcrt_mktime(CRTTM *tm) { LONGLONG t = msvcrt__mktime64(tm); return t > 0x7FFFFFFF ? -1 : (CLONG)t; }
CLONG __cdecl msvcrt__mktime32(CRTTM *tm) { return msvcrt_mktime(tm); }
LONGLONG __cdecl msvcrt__mkgmtime64(CRTTM *tm) { return msvcrt__mktime64(tm); }
CLONG __cdecl msvcrt__mkgmtime(CRTTM *tm) { return msvcrt_mktime(tm); }
CLONG __cdecl msvcrt_clock(VOID) { return (CLONG)(KeQueryTickCount() - Crt()->StartTick); }
void __cdecl msvcrt__tzset(VOID) { CRT *c = Crt(); c->Timezone = 0; c->Daylight = 0; }

static const char *const Days[7] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
static const char *const Months[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
static const char *const DaysLong[7] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
static const char *const MonthsLong[12] = { "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December" };

char *__cdecl msvcrt_asctime(const CRTTM *tm)
{
    char *b = Crt()->TimeBuf;
    if (!tm) return NULL;
    W32Sprintf(b, 26, "%s %s %02d %02d:%02d:%02d %04d\n", Days[tm->tm_wday % 7], Months[tm->tm_mon % 12], tm->tm_mday, tm->tm_hour, tm->tm_min, tm->tm_sec, tm->tm_year + 1900);
    return b;
}
char *__cdecl msvcrt_ctime(const CLONG *t) { CRTTM *tm = msvcrt_localtime(t); return tm ? msvcrt_asctime(tm) : NULL; }
char *__cdecl msvcrt__ctime64(const LONGLONG *t) { CRTTM *tm = msvcrt__localtime64(t); return tm ? msvcrt_asctime(tm) : NULL; }
char *__cdecl msvcrt__ctime32(const CLONG *t) { return msvcrt_ctime(t); }
wchar_t *__cdecl msvcrt__wctime(const CLONG *t)
{
    char *a = msvcrt_ctime(t);
    if (!a) return NULL;
    W32AtoW(Crt()->WTimeBuf, 26, a, -1);
    return Crt()->WTimeBuf;
}
wchar_t *__cdecl msvcrt__wasctime(const CRTTM *tm)
{
    char *a = msvcrt_asctime(tm);
    if (!a) return NULL;
    W32AtoW(Crt()->WTimeBuf, 26, a, -1);
    return Crt()->WTimeBuf;
}

size_t __cdecl msvcrt_strftime(char *out, size_t max, const char *fmt, const CRTTM *tm)
{
    size_t k = 0;
    char tmp[64];
    if (!out || !fmt || !tm || !max) return 0;
    for (const char *p = fmt; *p; p++) {
        if (*p != '%') { if (k + 1 >= max) return 0; out[k++] = *p; continue; }
        p++;
        if (*p == '#') p++;
        tmp[0] = 0;
        int h12 = tm->tm_hour % 12 ? tm->tm_hour % 12 : 12;
        switch (*p) {
        case 'a': strcpy(tmp, Days[tm->tm_wday % 7]); break;
        case 'A': strcpy(tmp, DaysLong[tm->tm_wday % 7]); break;
        case 'b': case 'h': strcpy(tmp, Months[tm->tm_mon % 12]); break;
        case 'B': strcpy(tmp, MonthsLong[tm->tm_mon % 12]); break;
        case 'c': W32Sprintf(tmp, 64, "%02d/%02d/%02d %02d:%02d:%02d", tm->tm_mon + 1, tm->tm_mday, tm->tm_year % 100, tm->tm_hour, tm->tm_min, tm->tm_sec); break;
        case 'd': W32Sprintf(tmp, 64, "%02d", tm->tm_mday); break;
        case 'e': W32Sprintf(tmp, 64, "%2d", tm->tm_mday); break;
        case 'H': W32Sprintf(tmp, 64, "%02d", tm->tm_hour); break;
        case 'I': W32Sprintf(tmp, 64, "%02d", h12); break;
        case 'j': W32Sprintf(tmp, 64, "%03d", tm->tm_yday + 1); break;
        case 'm': W32Sprintf(tmp, 64, "%02d", tm->tm_mon + 1); break;
        case 'M': W32Sprintf(tmp, 64, "%02d", tm->tm_min); break;
        case 'p': strcpy(tmp, tm->tm_hour < 12 ? "AM" : "PM"); break;
        case 'S': W32Sprintf(tmp, 64, "%02d", tm->tm_sec); break;
        case 'U': W32Sprintf(tmp, 64, "%02d", (tm->tm_yday + 7 - tm->tm_wday) / 7); break;
        case 'W': W32Sprintf(tmp, 64, "%02d", (tm->tm_yday + 7 - (tm->tm_wday + 6) % 7) / 7); break;
        case 'w': W32Sprintf(tmp, 64, "%d", tm->tm_wday); break;
        case 'x': case 'D': W32Sprintf(tmp, 64, "%02d/%02d/%02d", tm->tm_mon + 1, tm->tm_mday, tm->tm_year % 100); break;
        case 'X': case 'T': W32Sprintf(tmp, 64, "%02d:%02d:%02d", tm->tm_hour, tm->tm_min, tm->tm_sec); break;
        case 'y': W32Sprintf(tmp, 64, "%02d", tm->tm_year % 100); break;
        case 'Y': W32Sprintf(tmp, 64, "%d", tm->tm_year + 1900); break;
        case 'z': case 'Z': strcpy(tmp, *p == 'z' ? "+0000" : "UTC"); break;
        case 'F': W32Sprintf(tmp, 64, "%d-%02d-%02d", tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday); break;
        case 'R': W32Sprintf(tmp, 64, "%02d:%02d", tm->tm_hour, tm->tm_min); break;
        case 'n': strcpy(tmp, "\n"); break;
        case 't': strcpy(tmp, "\t"); break;
        case '%': strcpy(tmp, "%"); break;
        default: tmp[0] = '%'; tmp[1] = *p; tmp[2] = 0; if (!*p) p--; break;
        }
        size_t l = strlen(tmp);
        if (k + l >= max) return 0;
        memcpy(out + k, tmp, l);
        k += l;
    }
    out[k] = 0;
    return k;
}
size_t __cdecl msvcrt_wcsftime(wchar_t *out, size_t max, const wchar_t *fmt, const CRTTM *tm)
{
    char f[256], o[512];
    W32WtoA(f, sizeof(f), fmt, -1);
    size_t n = msvcrt_strftime(o, MIN(max, sizeof(o)), f, tm);
    if (!n && max) { out[0] = 0; return 0; }
    W32AtoW(out, (ULONG)max, o, -1);
    return n;
}
size_t __cdecl msvcrt__strftime_l(char *o, size_t m, const char *f, const CRTTM *t, PVOID l) { UNREFERENCED_PARAMETER(l); return msvcrt_strftime(o, m, f, t); }
char *__cdecl msvcrt__strdate(char *b) { CLONG t = msvcrt_time(NULL); CRTTM *tm = msvcrt_gmtime(&t); W32Sprintf(b, 9, "%02d/%02d/%02d", tm->tm_mon + 1, tm->tm_mday, tm->tm_year % 100); return b; }
char *__cdecl msvcrt__strtime(char *b) { CLONG t = msvcrt_time(NULL); CRTTM *tm = msvcrt_gmtime(&t); W32Sprintf(b, 9, "%02d:%02d:%02d", tm->tm_hour, tm->tm_min, tm->tm_sec); return b; }
wchar_t *__cdecl msvcrt__wstrdate(wchar_t *b) { char a[9]; msvcrt__strdate(a); W32AtoW(b, 9, a, -1); return b; }
wchar_t *__cdecl msvcrt__wstrtime(wchar_t *b) { char a[9]; msvcrt__strtime(a); W32AtoW(b, 9, a, -1); return b; }
typedef struct { CLONG time; unsigned short millitm; short timezone, dstflag; } TIMEB;
typedef struct { LONGLONG time; unsigned short millitm; short timezone, dstflag; } TIMEB64;
void __cdecl msvcrt__ftime(TIMEB *t)
{
    ULONGLONG ft;
    kernel32_GetSystemTimeAsFileTime(&ft);
    t->time = (CLONG)CrtUnixFromFileTime(ft);
    t->millitm = (unsigned short)(ft / 10000 % 1000);
    t->timezone = 0;
    t->dstflag = 0;
}
void __cdecl msvcrt__ftime32(TIMEB *t) { msvcrt__ftime(t); }
void __cdecl msvcrt__ftime64(TIMEB64 *t)
{
    ULONGLONG ft;
    kernel32_GetSystemTimeAsFileTime(&ft);
    t->time = CrtUnixFromFileTime(ft);
    t->millitm = (unsigned short)(ft / 10000 % 1000);
    t->timezone = 0;
    t->dstflag = 0;
}
/* the locale: "C", always */
char *__cdecl msvcrt_setlocale(int cat, const char *loc)
{
    UNREFERENCED_PARAMETER(cat);
    static char C[] = "C";
    static char Eng[] = "English_United States.1252";
    if (!loc) return C;
    if (!loc[0]) return Eng;
    return C;
}
wchar_t *__cdecl msvcrt__wsetlocale(int cat, const wchar_t *loc)
{
    UNREFERENCED_PARAMETER(cat); UNREFERENCED_PARAMETER(loc);
    static wchar_t C[] = L"C";
    return C;
}
typedef struct { char *decimal_point, *thousands_sep, *grouping, *int_curr_symbol, *currency_symbol, *mon_decimal_point, *mon_thousands_sep, *mon_grouping, *positive_sign, *negative_sign; char int_frac_digits, frac_digits, p_cs_precedes, p_sep_by_space, n_cs_precedes, n_sep_by_space, p_sign_posn, n_sign_posn; } LCONV;
static char Dot[] = ".", Empty[] = "";
static LCONV Lconv = { Dot, Empty, Empty, Empty, Empty, Empty, Empty, Empty, Empty, Empty, 127, 127, 127, 127, 127, 127, 127, 127 };
LCONV *__cdecl msvcrt_localeconv(VOID) { return &Lconv; }
PVOID __cdecl msvcrt__create_locale(int c, const char *l) { UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(l); return (PVOID)&Lconv; }
void __cdecl msvcrt__free_locale(PVOID l) { UNREFERENCED_PARAMETER(l); }
int __cdecl msvcrt__setmbcp(int cp) { UNREFERENCED_PARAMETER(cp); return 0; }
int __cdecl msvcrt__getmbcp(VOID) { return 0; }
int __cdecl msvcrt___crtLCMapStringA(LCID l, DWORD f, LPCSTR s, int n, LPSTR d, int dn, UINT cp, BOOL e)
{
    int WINAPI kernel32_LCMapStringA(LCID, DWORD, LPCSTR, int, LPSTR, int);
    UNREFERENCED_PARAMETER(cp); UNREFERENCED_PARAMETER(e);
    return kernel32_LCMapStringA(l, f, s, n, d, dn);
}
BOOL __cdecl msvcrt___crtGetStringTypeA(DWORD i, LPCSTR s, int n, LPWORD t, int cp, int lcid, BOOL e)
{
    BOOL WINAPI kernel32_GetStringTypeA(LCID, DWORD, LPCSTR, int, LPWORD);
    UNREFERENCED_PARAMETER(cp); UNREFERENCED_PARAMETER(e);
    return kernel32_GetStringTypeA((LCID)lcid, i, s, n, t);
}
int __cdecl msvcrt___crtCompareStringA(LCID l, DWORD f, LPCSTR a, int an, LPCSTR b, int bn, int cp)
{
    int WINAPI kernel32_CompareStringA(LCID, DWORD, LPCSTR, int, LPCSTR, int);
    UNREFERENCED_PARAMETER(cp);
    return kernel32_CompareStringA(l, f, a, an, b, bn);
}
