/*
 * mp.c - the other processors (Milestone 27)
 *
 * ApexOS's kernel was written for one processor: its locks are "interrupts off", and one
 * scheduler runs everything. Making all of it safe on several processors at once is a rewrite
 * of every lock, so ApexOS does what it can without one: the other cores (from the ACPI MADT)
 * are started and kept as helpers. They never run threads; they wait halted, woken by their own
 * local APIC timer, and take pieces of number-crunching the boot processor hands out through
 * KeParallelFor (the blur behind glass and Mica, image scaling), so that work finishes in a
 * fraction of the time on a 4- or 8-core machine.
 *
 *   start      INIT, then STARTUP twice (Intel's sequence), one processor at a time, into
 *              mptramp.asm at physical 0x6000, which brings it to the kernel's page tables
 *   helpers    their own GDT/IDT in the trampoline page, interrupts only from their timer
 *   work       KeParallelFor: indexes handed out one at a time; the caller works too, and
 *              waits until every piece is done. A helper that faults is stopped and the call
 *              is redone on the boot processor, then the helpers are left alone.
 *
 * /ONECPU (the F8 menu's "one processor") leaves the others off.
 */
#include "../inc/apex.h"
#include "mptramp.h"                       /* the trampoline, assembled (build/gen) */

#define TRAMP_PHYS      0x6000u
#define T_CR3           8
#define T_CR4           12
#define T_CR0           16
#define T_EFER          20
#define T_INDEX         28
#define T_STACK         32
#define T_ENTRY         40
#define T_IDTR          48
#define T_EOI           64
#define T_FAULT         72
#define T_HANDLERS      76

#define MAX_HELPERS     15
#define HELPER_STACK    (16 * 1024)
#define TIMER_VECTOR    0xF1
#define SPURIOUS_VECTOR 0xFF

#define LAPIC_ID        0x020
#define LAPIC_EOI       0x0B0
#define LAPIC_TPR       0x080
#define LAPIC_SVR       0x0F0
#define LAPIC_ESR       0x280
#define LAPIC_ICR_LO    0x300
#define LAPIC_ICR_HI    0x310
#define LAPIC_LVT_TIMER 0x320
#define LAPIC_TIMER_INIT 0x380
#define LAPIC_TIMER_CUR 0x390
#define LAPIC_TIMER_DIV 0x3E0

static volatile PULONG Lapic;
static PUCHAR Tramp;                       /* the trampoline page's kernel address */
static PVOID HelperIdt;
static ULONG HelperApicId[MAX_HELPERS];
static volatile LONG HelperOnline[MAX_HELPERS];
static ULONG HelperCount;                  /* started */
static volatile BOOLEAN MpDisabled;

static ULONGLONG ReadMsr(ULONG Msr)
{
    ULONG lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(Msr));
    return ((ULONGLONG)hi << 32) | lo;
}
static VOID WriteMsr(ULONG Msr, ULONGLONG V) { __asm__ volatile("wrmsr" :: "c"(Msr), "a"((ULONG)V), "d"((ULONG)(V >> 32))); }

/* Milestone 32: firmware may hand over with the local APICs in x2APIC mode, where the registers
   are MSRs and writes to the memory-mapped page do nothing (no processor would ever start) */
static BOOLEAN X2Apic;
static inline ULONG ApicRead(ULONG Reg) { return X2Apic ? (ULONG)ReadMsr(0x800 + Reg / 16) : Lapic[Reg / 4]; }
static inline VOID ApicWrite(ULONG Reg, ULONG V) { if (X2Apic) WriteMsr(0x800 + Reg / 16, V); else Lapic[Reg / 4] = V; }
static inline ULONG MyApicId(VOID) { return X2Apic ? ApicRead(LAPIC_ID) : ApicRead(LAPIC_ID) >> 24; }

/* ------------------------------------------------------------ the work */
static struct {
    KPARALLEL_ROUTINE Routine;
    PVOID Context;
    ULONG Count;
    volatile LONG Next, Done;
} Job;
static volatile LONG JobLock;              /* a spin lock: the job's fields */
static volatile LONG JobBusy;              /* a call is running */
static volatile LONG JobActive;            /* helpers working on the current job */
static volatile ULONG JobGeneration;

static VOID SpinLock(volatile LONG *L) { while (__atomic_exchange_n(L, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause(); }
static VOID SpinUnlock(volatile LONG *L) { __atomic_store_n(L, 0, __ATOMIC_RELEASE); }

ULONG KeHelperPieces;                       /* pieces of work the helpers have done (Task Manager, the self-test) */

static VOID WorkOn(KPARALLEL_ROUTINE R, PVOID C, ULONG Count, BOOLEAN Helper)
{
    for (;;) {
        LONG i = __atomic_fetch_add(&Job.Next, 1, __ATOMIC_ACQ_REL);
        if ((ULONG)i >= Count) break;
        R(C, (ULONG)i);
        if (Helper) __atomic_fetch_add(&KeHelperPieces, 1, __ATOMIC_RELAXED);
        __atomic_fetch_add(&Job.Done, 1, __ATOMIC_ACQ_REL);
    }
}

ULONG KeParallelSlots(VOID) { return 1 + MAX_HELPERS; }

static ULONG SlotOfApicId(ULONG Id)
{
    for (ULONG i = 0; i < HelperCount; i++) if (HelperApicId[i] == Id) return i + 1;
    return 0;
}

ULONG KeCurrentProcessorSlot(VOID)
{
    if (!Lapic || !HelperCount) return 0;
    return SlotOfApicId(MyApicId());
}

VOID KeParallelFor(ULONG Count, KPARALLEL_ROUTINE Routine, PVOID Context)
{
    if (!Count) return;
    if (KeProcessorInfo.ProcessorsOnline < 2 || MpDisabled || Count < 2 ||
        __atomic_exchange_n(&JobBusy, 1, __ATOMIC_ACQUIRE)) {           /* one at a time; the rest run here */
        for (ULONG i = 0; i < Count; i++) Routine(Context, i);
        return;
    }
    for (;;) {                                  /* helpers still leaving the last job */
        SpinLock(&JobLock);
        if (!JobActive) break;
        SpinUnlock(&JobLock);
        __builtin_ia32_pause();
    }
    Job.Routine = Routine;
    Job.Context = Context;
    Job.Count = Count;
    Job.Next = 0;
    Job.Done = 0;
    JobGeneration++;
    SpinUnlock(&JobLock);

    WorkOn(Routine, Context, Count, FALSE);
    ULONGLONG start = KeQueryTickCount();
    while ((ULONG)__atomic_load_n(&Job.Done, __ATOMIC_ACQUIRE) < Count) {
        if (*(volatile ULONG *)(Tramp + T_FAULT) || KeQueryTickCount() - start > 3000) {
            /* a helper stopped mid-piece: do it all again here, and use no helpers from now on */
            MpDisabled = TRUE;
            DbgPrint("Mp: a helper processor %s; doing the work on this one, and no helpers from now on\n",
                     *(volatile ULONG *)(Tramp + T_FAULT) ? "faulted" : "stopped answering");
            for (ULONG i = 0; i < Count; i++) Routine(Context, i);
            break;
        }
        __builtin_ia32_pause();
    }
    SpinLock(&JobLock);
    Job.Routine = NULL;
    SpinUnlock(&JobLock);
    __atomic_store_n(&JobBusy, 0, __ATOMIC_RELEASE);
}

/* ------------------------------------------------------------ a helper */
static VOID HelperTimer(VOID)
{
    /* about 1000 wake-ups a second: measured against the boot processor's clock */
    ApicWrite(LAPIC_TIMER_DIV, 0x3);                       /* divide by 16 */
    ApicWrite(LAPIC_LVT_TIMER, 0x10000 | TIMER_VECTOR);    /* masked while measuring */
    ApicWrite(LAPIC_TIMER_INIT, 0xFFFFFFFF);
    ULONGLONG t0 = KeTickCount;
    while (KeTickCount == t0) __builtin_ia32_pause();
    ULONG c0 = ApicRead(LAPIC_TIMER_CUR);
    t0 = KeTickCount;
    while (KeTickCount < t0 + 10) __builtin_ia32_pause();
    ULONG perMs = (c0 - ApicRead(LAPIC_TIMER_CUR)) / 10;
    if (!perMs) perMs = 100000;
    ApicWrite(LAPIC_LVT_TIMER, 0x20000 | TIMER_VECTOR);    /* periodic */
    ApicWrite(LAPIC_TIMER_INIT, perMs);
}

VOID KiApMain(ULONG Index)
{
    /* the boot processor's floating point setup (CR0 and CR4 came with the trampoline) */
    __asm__ volatile("fninit");
    if (KeSseEnabled) { ULONG mx = 0x1F80; __asm__ volatile("ldmxcsr %0" :: "m"(mx)); }
    MiInitializePatOnThisProcessor();
#ifdef __x86_64__
    { extern VOID Px64InitializeProcessor(VOID); Px64InitializeProcessor(); }   /* syscall for 64-bit Linux programs */
#endif
    ApicWrite(LAPIC_TPR, 0);
    ApicWrite(LAPIC_SVR, 0x100 | SPURIOUS_VECTOR);
    HelperTimer();
    __atomic_store_n(&HelperOnline[Index], 1, __ATOMIC_RELEASE);

    ULONG seen = JobGeneration;
    for (;;) {
        _disable();
        if (MpDisabled) { for (;;) __halt(); }
        if (JobGeneration != seen) {
            SpinLock(&JobLock);
            seen = JobGeneration;
            KPARALLEL_ROUTINE r = Job.Routine;
            PVOID c = Job.Context;
            ULONG n = Job.Count;
            if (r) __atomic_fetch_add(&JobActive, 1, __ATOMIC_ACQ_REL);
            SpinUnlock(&JobLock);
            if (r) {
                WorkOn(r, c, n, TRUE);
                __atomic_fetch_sub(&JobActive, 1, __ATOMIC_ACQ_REL);
            }
            continue;
        }
        __asm__ volatile("sti; hlt" ::: "memory");        /* until the timer: then look again */
    }
}

/* ------------------------------------------------------------ starting them */
static VOID BuildHelperIdt(VOID)
{
    ULONG_PTR timer = *(PULONG)(Tramp + T_HANDLERS), iret = *(PULONG)(Tramp + T_HANDLERS + 4), fault = *(PULONG)(Tramp + T_HANDLERS + 8);
#ifdef __x86_64__
    timer |= 0xFFFFFFFF00000000ull; iret |= 0xFFFFFFFF00000000ull; fault |= 0xFFFFFFFF00000000ull;   /* the high mirror */
    ULONGLONG *idt = HelperIdt;
    for (ULONG v = 0; v < 256; v++) {
        ULONG_PTR h = v == TIMER_VECTOR ? timer : v < 32 ? fault : iret;
        idt[v * 2] = (h & 0xFFFF) | (0x18ull << 16) | (0x8Eull << 40) | ((h >> 16 & 0xFFFF) << 48);
        idt[v * 2 + 1] = h >> 32;
    }
    *(PUSHORT)(Tramp + T_IDTR) = 256 * 16 - 1;
#else
    ULONGLONG *idt = HelperIdt;
    for (ULONG v = 0; v < 256; v++) {
        ULONG h = v == TIMER_VECTOR ? timer : v < 32 ? fault : iret;
        idt[v] = (h & 0xFFFF) | (0x08ull << 16) | (0x8Eull << 40) | ((ULONGLONG)(h >> 16) << 48);
    }
    *(PUSHORT)(Tramp + T_IDTR) = 256 * 8 - 1;
#endif
    *(ULONGLONG *)(Tramp + T_IDTR + 2) = (ULONG_PTR)HelperIdt;
}

static VOID Ipi(ULONG ApicId, ULONG Command)
{
    if (X2Apic) { WriteMsr(0x830, ((ULONGLONG)ApicId << 32) | Command); return; }   /* one 64-bit ICR */
    ApicWrite(LAPIC_ICR_HI, ApicId << 24);
    ApicWrite(LAPIC_ICR_LO, Command);
    for (ULONG i = 0; i < 100000 && (ApicRead(LAPIC_ICR_LO) & 0x1000); i++) __builtin_ia32_pause();   /* delivered */
}

VOID KeStartProcessors(VOID)
{
    KeProcessorInfo.ProcessorCount = 1;
    KeProcessorInfo.ProcessorsOnline = 1;
    PUCHAR madt = HalpAcpiFindTable("APIC");
    if (!madt) { DbgPrint("Mp: no MADT in the ACPI tables: one processor\n"); return; }
    if (!(KeProcessorInfo.FeatureEdx & (1 << 9))) { DbgPrint("Mp: no local APIC: one processor\n"); return; }
    ULONG len = *(PULONG)(madt + 4);
    ULONG apicBase = (ULONG)(ReadMsr(0x1B) & 0xFFFFF000u);
    Lapic = MmMapIoSpace(apicBase, PAGE_SIZE, MmNonCached);
    if (!Lapic) return;
    X2Apic = (ReadMsr(0x1B) & 0x400) != 0;
    X2Apic = (ReadMsr(0x1B) & 0x400) != 0;
    ULONG me = MyApicId();

    ULONG ids[64], n = 0, total = 0;
    for (ULONG o = 44; o + 2 <= len; o += madt[o + 1] ? madt[o + 1] : 2) {
        if (madt[o] != 0 || madt[o + 1] < 8) continue;          /* type 0: a processor's local APIC */
        ULONG flags = *(PULONG)(madt + o + 4);
        if (!(flags & 1)) continue;                                /* not enabled */
        total++;
        if (madt[o + 3] != me && n < ARRAYSIZE(ids)) ids[n++] = madt[o + 3];
    }
    KeProcessorInfo.ProcessorCount = MAX(total, 1u);
    DbgPrint("Mp: %u processor%s in the MADT (this one is APIC %u), local APIC at %08x%s\n",
             KeProcessorInfo.ProcessorCount, KeProcessorInfo.ProcessorCount == 1 ? "" : "s", me, apicBase,
             X2Apic ? " (x2APIC mode)" : "");
    if (!n) return;
    if (KeHasBootOption("/ONECPU") || KeHasBootOption("/SAFEMODE")) { DbgPrint("Mp: /ONECPU or Safe Mode: the others stay off\n"); return; }

    Tramp = (PUCHAR)(ULONG_PTR)(MM_KSEG0_BASE + TRAMP_PHYS);
    memcpy(Tramp, mptramp_bin, sizeof(mptramp_bin));
    HelperIdt = MiAllocatePages(1);
    if (!HelperIdt) return;
    BuildHelperIdt();
    *(PULONG)(Tramp + T_CR3) = MmKernelCr3;
    /* not PCIDE or CET, which can't be set before long mode and CR0.WP (the firmware may have left
       them on): the helper would fault in the trampoline and never answer */
    *(PULONG)(Tramp + T_CR4) = (ULONG)__readcr4() & ~((1u << 17) | (1u << 23));
    *(PULONG)(Tramp + T_CR0) = (ULONG)__readcr0() & ~8u;                 /* TS off */
#ifdef __x86_64__
    *(ULONGLONG *)(Tramp + T_EFER) = ReadMsr(0xC0000080);
#endif
    *(ULONGLONG *)(Tramp + T_ENTRY) = (ULONG_PTR)KiApMain;
    *(ULONGLONG *)(Tramp + T_EOI) = X2Apic ? 0 : (ULONG_PTR)Lapic + LAPIC_EOI;   /* 0: the EOI MSR */
    *(PULONG)(Tramp + T_FAULT) = 0;

    MmSetLowIdentity(TRUE);
    for (ULONG i = 0; i < n && HelperCount < MAX_HELPERS; i++) {
        PUCHAR stack = MiAllocatePages(HELPER_STACK / PAGE_SIZE);
        if (!stack) break;
        ULONG slot = HelperCount;
        *(PULONG)(Tramp + T_INDEX) = slot;
        *(ULONGLONG *)(Tramp + T_STACK) = (ULONG_PTR)(stack + HELPER_STACK - 16);
        HelperApicId[slot] = ids[i];
        __sync_synchronize();
        ApicWrite(LAPIC_ESR, 0);
        Ipi(ids[i], 0x4500);                                   /* INIT */
        KeStallExecutionProcessor(10000);
        for (int k = 0; k < 2 && !HelperOnline[slot]; k++) {
            Ipi(ids[i], 0x4600 | (TRAMP_PHYS >> 12));           /* STARTUP */
            KeStallExecutionProcessor(200);
        }
        for (ULONG w = 0; w < 500 && !HelperOnline[slot]; w++) KeStallExecutionProcessor(1000);
        if (HelperOnline[slot]) {
            HelperCount++;
            KeProcessorInfo.ProcessorsOnline++;
        } else {
            DbgPrint("Mp: the processor with APIC %u didn't start (APIC error %x%s%s)\n", ids[i], ApicRead(LAPIC_ESR),
                     *(volatile ULONG *)(Tramp + T_FAULT) ? ", faulted" : "", X2Apic ? ", x2APIC" : "");
            MiFreePages(stack, HELPER_STACK / PAGE_SIZE);
        }
    }
    MmSetLowIdentity(FALSE);
    DbgPrint("Mp: %u of %u processors working (%u helper%s for parallel work)\n", KeProcessorInfo.ProcessorsOnline,
             KeProcessorInfo.ProcessorCount, HelperCount, HelperCount == 1 ? "" : "s");
}
