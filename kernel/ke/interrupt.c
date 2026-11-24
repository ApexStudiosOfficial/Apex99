/*
 * interrupt.c - GDT/TSS/PCR setup, IDT, trap and interrupt dispatch
 */
#include "ki.h"

KPCR KiPcr;
static KTSS KiTss;
#ifdef __x86_64__
static ULONGLONG KiGdt[12];          /* 0x58: 64-bit programs in ring 3 (kernel/px64, Milestone 39) */
static ULONGLONG KiIdt[512];            /* 16-byte gates */
#else
static ULONGLONG KiGdt[9];
static ULONGLONG KiIdt[256];
#endif
static LIST_ENTRY KiIrqListHead[16];
static ULONG KiIrqCount[16];

extern VOID KiClockInterrupt(VOID);
VOID KiInterruptDispatch(PKTRAP_FRAME Tf);

static ULONGLONG KiMakeDescriptor(ULONG Base, ULONG Limit, UCHAR Access, UCHAR Flags)
{
    ULONGLONG d = 0;
    d |= Limit & 0xFFFF;
    d |= (ULONGLONG)(Base & 0xFFFFFF) << 16;
    d |= (ULONGLONG)Access << 40;
    d |= (ULONGLONG)((Limit >> 16) & 0xF) << 48;
    d |= (ULONGLONG)(Flags & 0xF) << 52;
    d |= (ULONGLONG)((Base >> 24) & 0xFF) << 56;
    return d;
}

#ifdef __x86_64__
VOID KiInitializeGdt(PVOID BootStackTop)
{
    KiGdt[0] = 0;
    KiGdt[KGDT_R0_CODE >> 3]   = KiMakeDescriptor(0, 0xFFFFF, 0x9A, 0xA);     /* 64-bit code (L) */
    KiGdt[KGDT_R0_DATA >> 3]   = KiMakeDescriptor(0, 0xFFFFF, 0x92, 0xC);
    KiGdt[KGDT_R0_CODE32 >> 3] = KiMakeDescriptor(0, 0xFFFFF, 0x9A, 0xC);     /* 32-bit code */
    KiGdt[KGDT_R3_DATA >> 3]   = KiMakeDescriptor(0, 0xFFFFF, 0xF2, 0xC);
    KiGdt[KGDT_TSS >> 3]       = 0;
    KiGdt[KGDT_R0_PCR >> 3]    = KiMakeDescriptor((ULONG)(ULONG_PTR)&KiPcr, sizeof(KiPcr) - 1, 0x92, 0x4);
    KiGdt[KGDT_TLS >> 3]       = KiMakeDescriptor(0, 0xFFFFF, 0xF2, 0xC);
    KiGdt[KGDT_TEB >> 3]       = KiMakeDescriptor(0, 0xFFF, 0x92, 0x4);
    KiGdt[11]                  = KiMakeDescriptor(0, 0xFFFFF, 0xFA, 0xA);     /* 64-bit code, DPL 3 */
    ULONG_PTR tss = (ULONG_PTR)&KiTss;
    KiGdt[KGDT_TSS64 >> 3]     = KiMakeDescriptor((ULONG)tss, sizeof(KiTss) - 1, 0x89, 0x0);
    KiGdt[(KGDT_TSS64 >> 3) + 1] = tss >> 32;

    memset(&KiTss, 0, sizeof(KiTss));
    KiTss.Rsp0 = (ULONG_PTR)BootStackTop;
    KiTss.IoMapBase = sizeof(KiTss);

    struct { USHORT Limit; ULONG_PTR Base; } __attribute__((packed)) gdtr = { sizeof(KiGdt) - 1, (ULONG_PTR)KiGdt };
    __asm__ volatile(
        "lgdt %0\n\t"
        "pushq $0x08\n\t"
        "leaq 1f(%%rip), %%rax\n\t"
        "pushq %%rax\n\t"
        "lretq\n"
        "1:\n\t"
        "mov $0x10, %%ax\n\t"
        "mov %%ax, %%ds\n\t"
        "mov %%ax, %%es\n\t"
        "mov %%ax, %%ss\n\t"
        "xor %%eax, %%eax\n\t"
        "mov %%ax, %%fs\n\t"
        "mov %%ax, %%gs\n\t"
        "mov $0x48, %%ax\n\t"
        "ltr %%ax\n\t"
        :: "m"(gdtr) : "rax", "memory");

    memset(&KiPcr, 0, sizeof(KiPcr));
    KiPcr.Self = &KiPcr;
    KiPcr.Irql = HIGH_LEVEL;
    KiPcr.Tss = &KiTss;
    InitializeListHead(&KiPcr.DpcListHead);
}

ULONG_PTR KiPx64KernelRsp;               /* the running thread's kernel stack (px64's syscall entry switches to it) */
VOID KiSetKernelStack(ULONG_PTR Esp0) { KiTss.Rsp0 = Esp0; KiPx64KernelRsp = Esp0; }
#else
VOID KiInitializeGdt(PVOID BootStackTop)
{
    KiGdt[0] = 0;
    KiGdt[KGDT_R0_CODE >> 3] = KiMakeDescriptor(0, 0xFFFFF, 0x9A, 0xC);
    KiGdt[KGDT_R0_DATA >> 3] = KiMakeDescriptor(0, 0xFFFFF, 0x92, 0xC);
    KiGdt[KGDT_R3_CODE >> 3] = KiMakeDescriptor(0, 0xFFFFF, 0xFA, 0xC);
    KiGdt[KGDT_R3_DATA >> 3] = KiMakeDescriptor(0, 0xFFFFF, 0xF2, 0xC);
    KiGdt[KGDT_TSS >> 3]     = KiMakeDescriptor((ULONG)&KiTss, sizeof(KiTss) - 1, 0x89, 0x0);
    KiGdt[KGDT_R0_PCR >> 3]  = KiMakeDescriptor((ULONG)&KiPcr, sizeof(KiPcr) - 1, 0x92, 0x4);
    KiGdt[KGDT_TLS >> 3]     = KiMakeDescriptor(0, 0xFFFFF, 0xF2, 0xC);
    KiGdt[KGDT_TEB >> 3]     = KiMakeDescriptor(0, 0xFFF, 0x92, 0x4);

    memset(&KiTss, 0, sizeof(KiTss));
    KiTss.Ss0 = KGDT_R0_DATA;
    KiTss.Esp0 = (ULONG)BootStackTop;
    KiTss.IoMapBase = sizeof(KiTss);

    struct { USHORT Limit; ULONG Base; } __attribute__((packed)) gdtr = { sizeof(KiGdt) - 1, (ULONG)KiGdt };
    __asm__ volatile(
        "lgdt %0\n\t"
        "ljmp $0x08, $1f\n"
        "1:\n\t"
        "mov $0x10, %%ax\n\t"
        "mov %%ax, %%ds\n\t"
        "mov %%ax, %%es\n\t"
        "mov %%ax, %%ss\n\t"
        "mov %%ax, %%gs\n\t"
        "mov $0x30, %%ax\n\t"
        "mov %%ax, %%fs\n\t"
        "mov $0x28, %%ax\n\t"
        "ltr %%ax\n\t"
        :: "m"(gdtr) : "eax", "memory");

    memset(&KiPcr, 0, sizeof(KiPcr));
    KiPcr.Self = &KiPcr;
    KiPcr.Irql = HIGH_LEVEL;
    KiPcr.Tss = &KiTss;
    InitializeListHead(&KiPcr.DpcListHead);
}

VOID KiSetKernelStack(ULONG_PTR Esp0) { KiTss.Esp0 = Esp0; }
#endif

/* POSIX threads' thread pointer: one GDT slot, rebased on every switch */
VOID KiSetTlsDescriptor(ULONG Base) { KiGdt[KGDT_TLS >> 3] = KiMakeDescriptor(Base, 0xFFFFF, 0xF2, 0xC); }

/* Windows programs' %fs: their thread's TEB (8 KB), rebased on every switch */
VOID KiSetTebDescriptor(ULONG Base) { KiGdt[KGDT_TEB >> 3] = KiMakeDescriptor(Base, 0x1FFF, 0x92, 0x4); }

VOID KeSetThreadTeb(PVOID Teb)
{
    PKTHREAD t = KeGetCurrentThread();
    ULONG f = KiDisableInterrupts();
    t->TebBase = (ULONG)(ULONG_PTR)Teb;
    if (Teb) {
        KiSetTebDescriptor((ULONG)(ULONG_PTR)Teb);
        __asm__ volatile("mov %0, %%fs" :: "r"((ULONG)KGDT_TEB) : "memory");
#ifdef __x86_64__
        /* 64-bit Windows programs find their TEB at gs:0 (KiSwapContext keeps it per thread) */
        __asm__ volatile("wrmsr" :: "c"(0xC0000101u), "a"((ULONG)(ULONG_PTR)Teb), "d"((ULONG)((ULONGLONG)(ULONG_PTR)Teb >> 32)) : "memory");
#endif
    } else {
#ifdef __x86_64__
        __asm__ volatile("mov %0, %%fs" :: "r"(0u) : "memory");
        __asm__ volatile("wrmsr" :: "c"(0xC0000101u), "a"(0u), "d"(0u) : "memory");
#else
        __asm__ volatile("mov %0, %%fs" :: "r"((ULONG)KGDT_R0_PCR) : "memory");
#endif
    }
    KiRestoreInterrupts(f);
}

#ifdef __x86_64__
static VOID KiWriteGate(ULONG Vector, ULONG_PTR Handler, UCHAR Type)
{
    ULONGLONG e = 0;
    e |= Handler & 0xFFFF;
    e |= (ULONGLONG)KGDT_R0_CODE << 16;
    e |= (ULONGLONG)Type << 40;
    e |= (ULONGLONG)((Handler >> 16) & 0xFFFF) << 48;
    KiIdt[Vector * 2] = e;
    KiIdt[Vector * 2 + 1] = Handler >> 32;
}
#else
static VOID KiWriteGate(ULONG Vector, ULONG_PTR Handler, UCHAR Type)
{
    ULONGLONG e = 0;
    e |= Handler & 0xFFFF;
    e |= (ULONGLONG)KGDT_R0_CODE << 16;
    e |= (ULONGLONG)Type << 40;
    e |= (ULONGLONG)(Handler >> 16) << 48;
    KiIdt[Vector] = e;
}
#endif

static VOID KiSetIdtEntry(ULONG Vector, ULONG_PTR Handler, UCHAR Dpl)
{
    KiWriteGate(Vector, Handler, 0x8E | (Dpl << 5));        /* present, interrupt gate */
}

/* a gate that doesn't go through the trap dispatcher (int 0x80 for POSIX programs) */
VOID KiSetIdtGate(ULONG Vector, ULONG_PTR Handler, BOOLEAN Trap)
{
    KiWriteGate(Vector, Handler, (Trap ? 0x8F : 0x8E) | (3 << 5));
}

VOID KiInitializeIdt(VOID)
{
    for (ULONG v = 0; v < 256; v++)
        KiSetIdtEntry(v, KiTrapStubTable[v], (v == 3 || v == 0x2E) ? 3 : 0);
    for (int i = 0; i < 16; i++)
        InitializeListHead(&KiIrqListHead[i]);
    struct { USHORT Limit; ULONG_PTR Base; } __attribute__((packed)) idtr = { sizeof(KiIdt) - 1, (ULONG_PTR)KiIdt };
    __asm__ volatile("lidt %0" :: "m"(idtr));
}

/* ------------------------------------------------------------ IRQL */
KIRQL KeGetCurrentIrql(VOID) { return KiPcr.Irql; }

VOID KeRaiseIrql(KIRQL NewIrql, PKIRQL OldIrql)
{
    KIRQL old = KiPcr.Irql;
    if (NewIrql >= DEVICE_LEVEL) _disable();
    KiPcr.Irql = NewIrql;
    *OldIrql = old;
}

KIRQL KeRaiseIrqlToDpcLevel(VOID)
{
    KIRQL old;
    KeRaiseIrql(DISPATCH_LEVEL, &old);
    return old;
}

/* Run DPCs and reschedule while there is pending dispatch-level work.
 * Called with interrupts disabled and IRQL below DISPATCH_LEVEL. */
VOID KiDispatchPending(VOID)
{
    KIRQL old = KiPcr.Irql;
    while (KiPcr.DpcPending || KiPcr.ReschedulePending) {
        KiPcr.Irql = DISPATCH_LEVEL;
        if (KiPcr.DpcPending) {
            _enable();
            KiRetireDpcList();
            _disable();
        }
        if (KiPcr.ReschedulePending) {
            KiPcr.ReschedulePending = 0;
            extern VOID KiSchedule(VOID);
            KiSchedule();
        }
        KiPcr.Irql = old;
    }
}

VOID KeLowerIrql(KIRQL NewIrql)
{
    _disable();
    KiPcr.Irql = NewIrql;
    if (NewIrql < DISPATCH_LEVEL)
        KiDispatchPending();
    if (NewIrql < DEVICE_LEVEL)
        _enable();
}

KIRQL KiAcquireDispatcherLock(VOID)
{
    KIRQL old = KiPcr.Irql;
    _disable();
    if (KiPcr.Irql < DISPATCH_LEVEL)
        KiPcr.Irql = DISPATCH_LEVEL;
    return old;
}

VOID KiReleaseDispatcherLock(KIRQL OldIrql)
{
    KeLowerIrql(OldIrql);
}

/* ------------------------------------------------------------ interrupt objects */
NTSTATUS IoConnectInterrupt(PKINTERRUPT *InterruptObject, PKSERVICE_ROUTINE ServiceRoutine,
                            PVOID ServiceContext, ULONG Irq)
{
    if (Irq >= 16 || Irq == 2 || !ServiceRoutine)
        return STATUS_INVALID_PARAMETER;
    PKINTERRUPT intr = ExAllocatePoolZero(NonPagedPool, sizeof(KINTERRUPT), 'tnIK');
    if (!intr) return STATUS_INSUFFICIENT_RESOURCES;
    intr->ServiceRoutine = ServiceRoutine;
    intr->ServiceContext = ServiceContext;
    intr->Irq = Irq;
    intr->Vector = PRIMARY_VECTOR_BASE + Irq;
    ULONG f = KiDisableInterrupts();
    InsertTailList(&KiIrqListHead[Irq], &intr->InterruptListEntry);
    intr->Connected = TRUE;
    KiRestoreInterrupts(f);
    HalEnableSystemInterrupt(Irq);
    if (InterruptObject) *InterruptObject = intr;
    return STATUS_SUCCESS;
}

VOID IoDisconnectInterrupt(PKINTERRUPT Interrupt)
{
    ULONG f = KiDisableInterrupts();
    RemoveEntryList(&Interrupt->InterruptListEntry);
    Interrupt->Connected = FALSE;
    if (IsListEmpty(&KiIrqListHead[Interrupt->Irq]))
        HalDisableSystemInterrupt(Interrupt->Irq);
    KiRestoreInterrupts(f);
    ExFreePool(Interrupt);
}

BOOLEAN KeSynchronizeExecution(PKINTERRUPT Interrupt, BOOLEAN (*Routine)(PVOID), PVOID Context)
{
    UNREFERENCED_PARAMETER(Interrupt);
    ULONG f = KiDisableInterrupts();
    BOOLEAN r = Routine(Context);
    KiRestoreInterrupts(f);
    return r;
}

ULONG KeGetInterruptCount(ULONG Irq) { return Irq < 16 ? KiIrqCount[Irq] : 0; }

static VOID KiDispatchIrq(ULONG Irq)
{
    if ((Irq == 7 || Irq == 15) && HalIsSpuriousInterrupt(Irq))
        return;
    KIRQL old = KiPcr.Irql;
    KiPcr.Irql = (Irq == 0) ? CLOCK_LEVEL : (KIRQL)(DEVICE_LEVEL + 15 - Irq);
    KiPcr.InterruptCount++;
    KiIrqCount[Irq]++;

    if (Irq == 0)
        KiClockInterrupt();
    BOOLEAN claimed = FALSE;
    for (PLIST_ENTRY e = KiIrqListHead[Irq].Flink; e != &KiIrqListHead[Irq]; e = e->Flink) {
        PKINTERRUPT intr = CONTAINING_RECORD(e, KINTERRUPT, InterruptListEntry);
        intr->Count++;
        if (intr->ServiceRoutine(intr, intr->ServiceContext)) claimed = TRUE;
    }
    /* Milestone 32: an interrupt storm - a level-triggered line that stays asserted with nobody
       answering it fires again as soon as it's acknowledged, and nothing else ever runs. Thousands
       unclaimed within a few clock ticks: the line is switched off, and the computer goes on. */
    if (Irq) {
        static ULONG unclaimed[16];
        static ULONGLONG since[16];
        ULONGLONG now = KeTickCount;
        if (claimed || now - since[Irq] > 50) { unclaimed[Irq] = 0; since[Irq] = now; }
        if (!claimed && ++unclaimed[Irq] >= 20000) {
            HalDisableSystemInterrupt(Irq);
            DbgPrint("Ke: IRQ %u fired %u times in %u ms with no driver answering: switched off\n",
                     Irq, unclaimed[Irq], (ULONG)(now - since[Irq]));
            unclaimed[Irq] = 0;
        }
    }
    HalEndOfInterrupt(Irq);
    KiPcr.Irql = old;
    if (old < DISPATCH_LEVEL)
        KiDispatchPending();
}

/* ------------------------------------------------------------ exceptions */
BOOLEAN (*KiProgramFaultHandler)(PKTRAP_FRAME Frame, ULONG Code, ULONG Address);
BOOLEAN (*KiShellFaultHandler)(PKTRAP_FRAME Tf, ULONG Code, ULONG_PTR Address);
/* Windows programs (apexwin/w32): faults become exceptions the program's handlers see, even in
   the API code it called; and an ending program's threads are stopped at the next clock tick */
BOOLEAN (*KiW32FaultHandler)(PKTRAP_FRAME Frame, ULONG Code, ULONG Address, BOOLEAN KernelCode);
VOID (*KiW32ClockHook)(PKTRAP_FRAME Frame);
#ifdef __x86_64__
/* 64-bit Linux programs (kernel/px64, Milestone 39): their memory comes in a page at a time */
BOOLEAN (*KiPx64FaultHandler)(PKTRAP_FRAME Frame, ULONG Code, ULONGLONG Address);
VOID (*KiPx64ClockHook)(PKTRAP_FRAME Frame);
/* 32-bit Windows programs on 64-bit ApexOS (apexwin/wow64.c): code segment 18h */
BOOLEAN (*KiWowFaultHandler)(PKTRAP_FRAME Frame, ULONG Code, ULONG Address);
VOID (*KiWowClockHook)(PKTRAP_FRAME Frame);
#endif

/* the kernel image, as its PE header says (it runs where it was linked) */
static BOOLEAN KiIsKernelCode(ULONG_PTR Eip)
{
    const ULONG base = 0x80100000;
    ULONG nt = base + *(PULONG)(ULONG_PTR)(base + 0x3C);
#ifdef __x86_64__
    if ((Eip >> 32) != 0xFFFFFFFFu && (Eip >> 32) != 0) return FALSE;      /* either mirror */
    Eip = (ULONG)Eip;
#endif
    return Eip >= base && Eip < base + *(PULONG)(ULONG_PTR)(nt + 0x50);
}

static VOID KiDispatchException(PKTRAP_FRAME Tf)
{
    static const ULONG codes[32] = {
        0xC0000094, 0x80000004, 0, 0x80000003, 0xC0000095, 0xC000008C, 0xC000001D, 0xC000008F,
        0, 0, 0, 0, 0xC00000FD, 0xC0000005, 0xC0000005, 0,
        0xC0000090, 0x80000002, 0, 0xC00002B5,
    };
#ifdef __x86_64__
    if (Tf->Vector < 20 && (codes[Tf->Vector] >= 0xC0000000 || ((Tf->Vector == 1 || Tf->Vector == 3) && (Tf->SegCs & 3) == 3)) &&
        Tf->Vector != 8 && KiPx64FaultHandler && KeGetCurrentThread()->Px64Thread && (Tf->Vector == 14 || !KiIsKernelCode(Tf->Rip)) &&
        KiPx64FaultHandler(Tf, codes[Tf->Vector], Tf->Vector == 14 ? __readcr2() : Tf->Rip))
        return;
    if (Tf->Vector < 20 && codes[Tf->Vector] >= 0xC0000000 && Tf->Vector != 8 && Tf->SegCs == 0x18 && KiWowFaultHandler &&
        KiWowFaultHandler(Tf, codes[Tf->Vector], Tf->Vector == 14 ? (ULONG)__readcr2() : (ULONG)Tf->Eip))
        return;
#endif
    if (Tf->Vector < 20 && codes[Tf->Vector] >= 0xC0000000 && Tf->Vector != 8 && KiW32FaultHandler &&
        KiW32FaultHandler(Tf, codes[Tf->Vector], Tf->Vector == 14 ? __readcr2() : Tf->Eip, KiIsKernelCode(Tf->Eip)))
        return;
    if (Tf->Vector < 20 && codes[Tf->Vector] >= 0xC0000000 && Tf->Vector != 8 && KiProgramFaultHandler &&
        !KiIsKernelCode(Tf->Eip) &&
        KiProgramFaultHandler(Tf, codes[Tf->Vector], Tf->Vector == 14 ? __readcr2() : Tf->Eip))
        return;
    /* the desktop's own code (a built-in program's window): the shell closes that program instead of stopping */
    if (Tf->Vector < 20 && codes[Tf->Vector] >= 0xC0000000 && Tf->Vector != 8 && KiShellFaultHandler &&
        KiIsKernelCode(Tf->Eip) && KiShellFaultHandler(Tf, codes[Tf->Vector], Tf->Vector == 14 ? __readcr2() : Tf->Eip))
        return;
    switch (Tf->Vector) {
    case 1:                     /* debug */
    case 3:                     /* breakpoint: report and continue */
        DbgPrint("*** Breakpoint at %p\n", Tf->Eip);
        return;
    case 2:
        DbgPrint("*** NMI received, ignored\n");
        return;
    case 14:
        KiBugCheckWithFrame(PAGE_FAULT_IN_NONPAGED_AREA, __readcr2(), Tf->ErrorCode & 2 ? 1 : 0,
                            Tf->Eip, Tf->ErrorCode, Tf);
    case 8:
        KiBugCheckWithFrame(UNEXPECTED_KERNEL_MODE_TRAP, 8, 0, Tf->Eip, 0, Tf);
    default:
        KiBugCheckWithFrame(KMODE_EXCEPTION_NOT_HANDLED,
                            codes[Tf->Vector] ? codes[Tf->Vector] : Tf->Vector,
                            Tf->Eip, Tf->ErrorCode, Tf->Vector, Tf);
    }
}

VOID KiInterruptDispatch(PKTRAP_FRAME Tf)
{
    ULONG v = Tf->Vector;
    if (v < 32)
        KiDispatchException(Tf);
    else if (v >= PRIMARY_VECTOR_BASE && v < PRIMARY_VECTOR_BASE + 16) {
        KiDispatchIrq(v - PRIMARY_VECTOR_BASE);
#ifdef __x86_64__
        if (v == PRIMARY_VECTOR_BASE && KiPx64ClockHook && KiPcr.Irql == PASSIVE_LEVEL && KeGetCurrentThread()->Px64Thread)
            KiPx64ClockHook(Tf);
        else if (v == PRIMARY_VECTOR_BASE && Tf->SegCs == 0x18 && KiWowClockHook && Tf->Eip < 0x80000000u && KiPcr.Irql == PASSIVE_LEVEL)
            KiWowClockHook(Tf);
        else
#endif
        if (v == PRIMARY_VECTOR_BASE && KiW32ClockHook && Tf->Eip < 0x80000000u && KiPcr.Irql == PASSIVE_LEVEL)
            KiW32ClockHook(Tf);
    }
    else
        DbgPrint("Ke: unexpected interrupt vector %x\n", v);
}
