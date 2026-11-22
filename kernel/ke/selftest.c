/*
 * selftest.c - ApexOS's own tests (Milestone 27)
 *
 * SELFTEST in the Command Prompt (or tools/runtests.py, which boots each disc in QEMU and types
 * it) runs these in the kernel and reports each one as a line:
 *
 *   SELFTEST: PASS rtl.format
 *   SELFTEST: FAIL pool.pattern (block 17 changed)
 *   SELFTEST: done, 11 passed, 0 failed, 1 skipped
 *
 * to the debug log (COM1) and to the caller. They check the pieces the rest is built on: text
 * formatting, the pool, waits and timers, threads, the scheduler's fairness, the other
 * processors' work sharing, and the file system on C: when there is one.
 */
#include "../inc/apex.h"

typedef VOID (*SELFTEST_OUT)(PCSTR Line);
static SELFTEST_OUT Report;
static ULONG Passed, Failed, Skipped;

static VOID Line(PCSTR Fmt, ...)
{
    CHAR b[200];
    va_list ap;
    va_start(ap, Fmt);
    _vsnprintf(b, sizeof(b), Fmt, ap);
    va_end(ap);
    b[sizeof(b) - 1] = 0;
    DbgPrint("%s", b);
    if (Report) Report(b);
}

static VOID Result(PCSTR Name, BOOLEAN Ok, PCSTR Why)
{
    if (Ok) Passed++; else Failed++;
    Line("SELFTEST: %s %s%s%s%s\n", Ok ? "PASS" : "FAIL", Name, Why && Why[0] ? " (" : "", Why ? Why : "", Why && Why[0] ? ")" : "");
}

static VOID Skip(PCSTR Name, PCSTR Why)
{
    Skipped++;
    Line("SELFTEST: SKIP %s (%s)\n", Name, Why);
}

/* ------------------------------------------------------------ rtl */
static VOID TestFormat(VOID)
{
    CHAR b[96];
    _snprintf(b, sizeof(b), "%u|%d|%x|%08X|%s|%c|%llu", 42u, -7, 0xBEEFu, 0x1234u, "ok", 'z', 12345678901ull);
    Result("rtl.format", !strcmp(b, "42|-7|beef|00001234|ok|z|12345678901"), b);
    BOOLEAN ok = strlen("ApexOS") == 6 && !_stricmp("Apex", "APEX") && memcmp("abc", "abd", 3) < 0 && _strnicmp("Hello", "help", 3) == 0;
    Result("rtl.strings", ok, NULL);
    WCHAR w[32];
    _snwprintf(w, 32, L"C:\\%s\\%u", L"Users", 7u);
    Result("rtl.wide", !wcscmp(w, L"C:\\Users\\7"), NULL);
}

/* ------------------------------------------------------------ pool */
static VOID TestPool(VOID)
{
    enum { N = 200 };
    static PUCHAR blocks[N];
    static ULONG sizes[N];
    ULONG seed = 12345, bad = ~0u;
    for (ULONG i = 0; i < N; i++) {
        seed = seed * 1103515245 + 12345;
        sizes[i] = 16 + (seed >> 8) % (i % 10 == 9 ? 20000 : 600);
        blocks[i] = ExAllocatePoolWithTag(NonPagedPool, sizes[i], 'tslS');
        if (!blocks[i]) { bad = i; break; }
        memset(blocks[i], (UCHAR)i, sizes[i]);
    }
    if (bad != ~0u) { Result("pool.allocate", FALSE, "out of pool"); for (ULONG i = 0; i < bad; i++) ExFreePool(blocks[i]); return; }
    for (ULONG i = 0; i < N && bad == ~0u; i += 2) { ExFreePool(blocks[i]); blocks[i] = NULL; }   /* holes, then refill */
    for (ULONG i = 0; i < N; i += 2) { blocks[i] = ExAllocatePoolWithTag(NonPagedPool, sizes[i], 'tslS'); if (blocks[i]) memset(blocks[i], (UCHAR)i, sizes[i]); }
    for (ULONG i = 0; i < N && bad == ~0u; i++) {
        if (!blocks[i]) { bad = i; break; }
        for (ULONG k = 0; k < sizes[i]; k++) if (blocks[i][k] != (UCHAR)i) { bad = i; break; }
    }
    CHAR why[48] = "";
    if (bad != ~0u) _snprintf(why, sizeof(why), "block %u changed", bad);
    Result("pool.pattern", bad == ~0u, why);
    for (ULONG i = 0; i < N; i++) if (blocks[i]) ExFreePool(blocks[i]);
}

/* ------------------------------------------------------------ time and waits */
static VOID TestSleep(VOID)
{
    ULONGLONG t0 = KeQueryTickCount();
    KeSleepMs(100);
    ULONG spent = (ULONG)(KeQueryTickCount() - t0);
    CHAR why[32];
    _snprintf(why, sizeof(why), "%u ms", spent);
    Result("ke.sleep", spent >= 90 && spent < 400, why);

    KEVENT e;
    KeInitializeEvent(&e, NotificationEvent, FALSE);
    LARGE_INTEGER t = { .QuadPart = KE_MS_TO_RELATIVE(60) };
    t0 = KeQueryTickCount();
    NTSTATUS st = KeWaitForSingleObject(&e, Executive, KernelMode, FALSE, &t);
    spent = (ULONG)(KeQueryTickCount() - t0);
    _snprintf(why, sizeof(why), "%08x after %u ms", st, spent);
    Result("ke.wait-timeout", st == STATUS_TIMEOUT && spent >= 50 && spent < 400, why);
}

/* ------------------------------------------------------------ threads */
static volatile LONG Counter;
static KEVENT ThreadsDone;
static volatile LONG ThreadsLeft;

static VOID CountThread(PVOID Ctx)
{
    ULONG n = (ULONG)(ULONG_PTR)Ctx;
    for (ULONG i = 0; i < n; i++) {
        __atomic_fetch_add(&Counter, 1, __ATOMIC_SEQ_CST);
        if (i % 1000 == 0) KeYieldExecution();
    }
    if (__atomic_sub_fetch(&ThreadsLeft, 1, __ATOMIC_SEQ_CST) == 0) KeSetEvent(&ThreadsDone, 0, FALSE);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID TestThreads(VOID)
{
    Counter = 0;
    ThreadsLeft = 4;
    KeInitializeEvent(&ThreadsDone, NotificationEvent, FALSE);
    for (int i = 0; i < 4; i++) PsCreateSystemThread(NULL, CountThread, (PVOID)(ULONG_PTR)25000, 8, "SelfTest");
    LARGE_INTEGER t = { .QuadPart = KE_MS_TO_RELATIVE(10000) };
    NTSTATUS st = KeWaitForSingleObject(&ThreadsDone, Executive, KernelMode, FALSE, &t);
    CHAR why[48];
    _snprintf(why, sizeof(why), "%u of 100000", (ULONG)Counter);
    Result("ke.threads", st == STATUS_SUCCESS && Counter == 100000, why);
}

/* the scheduler's fairness: a low-priority thread gets a turn while a higher one never waits */
static volatile ULONGLONG LowRanAt, SpinUntil;
static KEVENT LowDone, SpinDone;

static VOID LowThread(PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    LowRanAt = KeQueryTickCount();
    KeSetEvent(&LowDone, 0, FALSE);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID SpinThread(PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    while (KeQueryTickCount() < SpinUntil) __builtin_ia32_pause();
    KeSetEvent(&SpinDone, 0, FALSE);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID TestStarvation(VOID)
{
    KeInitializeEvent(&LowDone, NotificationEvent, FALSE);
    KeInitializeEvent(&SpinDone, NotificationEvent, FALSE);
    LowRanAt = 0;
    ULONG before = KeStarvationBoosts;
    ULONGLONG t0 = KeQueryTickCount();
    SpinUntil = t0 + 6000;
    PsCreateSystemThread(NULL, SpinThread, NULL, 9, "SelfTestSpin");      /* busy at 9 for 6 s */
    PsCreateSystemThread(NULL, LowThread, NULL, 2, "SelfTestLow");        /* ready at 2 */
    LARGE_INTEGER t = { .QuadPart = KE_MS_TO_RELATIVE(9000) };
    KeWaitForSingleObject(&SpinDone, Executive, KernelMode, FALSE, &t);
    KeWaitForSingleObject(&LowDone, Executive, KernelMode, FALSE, &t);
    ULONG waited = LowRanAt ? (ULONG)(LowRanAt - t0) : 0xFFFFFFFF;
    CHAR why[64];
    _snprintf(why, sizeof(why), "ran after %u ms, %u boost(s)", waited, KeStarvationBoosts - before);
    Result("ke.fairness", LowRanAt && waited < 5500, why);
}

/* ------------------------------------------------------------ the other processors */
static ULONG ParSeen[256];
static volatile LONG ParSum;
static volatile ULONG ParSink;
static VOID ParPiece(PVOID Ctx, ULONG Index)
{
    UNREFERENCED_PARAMETER(Ctx);
    ULONG x = Index;
    for (int k = 0; k < 400000; k++) x = x * 1664525 + 1013904223;    /* some work, so helpers take pieces */
    ParSink = x;                                                       /* keeps the work from being optimised away */
    __atomic_fetch_add(&ParSeen[Index], 1, __ATOMIC_SEQ_CST);
    __atomic_fetch_add(&ParSum, (LONG)Index, __ATOMIC_SEQ_CST);
}

static VOID TestParallel(VOID)
{
    memset(ParSeen, 0, sizeof(ParSeen));
    ParSum = 0;
    ULONG before = KeHelperPieces;
    KeParallelFor(256, ParPiece, NULL);
    BOOLEAN once = TRUE;
    for (ULONG i = 0; i < 256; i++) if (ParSeen[i] != 1) once = FALSE;
    CHAR why[80];
    _snprintf(why, sizeof(why), "%u processor(s), helpers did %u of 256", KeProcessorInfo.ProcessorsOnline, KeHelperPieces - before);
    Result("mp.parallel-for", once && ParSum == 256 * 255 / 2 && (KeProcessorInfo.ProcessorsOnline < 2 || KeHelperPieces != before), why);
    Result("mp.processors", KeProcessorInfo.ProcessorsOnline >= 1 && KeProcessorInfo.ProcessorsOnline <= MAX(KeProcessorInfo.ProcessorCount, 1u), NULL);
}

/* ------------------------------------------------------------ files */
static VOID TestFiles(VOID)
{
    HANDLE h;
    if (!NT_SUCCESS(ZwOpenFile(&h, L"C:\\", FILE_DIRECTORY_FILE))) { Skip("fs.roundtrip", "no drive C:"); return; }
    ZwClose(h);
    if (NT_SUCCESS(ZwCreateFile(&h, L"C:\\ApexOS\\Temp", FILE_OPEN_IF, FILE_DIRECTORY_FILE, 0, NULL))) ZwClose(h);
    UCHAR *data = ExAllocatePoolWithTag(NonPagedPool, 70000, 'tslS');
    if (!data) { Skip("fs.roundtrip", "no memory"); return; }
    for (ULONG i = 0; i < 70000; i++) data[i] = (UCHAR)(i * 7 + (i >> 8));
    NTSTATUS st = IoWriteWholeFile(L"C:\\ApexOS\\Temp\\SELFTEST.BIN", data, 70000);
    PVOID back = NULL;
    ULONG n = 0;
    if (NT_SUCCESS(st)) st = IoReadWholeFile(L"C:\\ApexOS\\Temp\\SELFTEST.BIN", &back, &n);
    BOOLEAN same = NT_SUCCESS(st) && n == 70000 && !memcmp(back, data, n);
    ExFreePool(data);
    if (back) ExFreePool(back);
    NTSTATUS del = ZwDeleteFile(L"C:\\ApexOS\\Temp\\SELFTEST.BIN");
    CHAR why[48];
    _snprintf(why, sizeof(why), "%08x, %u bytes back, delete %08x", st, n, del);
    Result("fs.roundtrip", same && NT_SUCCESS(del), why);
}

/* ------------------------------------------------------------ all of them */
/* Wi-Fi's crypto against IEEE 802.11i's test vectors (H.4: the PSK; RFC 3394: AES key wrap) */
static VOID TestWifiCrypto(VOID)
{
    static const UCHAR psk[32] = { 0xf4,0x2c,0x6f,0xc5,0x2d,0xf0,0xeb,0xef,0x9e,0xbb,0x4b,0x90,0xb3,0x8a,0x5f,0x90,
                                   0x2e,0x83,0xfe,0x1b,0x13,0x5a,0x70,0xe2,0x3a,0xed,0x76,0x2e,0x97,0x10,0xa1,0x2e };
    UCHAR pmk[32];
    WlanPassphraseToPmk("password", "IEEE", pmk);
    Result("wlan.psk", !memcmp(pmk, psk, 32), "PBKDF2(\"password\", \"IEEE\")");
    static const UCHAR kek[16] = { 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15 };
    static const UCHAR key[16] = { 0x00,0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,0x99,0xAA,0xBB,0xCC,0xDD,0xEE,0xFF };
    static const UCHAR wrapped[24] = { 0x1F,0xA6,0x8B,0x0A,0x81,0x12,0xB4,0x47,0xAE,0xF3,0x4B,0xD8,0xFB,0x5A,0x7B,0x82,
                                       0x9D,0x3E,0x86,0x23,0x71,0xD2,0xCF,0xE5 };
    UCHAR w[24], u[16];
    BOOLEAN ok = WlanAesWrap(kek, key, 16, w) && !memcmp(w, wrapped, 24) && WlanAesUnwrap(kek, w, 24, u) && !memcmp(u, key, 16);
    Result("wlan.keywrap", ok, "RFC 3394 4.1");
}

ULONG KeRunSelfTests(VOID (*Out)(PCSTR Line))
{
    Report = Out;
    Passed = Failed = Skipped = 0;
    Line("SELFTEST: starting (%s, %u processor(s))\n", NtVersionString, KeProcessorInfo.ProcessorsOnline);
    TestFormat();
    TestPool();
    TestSleep();
    TestThreads();
    TestParallel();
    TestFiles();
    TestStarvation();
    TestWifiCrypto();
    Line("SELFTEST: done, %u passed, %u failed, %u skipped\n", Passed, Failed, Skipped);
    Report = NULL;
    return Failed;
}
