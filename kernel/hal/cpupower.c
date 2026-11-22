/*
 * cpupower.c - the processor's power states (Milestone 36)
 *
 * Speed: on Intel processors with Speed Shift (HWP, 2015 on), ApexOS turns hardware-managed
 * performance on, so the processor picks its own clock between its lowest and its turbo speed
 * (balanced: energy/performance preference 128), instead of staying where the firmware left it.
 *
 * Idle: the idle loop used HLT (C1). Where the firmware lists deeper MWAIT states in _CST (C6, C8,
 * C10... on laptops) and the processor's APIC timer keeps running in them (ARAT), the idle loop
 * uses MWAIT with the deepest state that wakes within 250 microseconds. Not in a virtual machine
 * (the host does this), and /NOCSTATES leaves HLT.
 */
#include "../inc/apex.h"
#include "../acpi/apxacpi.h"

volatile ULONG KiIdleMwait;                 /* 0: HLT; else the MWAIT hint + 1 (thread.c) */
static CHAR Describe[160] = "Idle: HLT (C1)";

static ULONGLONG RdMsr(ULONG Msr) { ULONG lo, hi; __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(Msr)); return ((ULONGLONG)hi << 32) | lo; }
static VOID WrMsr(ULONG Msr, ULONGLONG V) { __asm__ volatile("wrmsr" :: "c"(Msr), "a"((ULONG)V), "d"((ULONG)(V >> 32))); }

static BOOLEAN Intel(VOID) { return !strcmp(KeProcessorInfo.VendorString, "GenuineIntel"); }
static BOOLEAN Virtual(VOID) { return (KeProcessorInfo.FeatureEcx & (1u << 31)) != 0; }

static VOID Speed(PCHAR Out, ULONG Size)
{
    ULONG r[4];
    __cpuid(r, 0);
    if (r[0] < 6 || !Intel() || Virtual()) { _snprintf(Out, Size, "speed set by the firmware"); return; }
    __cpuid(r, 6);
    if (!(r[0] & (1u << 7))) { _snprintf(Out, Size, "speed set by the firmware (no Speed Shift)"); return; }
    if (KeHasBootOption("/NOHWP")) { _snprintf(Out, Size, "Speed Shift left off (/NOHWP)"); return; }
    ULONGLONG cap = RdMsr(0x771);                         /* IA32_HWP_CAPABILITIES */
    ULONG highest = (ULONG)(cap & 0xFF), lowest = (ULONG)((cap >> 24) & 0xFF);
    WrMsr(0x770, 1);                                      /* IA32_PM_ENABLE: HWP on (it stays on until reset) */
    ULONGLONG req = lowest | ((ULONGLONG)highest << 8);   /* min, max; desired 0 = the processor decides */
    if (r[0] & (1u << 10)) req |= 0x80ull << 24;          /* EPP: balanced */
    WrMsr(0x774, req);                                    /* IA32_HWP_REQUEST */
    _snprintf(Out, Size, "Speed Shift on (ratio %u to %u)", lowest, highest);
}

static VOID Idle(PCHAR Out, ULONG Size)
{
    ULONG r[4];
    if (KeHasBootOption("/NOCSTATES")) { _snprintf(Out, Size, "idle: HLT (/NOCSTATES)"); return; }
    if (Virtual()) { _snprintf(Out, Size, "idle: HLT (a virtual machine)"); return; }
    if (!(KeProcessorInfo.FeatureEcx & (1u << 3))) { _snprintf(Out, Size, "idle: HLT (no MWAIT)"); return; }
    __cpuid(r, 0);
    if (r[0] < 6) { _snprintf(Out, Size, "idle: HLT"); return; }
    __cpuid(r, 6);
    BOOLEAN arat = (r[0] & (1u << 2)) != 0;
    /* _OSC/_PDC: SMP C1 power, C1 halt, C1 and C2/C3 by FFH (MWAIT), SMP C2/C3 */
    APX_CSTATE cs[8];
    int n = AcpiMgrIdleStates(cs, 8, 0x8 | 0x2 | 0x100 | 0x200 | 0x10);
    int best = -1;
    for (int i = 0; i < n; i++)
        if (cs[i].Type >= 2 && cs[i].LatencyUs <= 250 && (best < 0 || cs[i].Type >= cs[best].Type)) best = i;
    if (best < 0 || !arat) {
        _snprintf(Out, Size, "idle: HLT (%d MWAIT state%s%s)", n, n == 1 ? "" : "s", n && !arat ? ", but the timer stops in them" : "");
        return;
    }
    KiIdleMwait = cs[best].Hint + 1;
    _snprintf(Out, Size, "idle: MWAIT C%u (hint %02X, wakes in %u us)", cs[best].Type, (ULONG)cs[best].Hint, cs[best].LatencyUs);
}

VOID HalCpuPowerInit(VOID)
{
    CHAR a[80], b[80];
    Speed(a, sizeof(a));
    Idle(b, sizeof(b));
    _snprintf(Describe, sizeof(Describe), "%s; %s", a, b);
    DbgPrint("Power: processor %s\n", Describe);
}

PCSTR HalCpuPowerDescribe(VOID) { return Describe; }
