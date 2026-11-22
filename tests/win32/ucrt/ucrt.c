/*
 * ucrt.c - a console program built the way Visual C++ 2015-2022 builds them: no msvcrt.dll,
 * everything from the Universal CRT's api-ms-win-crt-* sets and vcruntime140.dll, startup
 * like __scrt_common_main_seh, and an EH4 (__try/__except) frame like /GS code has.
 * Prints PASS/FAIL lines; the last is "UCRT: n of m passed".
 */
typedef unsigned int size_t;
typedef unsigned short wchar_t;
typedef __builtin_va_list va_list;
#define va_start(ap, x) __builtin_va_start(ap, x)
#define va_end(ap) __builtin_va_end(ap)
#define IMP __declspec(dllimport)
typedef struct { void **First, **Last, **End; } onexit_table;
IMP int __cdecl _initialize_onexit_table(onexit_table *);
IMP int __cdecl _register_onexit_function(onexit_table *, void (*)(void));
IMP int __cdecl _execute_onexit_table(onexit_table *);
IMP int __cdecl _crt_atexit(void (*)(void));
IMP int __cdecl _configure_narrow_argv(int);
IMP int __cdecl _initialize_narrow_environment(void);
IMP char **__cdecl _get_initial_narrow_environment(void);
IMP int *__cdecl __p___argc(void);
IMP char ***__cdecl __p___argv(void);
IMP void __cdecl _set_app_type(int);
IMP void __cdecl _initterm(void (**)(void), void (**)(void));
IMP int __cdecl _initterm_e(int (**)(void), int (**)(void));
IMP char *__cdecl _get_narrow_winmain_command_line(void);
IMP void __cdecl exit(int);
IMP void __cdecl _cexit(void);
IMP void *__cdecl __acrt_iob_func(unsigned);
IMP int __cdecl __stdio_common_vfprintf(unsigned long long, void *, const char *, void *, va_list);
IMP int __cdecl __stdio_common_vsprintf(unsigned long long, char *, size_t, const char *, void *, va_list);
IMP int __cdecl __stdio_common_vsprintf_s(unsigned long long, char *, size_t, const char *, void *, va_list);
IMP int __cdecl __stdio_common_vsscanf(unsigned long long, const char *, size_t, const char *, void *, va_list);
IMP int __cdecl __stdio_common_vswprintf(unsigned long long, wchar_t *, size_t, const wchar_t *, void *, va_list);
IMP size_t __cdecl strlen(const char *);
IMP int __cdecl strcmp(const char *, const char *);
IMP void *__cdecl malloc(size_t);
IMP void __cdecl free(void *);
IMP double __cdecl round(double);
IMP float __cdecl roundf(float);
IMP double __cdecl cbrt(double);
IMP double __cdecl fmax(double, double);
IMP short __cdecl _dclass(double);
IMP double __cdecl strtod(const char *, char **);
typedef struct { const char *What; char DoFree; } exdata;
IMP void __cdecl __std_exception_copy(const exdata *, exdata *);
IMP void __cdecl __std_exception_destroy(exdata *);
typedef struct { char *Und; char Dec[16]; } tidata;
IMP const char *__cdecl __std_type_info_name(tidata *, void *);
IMP int __cdecl __std_type_info_compare(const tidata *, const tidata *);
/* kernel32 (Vista and up) */
typedef void *HANDLE;
typedef struct { void *p; } INIT_ONCE, SRWLOCK;
IMP int __stdcall InitOnceBeginInitialize(INIT_ONCE *, unsigned, int *, void **);
IMP int __stdcall InitOnceComplete(INIT_ONCE *, unsigned, void *);
IMP void __stdcall InitializeSRWLock(SRWLOCK *);
IMP int __stdcall TryAcquireSRWLockShared(SRWLOCK *);
IMP void __stdcall ReleaseSRWLockShared(SRWLOCK *);
IMP HANDLE __stdcall CreateMutexExW(void *, const wchar_t *, unsigned, unsigned);
IMP HANDLE __stdcall CreateFileW(const wchar_t *, unsigned, unsigned, void *, unsigned, unsigned, HANDLE);
IMP int __stdcall WriteFile(HANDLE, const void *, unsigned, unsigned *, void *);
IMP int __stdcall CloseHandle(HANDLE);
IMP int __stdcall GetFileInformationByHandleEx(HANDLE, int, void *, unsigned);
IMP unsigned __stdcall GetFinalPathNameByHandleW(HANDLE, wchar_t *, unsigned, unsigned);
IMP void *__stdcall CreateThreadpoolWork(void (__stdcall *)(void *, void *, void *), void *, void *);
IMP void __stdcall SubmitThreadpoolWork(void *);
IMP void __stdcall WaitForThreadpoolWorkCallbacks(void *, int);
IMP void __stdcall CloseThreadpoolWork(void *);
IMP int __stdcall GetCurrentPackageId(unsigned *, void *);
IMP unsigned long long __stdcall GetTickCount64(void);

int eh4_test(void);                     /* eh4.s: 42 if the __except block ran */
int _fltused = 0x9875;
static int passed, total;
IMP void __stdcall OutputDebugStringA(const char *);
static void say(const char *fmt, ...)
{
    va_list ap;
    char line[200];
    va_start(ap, fmt);
    __stdio_common_vsprintf(2, line, sizeof(line), fmt, 0, ap);
    va_end(ap);
    va_start(ap, fmt);
    __stdio_common_vfprintf(0, __acrt_iob_func(1), fmt, 0, ap);
    va_end(ap);
    OutputDebugStringA(line);                   /* the debugger (ApexOS: the kernel log) */
}
static int fmt(char *b, size_t n, unsigned long long o, const char *f, ...)
{
    va_list ap;
    va_start(ap, f);
    int r = __stdio_common_vsprintf(o, b, n, f, 0, ap);
    va_end(ap);
    return r;
}
static int fmt_s(char *b, size_t n, const char *f, ...) { va_list ap; va_start(ap, f); int r = __stdio_common_vsprintf_s(0, b, n, f, 0, ap); va_end(ap); return r; }
static int scan(const char *s, const char *f, ...) { va_list ap; va_start(ap, f); int r = __stdio_common_vsscanf(0, s, (size_t)-1, f, 0, ap); va_end(ap); return r; }
static void check(const char *what, int ok) { total++; passed += ok != 0; say("%s %s\n", ok ? "PASS" : "FAIL", what); }

static int byes;
static void bye(void) { byes++; }
static volatile int ran_init;
static void init1(void) { ran_init = 1; }
#pragma section(".CRT$XCU", read)
__declspec(allocate(".CRT$XCU")) void (*init_ptr)(void) = init1;
static volatile int work_ran;
static void __stdcall work(void *i, void *c, void *w) { (void)i; (void)w; *(volatile int *)c = 7; }

void __cdecl cxx_tests(void (*check)(const char *, int));   /* cxx.cpp */

int mainCRTStartup(void)
{
    _set_app_type(1);
    _configure_narrow_argv(2);
    _initialize_narrow_environment();
    static onexit_table t;
    void (*xc[2])(void) = { init1, 0 };
    _initterm(xc, xc + 1);
    char b[64];
    say("ApexOS UCRT test (built like Visual C++ 2015+)\n");
    check("_initterm ran the initializer", ran_init == 1);
    check("argc and argv", *__p___argc() >= 1 && (*__p___argv())[0] != 0);
    check("environment", _get_initial_narrow_environment() != 0);
    check("WinMain command line", _get_narrow_winmain_command_line() != 0);
    check("onexit table", _initialize_onexit_table(&t) == 0 && _register_onexit_function(&t, bye) == 0 &&
          _register_onexit_function(&t, bye) == 0 && _execute_onexit_table(&t) == 0 && byes == 2);
    check("_crt_atexit", _crt_atexit(bye) == 0);
    int n = fmt(b, sizeof(b), 0, "%d-%s-%.2f", 42, "ab", 3.14159);
    check("vsprintf", n == 10 && !strcmp(b, "42-ab-3.14"));
    n = fmt(b, 5, 2, "%s", "abcdefgh");                 /* C99 snprintf: length, truncated, ended */
    check("C99 snprintf truncation", n == 8 && !strcmp(b, "abcd"));
    n = fmt(b, 5, 0, "%s", "abcdefgh");                 /* legacy _snprintf: -1 */
    check("legacy _snprintf", n == -1);
    check("snprintf(NULL, 0) counts", fmt(0, 0, 2, "%05d", 7) == 5);
    n = fmt_s(b, 4, "%s", "too long");
    check("sprintf_s too long", n == -1 && b[0] == 0);
    int x = 0; char w[16];
    check("sscanf", scan("17 apex", "%d %15s", &x, w) == 2 && x == 17 && !strcmp(w, "apex"));
    check("round", round(2.5) == 3.0);
    check("roundf", roundf(-1.5f) == -2.0f);
    double cr = cbrt(27.0);
    check("cbrt", cr > 2.9999 && cr < 3.0001);
    check("fmax", fmax(1, 2) == 2);
    say("  round(2.5)=%d roundf(-1.5)=%d cbrt(27)*1000=%d\n", (int)round(2.5), (int)roundf(-1.5f), (int)(cr * 1000));
    check("_dclass", _dclass(0.0) == 0 && _dclass(1.0) == -1 && _dclass(1.0 / 0.0) == 1);
    exdata a = { "static", 0 }, c;
    __std_exception_copy(&a, &c);
    check("__std_exception_copy (static)", c.What == a.What && !c.DoFree);
    char *dyn = malloc(8); dyn[0] = 'h'; dyn[1] = 'i'; dyn[2] = 0;
    exdata d = { dyn, 1 }, e;
    __std_exception_copy(&d, &e);
    check("__std_exception_copy (owned)", e.What != d.What && !strcmp(e.What, "hi") && e.DoFree);
    __std_exception_destroy(&e);
    check("__std_exception_destroy", e.What == 0);
    tidata ti = { 0, ".?AVwidget@ui@@" }, ti2 = { 0, ".?AVwidget@ui@@" };
    const char *nm = __std_type_info_name(&ti, 0);
    check("type_info name", nm && !strcmp(nm, "class ui::widget"));
    check("type_info compare", __std_type_info_compare(&ti, &ti2) == 0);
    check("EH4 __try/__except (_except_handler4_common)", eh4_test() == 42);
    INIT_ONCE once = { 0 };
    int pending = 0;
    check("InitOnceBeginInitialize", InitOnceBeginInitialize(&once, 0, &pending, 0) && pending && InitOnceComplete(&once, 0, 0) &&
          InitOnceBeginInitialize(&once, 0, &pending, 0) && !pending);
    SRWLOCK l;
    InitializeSRWLock(&l);
    int got = TryAcquireSRWLockShared(&l);
    if (got) ReleaseSRWLockShared(&l);
    check("TryAcquireSRWLockShared", got);
    HANDLE m = CreateMutexExW(0, 0, 0, 0x1F0001);
    check("CreateMutexExW", m != 0);
    if (m) CloseHandle(m);
    HANDLE f = CreateFileW(L"C:\\UCRTTEST.TXT", 0xC0000000, 0, 0, 2, 0x80, 0);
    unsigned wr = 0;
    if (f != (HANDLE)-1) WriteFile(f, "hello, ucrt", 11, &wr, 0);
    struct { long long alloc, end; unsigned links; char del, dir; } si;
    check("GetFileInformationByHandleEx", f != (HANDLE)-1 && GetFileInformationByHandleEx(f, 1, &si, sizeof(si)) && si.end == 11 && !si.dir);
    wchar_t fp[300];
    unsigned fl = f != (HANDLE)-1 ? GetFinalPathNameByHandleW(f, fp, 300, 0) : 0;
    check("GetFinalPathNameByHandleW", fl > 4 && fp[0] == '\\' && fp[4] == 'C');
    if (f != (HANDLE)-1) CloseHandle(f);
    void *wk = CreateThreadpoolWork(work, (void *)&work_ran, 0);
    if (wk) { SubmitThreadpoolWork(wk); WaitForThreadpoolWorkCallbacks(wk, 0); CloseThreadpoolWork(wk); }
    check("thread pool work", work_ran == 7);
    unsigned len = 0;
    check("GetCurrentPackageId: not packaged", GetCurrentPackageId(&len, 0) == 15700);
    check("GetTickCount64", GetTickCount64() > 0);
    cxx_tests(check);
    say("UCRT: %d of %d passed\n", passed, total);
    _cexit();
    exit(passed == total ? 0 : 1);
    return 0;
}
