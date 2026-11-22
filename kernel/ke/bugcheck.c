/*
 * bugcheck.c - KeBugCheckEx: the stop screen and the crash record (Milestone 27, stack names Milestone 35)
 *
 * When ApexOS stops:
 *   1. the stop is written to the kernel log, with the registers and the stack (named from
 *      APEXKRNL.SYM when it was loaded);
 *   2. a crash record (CRASH_RECORD, 8 KB: the stop, the time, the stack and the end of the log) is
 *      put together and written to disk 0, in the 16 sectors in front of its first partition
 *      (drivers/storage/atapi.c, IoWriteCrashRecord), so the next start can report it;
 *   3. the theme's stop screen (apexwin/crashscreen.c, KePanicPainter) shows the progress, then
 *      counts down ten seconds and the computer restarts, unless /NOREBOOTONCRASH was given.
 * Without a painter (a stop before the desktop is up) the kernel draws a plain screen of its own.
 */
#include "ki.h"

static volatile LONG KiBugCheckActive;
static ULONG_PTR KiBugCheckCallerPc, KiBugCheckCallerSp;     /* KeBugCheckEx's caller, when there's no trap frame */

PKE_PANIC_PAINTER KePanicPainter;
volatile BOOLEAN KeBugCheckInProgress;
static CRASH_RECORD KiCrash __attribute__((aligned(16)));
static CHAR KiCulprit[96];
static ULONGLONG KiFrames[CRASH_FRAMES];

static PCSTR KiBugCheckName(ULONG Code)
{
    switch (Code) {
    case IRQL_NOT_LESS_OR_EQUAL:        return "IRQL_NOT_LESS_OR_EQUAL";
    case BAD_POOL_HEADER:               return "BAD_POOL_HEADER";
    case KMODE_EXCEPTION_NOT_HANDLED:   return "KMODE_EXCEPTION_NOT_HANDLED";
    case PHASE0_INITIALIZATION_FAILED:  return "PHASE0_INITIALIZATION_FAILED";
    case PHASE1_INITIALIZATION_FAILED:  return "PHASE1_INITIALIZATION_FAILED";
    case NO_MORE_SYSTEM_PTES:           return "NO_MORE_SYSTEM_PTES";
    case PAGE_FAULT_IN_NONPAGED_AREA:   return "PAGE_FAULT_IN_NONPAGED_AREA";
    case INACCESSIBLE_BOOT_DEVICE:      return "INACCESSIBLE_BOOT_DEVICE";
    case UNEXPECTED_KERNEL_MODE_TRAP:   return "UNEXPECTED_KERNEL_MODE_TRAP";
    case APEX_ASSERTION_FAILURE:        return "APEX_ASSERTION_FAILURE";
    case ATTEMPTED_SWITCH_FROM_DPC:     return "ATTEMPTED_SWITCH_FROM_DPC";
    case MANUALLY_INITIATED_CRASH:      return "MANUALLY_INITIATED_CRASH";
    default:                            return "APEXOS_STOP_ERROR";
    }
}

/* the stop machinery itself isn't who failed: the first frame outside it is the culprit */
static BOOLEAN KiIsStopMachinery(PCSTR Sym)
{
    static const PCSTR skip[] = { "KiBugCheck", "KeBugCheck", "KiTrap", "KiDispatch", "KiCommonTrap",
                                  "KiPageFault", "KiInterrupt", "RtlAssert", "KeAssert" };
    for (ULONG i = 0; i < ARRAYSIZE(skip); i++)
        if (!strncmp(Sym, skip[i], strlen(skip[i]))) return TRUE;
    return FALSE;
}

static VOID KiFindCulprit(ULONG Count)
{
    CHAR sym[96];
    KiCulprit[0] = 0;
    for (ULONG k = 0; k < Count; k++) {
        BOOLEAN named = k == 0 && KiFrames[0] == KiCrash.Frames[0]
                      ? KeLookupSymbol((ULONG_PTR)KiFrames[k], sym, sizeof(sym))
                      : KeLookupReturnAddress((ULONG_PTR)KiFrames[k], sym, sizeof(sym));
        if (!named) continue;
        if (KiIsStopMachinery(sym)) continue;
        strncpy(KiCulprit, sym, sizeof(KiCulprit) - 1);
        return;
    }
}

/* the plain screen, before the desktop's painter exists */
static VOID KiPlainScreen(const KE_PANIC_INFO *Info, PCSTR Line)
{
    if (!InbvIsAvailable()) return;
    ULONG w = InbvScreenWidth(), h = InbvScreenHeight();
    for (ULONG y = 0; y < h; y += 4) {               /* deep teal into midnight blue */
        ULONG t = y * 255 / h;
        ULONG r = 0x06 + (0x02 - 0x06) * (LONG)t / 255;
        ULONG g = 0x4A - (0x4A - 0x1A) * t / 255;
        ULONG b = 0x6E - (0x6E - 0x46) * t / 255;
        InbvSolidColorFill(0, y, w, y + 4, (r << 16) | (g << 8) | b);
    }
    ULONG x = 64, y = h / 6;
    CHAR t[160];
    InbvDrawString(x, y, ":(", 0xFFFFFF, 4);
    y += 96;
    InbvDrawString(x, y, "ApexOS ran into a problem and needs to restart.", 0xFFFFFF, 2);
    y += 44;
    InbvDrawString(x, y, "Collecting some error info, then it restarts for you.", 0xFFFFFF, 1);
    y += 36;
    _snprintf(t, sizeof(t), "Stop code: %s (0x%08X)", Info->Name, Info->Code);
    InbvDrawString(x, y, t, 0x7FFFD4, 1);
    y += 22;
    if (Info->Code == APEX_ASSERTION_FAILURE) {
        _snprintf(t, sizeof(t), "Assertion failed: %s (%s line %u)", (PCSTR)Info->Parameters[2], (PCSTR)Info->Parameters[1],
                  (ULONG)Info->Parameters[0]);
        InbvDrawString(x, y, t, 0xFFE9A0, 1);
        y += 22;
    }
    if (Info->Culprit) {
        _snprintf(t, sizeof(t), "Where: %s", Info->Culprit);
        InbvDrawString(x, y, t, 0xA8D8EE, 1);
        y += 22;
    }
    InbvDrawString(x, y, Line + 4, 0xA8D8EE, 1);
    VidPanicUpdate();
}

static VOID KiPlainStatus(const KE_PANIC_INFO *Info)
{
    if (!InbvIsAvailable() || KePanicPainter) return;
    ULONG w = InbvScreenWidth(), h = InbvScreenHeight();
    CHAR t[96];
    PCSTR s;
    if (Info->Percent < 100) { _snprintf(t, sizeof(t), "%u%% complete", Info->Percent); s = t; }
    else if (Info->SecondsLeft == 0xFFFFFFFF) s = "Restart the computer to continue.";
    else if (Info->SecondsLeft == 0) s = "Restarting...";
    else { _snprintf(t, sizeof(t), "Restarting in %u s", Info->SecondsLeft); s = t; }
    InbvSolidColorFill(64, h - 72, w, h - 48, 0x021A46);
    InbvDrawString(64, h - 68, s, 0xFFFFFF, 1);
    VidPanicUpdate();
}

static VOID KiShow(const KE_PANIC_INFO *Info)
{
    if (KePanicPainter) KePanicPainter(Info);
    else KiPlainStatus(Info);
}

VOID KiBugCheckWithFrame(ULONG Code, ULONG_PTR P1, ULONG_PTR P2, ULONG_PTR P3, ULONG_PTR P4,
                         PKTRAP_FRAME Tf)
{
    _disable();
    if (__atomic_fetch_add(&KiBugCheckActive, 1, __ATOMIC_SEQ_CST)) {
        /* a stop while stopping (the disk or the painter failed): restart without the rest */
        DbgPrint("Bugcheck: 0x%08X while stopping; restarting in 10 s\n", Code);
        if (KeHasBootOption("/NOREBOOTONCRASH")) for (;;) __halt();
        KeStallExecutionProcessor(10000000);
        HalReturnToFirmware(HalRebootRoutine);
    }

    CHAR line[160];
    PCSTR name = KiBugCheckName(Code);
    _snprintf(line, sizeof(line), "*** STOP: 0x%08X (0x%08X, 0x%08X, 0x%08X, 0x%08X)", Code, (ULONG)P1, (ULONG)P2, (ULONG)P3, (ULONG)P4);
    DbgPrint("\n\n%s\n%s\n", line, name);
    if (Code == APEX_ASSERTION_FAILURE)
        DbgPrint("Assertion failed: %s (%s line %u)\n", (PCSTR)P3, (PCSTR)P2, (ULONG)P1);

    /* the stack: the fault's, or KeBugCheckEx's caller's */
    ULONG_PTR sp, pc;
    if (Tf) {
#ifdef __x86_64__
        DbgPrint("RIP=%llx RSP=%llx RFL=%llx RAX=%llx RBX=%llx RCX=%llx RDX=%llx\n"
                 "RSI=%llx RDI=%llx RBP=%llx R8=%llx R9=%llx R10=%llx R11=%llx\n"
                 "R12=%llx R13=%llx R14=%llx R15=%llx ERR=%llx VEC=%u\n",
                 Tf->Rip, Tf->Rsp, Tf->RFlags, Tf->Rax, Tf->Rbx, Tf->Rcx, Tf->Rdx, Tf->Rsi, Tf->Rdi, Tf->Rbp,
                 Tf->R8, Tf->R9, Tf->R10, Tf->R11, Tf->R12, Tf->R13, Tf->R14, Tf->R15, Tf->ErrorCode, (ULONG)Tf->Vector);
        sp = Tf->Rsp;
        pc = Tf->Rip;
#else
        DbgPrint("EIP=%08x EFL=%08x EAX=%08x EBX=%08x ECX=%08x EDX=%08x\n"
                 "ESI=%08x EDI=%08x EBP=%08x ERR=%08x VEC=%u\n",
                 Tf->Eip, Tf->EFlags, Tf->Eax, Tf->Ebx, Tf->Ecx, Tf->Edx,
                 Tf->Esi, Tf->Edi, Tf->Ebp, Tf->ErrorCode, Tf->Vector);
        sp = (Tf->SegCs & 3) ? Tf->HardwareEsp : (ULONG_PTR)&Tf->HardwareEsp;   /* ring 0 pushes no ESP */
        pc = Tf->Eip;
#endif
    } else {
        sp = KiBugCheckCallerSp ? KiBugCheckCallerSp : (ULONG_PTR)__builtin_frame_address(0);
        pc = KiBugCheckCallerPc;
    }
    ULONG frames = KeCaptureStack(sp, pc, KiFrames, CRASH_FRAMES);
    DbgPrint("Stack (innermost first):\n");
    KeBugCheckInProgress = TRUE;
    for (ULONG k = 0; k < frames; k++) {
        CHAR sym[96];
        if (k == 0 && pc && KiFrames[0] == pc) KeLookupSymbol((ULONG_PTR)KiFrames[k], sym, sizeof(sym));
        else KeLookupReturnAddress((ULONG_PTR)KiFrames[k], sym, sizeof(sym));
        DbgPrint("  %p %s\n", (PVOID)(ULONG_PTR)KiFrames[k], sym);
    }

    /* the crash record */
    CRASH_RECORD *r = &KiCrash;
    memset(r, 0, sizeof(*r));
    memcpy(r->Magic, "APXCRSH2", 8);
    r->Version = 1;
    r->Code = Code;
    r->Parameters[0] = P1; r->Parameters[1] = P2; r->Parameters[2] = P3; r->Parameters[3] = P4;
    TIME_FIELDS tf;
    if (HalQueryRealTimeClock(&tf)) {
        r->Year = tf.Year; r->Month = tf.Month; r->Day = tf.Day;
        r->Hour = tf.Hour; r->Minute = tf.Minute; r->Second = tf.Second;
    }
    r->UptimeMs = KeTickCount;
    r->Irql = KiPcr.Irql;
    r->Bits = sizeof(PVOID) * 8;
    strncpy(r->Name, name, sizeof(r->Name) - 1);
    if (KiPcr.CurrentThread) strncpy(r->Thread, KiPcr.CurrentThread->Name, sizeof(r->Thread) - 1);
    if (Code == APEX_ASSERTION_FAILURE)
        _snprintf(r->Detail, sizeof(r->Detail), "Assertion failed: %s (%s line %u)", (PCSTR)P3, (PCSTR)P2, (ULONG)P1);
    else if (Tf) {
#ifdef __x86_64__
        _snprintf(r->Detail, sizeof(r->Detail), "RIP=%llX RSP=%llX RFL=%llX RAX=%llX RBX=%llX RCX=%llX RDX=%llX RSI=%llX RDI=%llX "
                  "RBP=%llX ERR=%llX VEC=%u", Tf->Rip, Tf->Rsp, Tf->RFlags, Tf->Rax, Tf->Rbx, Tf->Rcx, Tf->Rdx, Tf->Rsi, Tf->Rdi,
                  Tf->Rbp, Tf->ErrorCode, (ULONG)Tf->Vector);
#else
        _snprintf(r->Detail, sizeof(r->Detail), "EIP=%08X EFL=%08X EAX=%08X EBX=%08X ECX=%08X EDX=%08X ESI=%08X EDI=%08X EBP=%08X ERR=%08X VEC=%u",
                  Tf->Eip, Tf->EFlags, Tf->Eax, Tf->Ebx, Tf->Ecx, Tf->Edx, Tf->Esi, Tf->Edi, Tf->Ebp, Tf->ErrorCode, Tf->Vector);
#endif
    }
    r->KernelStamp = KeKernelStamp();
    r->FrameCount = frames;
    for (ULONG k = 0; k < frames; k++) r->Frames[k] = KiFrames[k];
    r->LogLength = KdReadLog(r->Log, sizeof(r->Log));
    KiFindCulprit(frames);

    BOOLEAN stay = KeHasBootOption("/NOREBOOTONCRASH");
    KE_PANIC_INFO info = { Code, name, { P1, P2, P3, P4 }, 0, stay ? 0xFFFFFFFF : 10, FALSE, KiCulprit[0] ? KiCulprit : NULL };

    if (!KePanicPainter) KiPlainScreen(&info, line);
    for (info.Percent = 0; info.Percent < 60; info.Percent += 20) { KiShow(&info); KeStallExecutionProcessor(150000); }
    NTSTATUS st = IoWriteCrashRecord(r);
    info.Saved = NT_SUCCESS(st);
    DbgPrint("Bugcheck: crash record %s\n", info.Saved ? "saved to disk 0" : "not saved (no place for it)");
    for (; info.Percent <= 100; info.Percent += 20) { KiShow(&info); KeStallExecutionProcessor(150000); }
    info.Percent = 100;

    if (stay) {
        KiShow(&info);
        for (;;) __halt();
    }
    for (ULONG s = 10; s > 0; s--) {
        info.SecondsLeft = s;
        KiShow(&info);
        KeStallExecutionProcessor(1000000);
    }
    info.SecondsLeft = 0;
    KiShow(&info);
    HalReturnToFirmware(HalRebootRoutine);
    KeStallExecutionProcessor(10000000);
    HalReturnToFirmware(HalRebootRoutine);
}

VOID KeBugCheckEx(ULONG Code, ULONG_PTR P1, ULONG_PTR P2, ULONG_PTR P3, ULONG_PTR P4)
{
    if (!KiBugCheckCallerPc) {
        KiBugCheckCallerPc = (ULONG_PTR)__builtin_return_address(0);
        KiBugCheckCallerSp = (ULONG_PTR)__builtin_frame_address(0) + 2 * sizeof(PVOID);   /* the caller's stack */
    }
    KiBugCheckWithFrame(Code, P1, P2, P3, P4, NULL);
}

VOID KeBugCheck(ULONG Code)
{
    if (!KiBugCheckCallerPc) {
        KiBugCheckCallerPc = (ULONG_PTR)__builtin_return_address(0);
        KiBugCheckCallerSp = (ULONG_PTR)__builtin_frame_address(0) + 2 * sizeof(PVOID);
    }
    KiBugCheckWithFrame(Code, 0, 0, 0, 0, NULL);
}
