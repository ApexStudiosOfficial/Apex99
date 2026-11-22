/*
 * bugcheck.c - KeBugCheckEx and the ApexOS stop screen
 */
#include "ki.h"

static volatile LONG KiBugCheckActive;
static ULONG_PTR KiBugCheckCallerPc, KiBugCheckCallerSp;     /* KeBugCheckEx's caller, when there's no trap frame */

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

VOID KiBugCheckWithFrame(ULONG Code, ULONG_PTR P1, ULONG_PTR P2, ULONG_PTR P3, ULONG_PTR P4,
                         PKTRAP_FRAME Tf)
{
    _disable();
    if (__atomic_fetch_add(&KiBugCheckActive, 1, __ATOMIC_SEQ_CST))
        for (;;) __halt();                    /* recursive bugcheck */

    CHAR line[160];
    PCSTR name = KiBugCheckName(Code);
    _snprintf(line, sizeof(line), "*** STOP: 0x%08X (0x%08X, 0x%08X, 0x%08X, 0x%08X)", Code, P1, P2, P3, P4);
    DbgPrint("\n\n%s\n%s\n", line, name);
    if (Code == APEX_ASSERTION_FAILURE)
        DbgPrint("Assertion failed: %s (%s line %u)\n", (PCSTR)P3, (PCSTR)P2, P1);
    if (Tf)
        DbgPrint("EIP=%08x EFL=%08x EAX=%08x EBX=%08x ECX=%08x EDX=%08x\n"
                 "ESI=%08x EDI=%08x EBP=%08x ERR=%08x VEC=%u\n",
                 Tf->Eip, Tf->EFlags, Tf->Eax, Tf->Ebx, Tf->Ecx, Tf->Edx,
                 Tf->Esi, Tf->Edi, Tf->Ebp, Tf->ErrorCode, Tf->Vector);
#ifdef __x86_64__
    if (Tf) {
        DbgPrint("RIP=%llx RSP=%llx CS=%x R8=%llx R9=%llx R10=%llx R11=%llx\nR12=%llx R13=%llx R14=%llx R15=%llx\n",
                 Tf->Rip, Tf->Rsp, (ULONG)Tf->SegCs, Tf->R8, Tf->R9, Tf->R10, Tf->R11, Tf->R12, Tf->R13, Tf->R14, Tf->R15);
    }
    {
        /* what called what: kernel addresses found on the stack (the fault's, or here) */
        ULONG_PTR here;
        __asm__ volatile("mov %%rsp, %0" : "=r"(here));
        ULONG_PTR rsp = Tf ? Tf->Rsp : here;
        PULONG_PTR sp = (PULONG_PTR)rsp;
        ULONG shown = 0;
        if (((ULONG)rsp >= 0x80000000u) || rsp < 0x80000000u)
            for (ULONG k = 0; k < 512 && shown < 20; k++) {
                ULONG_PTR v = sp[k];
                if ((v >> 32) == 0xFFFFFFFFu && (ULONG)v >= 0x80101000u && (ULONG)v < 0x80800000u) {
                    DbgPrint("  [rsp+%x] %llx\n", k * 8, v);
                    shown++;
                }
                if ((((ULONG_PTR)(sp + k + 1)) & 0xFFF) == 0 && k > 64) break;
            }
    }
#endif

    if (InbvIsAvailable()) {
        ULONG w = InbvScreenWidth(), h = InbvScreenHeight();
        /* vertical gradient: deep teal into midnight blue */
        for (ULONG y = 0; y < h; y += 4) {
            ULONG t = y * 255 / h;
            ULONG r = 0x06 + (0x02 - 0x06) * t / 255;
            ULONG g = 0x4A - (0x4A - 0x1A) * t / 255;
            ULONG b = 0x6E - (0x6E - 0x46) * t / 255;
            InbvSolidColorFill(0, y, w, y + 4, (r << 16) | (g << 8) | b);
        }
        ULONG x = 64, y = h / 6;
        InbvDrawString(x, y, "ApexOS", 0xBFF4FF, 3);
        y += 72;
        InbvDrawString(x, y, "ApexOS ran into a problem it could not recover from and was", 0xFFFFFF, 1);
        y += 20;
        InbvDrawString(x, y, "stopped to protect your computer.", 0xFFFFFF, 1);
        y += 40;
        InbvDrawString(x, y, name, 0x7FFFD4, 2);
        y += 48;
        InbvDrawString(x, y, line + 4, 0xFFFFFF, 1);
        y += 24;
        if (Code == APEX_ASSERTION_FAILURE) {
            _snprintf(line, sizeof(line), "Assertion: %s", (PCSTR)P3);
            InbvDrawString(x, y, line, 0xFFE9A0, 1);
            y += 20;
            _snprintf(line, sizeof(line), "at %s line %u", (PCSTR)P2, P1);
            InbvDrawString(x, y, line, 0xFFE9A0, 1);
            y += 20;
        }
        if (Tf) {
            y += 12;
            _snprintf(line, sizeof(line), "EIP %08X  EFL %08X  EAX %08X  EBX %08X  ECX %08X",
                      Tf->Eip, Tf->EFlags, Tf->Eax, Tf->Ebx, Tf->Ecx);
            InbvDrawString(x, y, line, 0xA8D8EE, 1);
            y += 20;
            _snprintf(line, sizeof(line), "EDX %08X  ESI %08X  EDI %08X  EBP %08X  ERR %08X",
                      Tf->Edx, Tf->Esi, Tf->Edi, Tf->Ebp, Tf->ErrorCode);
            InbvDrawString(x, y, line, 0xA8D8EE, 1);
            y += 20;
        }
        PKTHREAD t = KiPcr.CurrentThread;
        _snprintf(line, sizeof(line), "Thread: %s   IRQL: %u   Uptime: %u ms",
                  t ? t->Name : "?", KiPcr.Irql, (ULONG)KeTickCount);
        InbvDrawString(x, y + 8, line, 0xA8D8EE, 1);
        InbvDrawString(x, h - 64, "Restart the virtual machine to continue. If this happens again,", 0xFFFFFF, 1);
        InbvDrawString(x, h - 44, "write down the stop code above.", 0xFFFFFF, 1);
        VidPanicUpdate();
    }
    for (;;) __halt();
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
