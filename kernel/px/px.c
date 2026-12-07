/*
 * px.c - the POSIX subsystem: processes, threads, memory, futexes, time and the
 * system call dispatcher. See px.h.
 */
#include "pxp.h"

static LIST_ENTRY PxProcesses = { &PxProcesses, &PxProcesses };
static FAST_MUTEX PxListLock;
static BOOLEAN PxInitialized;
static ULONG PxNextPid = 100;
static LONG PxNextTid = 1000;
#define InterlockedIncrement(p) __sync_add_and_fetch((p), 1)

/* the reaper: frees what a process leaves behind once all its threads have ended */
static LIST_ENTRY PxReapList = { &PxReapList, &PxReapList };
static KEVENT PxReapEvent;

#define MAX_CALLBACKS 8
static struct { PX_EXIT_CALLBACK Fn; PVOID Ctx; } PxCallbacks[MAX_CALLBACKS];

extern VOID PxInt80Entry(VOID);
extern VOID PxRunOnStack(PVOID Func, PVOID Arg, PVOID StackTop);

static VOID PxReaper(PVOID Ctx);

static BOOLEAN PxProgramFault(PKTRAP_FRAME Tf, ULONG Code, ULONG Address);
/* ke/interrupt.c: a fault outside the kernel's own code goes here first; TRUE if it took it */
extern BOOLEAN (*KiProgramFaultHandler)(PKTRAP_FRAME Frame, ULONG Code, ULONG Address);

static VOID PxInitialize(VOID)
{
    if (PxInitialized) return;
    PxInitialized = TRUE;
    ExInitializeFastMutex(&PxListLock);
    KeInitializeEvent(&PxReapEvent, SynchronizationEvent, FALSE);
    KiSetIdtGate(0x80, (ULONG_PTR)PxInt80Entry, TRUE);
    PsCreateSystemThread(NULL, PxReaper, NULL, 9, "PxReaper");
    KiProgramFaultHandler = PxProgramFault;
}

PPX_THREAD PxpCurrentThread(VOID) { return (PPX_THREAD)KeGetCurrentThread()->PxThread; }

ULONG PxCurrentProcessId(VOID)
{
    PPX_THREAD t = PxpCurrentThread();
    return t ? t->Process->Pid : 0;
}

LONG PxpErrno(NTSTATUS St)
{
    switch (St) {
    case STATUS_OBJECT_NAME_NOT_FOUND: case STATUS_OBJECT_PATH_NOT_FOUND: case STATUS_NO_SUCH_FILE: return -PX_ENOENT;
    case STATUS_OBJECT_NAME_COLLISION: return -PX_EEXIST;
    case STATUS_ACCESS_DENIED: return -PX_EACCES;
    case STATUS_FILE_IS_A_DIRECTORY: return -PX_EISDIR;
    case STATUS_NOT_A_DIRECTORY: return -PX_ENOTDIR;
    case STATUS_DIRECTORY_NOT_EMPTY: return -PX_ENOTEMPTY;
    case STATUS_DISK_FULL: return -PX_ENOSPC;
    case STATUS_MEDIA_WRITE_PROTECTED: return -PX_EROFS;
    case STATUS_INSUFFICIENT_RESOURCES: return -PX_ENOMEM;
    case STATUS_INVALID_PARAMETER: return -PX_EINVAL;
    case STATUS_TIMEOUT: return -PX_ETIMEDOUT;
    default: return -PX_EIO;
    }
}

VOID PxRegisterExitCallback(PX_EXIT_CALLBACK Callback, PVOID Context)
{
    for (int i = 0; i < MAX_CALLBACKS; i++)
        if (!PxCallbacks[i].Fn) { PxCallbacks[i].Fn = Callback; PxCallbacks[i].Ctx = Context; return; }
}

static PPX_PROCESS PxFind(ULONG Pid)
{
    for (PLIST_ENTRY e = PxProcesses.Flink; e != &PxProcesses; e = e->Flink) {
        PPX_PROCESS p = CONTAINING_RECORD(e, PX_PROCESS, Link);
        if (p->Pid == Pid) return p;
    }
    return NULL;
}

BOOLEAN PxIsProcessRunning(ULONG Pid)
{
    if (!PxInitialized) return FALSE;
    ExAcquireFastMutex(&PxListLock);
    PPX_PROCESS p = PxFind(Pid);
    BOOLEAN r = p && !p->Exiting;
    ExReleaseFastMutex(&PxListLock);
    return r;
}

ULONG PxEnumerateProcesses(PX_PROCESS_INFO *Out, ULONG Max)
{
    if (!PxInitialized) return 0;
    ULONG n = 0;
    ExAcquireFastMutex(&PxListLock);
    for (PLIST_ENTRY e = PxProcesses.Flink; e != &PxProcesses && n < Max; e = e->Flink) {
        PPX_PROCESS p = CONTAINING_RECORD(e, PX_PROCESS, Link);
        Out[n].Pid = p->Pid;
        strncpy(Out[n].Name, p->Name, sizeof(Out[n].Name) - 1);
        Out[n].Name[sizeof(Out[n].Name) - 1] = 0;
        Out[n].Threads = p->ThreadCount;
        Out[n].MemoryKB = (p->MappedPages + p->MainStackPages) * 4;
        n++;
    }
    ExReleaseFastMutex(&PxListLock);
    return n;
}

/* ------------------------------------------------------------ time */
ULONGLONG PxpNowNs(BOOLEAN Monotonic)
{
    ULONGLONG ns = KeQueryInterruptTimeNs();          /* the PM timer: steady even when the VM is busy */
    static ULONGLONG last;
    if (ns < last) ns = last;
    last = ns;
    if (Monotonic) return ns;
    LARGE_INTEGER now;
    KeQuerySystemTime(&now);                    /* 100 ns since 1601 */
    ULONGLONG unix100 = (ULONGLONG)now.QuadPart - 116444736000000000ULL;
    return unix100 * 100ULL + ns % 1000000ULL;
}

static VOID PxSleepNs(ULONGLONG Ns)
{
    if (!Ns) { KeYieldExecution(); return; }
    LARGE_INTEGER t;
    t.QuadPart = -(LONGLONG)((Ns + 99) / 100);
    if (t.QuadPart > -10000) t.QuadPart = -10000;    /* at least a tick */
    KeDelayExecutionThread(KernelMode, FALSE, &t);
}

/* ------------------------------------------------------------ futexes
   The list is kept at DISPATCH_LEVEL, not with interrupts off: KeSetEvent turns interrupts
   back on and may switch threads, and a waiter that ran then could leave (and the program
   free the stack its PX_WAITER is on) while the list was being walked. */
typedef struct _PX_WAITER { LIST_ENTRY Link; PLONG Addr; KEVENT Event; BOOLEAN Woken; ULONG Pid; } PX_WAITER;
static LIST_ENTRY PxFutexList = { &PxFutexList, &PxFutexList };

static LONG PxFutexWait(PLONG Addr, LONG Val, LONGLONG TimeoutNs)
{
    Addr = PXP(Addr);
    PX_WAITER w;
    KeInitializeEvent(&w.Event, NotificationEvent, FALSE);
    w.Addr = Addr;
    w.Woken = FALSE;
    w.Pid = PxCurrentProcessId();
    (VOID)*(volatile LONG *)Addr;                   /* a bad address faults here, where the program can crash */
    KIRQL f; KeRaiseIrql(DISPATCH_LEVEL, &f);
    if (*(volatile LONG *)Addr != Val) { KeLowerIrql(f); return -PX_EAGAIN; }
    InsertTailList(&PxFutexList, &w.Link);
    KeLowerIrql(f);
    NTSTATUS st;
    if (TimeoutNs >= 0) {
        LARGE_INTEGER t;
        t.QuadPart = -(TimeoutNs / 100);
        if (t.QuadPart > -1) t.QuadPart = -1;
        st = KeWaitForSingleObject(&w.Event, Executive, KernelMode, FALSE, &t);
    } else st = KeWaitForSingleObject(&w.Event, Executive, KernelMode, FALSE, NULL);
    KeRaiseIrql(DISPATCH_LEVEL, &f);
    if (!w.Woken) RemoveEntryList(&w.Link);
    BOOLEAN woken = w.Woken;
    KeLowerIrql(f);
    if (woken) return 0;
    return st == STATUS_TIMEOUT ? -PX_ETIMEDOUT : -PX_EINTR;
}

VOID PxpFutexWake(PLONG Addr, LONG Count)
{
    Addr = PXP(Addr);
    KIRQL f; KeRaiseIrql(DISPATCH_LEVEL, &f);
    LONG n = 0;
    for (PLIST_ENTRY e = PxFutexList.Flink; e != &PxFutexList && n < Count;) {
        PX_WAITER *w = CONTAINING_RECORD(e, PX_WAITER, Link);
        e = e->Flink;
        if (w->Addr == Addr) {
            RemoveEntryList(&w->Link);
            w->Woken = TRUE;
            KeSetEvent(&w->Event, 0, FALSE);
            n++;
        }
    }
    KeLowerIrql(f);
}

static LONG PxFutexWakeCount(PLONG Addr, LONG Count)
{
    Addr = PXP(Addr);
    KIRQL f; KeRaiseIrql(DISPATCH_LEVEL, &f);
    LONG n = 0;
    for (PLIST_ENTRY e = PxFutexList.Flink; e != &PxFutexList && n < Count;) {
        PX_WAITER *w = CONTAINING_RECORD(e, PX_WAITER, Link);
        e = e->Flink;
        if (w->Addr == Addr) { RemoveEntryList(&w->Link); w->Woken = TRUE; KeSetEvent(&w->Event, 0, FALSE); n++; }
    }
    KeLowerIrql(f);
    return n;
}

/* wakes every waiter of a process that is ending, so its threads notice */
static VOID PxWakeProcess(ULONG Pid)
{
    KIRQL f; KeRaiseIrql(DISPATCH_LEVEL, &f);
    for (PLIST_ENTRY e = PxFutexList.Flink; e != &PxFutexList;) {
        PX_WAITER *w = CONTAINING_RECORD(e, PX_WAITER, Link);
        e = e->Flink;
        if (w->Pid == Pid) { RemoveEntryList(&w->Link); w->Woken = TRUE; KeSetEvent(&w->Event, 0, FALSE); }
    }
    KeLowerIrql(f);
}

/* ------------------------------------------------------------ memory */
static BOOLEAN PxAddRegion(PPX_PROCESS P, PUCHAR Base, ULONG Pages)
{
    if (P->RegionCount == P->RegionCap) {
        ULONG cap = P->RegionCap ? P->RegionCap * 2 : 64;
        PX_REGION *r = ExAllocatePoolWithTag(NonPagedPool, cap * sizeof(PX_REGION), 'rgxP');
        if (!r) return FALSE;
        if (P->Regions) { memcpy(r, P->Regions, P->RegionCount * sizeof(PX_REGION)); ExFreePool(P->Regions); }
        P->Regions = r;
        P->RegionCap = cap;
    }
    P->Regions[P->RegionCount].Base = Base;
    P->Regions[P->RegionCount].Pages = Pages;
    P->RegionCount++;
    P->MappedPages += Pages;
    return TRUE;
}

static PX_REGION *PxFindRegion(PPX_PROCESS P, PUCHAR Addr)
{
    for (ULONG i = 0; i < P->RegionCount; i++) {
        PX_REGION *r = &P->Regions[i];
        if (Addr >= r->Base && Addr < r->Base + r->Pages * PAGE_SIZE) return r;
    }
    return NULL;
}

static LONG PxMmap(PPX_PROCESS P, PUCHAR Addr, ULONG Len, ULONG Prot, ULONG Flags, LONG Fd, ULONGLONG Off)
{
    Addr = PXP(Addr);
    if (!Len) return -PX_EINVAL;
    ULONG pages = (Len + PAGE_SIZE - 1) / PAGE_SIZE;
    ExAcquireFastMutex(&P->Lock);
    if ((Flags & 0x10) && Addr) {                   /* MAP_FIXED inside something already mapped: reuse it */
        PX_REGION *r = PxFindRegion(P, Addr);
        if (r && Addr + pages * PAGE_SIZE <= r->Base + r->Pages * PAGE_SIZE) {
            ExReleaseFastMutex(&P->Lock);
            if (Flags & 0x20) memset(Addr, 0, pages * PAGE_SIZE);
            return (LONG)Addr;
        }
        ExReleaseFastMutex(&P->Lock);
        return -PX_ENOMEM;
    }
    PUCHAR va = MiAllocatePages(pages);
    if (!va || !PxAddRegion(P, va, pages)) {
        if (va) MiFreePages(va, pages);
        ExReleaseFastMutex(&P->Lock);
        DbgPrint("Px: [%u] out of memory mapping %u KB\n", P->Pid, pages * 4);
        return -PX_ENOMEM;
    }
    ExReleaseFastMutex(&P->Lock);
    memset(va, 0, pages * PAGE_SIZE);
    if (!(Flags & 0x20)) {                           /* a file mapping: a private copy of the file */
        PX_FILE *f = PxpGetFile(P, Fd);
        if (!f || f->Type != FD_FILE) { if (f) PxpRelease(f); return -PX_EBADF; }
        LARGE_INTEGER o;
        o.QuadPart = (LONGLONG)Off;
        ULONG got = 0;
        ZwReadFile(f->Handle, va, Len, &o, &got);
        PxpRelease(f);
    }
    UNREFERENCED_PARAMETER(Prot);
    return (LONG)va;
}

static LONG PxMunmap(PPX_PROCESS P, PUCHAR Addr, ULONG Len)
{
    Addr = PXP(Addr);
    ULONG pages = (Len + PAGE_SIZE - 1) / PAGE_SIZE;
    if ((ULONG_PTR)Addr & (PAGE_SIZE - 1)) return -PX_EINVAL;
    ExAcquireFastMutex(&P->Lock);
    for (ULONG i = 0; i < P->RegionCount && pages; i++) {
        PX_REGION *r = &P->Regions[i];
        PUCHAR end = r->Base + r->Pages * PAGE_SIZE;
        if (Addr < r->Base || Addr >= end) continue;
        ULONG first = (ULONG)(Addr - r->Base) / PAGE_SIZE;
        ULONG n = MIN(pages, r->Pages - first);
        /* a thread freeing the stack it is running on (musl's __unmapself) keeps it until it ends */
        ULONG esp;
        __asm__ volatile("mov %%esp, %0" : "=r"(esp));
        if (esp >= (ULONG)(r->Base + first * PAGE_SIZE) && esp < (ULONG)(r->Base + (first + n) * PAGE_SIZE)) break;
        MiFreePages(r->Base + first * PAGE_SIZE, n);
        P->MappedPages -= n;
        if (first == 0 && n == r->Pages) {
            P->Regions[i] = P->Regions[--P->RegionCount];
        } else if (first == 0) {
            r->Base += n * PAGE_SIZE; r->Pages -= n;
        } else if (first + n == r->Pages) {
            r->Pages = first;
        } else {
            PUCHAR tail = r->Base + (first + n) * PAGE_SIZE;
            ULONG tailPages = r->Pages - first - n;
            r->Pages = first;
            P->MappedPages -= tailPages;            /* PxAddRegion counts it again */
            PxAddRegion(P, tail, tailPages);
        }
        break;
    }
    ExReleaseFastMutex(&P->Lock);
    return 0;
}

static LONG PxMremap(PPX_PROCESS P, PUCHAR Old, ULONG OldLen, ULONG NewLen, ULONG Flags)
{
    Old = PXP(Old);
    ULONG oldPages = (OldLen + PAGE_SIZE - 1) / PAGE_SIZE, newPages = (NewLen + PAGE_SIZE - 1) / PAGE_SIZE;
    if (newPages <= oldPages) {
        if (newPages < oldPages) PxMunmap(P, Old + newPages * PAGE_SIZE, (oldPages - newPages) * PAGE_SIZE);
        return (LONG)Old;
    }
    if (!(Flags & 1)) return -PX_ENOMEM;            /* MREMAP_MAYMOVE */
    LONG n = PxMmap(P, NULL, NewLen, 3, 0x22, -1, 0);
    if (n < 0 && n > -4096) return n;
    memcpy((PVOID)n, Old, OldLen);
    PxMunmap(P, Old, OldLen);
    return n;
}

/* ------------------------------------------------------------ threads */
static VOID PxThreadExit(LONG Code, BOOLEAN Group) DECLSPEC_NORETURN;

static VOID PxThreadStart(PVOID Ctx)
{
    PPX_THREAD t = Ctx;
    PKTHREAD k = KeGetCurrentThread();
    k->PxThread = t;
    k->TlsBase = t->TlsBase;
    if (k->TlsBase) {
        KiSetTlsDescriptor(k->TlsBase);
        __asm__ volatile("mov %0, %%gs" :: "r"((ULONG)(KGDT_TLS | 3)));
    }
    PxRunOnStack(t->Func, t->Arg, t->Stack);
}

VOID PxStackReturned(LONG Code)
{
    PPX_THREAD t = PxpCurrentThread();
    PxThreadExit(Code, t->Main);
}

static PPX_THREAD PxNewThread(PPX_PROCESS P)
{
    PPX_THREAD t = ExAllocatePoolZero(NonPagedPool, sizeof(PX_THREAD), 'rhxP');
    if (!t) return NULL;
    t->Process = P;
    t->Tid = InterlockedIncrement(&PxNextTid);
    return t;
}

LONG PxCloneThread(PVOID Func, PVOID Stack, PVOID Arg, PLONG ParentTid, PVOID Tls, PLONG ChildTid, ULONG Flags)
{
    PPX_THREAD cur = PxpCurrentThread();
    if (!cur) return -PX_EINVAL;
    PPX_PROCESS P = cur->Process;
    if (P->Exiting) return -PX_EAGAIN;
    PPX_THREAD t = PxNewThread(P);
    if (!t) return -PX_ENOMEM;
    t->Func = Func;
    t->Arg = Arg;
    t->Stack = (PVOID)((ULONG_PTR)Stack & ~15u);
    if (Flags & 0x00200000) t->ClearTid = PXP(ChildTid);       /* CLONE_CHILD_CLEARTID */
    if ((Flags & 0x00100000) && ParentTid) *ParentTid = t->Tid;  /* CLONE_PARENT_SETTID */
    t->TlsBase = (Flags & 0x00080000) ? (ULONG)Tls : KeGetCurrentThread()->TlsBase;   /* CLONE_SETTLS */
    CHAR name[24];
    _snprintf(name, sizeof(name), "%.12s:%d", P->Name, t->Tid);
    ExAcquireFastMutex(&P->Lock);
    InsertTailList(&P->Threads, &t->Link);
    P->ThreadCount++;
    ExReleaseFastMutex(&P->Lock);
    PKTHREAD k;
    /* the thread pointer has to be in place before the thread first runs */
    NTSTATUS st = PsCreateSystemThread(&k, PxThreadStart, t, 8, name);
    if (!NT_SUCCESS(st)) {
        ExAcquireFastMutex(&P->Lock);
        RemoveEntryList(&t->Link);
        P->ThreadCount--;
        ExReleaseFastMutex(&P->Lock);
        ExFreePool(t);
        return -PX_EAGAIN;
    }
    t->Thread = k;
    return t->Tid;
}

/* A thread ends on its own kernel stack, never on the program's: once its tid is cleared and
   pthread_join wakes, the program may free the stack the thread was running on (and anything
   still on it, such as where the thread's switch frame is saved, would be overwritten). */
ULONG PxCrashStack(VOID);
extern VOID PxCallOnStack(PVOID Fn, ULONG_PTR A, ULONG_PTR B, ULONG_PTR Stack) DECLSPEC_NORETURN;
static VOID PxThreadExitNow(LONG Code, BOOLEAN Group) DECLSPEC_NORETURN;

static VOID PxThreadExit(LONG Code, BOOLEAN Group)
{
    PKTHREAD k = KeGetCurrentThread();
    ULONG sp = (ULONG)(ULONG_PTR)__builtin_frame_address(0), base = (ULONG)(ULONG_PTR)k->StackBase;
    if (sp >= base && sp < base + k->StackSize) PxThreadExitNow(Code, Group);
    PxCallOnStack((PVOID)PxThreadExitNow, (ULONG_PTR)(LONG_PTR)Code, Group, PxCrashStack());
}

static VOID PxThreadExitNow(LONG Code, BOOLEAN Group)
{
    PPX_THREAD t = PxpCurrentThread();
    PPX_PROCESS P = t->Process;
    if (Group && !P->Exiting) {
        P->Exiting = TRUE;
        P->ExitCode = Code;
        DbgPrint("Px: [%u] %s exited with code %d\n", P->Pid, P->Name, Code);
        PxWakeProcess(P->Pid);
    }
    if (t->ClearTid) {
        *t->ClearTid = 0;
        PxpFutexWake(t->ClearTid, 0x7FFFFFFF);
    }
    ExAcquireFastMutex(&P->Lock);
    RemoveEntryList(&t->Link);
    BOOLEAN last = --P->ThreadCount == 0;
    if (P->DeadCount < ARRAYSIZE(P->Dead)) P->Dead[P->DeadCount++] = KeGetCurrentThread();
    ExReleaseFastMutex(&P->Lock);
    KeGetCurrentThread()->PxThread = NULL;
    ExFreePool(t);
    if (last) {
        if (!P->Exiting) { P->Exiting = TRUE; P->ExitCode = Code; DbgPrint("Px: [%u] %s ended (code %d)\n", P->Pid, P->Name, Code); }
        ExAcquireFastMutex(&PxListLock);
        RemoveEntryList(&P->Link);                  /* off the process list: the reaper owns it now */
        ExReleaseFastMutex(&PxListLock);
        ULONG f = KiDisableInterrupts();
        InsertTailList(&PxReapList, &P->Link);
        KiRestoreInterrupts(f);
        KeSetEvent(&PxReapEvent, 0, FALSE);
    }
    /* this thread's %gs must not point at memory that is about to be freed */
    __asm__ volatile("mov %0, %%gs" :: "r"((ULONG)KGDT_R0_DATA));
    KeGetCurrentThread()->TlsBase = 0;
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* ------------------------------------------------------------ crashes
   A program that faults (a bad pointer, a jump into nowhere, a division by zero) ends,
   like on any other system, instead of stopping ApexOS. The trap returns into PxCrashStub
   (pxentry.asm), which moves to the thread's own kernel stack and calls PxCrashed. */
VOID PxCrashStub(VOID);
void ApexMessageBox(int h, const char *Title, const char *Text);

ULONG PxCrashStack(VOID)
{
    PKTHREAD k = KeGetCurrentThread();
    return ((ULONG)k->StackBase + k->StackSize - 1024) & ~15u;
}

static BOOLEAN PxProgramFault(PKTRAP_FRAME Tf, ULONG Code, ULONG Address)
{
    PPX_THREAD t = PxpCurrentThread();
    if (!t || KeGetCurrentIrql() > APC_LEVEL) return FALSE;
    t->CrashCode = Code;
    t->CrashAddress = Address;
    t->CrashEip = (ULONG)Tf->Eip;
#ifdef __x86_64__
    Tf->Rip = (ULONG_PTR)PxCrashStub;               /* 64-bit code: out of compatibility mode */
    Tf->SegCs = 0x08;
#else
    Tf->Eip = (ULONG)PxCrashStub;
#endif
    Tf->EFlags &= ~0x400u;                          /* DF clear, as C code wants */
    return TRUE;
}

VOID PxCrashed(VOID)
{
    PPX_THREAD t = PxpCurrentThread();
    PPX_PROCESS P = t->Process;
    ULONG base = (ULONG)P->ImageBase;
    PCSTR what = t->CrashCode == 0xC0000005 ? "access violation" : t->CrashCode == 0xC0000094 ? "division by zero" :
                 t->CrashCode == 0xC000001D ? "illegal instruction" : t->CrashCode == 0xC00000FD ? "stack overflow" : "exception";
    DbgPrint("Px: [%u] %s crashed (thread %d): %s %08x at %08x (image+%x), address %08x\n", P->Pid, P->Name, t->Tid,
             what, t->CrashCode, t->CrashEip, t->CrashEip - base, t->CrashAddress);
    BOOLEAN first = FALSE;
    ExAcquireFastMutex(&PxListLock);
    if (!P->Crashed && !P->Exiting) { P->Crashed = first = TRUE; P->Exiting = TRUE; P->ExitCode = (LONG)t->CrashCode; }
    ExReleaseFastMutex(&PxListLock);
    if (first) {
        PxWakeProcess(P->Pid);
        CHAR text[300];
        _snprintf(text, sizeof(text), "%s has stopped working.\n\nA problem (%s at %08x, offset %x) caused the program "
                  "to stop. Anything it hadn't saved is lost.", P->Name, what, t->CrashEip, t->CrashEip - base);
        ApexMessageBox(0, P->Name, text);
    }
    PxThreadExit((LONG)t->CrashCode, TRUE);
}

VOID PxTerminateProcess(ULONG Pid, LONG ExitCode)
{
    ExAcquireFastMutex(&PxListLock);
    PPX_PROCESS p = PxFind(Pid);
    if (p && !p->Exiting) {
        p->Exiting = TRUE;
        p->ExitCode = ExitCode;
        PxWakeProcess(Pid);
    }
    ExReleaseFastMutex(&PxListLock);
}

static VOID PxReaper(PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    for (;;) {
        KeWaitForSingleObject(&PxReapEvent, Executive, KernelMode, FALSE, NULL);
        for (;;) {
            ULONG f = KiDisableInterrupts();
            if (IsListEmpty(&PxReapList)) { KiRestoreInterrupts(f); break; }
            PPX_PROCESS P = CONTAINING_RECORD(RemoveHeadList(&PxReapList), PX_PROCESS, Link);
            KiRestoreInterrupts(f);
            /* let every thread finish leaving before its stack goes */
            for (ULONG i = 0; i < P->DeadCount; i++)
                KeWaitForSingleObject(P->Dead[i], Executive, KernelMode, FALSE, NULL);
            for (int i = 0; i < MAX_CALLBACKS; i++) if (PxCallbacks[i].Fn) PxCallbacks[i].Fn(PxCallbacks[i].Ctx, P->Pid);
            PxpCloseAll(P);
            for (ULONG i = 0; i < P->RegionCount; i++) MiFreePages(P->Regions[i].Base, P->Regions[i].Pages);
            if (P->Regions) ExFreePool(P->Regions);
            if (P->MainStack) MiFreePages(P->MainStack, P->MainStackPages);
            if (P->ImageBase) LdrUnloadProgram(P->ImageBase);
            DbgPrint("Px: [%u] %s cleaned up\n", P->Pid, P->Name);
            ExFreePool(P);
        }
    }
}

/* the main thread: the Linux initial stack, then the C runtime */
#define MAIN_STACK_PAGES 2048           /* 8 MB, like Linux's default */

static PUCHAR PxPush(PUCHAR *Sp, const VOID *Data, ULONG Len)
{
    *Sp -= Len;
    memcpy(*Sp, Data, Len);
    return *Sp;
}

#ifdef __x86_64__
extern ULONG PxWowSyscallStub;      /* pxwow.c: 32-bit programs' way in */
BOOLEAN PxWowInitialize(VOID);
#define PX_SYSINFO PxWowSyscallStub
#else
#define PX_SYSINFO PxSystemCallEntry
#endif

NTSTATUS PxStartProgram(PAPEX_PROGRAM_ARGS Args, PX_CRT_START CrtStart, PVOID Phdr, ULONG Phnum)
{
    PxInitialize();
#ifdef __x86_64__
    if (!PxWowInitialize()) return STATUS_INSUFFICIENT_RESOURCES;
#endif
    /* one copy at a time: a second start just shows the running one */
    ExAcquireFastMutex(&PxListLock);
    for (PLIST_ENTRY e = PxProcesses.Flink; e != &PxProcesses; e = e->Flink) {
        PPX_PROCESS p = CONTAINING_RECORD(e, PX_PROCESS, Link);
        if (p->ImageBase == Args->ImageBase) {
            ExReleaseFastMutex(&PxListLock);
            return STATUS_IMAGE_ALREADY_LOADED;
        }
    }
    ExReleaseFastMutex(&PxListLock);

    PPX_PROCESS P = ExAllocatePoolZero(NonPagedPool, sizeof(PX_PROCESS), 'crxP');
    if (!P) return STATUS_INSUFFICIENT_RESOURCES;
    ExInitializeFastMutex(&P->Lock);
    InitializeListHead(&P->Threads);
    P->ImageBase = Args->ImageBase;
    wcsncpy(P->ImagePath, Args->ImagePath, 259);
    PCWSTR leaf = wcsrchr(Args->ImagePath, L'\\');
    PxpWideToUtf8(leaf ? leaf + 1 : Args->ImagePath, P->Name, sizeof(P->Name));
    PCHAR dot = strrchr(P->Name, '.');
    if (dot) *dot = 0;
    PxpDosToPosix(Args->Folder, P->Cwd, sizeof(P->Cwd));
    PxpInitStdio(P);

    P->MainStackPages = MAIN_STACK_PAGES;
    P->MainStack = MiAllocatePages(P->MainStackPages);
    if (!P->MainStack) { PxpCloseAll(P); ExFreePool(P); return STATUS_INSUFFICIENT_RESOURCES; }

    /* argv, envp and auxv, at the top of the stack */
    PUCHAR sp = P->MainStack + P->MainStackPages * PAGE_SIZE;
    CHAR exe[300], doc[300], home[160], user[64];
    PxpDosToPosix(Args->ImagePath, exe, sizeof(exe));
    PCSTR argv[24];
    ULONG argc = 0;
    argv[argc++] = (PCSTR)PxPush(&sp, exe, (ULONG)strlen(exe) + 1);
    if (Args->Document) {
        /* a file to open (double-clicked: one argument, spaces and all), or a command
           line typed in Run ("-L D:\cores\x.so D:\game.nes"): split on spaces, with
           quotes, and every C:\-style path in it turned into /c/... */
        HANDLE h;
        if (NT_SUCCESS(ZwOpenFile(&h, Args->Document, 0))) {
            ZwClose(h);
            PxpDosToPosix(Args->Document, doc, sizeof(doc));
            argv[argc++] = (PCSTR)PxPush(&sp, doc, (ULONG)strlen(doc) + 1);
        } else {
            PCWSTR c = Args->Document;
            while (*c && argc < ARRAYSIZE(argv) - 1) {
                WCHAR tok[300];
                ULONG n = 0;
                BOOLEAN quoted = FALSE;
                while (*c == L' ') c++;
                if (!*c) break;
                for (; *c && (quoted || *c != L' '); c++) {
                    if (*c == L'"') { quoted = !quoted; continue; }
                    if (n < ARRAYSIZE(tok) - 1) tok[n++] = *c;
                }
                tok[n] = 0;
                if (n >= 2 && tok[1] == L':' && ((tok[0] | 0x20) >= L'a' && (tok[0] | 0x20) <= L'z'))
                    PxpDosToPosix(tok, doc, sizeof(doc));
                else
                    PxpWideToUtf8(tok, doc, sizeof(doc));
                argv[argc++] = (PCSTR)PxPush(&sp, doc, (ULONG)strlen(doc) + 1);
            }
        }
    }
    /* the environment */
    extern CHAR ShUserName[64];
    strncpy(user, ShUserName[0] ? ShUserName : "User", sizeof(user) - 1);
    user[sizeof(user) - 1] = 0;
    _snprintf(home, sizeof(home), "/c/Users/%s", user);
    CHAR envBuf[6][200];
    _snprintf(envBuf[0], 200, "HOME=%s", home);
    _snprintf(envBuf[1], 200, "USER=%s", user);
    _snprintf(envBuf[2], 200, "PATH=/c/ApexOS");
    _snprintf(envBuf[3], 200, "LANG=C.UTF-8");
    _snprintf(envBuf[4], 200, "TMPDIR=/c/ApexOS/Temp");
    _snprintf(envBuf[5], 200, "APEXOS=%u", APEX_MILESTONE);
    PCSTR envp[6];
    for (int i = 0; i < 6; i++) envp[i] = (PCSTR)PxPush(&sp, envBuf[i], (ULONG)strlen(envBuf[i]) + 1);
    ULONG rnd[4] = { (ULONG)__rdtsc(), (ULONG)(__rdtsc() >> 7) ^ 0x9E3779B9, (ULONG)KeQueryTickCount() * 2654435761u, 0x5A17 };
    PCSTR random = (PCSTR)PxPush(&sp, rnd, 16);
    sp = (PUCHAR)((ULONG_PTR)sp & ~15u);
    ULONG cpu[4];
    __cpuid(cpu, 1);
    LONG auxv[] = { 3, (LONG)Phdr, 4, 32, 5, (LONG)Phnum, 9, (LONG)CrtStart, 7, 0,
                    6, PAGE_SIZE, 16, (LONG)cpu[3], 25, (LONG)random, 32, (LONG)PX_SYSINFO, 23, 0,
                    11, 1000, 12, 1000, 13, 1000, 14, 1000, 31, (LONG)argv[0], 0, 0 };
    LONG block[1 + ARRAYSIZE(argv) + 1 + 6 + 1 + ARRAYSIZE(auxv)];
    ULONG n = 0;
    block[n++] = (LONG)argc;
    for (ULONG i = 0; i < argc; i++) block[n++] = (LONG)argv[i];
    block[n++] = 0;
    for (int i = 0; i < 6; i++) block[n++] = (LONG)envp[i];
    block[n++] = 0;
    for (ULONG i = 0; i < ARRAYSIZE(auxv); i++) block[n++] = auxv[i];
    PLONG b = (PLONG)PxPush(&sp, block, n * sizeof(LONG));
    sp = (PUCHAR)((ULONG_PTR)b & ~15u) - 16;

    PPX_THREAD t = PxNewThread(P);
    if (!t) { MiFreePages(P->MainStack, P->MainStackPages); PxpCloseAll(P); ExFreePool(P); return STATUS_INSUFFICIENT_RESOURCES; }
    t->Func = (PVOID)CrtStart;
    t->Arg = b;
    t->Stack = sp;
    t->Main = TRUE;
    InsertTailList(&P->Threads, &t->Link);
    P->ThreadCount = 1;
    ExAcquireFastMutex(&PxListLock);
    P->Pid = PxNextPid++;
    InsertTailList(&PxProcesses, &P->Link);
    ExReleaseFastMutex(&PxListLock);
    DbgPrint("Px: [%u] starting %S (cwd %s)\n", P->Pid, Args->ImagePath, P->Cwd);
    NTSTATUS st = PsCreateSystemThread(&t->Thread, PxThreadStart, t, 8, P->Name);
    if (!NT_SUCCESS(st)) {
        ExAcquireFastMutex(&PxListLock);
        RemoveEntryList(&P->Link);
        ExReleaseFastMutex(&PxListLock);
        MiFreePages(P->MainStack, P->MainStackPages);
        PxpCloseAll(P);
        ExFreePool(t);
        ExFreePool(P);
        return st;
    }
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------ the dispatcher */
static LONG PxUname(PCHAR u)
{
    memset(u, 0, 65 * 6);
    extern CHAR ShComputerName[64];
    strcpy(u, "Apex99");
    strncpy(u + 65, ShComputerName[0] ? ShComputerName : "apexos", 64);
    _snprintf(u + 130, 65, "6.1.0-apexos-m%u", APEX_MILESTONE);
    _snprintf(u + 195, 65, "#%u Apex99 Milestone %u", APEX_BUILD_NUMBER, APEX_MILESTONE);
    strcpy(u + 260, "i686");
    return 0;
}

static ULONG PxRandomState;
static ULONG PxRandom(VOID)
{
    if (!PxRandomState) PxRandomState = (ULONG)__rdtsc() | 1;
    PxRandomState ^= PxRandomState << 13;
    PxRandomState ^= PxRandomState >> 17;
    PxRandomState ^= PxRandomState << 5;
    return PxRandomState ^ (ULONG)__rdtsc();
}

LONG PxSystemCall(PX_FRAME *f)
{
    PPX_THREAD t = PxpCurrentThread();
    if (!t) return -PX_ENOSYS;
    PPX_PROCESS P = t->Process;
    LONG nr = f->Eax;
    /* a process that is ending: its other threads leave at their next system call */
    if (P->Exiting && nr != 1 && nr != 252) PxThreadExit(P->ExitCode, FALSE);

    BOOLEAN handled = FALSE;
    LONG r = PxpFileSyscall(P, f, &handled);
    if (handled) return r;
    r = PxpNetSyscall(P, f, &handled);
    if (handled) return r;

    switch (nr) {
    case 1: PxThreadExit(f->Ebx, FALSE);                    /* exit (this thread) */
    case 252: PxThreadExit(f->Ebx, TRUE);                   /* exit_group */
    case 13: { LONG s = (LONG)(PxpNowNs(FALSE) / 1000000000ULL); if (f->Ebx) *(PLONG)f->Ebx = s; return s; }  /* time */
    case 20: return (LONG)P->Pid;                           /* getpid */
    case 64: return 1;                                      /* getppid */
    case 224: return t->Tid;                                /* gettid */
    case 199: case 200: case 201: case 202: return 1000;    /* getuid32 ... */
    case 24: case 47: case 49: case 50: return 1000;
    case 45: return 0;                                      /* brk: none, musl uses mmap */
    case 90: {                                              /* old mmap: a block of arguments */
        PLONG a = (PLONG)f->Ebx;
        return PxMmap(P, (PUCHAR)a[0], (ULONG)a[1], (ULONG)a[2], (ULONG)a[3], a[4], (ULONG)a[5]);
    }
    case 192: return PxMmap(P, (PUCHAR)f->Ebx, (ULONG)f->Ecx, (ULONG)f->Edx, (ULONG)f->Esi, f->Edi, (ULONGLONG)(ULONG)f->Ebp * PAGE_SIZE);
    case 91: return PxMunmap(P, (PUCHAR)f->Ebx, (ULONG)f->Ecx);
    case 163: return PxMremap(P, (PUCHAR)f->Ebx, (ULONG)f->Ecx, (ULONG)f->Edx, (ULONG)f->Esi);
    case 125: case 219: case 150: case 151: case 152: case 153: return 0;     /* mprotect, madvise, mlock... */
    case 78: {                                              /* gettimeofday */
        ULONGLONG ns = PxpNowNs(FALSE);
        if (f->Ebx) { PLONG tv = (PLONG)f->Ebx; tv[0] = (LONG)(ns / 1000000000ULL); tv[1] = (LONG)(ns % 1000000000ULL / 1000); }
        return 0;
    }
    case 265: case 403: {                                   /* clock_gettime, clock_gettime64 */
        ULONG clk = (ULONG)f->Ebx;
        ULONGLONG ns = PxpNowNs(clk != 0 && clk != 8 && clk != 11 ? TRUE : FALSE);
        if (clk == 2 || clk == 3) ns = PxpNowNs(TRUE);      /* process / thread CPU time: close enough */
        if (nr == 265) { PLONG ts = (PLONG)f->Ecx; ts[0] = (LONG)(ns / 1000000000ULL); ts[1] = (LONG)(ns % 1000000000ULL); }
        else { PLONGLONG ts = (PLONGLONG)f->Ecx; ts[0] = (LONGLONG)(ns / 1000000000ULL); ts[1] = (LONGLONG)(ns % 1000000000ULL); }
        return 0;
    }
    case 266: case 406: {                                   /* clock_getres */
        if (f->Ecx) { if (nr == 266) { ((PLONG)f->Ecx)[0] = 0; ((PLONG)f->Ecx)[1] = 1000; } else { ((PLONGLONG)f->Ecx)[0] = 0; ((PLONGLONG)f->Ecx)[1] = 1000; } }
        return 0;
    }
    case 162: { PLONG ts = (PLONG)f->Ebx; PxSleepNs((ULONGLONG)ts[0] * 1000000000ULL + (ULONG)ts[1]); return 0; }   /* nanosleep */
    case 267: case 407: {                                   /* clock_nanosleep(_time64) */
        ULONGLONG want;
        if (nr == 267) { PLONG ts = (PLONG)f->Edx; want = (ULONGLONG)ts[0] * 1000000000ULL + (ULONG)ts[1]; }
        else { PLONGLONG ts = (PLONGLONG)f->Edx; want = (ULONGLONG)ts[0] * 1000000000ULL + (ULONGLONG)ts[1]; }
        if (f->Ecx & 1) {                                   /* TIMER_ABSTIME */
            ULONGLONG now = PxpNowNs(f->Ebx != 0);
            want = want > now ? want - now : 0;
        }
        PxSleepNs(want);
        return 0;
    }
    case 158: KeYieldExecution(); return 0;                 /* sched_yield */
    case 240: case 422: {                                   /* futex, futex_time64 */
        ULONG op = (ULONG)f->Ecx & 0x7F;
        if (op == 0 || op == 9) {                           /* WAIT, WAIT_BITSET */
            LONGLONG timeout = -1;
            if (f->Esi) {
                if (nr == 240) { PLONG ts = (PLONG)f->Esi; timeout = (LONGLONG)ts[0] * 1000000000LL + ts[1]; }
                else { PLONGLONG ts = (PLONGLONG)f->Esi; timeout = ts[0] * 1000000000LL + ts[1]; }
                if (op == 9) { LONGLONG now = (LONGLONG)PxpNowNs(!((ULONG)f->Ecx & 256)); timeout = timeout > now ? timeout - now : 0; }
            }
            return PxFutexWait((PLONG)f->Ebx, f->Edx, timeout);
        }
        if (op == 1 || op == 10) return PxFutexWakeCount((PLONG)f->Ebx, f->Edx);   /* WAKE, WAKE_BITSET */
        if (op == 3 || op == 4) {                           /* REQUEUE, CMP_REQUEUE: wake them all instead */
            if (op == 4 && *(volatile LONG *)f->Ebx != f->Ebp) return -PX_EAGAIN;
            return PxFutexWakeCount((PLONG)f->Ebx, 0x7FFFFFFF);
        }
        return -PX_ENOSYS;
    }
    case 243: {                                             /* set_thread_area */
        PULONG d = (PULONG)f->Ebx;                          /* struct user_desc: entry, base, limit, flags */
        if ((LONG)d[0] != -1 && d[0] != (KGDT_TLS >> 3)) return -PX_EINVAL;
        d[0] = KGDT_TLS >> 3;
        KeGetCurrentThread()->TlsBase = d[1];
        KiSetTlsDescriptor(d[1]);
        return 0;
    }
    case 258: t->ClearTid = PXP(f->Ebx); return t->Tid;   /* set_tid_address */
    case 311: case 312: return 0;                           /* set_robust_list, get_robust_list */
    case 174: if (f->Edx) memset((PVOID)f->Edx, 0, 20); return 0;   /* rt_sigaction */
    case 175: if (f->Edx) memset((PVOID)f->Edx, 0, 8); return 0;    /* rt_sigprocmask */
    case 186: case 176: case 179: return 0;                 /* sigaltstack, rt_sigpending, rt_sigsuspend */
    case 37: case 238: case 270: {                          /* kill, tkill, tgkill */
        LONG sig = nr == 270 ? f->Edx : f->Ecx;
        if (!sig) return 0;
        if (sig == 13 || sig == 17 || sig == 28 || sig == 23) return 0;   /* SIGPIPE, SIGCHLD, SIGWINCH, SIGURG */
        DbgPrint("Px: [%u] %s raised signal %d\n", P->Pid, P->Name, sig);
        PxThreadExit(128 + sig, TRUE);
    }
    case 122: return PxUname((PCHAR)f->Ebx);                /* uname */
    case 355: {                                             /* getrandom */
        PUCHAR p = (PUCHAR)f->Ebx;
        for (ULONG i = 0; i < (ULONG)f->Ecx; i++) p[i] = (UCHAR)(PxRandom() >> 11);
        return f->Ecx;
    }
    case 191: case 76: {                                    /* ugetrlimit, getrlimit */
        PULONG rl = (PULONG)f->Ecx;
        rl[0] = rl[1] = (f->Ebx == 3) ? MAIN_STACK_PAGES * PAGE_SIZE : (f->Ebx == 7 ? PX_MAX_FD : 0xFFFFFFFF);
        return 0;
    }
    case 340: {                                             /* prlimit64 */
        if (f->Esi) {
            PULONGLONG rl = (PULONGLONG)f->Esi;
            rl[0] = rl[1] = (f->Ecx == 3) ? MAIN_STACK_PAGES * PAGE_SIZE : (f->Ecx == 7 ? PX_MAX_FD : ~0ULL);
        }
        return 0;
    }
    case 75: return 0;                                      /* setrlimit */
    case 242: { if (f->Ecx >= 4) *(PULONG)f->Edx = 1; return 4; }      /* sched_getaffinity: one CPU */
    case 241: case 154: case 156: case 157: case 159: case 160: return 0;   /* sched_setaffinity, sched_setparam... */
    case 96: return 0;                                      /* getpriority */
    case 97: {                                              /* setpriority: the calling thread, by its nice value (Milestone 38) */
        LONG nice = (LONG)f->Edx;
        if (f->Ecx != 0) return 0;                          /* someone else: nothing to do */
        LONG pri = nice > 0 ? MAX(4, 8 - (nice + 4) / 5) : MIN(12, 8 + (-nice) / 5);
        KeSetPriorityThread(KeGetCurrentThread(), pri);
        return 0;
    }
    case 114: case 7: return -PX_ECHILD;                    /* wait4, waitpid */
    case 2: case 190: case 120: case 11: case 358: return -PX_ENOSYS;    /* fork, vfork, clone, execve: no new processes */
    case 172: return 0;                                     /* prctl */
    case 116: {                                             /* sysinfo */
        PULONG si = (PULONG)f->Ebx;
        memset(si, 0, 64);
        si[0] = (ULONG)(KeQueryTickCount() / 1000);
        si[4] = MmStatistics.TotalPages * PAGE_SIZE;
        si[5] = MmStatistics.FreePages * PAGE_SIZE;
        si[13] = 1;                                         /* mem_unit */
        return 0;
    }
    case 384: case 386: case 375: return -PX_ENOSYS;        /* arch_prctl, rseq, membarrier */
    }
    DbgPrint("Px: [%u] %s: system call %d isn't supported\n", P->Pid, P->Name, nr);
    return -PX_ENOSYS;
}
