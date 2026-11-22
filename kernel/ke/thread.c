/*
 * thread.c - kernel threads and the priority-based preemptive scheduler
 *
 * 32 priority levels with round-robin within a level, like NT. A thread runs
 * until it blocks, its quantum expires, or a higher-priority thread becomes
 * ready. All scheduling happens at DISPATCH_LEVEL with interrupts disabled.
 */
#include "ki.h"

#define KERNEL_STACK_SIZE   (16 * 1024)
#define DESKTOP_STACK_SIZE  (256 * 1024)     /* Milestone 31: QuickJS wants more than Duktape did */
#define THREAD_QUANTUM      10              /* clock ticks (ms) */

static LIST_ENTRY KiReadyQueue[32];
static ULONG KiReadySummary;
static LIST_ENTRY KiThreadListHead;
static LIST_ENTRY KiReaperListHead;
static ULONG KiNextThreadId = 4;
volatile ULONG KeStarvationBoosts;
extern volatile ULONGLONG KeTickCount;

#define STARVE_MS     3000                  /* a thread ready this long without running gets a turn */
#define STARVE_SCAN   250                   /* how often the ready queues are looked at (ticks) */
static KTHREAD KiIdleThreadObject;

VOID KiSchedule(VOID);

/* ---------------------------------------------------------------- FPU and SSE
   Every thread has its own x87/SSE registers: they're saved and restored on each switch
   (FXSAVE/FXRSTOR, or FNSAVE/FRSTOR on processors without them). Kernel code itself is
   built without floating point, so interrupts never touch them. */
BOOLEAN KeSseEnabled;
static BOOLEAN KiFxsr;
static UCHAR KiFpuTemplate[512] __attribute__((aligned(16)));
#define FPU_AREA(t) ((PUCHAR)(((ULONG_PTR)(t)->FpuArea + 15) & ~(ULONG_PTR)15))

VOID KiInitializeFpu(VOID)
{
    ULONG r[4];
    __cpuid(r, 1);
    KiFxsr = (r[3] >> 24) & 1;
    ULONG_PTR cr0 = __readcr0();
    cr0 &= ~((1u << 2) | (1u << 3));          /* EM, TS off */
    cr0 |= (1u << 1) | (1u << 5);             /* MP, NE on */
    __writecr0(cr0);
    if (KiFxsr) {
        ULONG_PTR cr4 = __readcr4();
        cr4 |= 1u << 9;                       /* OSFXSR */
        if ((r[3] >> 25) & 1) { cr4 |= 1u << 10; KeSseEnabled = TRUE; }   /* OSXMMEXCPT */
        __writecr4(cr4);
    }
    __asm__ volatile("fninit");
    if (KeSseEnabled) { ULONG mx = 0x1F80; __asm__ volatile("ldmxcsr %0" :: "m"(mx)); }
#ifdef __x86_64__
    __asm__ volatile("fxsave64 %0" : "=m"(KiFpuTemplate));
#else
    if (KiFxsr) __asm__ volatile("fxsave %0" : "=m"(KiFpuTemplate));
    else __asm__ volatile("fnsave %0; frstor %0" : "+m"(KiFpuTemplate));
#endif
    DbgPrint("Ke: FPU state per thread (%s)\n", KeSseEnabled ? "FXSAVE, SSE on" : KiFxsr ? "FXSAVE" : "FNSAVE");
}

static VOID KiSwitchFpu(PKTHREAD From, PKTHREAD To)
{
#ifdef __x86_64__
    __asm__ volatile("fxsave64 (%0)" :: "r"(FPU_AREA(From)) : "memory");
    __asm__ volatile("fxrstor64 (%0)" :: "r"(FPU_AREA(To)) : "memory");
#else
    if (KiFxsr) {
        __asm__ volatile("fxsave (%0)" :: "r"(FPU_AREA(From)) : "memory");
        __asm__ volatile("fxrstor (%0)" :: "r"(FPU_AREA(To)) : "memory");
    } else {
        __asm__ volatile("fnsave (%0)" :: "r"(FPU_AREA(From)) : "memory");
        __asm__ volatile("frstor (%0)" :: "r"(FPU_AREA(To)) : "memory");
    }
#endif
}

static VOID KiInitThreadHeader(PKTHREAD t, CHAR Priority, PCSTR Name)
{
    memcpy(FPU_AREA(t), KiFpuTemplate, 512);
    t->Header.Type = ThreadObject;
    t->Header.SignalState = 0;
    InitializeListHead(&t->Header.WaitListHead);
    KeInitializeTimer(&t->Timer);
    t->Priority = t->BasePriority = Priority;
    t->Quantum = THREAD_QUANTUM;
    t->ThreadId = KiNextThreadId;
    KiNextThreadId += 4;
    strncpy(t->Name, Name ? Name : "thread", sizeof(t->Name) - 1);
}

VOID KiInitializeScheduler(VOID)
{
    for (int i = 0; i < 32; i++)
        InitializeListHead(&KiReadyQueue[i]);
    InitializeListHead(&KiThreadListHead);
    InitializeListHead(&KiReaperListHead);
}

/* The boot stack becomes the idle thread's stack. */
PKTHREAD KiCreateIdleThread(PVOID StackTop)
{
    PKTHREAD t = &KiIdleThreadObject;
    memset(t, 0, sizeof(*t));
    KiInitThreadHeader(t, 0, "Idle");
    t->ThreadId = 0;
    t->StackBase = (PUCHAR)StackTop - KERNEL_STACK_SIZE;
    t->StackSize = KERNEL_STACK_SIZE;
    t->State = Running;
    InsertTailList(&KiThreadListHead, &t->ThreadListEntry);
    KiPcr.CurrentThread = t;
    KiPcr.IdleThread = t;
    return t;
}

PKTHREAD KeGetCurrentThread(VOID) { return KiPcr.CurrentThread; }

static VOID KiInsertReady(PKTHREAD t)
{
    if (t->State != Ready) t->ReadySince = KeTickCount;
    t->State = Ready;
    InsertTailList(&KiReadyQueue[(int)t->Priority], &t->ReadyListEntry);
    KiReadySummary |= 1u << t->Priority;
}

VOID KiReadyThread(PKTHREAD t)
{
    KiInsertReady(t);
    PKTHREAD cur = KiPcr.CurrentThread;
    if (cur == KiPcr.IdleThread || t->Priority > cur->Priority)
        KiPcr.ReschedulePending = 1;
}

static PKTHREAD KiSelectReadyThread(LONG MinPriority)
{
    if (!KiReadySummary) return NULL;
    LONG top = 31 - __builtin_clz(KiReadySummary);
    if (top < MinPriority) return NULL;
    PLIST_ENTRY e = RemoveHeadList(&KiReadyQueue[top]);
    if (IsListEmpty(&KiReadyQueue[top]))
        KiReadySummary &= ~(1u << top);
    return CONTAINING_RECORD(e, KTHREAD, ReadyListEntry);
}

static VOID KiSwitchTo(PKTHREAD Next)
{
    PKTHREAD cur = KiPcr.CurrentThread;
    Next->State = Running;
    if (Next == cur)
        return;
    KiPcr.CurrentThread = Next;
    KiPcr.ContextSwitches++;
    KiSetKernelStack((ULONG_PTR)Next->StackBase + Next->StackSize);
    KiSwitchFpu(cur, Next);
    if (Next->TlsBase) KiSetTlsDescriptor(Next->TlsBase);
    if (Next->TebBase) KiSetTebDescriptor(Next->TebBase);
    if (Next->AddressSpace) MiSwitchSpace(Next->AddressSpace);
    KiSwapContext(&cur->KernelStack, Next->KernelStack);
}

/* Preemption point: called from KiDispatchPending (IF=0, DISPATCH_LEVEL). */
VOID KiSchedule(VOID)
{
    PKTHREAD cur = KiPcr.CurrentThread;
    PKTHREAD next;

    if (cur == KiPcr.IdleThread) {
        next = KiSelectReadyThread(0);
        if (!next) return;
    } else if (cur->State == Running) {
        next = KiSelectReadyThread(cur->Quantum == 0 ? cur->Priority : cur->Priority + 1);
        if (!next) {
            if (cur->Quantum == 0) cur->Quantum = THREAD_QUANTUM;
            return;
        }
        cur->Quantum = THREAD_QUANTUM;
        KiInsertReady(cur);
    } else {
        next = KiSelectReadyThread(0);
        if (!next) next = KiPcr.IdleThread;
    }
    KiSwitchTo(next);
}

/* Block the current thread (state already set by the caller). */
NTSTATUS KiSwapThread(VOID)
{
    PKTHREAD cur = KiPcr.CurrentThread;
    cur->HogQuanta = 0;                             /* it waits: not hogging the processor */
    if (KiPcr.DpcRoutineActive)
        KeBugCheckEx(ATTEMPTED_SWITCH_FROM_DPC, (ULONG_PTR)cur, 0, 0, 0);
    PKTHREAD next = KiSelectReadyThread(0);
    if (!next) next = KiPcr.IdleThread;
    KiSwitchTo(next);
    return cur->WaitStatus;
}

/* The balance set, like NT's: a thread kept off the processor by busier, higher-priority ones
   gets one quantum at priority 15 once it has been ready for STARVE_MS, so nothing below the
   desktop starves. Threads already demoted for hogging (NoBoost) and real-time ones are left be. */
static VOID KiBalanceReady(VOID)
{
    ULONGLONG now = KeTickCount;
    for (int p = 1; p < 15; p++) {
        if (!(KiReadySummary & (1u << p))) continue;
        PLIST_ENTRY e = KiReadyQueue[p].Flink;
        while (e != &KiReadyQueue[p]) {
            PKTHREAD t = CONTAINING_RECORD(e, KTHREAD, ReadyListEntry);
            e = e->Flink;
            if (t->NoBoost || now - t->ReadySince < STARVE_MS) continue;
            RemoveEntryList(&t->ReadyListEntry);
            if (IsListEmpty(&KiReadyQueue[p])) KiReadySummary &= ~(1u << p);
            t->Priority = 15;
            t->Starved = TRUE;
            t->Quantum = THREAD_QUANTUM;
            InsertTailList(&KiReadyQueue[15], &t->ReadyListEntry);
            KiReadySummary |= 1u << 15;
            KeStarvationBoosts++;
            if (15 > KiPcr.CurrentThread->Priority) KiPcr.ReschedulePending = 1;
        }
    }
}

/* clock tick accounting (from the clock ISR, IF=0) */
VOID KiQuantumTick(VOID)
{
    PKTHREAD cur = KiPcr.CurrentThread;
    cur->CycleTicks++;
    if (cur == KiPcr.IdleThread) {
        if (KiReadySummary) KiPcr.ReschedulePending = 1;
        return;
    }
    if ((KeTickCount % STARVE_SCAN) == 0) KiBalanceReady();
    if (cur->Quantum && --cur->Quantum == 0) {
        if (cur->Starved) { cur->Starved = FALSE; cur->Priority = cur->BasePriority; }
        else if (cur->Priority > cur->BasePriority) cur->Priority--;     /* a wait boost wears off */
        /* A thread raised above the desktop (an audio feeder) has to wait now and then: one that runs
           three whole quanta in a row without waiting would freeze the desktop and the mouse, so it
           goes back to an ordinary program's priority, for good. */
        if (cur->HogQuanta < 255) cur->HogQuanta++;
        if (cur->BasePriority > 15 && cur->BasePriority < 24 && cur->HogQuanta >= 3) {
            cur->BasePriority = cur->Priority = THREAD_PRIORITY_NORMAL;
            cur->NoBoost = TRUE;
            KiPcr.ReschedulePending = 1;
        }
        if (KiReadySummary && (31 - __builtin_clz(KiReadySummary)) >= cur->Priority)
            KiPcr.ReschedulePending = 1;
        else
            cur->Quantum = THREAD_QUANTUM;
    }
}

/* ------------------------------------------------------------ creation */
VOID KiThreadStartup(VOID)
{
    PKTHREAD t = KiPcr.CurrentThread;
    KeLowerIrql(PASSIVE_LEVEL);
    t->StartRoutine(t->StartContext);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID KiReapThreads(VOID)
{
    for (;;) {
        ULONG f = KiDisableInterrupts();
        if (IsListEmpty(&KiReaperListHead)) { KiRestoreInterrupts(f); return; }
        PKTHREAD t = CONTAINING_RECORD(RemoveHeadList(&KiReaperListHead), KTHREAD, ReadyListEntry);
        KiRestoreInterrupts(f);
        ExFreePool(t->StackBase);
        /* the KTHREAD itself stays allocated: others may still hold a pointer to wait on it */
    }
}

NTSTATUS PsCreateSystemThread(PKTHREAD *ThreadOut, PKSTART_ROUTINE Start, PVOID Context,
                              CHAR Priority, PCSTR Name)
{
    KiReapThreads();
    PKTHREAD t = ExAllocatePoolZero(NonPagedPool, sizeof(KTHREAD), 'erhT');
    if (!t) return STATUS_INSUFFICIENT_RESOURCES;
    /* the Desktop thread runs the picture and MP3 decoders, which want big stack frames */
    /* the desktop (codecs, the game) and the web workers (TLS, page layout) need deep stacks */
    ULONG stackSize = Name && (!strcmp(Name, "Desktop") || !strncmp(Name, "Web", 3)) ? DESKTOP_STACK_SIZE : KERNEL_STACK_SIZE;
    PUCHAR stack = ExAllocatePoolWithTag(NonPagedPool, stackSize, 'ktSK');
    if (!stack) { ExFreePool(t); return STATUS_INSUFFICIENT_RESOURCES; }

    if (Priority < 1) Priority = 1;
    if (Priority > 31) Priority = 31;
    KiInitThreadHeader(t, Priority, Name);
    t->StackBase = stack;
    t->StackSize = stackSize;
    t->StartRoutine = Start;
    t->StartContext = Context;

#ifdef __x86_64__
    /* KiSwapContext's frame (amd64/trap.asm): FS, GS, their bases, RFLAGS, R15-R12, RBX, RBP */
    PULONG_PTR sp = (PULONG_PTR)(stack + stackSize);
    *--sp = 0;                                  /* fake frame */
    *--sp = 0;                                  /* alignment: the thunk starts 16-byte aligned */
    *--sp = (ULONG_PTR)KiThreadStartupThunk;    /* KiSwapContext "returns" here */
    for (int i = 0; i < 6; i++) *--sp = 0;      /* rbp, rbx, r12-r15 */
    *--sp = 0x00000002;                         /* rflags, IF=0 */
    *--sp = 0;                                  /* gs base */
    *--sp = 0;                                  /* fs base */
    *--sp = 0;                                  /* gs */
    *--sp = 0;                                  /* fs */
    t->KernelStack = (ULONG_PTR)sp;
#else
    PULONG sp = (PULONG)(stack + stackSize);
    *--sp = 0;                                  /* alignment / fake frame */
    *--sp = (ULONG)KiThreadStartupThunk;        /* KiSwapContext "returns" here */
    *--sp = 0;                                  /* ebp */
    *--sp = 0;                                  /* ebx */
    *--sp = 0;                                  /* esi */
    *--sp = 0;                                  /* edi */
    *--sp = 0x00000002;                         /* eflags, IF=0 */
    *--sp = KGDT_R0_DATA;                       /* gs */
    *--sp = KGDT_R0_PCR;                        /* fs */
    t->KernelStack = (ULONG)sp;
#endif

    KIRQL old = KiAcquireDispatcherLock();
    InsertTailList(&KiThreadListHead, &t->ThreadListEntry);
    KiReadyThread(t);
    KiReleaseDispatcherLock(old);

    if (ThreadOut) *ThreadOut = t;
    return STATUS_SUCCESS;
}

VOID PsTerminateSystemThread(NTSTATUS Status)
{
    PKTHREAD t = KiPcr.CurrentThread;
    KiAcquireDispatcherLock();
    t->State = Terminated;
    t->WaitStatus = Status;
    RemoveEntryList(&t->ThreadListEntry);
    InsertTailList(&KiReaperListHead, &t->ReadyListEntry);
    t->Header.SignalState = 1;
    KiWaitTest(&t->Header, 0);
    KiSwapThread();
    for (;;) __halt();          /* never resumed */
}

KPRIORITY KeSetPriorityThread(PKTHREAD Thread, KPRIORITY Priority)
{
    KIRQL old = KiAcquireDispatcherLock();
    KPRIORITY prev = Thread->Priority;
    if (Thread->State == Ready) {
        RemoveEntryList(&Thread->ReadyListEntry);
        if (IsListEmpty(&KiReadyQueue[prev])) KiReadySummary &= ~(1u << prev);
        Thread->Priority = (CHAR)Priority;
        KiReadyThread(Thread);
    } else {
        Thread->Priority = (CHAR)Priority;
        if (Thread == KiPcr.CurrentThread && KiReadySummary &&
            (31 - __builtin_clz(KiReadySummary)) > Priority)
            KiPcr.ReschedulePending = 1;
    }
    Thread->BasePriority = (CHAR)Priority;
    KiReleaseDispatcherLock(old);
    return prev;
}

VOID KeYieldExecution(VOID)
{
    KIRQL old = KiAcquireDispatcherLock();
    PKTHREAD cur = KiPcr.CurrentThread;
    cur->Quantum = 0;
    KiPcr.ReschedulePending = 1;
    KiReleaseDispatcherLock(old);
}

ULONG KeEnumerateThreads(PKTHREAD *Array, ULONG Max)
{
    ULONG n = 0;
    ULONG f = KiDisableInterrupts();
    for (PLIST_ENTRY e = KiThreadListHead.Flink; e != &KiThreadListHead; e = e->Flink) {
        if (n < Max) Array[n] = CONTAINING_RECORD(e, KTHREAD, ThreadListEntry);
        n++;
    }
    KiRestoreInterrupts(f);
    return n;
}

ULONG KeSnapshotThreads(THREAD_SNAPSHOT *Out, ULONG Max)
{
    ULONG n = 0;
    ULONG f = KiDisableInterrupts();
    for (PLIST_ENTRY e = KiThreadListHead.Flink; e != &KiThreadListHead && n < Max; e = e->Flink) {
        PKTHREAD t = CONTAINING_RECORD(e, KTHREAD, ThreadListEntry);
        if (t->State == Terminated) continue;
        THREAD_SNAPSHOT *o = &Out[n++];
        o->ThreadId = t->ThreadId;
        memcpy(o->Name, t->Name, sizeof(o->Name));
        o->Name[sizeof(o->Name) - 1] = 0;
        o->State = t->State;
        o->Priority = t->Priority;
        o->Idle = t == KiPcr.IdleThread;
        o->CycleTicks = t->CycleTicks;
        o->StackSize = t->StackSize;
    }
    KiRestoreInterrupts(f);
    return n;
}

/* ------------------------------------------------------------ idle loop */
extern volatile ULONG KiIdleMwait;          /* hal/cpupower.c (Milestone 36) */
VOID KiIdleLoop(VOID)
{
    for (;;) {
        _disable();
        if (KiReadySummary || KiPcr.DpcPending) {
            KiPcr.ReschedulePending = 1;
            KiDispatchPending();
        }
        ULONG hint = KiIdleMwait;
        if (hint) {                              /* a deeper C-state: an interrupt (or work being queued) wakes it */
            __asm__ volatile("monitor" :: "a"((PVOID)&KiReadySummary), "c"(0), "d"(0) : "memory");
            if (!KiReadySummary && !KiPcr.DpcPending) __asm__ volatile("sti; mwait" :: "a"(hint - 1), "c"(0) : "memory");
            else _enable();
        } else
            __asm__ volatile("sti; hlt");
    }
}
