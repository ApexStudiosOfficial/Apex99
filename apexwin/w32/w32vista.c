/*
 * w32vista.c - what programs built for Windows Vista to Windows 10 (32-bit) call that older
 * programs didn't:
 *
 *   vcruntime140.dll   the Visual C++ 2015-2022 runtime: std::exception and type_info helpers,
 *                      the current exception, invalid-parameter reports (the C++ exception
 *                      machinery itself is msvcrt's; _except_handler4_common is in msvcrt.asm)
 *   kernel32           slim reader/writer locks (shared tries), condition variables on them,
 *                      one-time initialization in two steps, the -Ex creation functions,
 *                      WaitOnAddress, the thread pool's simple work items, thread names,
 *                      file information by handle, the final path of a handle, app model
 *                      ("not a packaged app"), DLL directories, processor information
 *   user32             per-monitor DPI (ApexOS is 96 DPI everywhere), message filters, power
 *                      and raw input registration (accepted, nothing arrives)
 *   uxtheme, dwmapi    visual styles and the desktop window manager: "not themed" and "no
 *                      composition", so programs draw their classic look
 *
 * vcruntime140, ucrtbase and the api-ms-win-crt-* sets all bind to msvcrt (w32proc.c), so
 * those functions are msvcrt_ here; the UCRT's stdio is in crtio.c and its startup in crtmain.c.
 */
#include "crt.h"
typedef unsigned int UINT32;
typedef struct { ULONG a, b; USHORT c, d; UCHAR e[8]; } GUID_;
#define GUID GUID_
#ifndef ERROR_GEN_FAILURE
#define ERROR_GEN_FAILURE 31
#endif
#ifndef MOVEFILE_REPLACE_EXISTING
#define MOVEFILE_REPLACE_EXISTING 1
#endif
typedef struct { DWORD dwFileAttributes; FILETIME ftCreationTime, ftLastAccessTime, ftLastWriteTime; DWORD dwVolumeSerialNumber,
                 nFileSizeHigh, nFileSizeLow, nNumberOfLinks, nFileIndexHigh, nFileIndexLow; } BHFI_;
#define BY_HANDLE_FILE_INFORMATION BHFI_

/* ================================================================ vcruntime140 */
/* std::exception's data: the message and whether it's the exception's own copy */
typedef struct { const char *What; char DoFree; } STD_EXCEPTION_DATA;
void __cdecl msvcrt___std_exception_copy(const STD_EXCEPTION_DATA *From, STD_EXCEPTION_DATA *To)
{
    if (From->DoFree && From->What) {
        size_t n = strlen(From->What) + 1;
        char *p = msvcrt_malloc(n);
        if (p) { memcpy(p, From->What, n); To->What = p; To->DoFree = 1; return; }
    }
    To->What = From->What;
    To->DoFree = 0;
}
void __cdecl msvcrt___std_exception_destroy(STD_EXCEPTION_DATA *D)
{
    if (D->DoFree) msvcrt_free((void *)D->What);
    D->What = NULL;
    D->DoFree = 0;
}

/* type_info's data: the undecorated name (made on demand), then ".?AVname@@" */
typedef struct { char *Undecorated; char Decorated[1]; } TYPE_INFO_DATA;
const char *__cdecl msvcrt___std_type_info_name(TYPE_INFO_DATA *T, PVOID List)
{
    UNREFERENCED_PARAMETER(List);
    if (T->Undecorated) return T->Undecorated;
    /* ".?AVFoo@Bar@@" -> "class Bar::Foo" (simple names; templates come out decorated) */
    const char *d = T->Decorated;
    const char *kind = d[0] == '.' && d[1] == '?' && d[2] == 'A' ? (d[3] == 'U' ? "struct " : d[3] == 'W' ? "enum " : "class ") : "";
    const char *p = *kind ? d + 4 : d;
    char parts[8][64];
    int np = 0;
    while (*p && *p != '@' && np < 8) {
        int n = 0;
        while (*p && *p != '@' && n < 63) parts[np][n++] = *p++;
        parts[np++][n] = 0;
        if (*p == '@') p++;
    }
    size_t len = strlen(kind) + 1;
    for (int i = 0; i < np; i++) len += strlen(parts[i]) + 2;
    char *out = msvcrt_malloc(len);
    if (!out) return d;
    strcpy(out, kind);
    for (int i = np - 1; i >= 0; i--) { strcat(out, parts[i]); if (i) strcat(out, "::"); }
    if (__sync_val_compare_and_swap(&T->Undecorated, NULL, out) != NULL) msvcrt_free(out);
    return T->Undecorated;
}
int __cdecl msvcrt___std_type_info_compare(const TYPE_INFO_DATA *A, const TYPE_INFO_DATA *B)
{
    return A == B ? 0 : strcmp(A->Decorated + 1, B->Decorated + 1);
}
size_t __cdecl msvcrt___std_type_info_hash(const TYPE_INFO_DATA *T)
{
    ULONG h = 0x811C9DC5;
    for (const char *p = T->Decorated + 1; *p; p++) { h ^= (UCHAR)*p; h *= 0x01000193; }
    return h;
}
void __cdecl msvcrt___std_type_info_destroy_list(PVOID List) { UNREFERENCED_PARAMETER(List); }

/* std::current_exception() looks at these */
static PVOID CurrentException, CurrentContext;
PVOID *__cdecl msvcrt___current_exception(VOID) { return &CurrentException; }
PVOID *__cdecl msvcrt___current_exception_context(VOID) { return &CurrentContext; }
int *__cdecl msvcrt___processing_throw(VOID) { static int n; return &n; }

/* a bad argument to a secure function: Windows' default ends the program, ApexOS tells it so */
void __cdecl msvcrt__invalid_parameter_noinfo(VOID) { Crt()->Errno = 22; /* EINVAL: the function returns its error */ }
void __cdecl msvcrt__invalid_parameter_noinfo_noreturn(VOID)
{
    void __cdecl msvcrt_abort(VOID);
    msvcrt_abort();
}
PVOID __cdecl msvcrt__set_invalid_parameter_handler(PVOID h);
PVOID __cdecl msvcrt__set_thread_local_invalid_parameter_handler(PVOID h) { return msvcrt__set_invalid_parameter_handler(h); }
PVOID __cdecl msvcrt___acrt_get_sigabrt_handler(VOID) { return NULL; }
void __cdecl msvcrt___telemetry_main_invoke_trigger(PVOID h) { UNREFERENCED_PARAMETER(h); }
void __cdecl msvcrt___telemetry_main_return_trigger(PVOID h) { UNREFERENCED_PARAMETER(h); }
int __cdecl msvcrt__query_app_type(VOID) { return Crt()->AppType; }

/* the secure time and error-text functions the UCRT's headers turn ctime_s etc. into */
char *__cdecl msvcrt__ctime64(const LONGLONG *t);
int __cdecl msvcrt__ctime64_s(char *b, size_t n, const LONGLONG *t)
{
    if (!b || n < 26 || !t) return 22;
    const char *s = msvcrt__ctime64(t);
    if (!s) { b[0] = 0; return 22; }
    strncpy(b, s, n - 1);
    b[n - 1] = 0;
    return 0;
}
int __cdecl msvcrt__ctime32_s(char *b, size_t n, const LONG *t) { LONGLONG t64 = *t; return msvcrt__ctime64_s(b, n, &t64); }
int __cdecl msvcrt_ctime_s(char *b, size_t n, const LONGLONG *t) { return msvcrt__ctime64_s(b, n, t); }
int __cdecl msvcrt__localtime64_s(PVOID tm, const LONGLONG *t);
int __cdecl msvcrt_localtime_s(PVOID tm, const LONGLONG *t) { return msvcrt__localtime64_s(tm, t); }
int __cdecl msvcrt_strerror_s(char *b, size_t n, int e);
int __cdecl msvcrt__strerror_s(char *b, size_t n, const char *msg)
{
    if (!b || !n) return 22;
    char tmp[96];
    msvcrt_strerror_s(tmp, sizeof(tmp), Crt()->Errno);
    W32Sprintf(b, (ULONG)n, msg && *msg ? "%s: %s\n" : "%s%s\n", msg && *msg ? msg : "", tmp);
    return 0;
}
int __cdecl msvcrt__wcserror_s(wchar_t *b, size_t n, int e)
{
    char tmp[96];
    if (!b || !n) return 22;
    msvcrt_strerror_s(tmp, sizeof(tmp), e);
    W32AtoW(b, (int)n, tmp, -1);
    return 0;
}
int __cdecl msvcrt_wcserror_s(wchar_t *b, size_t n, int e) { return msvcrt__wcserror_s(b, n, e); }
void __cdecl msvcrt__wsplitpath(const wchar_t *p, wchar_t *d, wchar_t *dir, wchar_t *f, wchar_t *e);
int __cdecl msvcrt__wsplitpath_s(const wchar_t *p, wchar_t *d, size_t dn, wchar_t *dir, size_t dirn, wchar_t *f, size_t fn, wchar_t *e, size_t en)
{
    wchar_t a[3], b[260], c[260], x[260];
    msvcrt__wsplitpath(p, a, b, c, x);
    if ((d && wcslen(a) >= dn) || (dir && wcslen(b) >= dirn) || (f && wcslen(c) >= fn) || (e && wcslen(x) >= en)) return CRT_ERANGE;
    if (d) wcscpy(d, a);
    if (dir) wcscpy(dir, b);
    if (f) wcscpy(f, c);
    if (e) wcscpy(e, x);
    return 0;
}
void __cdecl msvcrt__wmakepath(wchar_t *o, const wchar_t *d, const wchar_t *dir, const wchar_t *f, const wchar_t *e);
int __cdecl msvcrt__wmakepath_s(wchar_t *o, size_t n, const wchar_t *d, const wchar_t *dir, const wchar_t *f, const wchar_t *e)
{
    wchar_t tmp[520];
    msvcrt__wmakepath(tmp, d, dir, f, e);
    if (!o || wcslen(tmp) >= n) return CRT_ERANGE;
    wcscpy(o, tmp);
    return 0;
}

/* ================================================================ kernel32: Vista to Windows 10 */
typedef struct { PVOID Ptr; } SRWLOCK_, INIT_ONCE_, CONDITION_VARIABLE_;
VOID WINAPI kernel32_AcquireSRWLockExclusive(SRWLOCK_ *l);
VOID WINAPI kernel32_ReleaseSRWLockExclusive(SRWLOCK_ *l);
BOOL WINAPI kernel32_TryAcquireSRWLockExclusive(SRWLOCK_ *l);
VOID WINAPI kernel32_Sleep(DWORD ms);
BOOL WINAPI kernel32_TryAcquireSRWLockShared(SRWLOCK_ *l) { return kernel32_TryAcquireSRWLockExclusive(l); }
BOOL WINAPI kernel32_SleepConditionVariableSRW(CONDITION_VARIABLE_ *c, SRWLOCK_ *l, DWORD ms, ULONG Flags)
{
    UNREFERENCED_PARAMETER(Flags);
    LONG seen = (LONG)(ULONG_PTR)c->Ptr;
    kernel32_ReleaseSRWLockExclusive(l);
    ULONGLONG until = ms == INFINITE ? ~0ULL : KeQueryTickCount() + ms;
    BOOL woke = TRUE;
    while ((LONG)(ULONG_PTR)c->Ptr == seen) {
        if (KeQueryTickCount() >= until) { woke = FALSE; break; }
        kernel32_Sleep(1);
    }
    kernel32_AcquireSRWLockExclusive(l);
    if (!woke) W32SetLastError(ERROR_TIMEOUT);
    return woke;
}
/* one-time initialization in two steps: 1 = someone is doing it, 2 = done */
#define INIT_ONCE_CHECK_ONLY 1
#define INIT_ONCE_INIT_FAILED 4
BOOL WINAPI kernel32_InitOnceBeginInitialize(INIT_ONCE_ *o, DWORD Flags, PBOOL Pending, PVOID *Ctx)
{
    if (Ctx) *Ctx = NULL;
    for (;;) {
        PVOID v = Flags & INIT_ONCE_CHECK_ONLY ? o->Ptr : __sync_val_compare_and_swap(&o->Ptr, NULL, (PVOID)1);
        if (v == (PVOID)2) { *Pending = FALSE; return TRUE; }
        if (Flags & INIT_ONCE_CHECK_ONLY) { W32SetLastError(ERROR_GEN_FAILURE); return FALSE; }
        if (v == NULL) { *Pending = TRUE; return TRUE; }
        kernel32_Sleep(1);
    }
}
BOOL WINAPI kernel32_InitOnceComplete(INIT_ONCE_ *o, DWORD Flags, PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    o->Ptr = Flags & INIT_ONCE_INIT_FAILED ? NULL : (PVOID)2;
    return TRUE;
}
VOID WINAPI kernel32_InitOnceInitialize(INIT_ONCE_ *o) { o->Ptr = NULL; }

HANDLE WINAPI kernel32_CreateEventExW(LPSECURITY_ATTRIBUTES sa, LPCWSTR n, DWORD f, DWORD a);
HANDLE WINAPI kernel32_CreateEventExA(LPSECURITY_ATTRIBUTES sa, LPCSTR n, DWORD f, DWORD a)
{
    WCHAR w[64];
    if (n) W32AtoW(w, 64, n, -1);
    return kernel32_CreateEventExW(sa, n ? w : NULL, f, a);
}
HANDLE WINAPI kernel32_CreateMutexW(LPSECURITY_ATTRIBUTES sa, BOOL Owned, LPCWSTR Name);
HANDLE WINAPI kernel32_CreateMutexExW(LPSECURITY_ATTRIBUTES sa, LPCWSTR n, DWORD f, DWORD a) { UNREFERENCED_PARAMETER(a); return kernel32_CreateMutexW(sa, f & 1, n); }
HANDLE WINAPI kernel32_CreateMutexExA(LPSECURITY_ATTRIBUTES sa, LPCSTR n, DWORD f, DWORD a)
{
    WCHAR w[64];
    if (n) W32AtoW(w, 64, n, -1);
    return kernel32_CreateMutexExW(sa, n ? w : NULL, f, a);
}
HANDLE WINAPI kernel32_CreateSemaphoreW(LPSECURITY_ATTRIBUTES sa, LONG Initial, LONG Max, LPCWSTR Name);
HANDLE WINAPI kernel32_CreateSemaphoreExW(LPSECURITY_ATTRIBUTES sa, LONG i, LONG m, LPCWSTR n, DWORD f, DWORD a)
{
    UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(a);
    return kernel32_CreateSemaphoreW(sa, i, m, n);
}

/* WaitOnAddress (Windows 8): wait while the value there is still what the caller saw */
BOOL WINAPI kernel32_WaitOnAddress(volatile VOID *Addr, PVOID Compare, SIZE_T Size, DWORD ms)
{
    ULONGLONG until = ms == INFINITE ? ~0ULL : KeQueryTickCount() + ms;
    for (;;) {
        if (memcmp((const VOID *)Addr, Compare, Size)) return TRUE;
        if (KeQueryTickCount() >= until) { W32SetLastError(ERROR_TIMEOUT); return FALSE; }
        kernel32_Sleep(1);
        W32CheckExit();
    }
}
VOID WINAPI kernel32_WakeByAddressSingle(PVOID Addr) { UNREFERENCED_PARAMETER(Addr); }
VOID WINAPI kernel32_WakeByAddressAll(PVOID Addr) { UNREFERENCED_PARAMETER(Addr); }

/* the thread pool's work items: a thread each time it's submitted */
typedef VOID (CALLBACK *PTP_WORK_CALLBACK_)(PVOID Instance, PVOID Context, PVOID Work);
typedef struct { PTP_WORK_CALLBACK_ Fn; PVOID Ctx; volatile LONG Running; } TP_WORK_;
HANDLE WINAPI kernel32_CreateThread(LPSECURITY_ATTRIBUTES sa, SIZE_T Stack, PVOID Start, LPVOID Param, DWORD Flags, LPDWORD Tid);
BOOL WINAPI kernel32_CloseHandle(HANDLE h);
static DWORD WINAPI WorkThread(PVOID p)
{
    TP_WORK_ *w = p;
    w->Fn(NULL, w->Ctx, w);
    InterlockedDecrement(&w->Running);
    return 0;
}
TP_WORK_ *WINAPI kernel32_CreateThreadpoolWork(PTP_WORK_CALLBACK_ Fn, PVOID Ctx, PVOID Env)
{
    UNREFERENCED_PARAMETER(Env);
    TP_WORK_ *w = msvcrt_malloc(sizeof(TP_WORK_));
    if (!w) return NULL;
    w->Fn = Fn;
    w->Ctx = Ctx;
    w->Running = 0;
    return w;
}
VOID WINAPI kernel32_SubmitThreadpoolWork(TP_WORK_ *w)
{
    InterlockedIncrement(&w->Running);
    HANDLE h = kernel32_CreateThread(NULL, 0, (PVOID)WorkThread, w, 0, NULL);
    if (h) kernel32_CloseHandle(h); else InterlockedDecrement(&w->Running);
}
VOID WINAPI kernel32_WaitForThreadpoolWorkCallbacks(TP_WORK_ *w, BOOL Cancel)
{
    UNREFERENCED_PARAMETER(Cancel);
    while (w->Running > 0) kernel32_Sleep(1);
}
VOID WINAPI kernel32_CloseThreadpoolWork(TP_WORK_ *w) { kernel32_WaitForThreadpoolWorkCallbacks(w, FALSE); msvcrt_free(w); }
typedef VOID (CALLBACK *PTP_SIMPLE_CALLBACK_)(PVOID Instance, PVOID Context);
typedef struct { PTP_SIMPLE_CALLBACK_ Fn; PVOID Ctx; } SIMPLE_CB;
static DWORD WINAPI SimpleThread(PVOID p) { SIMPLE_CB c = *(SIMPLE_CB *)p; msvcrt_free(p); c.Fn(NULL, c.Ctx); return 0; }
BOOL WINAPI kernel32_TrySubmitThreadpoolCallback(PTP_SIMPLE_CALLBACK_ Fn, PVOID Ctx, PVOID Env)
{
    UNREFERENCED_PARAMETER(Env);
    SIMPLE_CB *c = msvcrt_malloc(sizeof(SIMPLE_CB));
    if (!c) return FALSE;
    c->Fn = Fn;
    c->Ctx = Ctx;
    HANDLE h = kernel32_CreateThread(NULL, 0, (PVOID)SimpleThread, c, 0, NULL);
    if (!h) { msvcrt_free(c); return FALSE; }
    kernel32_CloseHandle(h);
    return TRUE;
}

/* thread names (Windows 10): kept, so GetThreadDescription gives them back */
HRESULT WINAPI kernel32_SetThreadDescription(HANDLE h, LPCWSTR d) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(d); return 0; }
HRESULT WINAPI kernel32_GetThreadDescription(HANDLE h, LPWSTR *d)
{
    UNREFERENCED_PARAMETER(h);
    PVOID WINAPI kernel32_LocalAlloc(UINT f, SIZE_T n);
    *d = kernel32_LocalAlloc(0x40, 2);
    return *d ? 0 : (HRESULT)0x8007000E;
}

UINT WINAPI kernel32_SetErrorMode(UINT m);
BOOL WINAPI kernel32_SetThreadErrorMode(DWORD m, LPDWORD Old) { UINT o = kernel32_SetErrorMode(m); if (Old) *Old = o; return TRUE; }
DWORD WINAPI kernel32_GetThreadErrorMode(VOID) { UINT o = kernel32_SetErrorMode(0); kernel32_SetErrorMode(o); return o; }

/* "this isn't a packaged (Store) app": what desktop programs expect to hear */
#define APPMODEL_ERROR_NO_PACKAGE 15700
LONG WINAPI kernel32_GetCurrentPackageId(UINT32 *Len, PBYTE Buf) { UNREFERENCED_PARAMETER(Len); UNREFERENCED_PARAMETER(Buf); return APPMODEL_ERROR_NO_PACKAGE; }
LONG WINAPI kernel32_GetCurrentPackageFullName(UINT32 *Len, PWSTR Buf) { UNREFERENCED_PARAMETER(Len); UNREFERENCED_PARAMETER(Buf); return APPMODEL_ERROR_NO_PACKAGE; }
LONG WINAPI kernel32_GetPackageFamilyName(HANDLE h, UINT32 *Len, PWSTR Buf) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(Len); UNREFERENCED_PARAMETER(Buf); return APPMODEL_ERROR_NO_PACKAGE; }
LONG WINAPI kernel32_AppPolicyGetProcessTerminationMethod(HANDLE t, int *p) { UNREFERENCED_PARAMETER(t); *p = 0; return 0; }   /* ExitProcess */
LONG WINAPI kernel32_AppPolicyGetThreadInitializationType(HANDLE t, int *p) { UNREFERENCED_PARAMETER(t); *p = 0; return 0; } /* none */
LONG WINAPI kernel32_AppPolicyGetShowDeveloperDiagnostic(HANDLE t, int *p) { UNREFERENCED_PARAMETER(t); *p = 0; return 0; }
LONG WINAPI kernel32_AppPolicyGetWindowingModel(HANDLE t, int *p) { UNREFERENCED_PARAMETER(t); *p = 1; return 0; }          /* ClassicDesktop */

BOOL WINAPI kernel32_GetProductInfo(DWORD a, DWORD b, DWORD c, DWORD d, PDWORD Type)
{
    UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(b); UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(d);
    *Type = 0x30;                                   /* PRODUCT_PROFESSIONAL */
    return TRUE;
}
BOOL WINAPI kernel32_SetProcessDEPPolicy(DWORD f) { UNREFERENCED_PARAMETER(f); return TRUE; }
HRESULT WINAPI kernel32_RegisterApplicationRestart(LPCWSTR c, DWORD f) { UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(f); return 0; }
HRESULT WINAPI kernel32_UnregisterApplicationRestart(VOID) { return 0; }
HRESULT WINAPI kernel32_RegisterApplicationRecoveryCallback(PVOID f, PVOID p, DWORD i, DWORD fl) { UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(fl); return 0; }
BOOL WINAPI kernel32_SetSearchPathMode(DWORD f) { UNREFERENCED_PARAMETER(f); return TRUE; }
PVOID WINAPI kernel32_AddDllDirectory(LPCWSTR d) { UNREFERENCED_PARAMETER(d); return (PVOID)1; }
BOOL WINAPI kernel32_RemoveDllDirectory(PVOID c) { UNREFERENCED_PARAMETER(c); return TRUE; }
BOOL WINAPI kernel32_SetDefaultDllDirectories(DWORD f) { UNREFERENCED_PARAMETER(f); return TRUE; }
ULONGLONG WINAPI kernel32_GetEnabledXStateFeatures(VOID) { return 3; }          /* x87 and SSE */
BOOL WINAPI kernel32_CancelIoEx(HANDLE h, PVOID o) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(o); W32SetLastError(1168 /* ERROR_NOT_FOUND */); return FALSE; }
BOOL WINAPI kernel32_CancelSynchronousIo(HANDLE h) { UNREFERENCED_PARAMETER(h); return FALSE; }

/* one processor, one core */
typedef struct { ULONG_PTR Mask; int Relationship; union { struct { BYTE Flags; } Core; struct { DWORD Node; } Numa; BYTE Cache[12]; ULONGLONG Reserved[2]; } u; } SLPI;
BOOL WINAPI kernel32_GetLogicalProcessorInformation(SLPI *Buf, PDWORD Len)
{
    if (!Len) return FALSE;
    if (!Buf || *Len < sizeof(SLPI) * 2) { *Len = sizeof(SLPI) * 2; W32SetLastError(122 /* ERROR_INSUFFICIENT_BUFFER */); return FALSE; }
    memset(Buf, 0, sizeof(SLPI) * 2);
    Buf[0].Mask = 1; Buf[0].Relationship = 0;    /* RelationProcessorCore */
    Buf[1].Mask = 1; Buf[1].Relationship = 3;    /* RelationProcessorPackage */
    *Len = sizeof(SLPI) * 2;
    return TRUE;
}

/* the return addresses on the stack, from the frame pointers */
USHORT WINAPI kernel32_RtlCaptureStackBackTrace(ULONG Skip, ULONG Count, PVOID *Out, PULONG Hash)
{
    ULONG_PTR *fp = __builtin_frame_address(0);
    USHORT n = 0;
    ULONG h = 0;
    for (ULONG i = 0; fp && i < Skip + Count + 1 && i < 64; i++) {
        ULONG_PTR ret = fp[1], *next = (ULONG_PTR *)fp[0];
        if (i > Skip && n < Count) { Out[n++] = (PVOID)ret; h += (ULONG)ret; }
        if (next <= fp || (ULONG_PTR)next - (ULONG_PTR)fp > 0x100000) break;
        fp = next;
    }
    if (Hash) *Hash = h;
    return n;
}
USHORT WINAPI ntdll_RtlCaptureStackBackTrace(ULONG s, ULONG c, PVOID *o, PULONG h) { return kernel32_RtlCaptureStackBackTrace(s, c, o, h); }

/* locales: ApexOS speaks en-US */
BOOL WINAPI kernel32_IsValidLocaleName(LPCWSTR n) { return n && (!_wcsicmp(n, L"en-US") || !_wcsicmp(n, L"en") || !*n); }
BOOL WINAPI kernel32_EnumSystemLocalesEx(BOOL (CALLBACK *Fn)(LPWSTR, DWORD, LPARAM), DWORD f, LPARAM p, PVOID r)
{
    UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(r);
    WCHAR n[] = L"en-US";
    Fn(n, 1, p);
    return TRUE;
}
static BOOL Languages(PULONG Num, PWSTR Buf, PULONG Len)
{
    *Num = 1;
    if (!Buf) { *Len = 7; return TRUE; }
    if (*Len < 7) { *Len = 7; W32SetLastError(122); return FALSE; }
    memcpy(Buf, L"en-US\0", 7 * sizeof(WCHAR));
    *Len = 7;
    return TRUE;
}
BOOL WINAPI kernel32_GetThreadPreferredUILanguages(DWORD f, PULONG n, PWSTR b, PULONG l) { UNREFERENCED_PARAMETER(f); return Languages(n, b, l); }
BOOL WINAPI kernel32_GetUserPreferredUILanguages(DWORD f, PULONG n, PWSTR b, PULONG l) { UNREFERENCED_PARAMETER(f); return Languages(n, b, l); }
BOOL WINAPI kernel32_GetProcessPreferredUILanguages(DWORD f, PULONG n, PWSTR b, PULONG l) { UNREFERENCED_PARAMETER(f); return Languages(n, b, l); }
BOOL WINAPI kernel32_GetSystemPreferredUILanguages(DWORD f, PULONG n, PWSTR b, PULONG l) { UNREFERENCED_PARAMETER(f); return Languages(n, b, l); }
BOOL WINAPI kernel32_SetThreadPreferredUILanguages(DWORD f, PCWSTR l, PULONG n) { UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(l); if (n) *n = 1; return TRUE; }

/* time zones: the one ApexOS has, with a name */
typedef struct { LONG Bias; WCHAR StandardName[32]; SYSTEMTIME StandardDate; LONG StandardBias; WCHAR DaylightName[32];
                 SYSTEMTIME DaylightDate; LONG DaylightBias; } TZI_;
typedef struct { TZI_ Tz; WCHAR KeyName[128]; BOOLEAN DynamicDaylightTimeDisabled; } DTZI_;
DWORD WINAPI kernel32_GetTimeZoneInformation(PVOID tz);
DWORD WINAPI kernel32_GetDynamicTimeZoneInformation(DTZI_ *d)
{
    memset(d, 0, sizeof(*d));
    DWORD r = kernel32_GetTimeZoneInformation(&d->Tz);
    wcscpy(d->KeyName, d->Tz.StandardName[0] ? d->Tz.StandardName : L"UTC");
    return r;
}
BOOL WINAPI kernel32_GetTimeZoneInformationForYear(USHORT Year, DTZI_ *d, TZI_ *Out)
{
    UNREFERENCED_PARAMETER(Year); UNREFERENCED_PARAMETER(d);
    kernel32_GetTimeZoneInformation(Out);
    return TRUE;
}

/* the file name of a module in another process: ApexOS answers for this one */
DWORD WINAPI kernel32_GetModuleFileNameW(HMODULE h, LPWSTR Buf, DWORD Size);
DWORD WINAPI kernel32_K32GetModuleFileNameExW(HANDLE p, HMODULE m, LPWSTR b, DWORD n) { UNREFERENCED_PARAMETER(p); return kernel32_GetModuleFileNameW(m, b, n); }
DWORD WINAPI kernel32_K32GetModuleBaseNameW(HANDLE p, HMODULE m, LPWSTR b, DWORD n)
{
    UNREFERENCED_PARAMETER(p);
    WCHAR full[MAX_PATH];
    DWORD l = kernel32_GetModuleFileNameW(m, full, MAX_PATH);
    if (!l) return 0;
    PCWSTR s = wcsrchr(full, L'\\');
    s = s ? s + 1 : full;
    wcsncpy(b, s, n);
    if (n) b[n - 1] = 0;
    return (DWORD)wcslen(b);
}
BOOL WINAPI kernel32_K32EnumProcessModules(HANDLE p, HMODULE *Mods, DWORD Size, LPDWORD Needed)
{
    UNREFERENCED_PARAMETER(p);
    HMODULE WINAPI kernel32_GetModuleHandleW(LPCWSTR n);
    if (Needed) *Needed = sizeof(HMODULE);
    if (Mods && Size >= sizeof(HMODULE)) Mods[0] = kernel32_GetModuleHandleW(NULL);
    return TRUE;
}
BOOL WINAPI kernel32_QueryFullProcessImageNameW(HANDLE p, DWORD f, LPWSTR b, PDWORD n)
{
    UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(f);
    DWORD l = kernel32_GetModuleFileNameW(NULL, b, *n);
    if (!l) return FALSE;
    *n = l;
    return TRUE;
}
BOOL WINAPI kernel32_QueryFullProcessImageNameA(HANDLE p, DWORD f, LPSTR b, PDWORD n)
{
    WCHAR w[MAX_PATH];
    DWORD l = MAX_PATH;
    if (!kernel32_QueryFullProcessImageNameW(p, f, w, &l)) return FALSE;
    W32WtoA(b, (int)*n, w, -1);
    *n = (DWORD)strlen(b);
    return TRUE;
}

/* a handle's file: its path, and the information classes programs ask for */
static PW32_OBJECT FileOf(HANDLE h) { return W32Ref(h, W32H_FILE); }
DWORD WINAPI kernel32_GetFinalPathNameByHandleW(HANDLE h, LPWSTR Buf, DWORD Size, DWORD Flags)
{
    PW32_OBJECT o = FileOf(h);
    if (!o) return 0;
    WCHAR p[MAX_PATH + 8];
    if (Flags & 0x4 /* VOLUME_NAME_NONE */) wcscpy(p, o->File.Path[1] == L':' ? o->File.Path + 2 : o->File.Path);
    else { wcscpy(p, L"\\\\?\\"); wcscat(p, o->File.Path); }
    W32DerefObject(o);
    DWORD n = (DWORD)wcslen(p);
    if (!Buf || Size <= n) return n + 1;
    wcscpy(Buf, p);
    return n;
}
DWORD WINAPI kernel32_GetFinalPathNameByHandleA(HANDLE h, LPSTR Buf, DWORD Size, DWORD Flags)
{
    WCHAR w[MAX_PATH + 8];
    DWORD n = kernel32_GetFinalPathNameByHandleW(h, w, ARRAYSIZE(w), Flags);
    if (!n || n >= ARRAYSIZE(w)) return n;
    if (!Buf || Size <= n) return n + 1;
    W32WtoA(Buf, (int)Size, w, -1);
    return n;
}
BOOL WINAPI kernel32_GetFileInformationByHandle(HANDLE h, BY_HANDLE_FILE_INFORMATION *i);
BOOL WINAPI kernel32_GetFileSizeEx(HANDLE h, LARGE_INTEGER *Size);
BOOL WINAPI kernel32_GetFileInformationByHandleEx(HANDLE h, int Class, LPVOID Info, DWORD Size)
{
    BY_HANDLE_FILE_INFORMATION bi;
    if (!kernel32_GetFileInformationByHandle(h, &bi)) return FALSE;
    switch (Class) {
    case 0: {                                   /* FileBasicInfo */
        struct { LARGE_INTEGER C, A, W, Ch; DWORD Attr; } *b = Info;
        if (Size < sizeof(*b)) break;
        memcpy(&b->C, &bi.ftCreationTime, 8);
        memcpy(&b->A, &bi.ftLastAccessTime, 8);
        memcpy(&b->W, &bi.ftLastWriteTime, 8);
        memcpy(&b->Ch, &bi.ftLastWriteTime, 8);
        b->Attr = bi.dwFileAttributes;
        return TRUE;
    }
    case 1: {                                   /* FileStandardInfo */
        struct { LARGE_INTEGER Alloc, End; DWORD Links; BOOLEAN Delete, Dir; } *s = Info;
        if (Size < sizeof(*s)) break;
        s->End.LowPart = bi.nFileSizeLow;
        s->End.HighPart = (LONG)bi.nFileSizeHigh;
        s->Alloc.QuadPart = (s->End.QuadPart + 4095) & ~4095LL;
        s->Links = 1;
        s->Delete = FALSE;
        s->Dir = (bi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        return TRUE;
    }
    case 2: {                                   /* FileNameInfo: the path without the drive */
        struct { DWORD Len; WCHAR Name[1]; } *n = Info;
        PW32_OBJECT o = FileOf(h);
        if (!o) return FALSE;
        PCWSTR p = o->File.Path[1] == L':' ? o->File.Path + 2 : o->File.Path;
        DWORD bytes = (DWORD)wcslen(p) * 2;
        BOOL ok = Size >= 4 + bytes;
        if (Size >= 4) n->Len = bytes;
        if (ok) memcpy(n->Name, p, bytes);
        W32DerefObject(o);
        if (!ok) { W32SetLastError(234 /* ERROR_MORE_DATA */); return FALSE; }
        return TRUE;
    }
    case 9: {                                   /* FileAttributeTagInfo */
        struct { DWORD Attr, Tag; } *t = Info;
        if (Size < sizeof(*t)) break;
        t->Attr = bi.dwFileAttributes;
        t->Tag = 0;
        return TRUE;
    }
    case 18: {                                  /* FileIdInfo */
        struct { ULONGLONG Vol; BYTE Id[16]; } *d = Info;
        if (Size < sizeof(*d)) break;
        memset(d, 0, sizeof(*d));
        d->Vol = bi.dwVolumeSerialNumber;
        memcpy(d->Id, &bi.nFileIndexLow, 4);
        memcpy(d->Id + 4, &bi.nFileIndexHigh, 4);
        return TRUE;
    }
    default:
        W32SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    W32SetLastError(24 /* ERROR_BAD_LENGTH */);
    return FALSE;
}
BOOL WINAPI kernel32_SetEndOfFile(HANDLE h);
DWORD WINAPI kernel32_SetFilePointer(HANDLE h, LONG d, PLONG hi, DWORD m);
BOOL WINAPI kernel32_SetFileTime(HANDLE h, const FILETIME *c, const FILETIME *a, const FILETIME *w);
BOOL WINAPI kernel32_MoveFileExW(LPCWSTR From, LPCWSTR To, DWORD Flags);
BOOL WINAPI kernel32_SetFileInformationByHandle(HANDLE h, int Class, LPVOID Info, DWORD Size)
{
    UNREFERENCED_PARAMETER(Size);
    PW32_OBJECT o;
    switch (Class) {
    case 0: {                                   /* FileBasicInfo: the times */
        struct { LARGE_INTEGER C, A, W, Ch; DWORD Attr; } *b = Info;
        return kernel32_SetFileTime(h, b->C.QuadPart ? (FILETIME *)&b->C : NULL, b->A.QuadPart ? (FILETIME *)&b->A : NULL,
                                    b->W.QuadPart ? (FILETIME *)&b->W : NULL);
    }
    case 3: {                                   /* FileRenameInfo */
        struct { BOOLEAN Replace; HANDLE Root; DWORD Len; WCHAR Name[1]; } *r = Info;
        if (!(o = FileOf(h))) return FALSE;
        WCHAR from[MAX_PATH], to[MAX_PATH];
        wcscpy(from, o->File.Path);
        W32DerefObject(o);
        DWORD n = MIN(r->Len / 2, (DWORD)MAX_PATH - 1);
        memcpy(to, r->Name, n * 2);
        to[n] = 0;
        return kernel32_MoveFileExW(from, to, r->Replace ? MOVEFILE_REPLACE_EXISTING : 0);
    }
    case 4: {                                   /* FileDispositionInfo: delete when closed */
        if (!(o = FileOf(h))) return FALSE;
        o->File.DeleteOnClose = *(BOOLEAN *)Info;
        W32DerefObject(o);
        return TRUE;
    }
    case 6: {                                   /* FileEndOfFileInfo */
        LONG hi = ((LARGE_INTEGER *)Info)->HighPart;
        kernel32_SetFilePointer(h, (LONG)((LARGE_INTEGER *)Info)->LowPart, &hi, 0);
        return kernel32_SetEndOfFile(h);
    }
    case 5:                                     /* FileAllocationInfo */
        return TRUE;
    default:
        W32SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
}
/* CreateFile2 (Windows 8): CreateFileW with its extras in a structure */
typedef struct { DWORD Size, Attributes, Flags, Qos; LPSECURITY_ATTRIBUTES Sa; HANDLE Template; } CF2_PARAMS;
HANDLE WINAPI kernel32_CreateFileW(LPCWSTR Name, DWORD Access, DWORD Share, LPSECURITY_ATTRIBUTES sa, DWORD Disp, DWORD Flags, HANDLE Template);
HANDLE WINAPI kernel32_CreateFile2(LPCWSTR Name, DWORD Access, DWORD Share, DWORD Disp, CF2_PARAMS *p)
{
    return kernel32_CreateFileW(Name, Access, Share, p ? p->Sa : NULL, Disp, p ? (p->Attributes | p->Flags) : FILE_ATTRIBUTE_NORMAL,
                                p ? p->Template : NULL);
}

/* ================================================================ user32: DPI and Windows 7-10 registrations */
UINT WINAPI user32_GetSystemMetrics(int i);
int WINAPI user32_GetSystemMetricsForDpi(int i, UINT dpi) { UNREFERENCED_PARAMETER(dpi); return user32_GetSystemMetrics(i); }
BOOL WINAPI user32_AdjustWindowRectEx(LPRECT r, DWORD s, BOOL m, DWORD x);
BOOL WINAPI user32_AdjustWindowRectExForDpi(LPRECT r, DWORD s, BOOL m, DWORD x, UINT dpi) { UNREFERENCED_PARAMETER(dpi); return user32_AdjustWindowRectEx(r, s, m, x); }
BOOL WINAPI user32_SystemParametersInfoW(UINT a, UINT u, PVOID p, UINT w);
BOOL WINAPI user32_SystemParametersInfoForDpi(UINT a, UINT u, PVOID p, UINT w, UINT dpi) { UNREFERENCED_PARAMETER(dpi); return user32_SystemParametersInfoW(a, u, p, w); }
BOOL WINAPI user32_EnableNonClientDpiScaling(HWND h) { UNREFERENCED_PARAMETER(h); return TRUE; }
PVOID WINAPI user32_GetThreadDpiAwarenessContext(VOID) { return (PVOID)(LONG_PTR)-1; }          /* DPI_AWARENESS_CONTEXT_UNAWARE */
PVOID WINAPI user32_SetThreadDpiAwarenessContext(PVOID c) { UNREFERENCED_PARAMETER(c); return (PVOID)(LONG_PTR)-1; }
PVOID WINAPI user32_GetWindowDpiAwarenessContext(HWND h) { UNREFERENCED_PARAMETER(h); return (PVOID)(LONG_PTR)-1; }
int WINAPI user32_GetAwarenessFromDpiAwarenessContext(PVOID c) { UNREFERENCED_PARAMETER(c); return 0; }
BOOL WINAPI user32_AreDpiAwarenessContextsEqual(PVOID a, PVOID b) { return a == b; }
BOOL WINAPI user32_IsValidDpiAwarenessContext(PVOID c) { UNREFERENCED_PARAMETER(c); return TRUE; }
UINT WINAPI user32_GetDpiForWindow(HWND h);
UINT WINAPI user32_GetDpiFromDpiAwarenessContext(PVOID c) { UNREFERENCED_PARAMETER(c); return 96; }
BOOL WINAPI user32_ChangeWindowMessageFilter(UINT m, DWORD f) { UNREFERENCED_PARAMETER(m); UNREFERENCED_PARAMETER(f); return TRUE; }
BOOL WINAPI user32_ChangeWindowMessageFilterEx(HWND h, UINT m, DWORD a, PVOID p) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(m); UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(p); return TRUE; }
BOOL WINAPI user32_RegisterTouchWindow(HWND h, ULONG f) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(f); return TRUE; }
BOOL WINAPI user32_UnregisterTouchWindow(HWND h) { UNREFERENCED_PARAMETER(h); return TRUE; }
BOOL WINAPI user32_GetWindowDisplayAffinity(HWND h, PDWORD a) { UNREFERENCED_PARAMETER(h); *a = 0; return TRUE; }
BOOL WINAPI user32_SetWindowDisplayAffinity(HWND h, DWORD a) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(a); return TRUE; }
PVOID WINAPI user32_RegisterPowerSettingNotification(HANDLE h, const GUID *g, DWORD f) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(g); UNREFERENCED_PARAMETER(f); return (PVOID)1; }
BOOL WINAPI user32_UnregisterPowerSettingNotification(PVOID h) { UNREFERENCED_PARAMETER(h); return TRUE; }
PVOID WINAPI user32_RegisterSuspendResumeNotification(HANDLE h, DWORD f) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(f); return (PVOID)1; }
BOOL WINAPI user32_UnregisterSuspendResumeNotification(PVOID h) { UNREFERENCED_PARAMETER(h); return TRUE; }
BOOL WINAPI user32_ShutdownBlockReasonCreate(HWND h, LPCWSTR r) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(r); return TRUE; }
BOOL WINAPI user32_ShutdownBlockReasonDestroy(HWND h) { UNREFERENCED_PARAMETER(h); return TRUE; }
BOOL WINAPI user32_GetPointerType(UINT32 id, PDWORD t) { UNREFERENCED_PARAMETER(id); *t = 4; return TRUE; }                 /* PT_MOUSE */
BOOL WINAPI user32_EnableMouseInPointer(BOOL e) { UNREFERENCED_PARAMETER(e); return TRUE; }
BOOL WINAPI user32_IsMouseInPointerEnabled(VOID) { return FALSE; }
BOOL WINAPI user32_RegisterRawInputDevices(PVOID d, UINT n, UINT s) { UNREFERENCED_PARAMETER(d); UNREFERENCED_PARAMETER(n); UNREFERENCED_PARAMETER(s); return TRUE; }
UINT WINAPI user32_GetRawInputData(HANDLE h, UINT c, PVOID d, PUINT s, UINT hs) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(d); UNREFERENCED_PARAMETER(hs); if (s) *s = 0; return (UINT)-1; }
UINT WINAPI user32_GetRawInputDeviceList(PVOID l, PUINT n, UINT s) { UNREFERENCED_PARAMETER(l); UNREFERENCED_PARAMETER(s); if (n) *n = 0; return 0; }
UINT WINAPI user32_GetRegisteredRawInputDevices(PVOID l, PUINT n, UINT s) { UNREFERENCED_PARAMETER(l); UNREFERENCED_PARAMETER(s); if (n) *n = 0; return 0; }
BOOL WINAPI user32_GetGestureInfo(HANDLE h, PVOID i) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(i); return FALSE; }
BOOL WINAPI user32_SetGestureConfig(HWND h, DWORD r, UINT n, PVOID c, UINT s) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(r); UNREFERENCED_PARAMETER(n); UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(s); return TRUE; }
BOOL WINAPI user32_CloseGestureInfoHandle(HANDLE h) { UNREFERENCED_PARAMETER(h); return TRUE; }
BOOL WINAPI user32_IsWindowArranged(HWND h) { UNREFERENCED_PARAMETER(h); return FALSE; }
LONG WINAPI user32_GetDisplayConfigBufferSizes(UINT32 f, UINT32 *p, UINT32 *m) { UNREFERENCED_PARAMETER(f); *p = 0; *m = 0; return 0; }
LONG WINAPI user32_QueryDisplayConfig(UINT32 f, UINT32 *p, PVOID pa, UINT32 *m, PVOID ma, PVOID t) { UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(pa); UNREFERENCED_PARAMETER(ma); UNREFERENCED_PARAMETER(t); *p = 0; *m = 0; return 0; }
BOOL WINAPI user32_CalculatePopupWindowPosition(const POINT *a, const SIZE *s, UINT f, RECT *ex, RECT *out)
{
    UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(ex);
    out->left = a->x; out->top = a->y; out->right = a->x + s->cx; out->bottom = a->y + s->cy;
    return TRUE;
}

/* ================================================================ uxtheme and dwmapi: classic look, no composition */
#define E_NOTIMPL_ ((HRESULT)0x80004001)
BOOL WINAPI uxtheme_IsThemeActive(VOID) { return FALSE; }
BOOL WINAPI uxtheme_IsAppThemed(VOID) { return FALSE; }
BOOL WINAPI uxtheme_IsCompositionActive(VOID) { return FALSE; }
HANDLE WINAPI uxtheme_OpenThemeData(HWND h, LPCWSTR c) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(c); return NULL; }
HANDLE WINAPI uxtheme_OpenThemeDataEx(HWND h, LPCWSTR c, DWORD f) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(f); return NULL; }
HANDLE WINAPI uxtheme_OpenThemeDataForDpi(HWND h, LPCWSTR c, UINT d) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(d); return NULL; }
HRESULT WINAPI uxtheme_CloseThemeData(HANDLE t) { UNREFERENCED_PARAMETER(t); return 0; }
HRESULT WINAPI uxtheme_SetWindowTheme(HWND h, LPCWSTR a, LPCWSTR b) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(b); return 0; }
HRESULT WINAPI uxtheme_EnableThemeDialogTexture(HWND h, DWORD f) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(f); return 0; }
HRESULT WINAPI uxtheme_BufferedPaintInit(VOID) { return 0; }
HRESULT WINAPI uxtheme_BufferedPaintUnInit(VOID) { return 0; }
HRESULT WINAPI uxtheme_DrawThemeBackground(HANDLE t, HDC d, int p, int s, const RECT *r, const RECT *c) { UNREFERENCED_PARAMETER(t); UNREFERENCED_PARAMETER(d); UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(s); UNREFERENCED_PARAMETER(r); UNREFERENCED_PARAMETER(c); return E_NOTIMPL_; }
HRESULT WINAPI uxtheme_DrawThemeText(HANDLE t, HDC d, int p, int s, LPCWSTR x, int n, DWORD f, DWORD f2, const RECT *r) { UNREFERENCED_PARAMETER(t); UNREFERENCED_PARAMETER(d); UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(s); UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(n); UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(f2); UNREFERENCED_PARAMETER(r); return E_NOTIMPL_; }
HRESULT WINAPI uxtheme_GetThemeColor(HANDLE t, int p, int s, int pr, COLORREF *c) { UNREFERENCED_PARAMETER(t); UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(s); UNREFERENCED_PARAMETER(pr); UNREFERENCED_PARAMETER(c); return E_NOTIMPL_; }
HRESULT WINAPI uxtheme_GetThemePartSize(HANDLE t, HDC d, int p, int s, const RECT *r, int e, SIZE *z) { UNREFERENCED_PARAMETER(t); UNREFERENCED_PARAMETER(d); UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(s); UNREFERENCED_PARAMETER(r); UNREFERENCED_PARAMETER(e); UNREFERENCED_PARAMETER(z); return E_NOTIMPL_; }
BOOL WINAPI uxtheme_IsThemePartDefined(HANDLE t, int p, int s) { UNREFERENCED_PARAMETER(t); UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(s); return FALSE; }
BOOL WINAPI uxtheme_IsThemeBackgroundPartiallyTransparent(HANDLE t, int p, int s) { UNREFERENCED_PARAMETER(t); UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(s); return FALSE; }
HRESULT WINAPI uxtheme_DrawThemeParentBackground(HWND h, HDC d, const RECT *r) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(d); UNREFERENCED_PARAMETER(r); return E_NOTIMPL_; }
HRESULT WINAPI uxtheme_GetThemeBackgroundContentRect(HANDLE t, HDC d, int p, int s, const RECT *b, RECT *c) { UNREFERENCED_PARAMETER(t); UNREFERENCED_PARAMETER(d); UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(s); *c = *b; return 0; }
DWORD WINAPI uxtheme_GetThemeAppProperties(VOID) { return 0; }
VOID WINAPI uxtheme_SetThemeAppProperties(DWORD f) { UNREFERENCED_PARAMETER(f); }

HRESULT WINAPI dwmapi_DwmIsCompositionEnabled(BOOL *e) { *e = FALSE; return 0; }
HRESULT WINAPI dwmapi_DwmEnableComposition(UINT u) { UNREFERENCED_PARAMETER(u); return 0; }
HRESULT WINAPI dwmapi_DwmExtendFrameIntoClientArea(HWND h, const VOID *m) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(m); return (HRESULT)0x80263001; }   /* DWM_E_COMPOSITIONDISABLED */
HRESULT WINAPI dwmapi_DwmEnableBlurBehindWindow(HWND h, const VOID *b) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(b); return (HRESULT)0x80263001; }
HRESULT WINAPI dwmapi_DwmGetWindowAttribute(HWND h, DWORD a, PVOID v, DWORD n) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(a); if (v && n) memset(v, 0, n); return E_NOTIMPL_; }
HRESULT WINAPI dwmapi_DwmSetWindowAttribute(HWND h, DWORD a, LPCVOID v, DWORD n) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(v); UNREFERENCED_PARAMETER(n); return 0; }
HRESULT WINAPI dwmapi_DwmFlush(VOID) { return 0; }
HRESULT WINAPI dwmapi_DwmGetColorizationColor(PDWORD c, PBOOL o) { *c = 0xFF1E64B4; *o = TRUE; return 0; }
BOOL WINAPI dwmapi_DwmDefWindowProc(HWND h, UINT m, WPARAM w, LPARAM l, LRESULT *r) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(m); UNREFERENCED_PARAMETER(w); UNREFERENCED_PARAMETER(l); UNREFERENCED_PARAMETER(r); return FALSE; }
HRESULT WINAPI dwmapi_DwmGetCompositionTimingInfo(HWND h, PVOID t) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(t); return (HRESULT)0x80263001; }

/* ================================================================ shcore (Windows 8.1): DPI per monitor */
HRESULT WINAPI shcore_SetProcessDpiAwareness(int v) { UNREFERENCED_PARAMETER(v); return 0; }
HRESULT WINAPI shcore_GetProcessDpiAwareness(HANDLE p, int *v) { UNREFERENCED_PARAMETER(p); *v = 0; return 0; }
HRESULT WINAPI shcore_GetDpiForMonitor(HANDLE m, int t, UINT *x, UINT *y) { UNREFERENCED_PARAMETER(m); UNREFERENCED_PARAMETER(t); *x = *y = 96; return 0; }
HRESULT WINAPI shcore_GetScaleFactorForMonitor(HANDLE m, int *s) { UNREFERENCED_PARAMETER(m); *s = 100; return 0; }

/* noexcept functions that throw end up here (vcruntime140) */
void __cdecl msvcrt_terminate(VOID);
void __cdecl msvcrt___std_terminate(VOID) { msvcrt_terminate(); }
