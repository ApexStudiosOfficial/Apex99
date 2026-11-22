/*
 * acpiglue.c - the kernel's services for ACPICA's OS layer, in plain C types (Milestone 35;
 * see kernel/acpi/apxacpi.h for why the two sides meet that way).
 */
#include "../inc/apex.h"
#include "../acpi/apxacpi.h"

void *ApxAlloc(unsigned long Size) { return ExAllocatePoolWithTag(NonPagedPool, Size ? Size : 1, 'ipcA'); }
void ApxFree(void *P) { if (P) ExFreePool(P); }
void *ApxMap(unsigned long long Pa, unsigned long Len) { return MmMapIoSpace((PHYSICAL_ADDRESS)Pa, Len, MmCached); }
unsigned long long ApxPhys(void *Va) { return (unsigned long long)MmGetPhysicalAddress(Va); }
unsigned long ApxThreadId(void) { PKTHREAD t = KeGetCurrentThread(); return t ? t->ThreadId : 0; }
void ApxStallUs(unsigned long Us) { KeStallExecutionProcessor(Us); }
unsigned long long ApxTime100ns(void) { return KeQueryTickCount() * 10000ull; }
void ApxPrint(const char *Text) { DbgPrint("%s", Text); }
int ApxBootOption(const char *Option) { return KeHasBootOption(Option) ? 1 : 0; }
void ApxFatal(const char *What) { DbgPrint("ACPI: fatal: %s\n", What); }

void ApxSleepMs(unsigned long Ms)
{
    if (KeGetCurrentIrql() > PASSIVE_LEVEL || !KeGetCurrentThread()) { KeStallExecutionProcessor(Ms * 1000); return; }
    KeSleepMs(Ms ? Ms : 1);
}

/* ---------------------------------------------------------------- semaphores */
typedef struct { KSEMAPHORE Sem; } APX_SEM;

void *ApxSemCreate(unsigned long Max, unsigned long Initial)
{
    APX_SEM *s = ExAllocatePoolWithTag(NonPagedPool, sizeof(APX_SEM), 'ipcA');
    if (!s) return NULL;
    KeInitializeSemaphore(&s->Sem, (LONG)Initial, (LONG)(Max ? Max : 0x7FFFFFFF));
    return s;
}

void ApxSemDelete(void *S) { ApxFree(S); }

int ApxSemWait(void *S, unsigned long Units, unsigned long Ms)
{
    APX_SEM *s = S;
    ULONGLONG until = KeQueryTickCount() + Ms;
    for (unsigned long u = 0; u < Units; u++) {
        NTSTATUS st;
        if (Ms == 0xFFFF) st = KeWaitForSingleObject(&s->Sem, Executive, KernelMode, FALSE, NULL);
        else {
            ULONGLONG now = KeQueryTickCount();
            LARGE_INTEGER t;
            t.QuadPart = KE_MS_TO_RELATIVE(now < until ? until - now : 0);
            st = KeWaitForSingleObject(&s->Sem, Executive, KernelMode, FALSE, &t);
        }
        if (st == STATUS_TIMEOUT) {
            if (u) KeReleaseSemaphore(&s->Sem, 0, (LONG)u, FALSE);       /* all or none */
            return -1;
        }
    }
    return 0;
}

void ApxSemSignal(void *S, unsigned long Units) { KeReleaseSemaphore(&((APX_SEM *)S)->Sem, 0, (LONG)Units, FALSE); }

/* ---------------------------------------------------------------- spin locks (taken from the SCI too) */
typedef struct { volatile LONG Held; } APX_LOCK;

void *ApxLockCreate(void)
{
    APX_LOCK *l = ExAllocatePoolWithTag(NonPagedPool, sizeof(APX_LOCK), 'ipcA');
    if (l) l->Held = 0;
    return l;
}

void ApxLockDelete(void *L) { ApxFree(L); }

unsigned long ApxLockAcquire(void *L)
{
    APX_LOCK *l = L;
    ULONG f = KiDisableInterrupts();
    while (__atomic_exchange_n(&l->Held, 1, __ATOMIC_ACQUIRE)) __asm__ volatile("pause");
    return f;
}

void ApxLockRelease(void *L, unsigned long Flags)
{
    __atomic_store_n(&((APX_LOCK *)L)->Held, 0, __ATOMIC_RELEASE);
    KiRestoreInterrupts((ULONG)Flags);
}

/* ---------------------------------------------------------------- deferred work (GPE methods, notifications) */
#define WORK_MAX 128
static struct { void (*Fn)(void *); void *Ctx; } Work[WORK_MAX];
static volatile ULONG WorkHead, WorkTail, WorkBusy;
static KEVENT WorkWake;
static BOOLEAN WorkStarted;
static APX_LOCK WorkLock;

static VOID WorkThread(PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    for (;;) {
        KeWaitForSingleObject(&WorkWake, Executive, KernelMode, FALSE, NULL);
        for (;;) {
            unsigned long f = ApxLockAcquire(&WorkLock);
            if (WorkHead == WorkTail) { ApxLockRelease(&WorkLock, f); break; }
            void (*fn)(void *) = Work[WorkTail % WORK_MAX].Fn;
            void *ctx = Work[WorkTail % WORK_MAX].Ctx;
            WorkTail++;
            WorkBusy = 1;
            ApxLockRelease(&WorkLock, f);
            fn(ctx);
            WorkBusy = 0;
        }
    }
}

int ApxQueueWork(void (*Fn)(void *), void *Ctx)
{
    if (!WorkStarted) {
        WorkStarted = TRUE;
        KeInitializeEvent(&WorkWake, SynchronizationEvent, FALSE);
        if (!NT_SUCCESS(PsCreateSystemThread(NULL, WorkThread, NULL, 13, "ACPI"))) { WorkStarted = FALSE; return -1; }
    }
    unsigned long f = ApxLockAcquire(&WorkLock);
    if (WorkHead - WorkTail >= WORK_MAX) { ApxLockRelease(&WorkLock, f); return -1; }
    Work[WorkHead % WORK_MAX].Fn = Fn;
    Work[WorkHead % WORK_MAX].Ctx = Ctx;
    WorkHead++;
    ApxLockRelease(&WorkLock, f);
    KeSetEvent(&WorkWake, 0, FALSE);
    return 0;
}

void ApxWaitWork(void)
{
    for (int i = 0; i < 5000 && (WorkHead != WorkTail || WorkBusy); i++) ApxSleepMs(1);
}

int ApxStartThread(void (*Fn)(void *), void *Ctx, const char *Name)
{
    return NT_SUCCESS(PsCreateSystemThread(NULL, (PKSTART_ROUTINE)Fn, Ctx, 9, Name)) ? 0 : -1;
}

/* ---------------------------------------------------------------- the SCI */
typedef struct { int (*Isr)(void *); void *Ctx; PKINTERRUPT Int; } APX_IRQ;

static BOOLEAN IrqThunk(PKINTERRUPT Interrupt, PVOID Context)
{
    UNREFERENCED_PARAMETER(Interrupt);
    APX_IRQ *q = Context;
    return q->Isr(q->Ctx) ? TRUE : FALSE;
}

int ApxConnectIrq(unsigned long Irq, int (*Isr)(void *), void *Ctx, void **Handle)
{
    APX_IRQ *q = ExAllocatePoolWithTag(NonPagedPool, sizeof(APX_IRQ), 'ipcA');
    if (!q) return -1;
    q->Isr = Isr;
    q->Ctx = Ctx;
    if (!NT_SUCCESS(IoConnectInterrupt(&q->Int, IrqThunk, q, Irq))) { ExFreePool(q); return -1; }
    *Handle = q;
    return 0;
}

void ApxDisconnectIrq(void *Handle)
{
    APX_IRQ *q = Handle;
    if (!q) return;
    IoDisconnectInterrupt(q->Int);
    ExFreePool(q);
}

/* ---------------------------------------------------------------- PCI configuration space and I/O ports */
unsigned long ApxPciRead(unsigned long Seg, unsigned long Bus, unsigned long Dev, unsigned long Fn, unsigned long Reg, unsigned long Width)
{
    UNREFERENCED_PARAMETER(Seg);
    ULONG v = HalPciReadConfig(Bus, Dev, Fn, Reg & ~3u) >> ((Reg & 3) * 8);
    return Width == 8 ? (v & 0xFF) : Width == 16 ? (v & 0xFFFF) : v;
}

void ApxPciWrite(unsigned long Seg, unsigned long Bus, unsigned long Dev, unsigned long Fn, unsigned long Reg, unsigned long long Value, unsigned long Width)
{
    UNREFERENCED_PARAMETER(Seg);
    if (Width == 32) { HalPciWriteConfig(Bus, Dev, Fn, Reg & ~3u, (ULONG)Value); return; }
    ULONG old = HalPciReadConfig(Bus, Dev, Fn, Reg & ~3u), sh = (Reg & 3) * 8;
    ULONG mask = (Width == 8 ? 0xFFu : 0xFFFFu) << sh;
    HalPciWriteConfig(Bus, Dev, Fn, Reg & ~3u, (old & ~mask) | (((ULONG)Value << sh) & mask));
}

unsigned long ApxInPort(unsigned long Port, unsigned long Width)
{
    return Width == 8 ? READ_PORT_UCHAR(Port) : Width == 16 ? READ_PORT_USHORT(Port) : READ_PORT_ULONG(Port);
}

void ApxOutPort(unsigned long Port, unsigned long Value, unsigned long Width)
{
    if (Width == 8) WRITE_PORT_UCHAR(Port, Value);
    else if (Width == 16) WRITE_PORT_USHORT(Port, Value);
    else WRITE_PORT_ULONG(Port, Value);
}

/* ---------------------------------------------------------------- the tables */
unsigned long long ApxRsdp(void)
{
    if (KeBootedFromUefi() && KeEfiInfo.Rsdp) return KeEfiInfo.Rsdp;
    ULONG ebda = (ULONG)(*(USHORT *)MmMapIoSpace(0x40E, 2, MmCached)) << 4;
    ULONG ranges[2][2] = { { ebda, ebda + 1024 }, { 0xE0000, 0x100000 } };
    for (int r = 0; r < 2; r++) {
        if (!ranges[r][0]) continue;
        for (ULONG a = ranges[r][0]; a < ranges[r][1]; a += 16) {
            char *p = MmMapIoSpace(a, 20, MmCached);
            if (memcmp(p, "RSD PTR ", 8)) continue;
            UCHAR sum = 0;
            for (int i = 0; i < 20; i++) sum += (UCHAR)p[i];
            if (!sum) return a;
        }
    }
    return 0;
}

void ApxReleaseOldSci(void) { HalpAcpiReleaseSci(); }
void ApxButtonPressed(unsigned long Bits) { HalpAcpiSignalButtons((ULONG)Bits); }

/* \Driver\ACPI (Milestone 35) */
NTSTATUS AcpiDriverEntry(PDRIVER_OBJECT Drv, PUNICODE_STRING Reg)
{
    UNREFERENCED_PARAMETER(Drv); UNREFERENCED_PARAMETER(Reg);
    BOOLEAN ok = AcpiMgrStart() != 0;
    HalCpuPowerInit();                                   /* processor speed and idle states (Milestone 36) */
    return ok ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED;
}
