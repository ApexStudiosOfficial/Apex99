/*
 * wait.c - dispatcher objects (events, semaphores, timers), waits and the
 * clock interrupt.
 */
#include "ki.h"

volatile ULONGLONG KeTickCount;        /* milliseconds since the clock started */
ULONG KiClockInterrupts;                 /* how many clock interrupts arrived (lost ones aren't counted) */

/* The clock. Counting timer interrupts loses time whenever interrupts are late or
   merged, which happens in virtual machines under load and made games run slow, so
   once ACPI's PM timer is known the millisecond count comes from it: each clock
   interrupt catches the count up to the PM timer. */
#define PM_HZ 3579545ULL
static USHORT KiPmPort;
static ULONG KiPmMask, KiPmLast;
static ULONGLONG KiPmTotal, KiPmBaseMs;

static inline ULONG KiPmRead(VOID) { return READ_PORT_ULONG(KiPmPort) & KiPmMask; }

VOID KiUsePmTimer(USHORT Port, BOOLEAN Bits32)
{
    ULONG f = KiDisableInterrupts();
    KiPmPort = Port;
    KiPmMask = Bits32 ? 0xFFFFFFFF : 0xFFFFFF;
    KiPmLast = KiPmRead();
    KiPmTotal = 0;
    KiPmBaseMs = KeTickCount;
    KiRestoreInterrupts(f);
    DbgPrint("Ke: clock from the ACPI PM timer at port %x (%u-bit)\n", Port, Bits32 ? 32 : 24);
}

/* nanoseconds since the clock started, as finely as the hardware allows */
ULONGLONG KeQueryInterruptTimeNs(VOID)
{
    ULONG f = KiDisableInterrupts();
    ULONGLONG ns;
    if (KiPmPort) {
        ULONGLONG counts = KiPmTotal + ((KiPmRead() - KiPmLast) & KiPmMask);
        ns = KiPmBaseMs * 1000000ULL + counts * 1000000000ULL / PM_HZ;
    } else ns = KeTickCount * 1000000ULL;
    KiRestoreInterrupts(f);
    return ns;
}
static LIST_ENTRY KiTimerListHead;
static KDPC KiTimerExpireDpc;

ULONGLONG KeQueryTickCount(VOID)
{
    ULONG f = KiDisableInterrupts();
    ULONGLONG t = KeTickCount;
    KiRestoreInterrupts(f);
    return t;
}

ULONG KeQueryTimeIncrement(VOID) { return 10000; }   /* 1 ms in 100 ns units */

/* ------------------------------------------------------------ wait core */
static VOID KiWaitSatisfy(DISPATCHER_HEADER *Obj)
{
    switch (Obj->Type) {
    case EventSynchronizationObject:
    case TimerSynchronizationObject:
        Obj->SignalState = 0;
        break;
    case SemaphoreObject:
        Obj->SignalState--;
        break;
    default:
        break;          /* notification events/timers and threads stay signalled */
    }
}

static VOID KiUnwaitThread(PKTHREAD t, NTSTATUS Status)
{
    for (ULONG i = 0; i <= MAXIMUM_WAIT_OBJECTS; i++) {
        if (t->WaitBlock[i].Linked) {
            RemoveEntryList(&t->WaitBlock[i].WaitListEntry);
            t->WaitBlock[i].Linked = FALSE;
        }
    }
    if (t->Timer.Inserted)
        KiRemoveTimerLocked(&t->Timer);
    t->WaitStatus = Status;
    /* like NT: a thread whose wait ends gets a short priority boost, so a sound or input
       thread that wakes up runs now instead of after a busy game thread's whole quantum */
    if (!t->NoBoost && t->BasePriority >= 1 && t->BasePriority < 15 && t->Priority < t->BasePriority + 2)
        t->Priority = (CHAR)MIN(t->BasePriority + 2, 15);
    KiReadyThread(t);
}

VOID KiWaitTest(DISPATCHER_HEADER *Obj, KPRIORITY Increment)
{
    UNREFERENCED_PARAMETER(Increment);
    PLIST_ENTRY e = Obj->WaitListHead.Flink;
    while (Obj->SignalState > 0 && e != &Obj->WaitListHead) {
        PKWAIT_BLOCK wb = CONTAINING_RECORD(e, KWAIT_BLOCK, WaitListEntry);
        e = e->Flink;
        KiWaitSatisfy(Obj);
        KiUnwaitThread(wb->Thread, wb->WaitKey);
    }
}

static ULONGLONG KiTimeoutToTicks(PLARGE_INTEGER Timeout)
{
    LONGLONG t = Timeout->QuadPart;
    if (t < 0) t = -t;                       /* relative (absolute treated as relative) */
    ULONGLONG ms = (ULONGLONG)(t + 9999) / 10000;
    return ms ? ms : 1;
}

NTSTATUS KeWaitForMultipleObjects(ULONG Count, PVOID Object[], WAIT_TYPE WaitType,
                                  KWAIT_REASON Reason, KPROCESSOR_MODE Mode,
                                  BOOLEAN Alertable, PLARGE_INTEGER Timeout,
                                  PKWAIT_BLOCK WaitBlockArray)
{
    UNREFERENCED_PARAMETER(WaitType);       /* WaitAny semantics */
    UNREFERENCED_PARAMETER(Reason);
    UNREFERENCED_PARAMETER(Mode);
    UNREFERENCED_PARAMETER(Alertable);
    UNREFERENCED_PARAMETER(WaitBlockArray);
    if (Count > MAXIMUM_WAIT_OBJECTS)
        return STATUS_INVALID_PARAMETER;
    if (KeGetCurrentIrql() >= DISPATCH_LEVEL && !(Timeout && Timeout->QuadPart == 0))
        KeBugCheckEx(IRQL_NOT_LESS_OR_EQUAL, (ULONG_PTR)Object, KeGetCurrentIrql(), 0, 0);

    PKTHREAD t = KeGetCurrentThread();
    KIRQL old = KiAcquireDispatcherLock();

    for (ULONG i = 0; i < Count; i++) {
        DISPATCHER_HEADER *h = Object[i];
        if (h->SignalState > 0) {
            KiWaitSatisfy(h);
            KiReleaseDispatcherLock(old);
            return STATUS_WAIT_0 + i;
        }
    }
    if (Timeout && Timeout->QuadPart == 0) {
        KiReleaseDispatcherLock(old);
        return STATUS_TIMEOUT;
    }

    for (ULONG i = 0; i < Count; i++) {
        PKWAIT_BLOCK wb = &t->WaitBlock[i];
        wb->Thread = t;
        wb->Object = Object[i];
        wb->WaitKey = STATUS_WAIT_0 + i;
        wb->Linked = TRUE;
        InsertTailList(&((DISPATCHER_HEADER *)Object[i])->WaitListHead, &wb->WaitListEntry);
    }
    t->WaitCount = Count;
    if (Timeout) {
        PKWAIT_BLOCK wb = &t->WaitBlock[MAXIMUM_WAIT_OBJECTS];
        t->Timer.Header.SignalState = 0;
        t->Timer.Period = 0;
        t->Timer.Dpc = NULL;
        t->Timer.DueTime = KeTickCount + KiTimeoutToTicks(Timeout);
        wb->Thread = t;
        wb->Object = &t->Timer;
        wb->WaitKey = STATUS_TIMEOUT;
        wb->Linked = TRUE;
        InsertTailList(&t->Timer.Header.WaitListHead, &wb->WaitListEntry);
        KiInsertTimerLocked(&t->Timer);
    }
    t->State = Waiting;
    t->WaitStatus = STATUS_PENDING;
    NTSTATUS status = KiSwapThread();
    KiReleaseDispatcherLock(old);
    return status;
}

NTSTATUS KeWaitForSingleObject(PVOID Object, KWAIT_REASON Reason, KPROCESSOR_MODE Mode,
                               BOOLEAN Alertable, PLARGE_INTEGER Timeout)
{
    return KeWaitForMultipleObjects(1, &Object, WaitAny, Reason, Mode, Alertable, Timeout, NULL);
}

NTSTATUS KeDelayExecutionThread(KPROCESSOR_MODE Mode, BOOLEAN Alertable, PLARGE_INTEGER Interval)
{
    UNREFERENCED_PARAMETER(Mode);
    UNREFERENCED_PARAMETER(Alertable);
    return KeWaitForMultipleObjects(0, NULL, WaitAny, DelayExecution, KernelMode, FALSE, Interval, NULL);
}

VOID KeSleepMs(ULONG Milliseconds)
{
    LARGE_INTEGER li;
    li.QuadPart = KE_MS_TO_RELATIVE(Milliseconds ? Milliseconds : 1);
    KeDelayExecutionThread(KernelMode, FALSE, &li);
}

/* ------------------------------------------------------------ events & semaphores */
VOID KeInitializeEvent(PKEVENT Event, EVENT_TYPE Type, BOOLEAN State)
{
    Event->Header.Type = (Type == NotificationEvent) ? EventNotificationObject : EventSynchronizationObject;
    Event->Header.SignalState = State ? 1 : 0;
    InitializeListHead(&Event->Header.WaitListHead);
}

LONG KeSetEvent(PKEVENT Event, KPRIORITY Increment, BOOLEAN Wait)
{
    UNREFERENCED_PARAMETER(Wait);
    KIRQL old = KiAcquireDispatcherLock();
    LONG prev = Event->Header.SignalState;
    Event->Header.SignalState = 1;
    KiWaitTest(&Event->Header, Increment);
    KiReleaseDispatcherLock(old);
    return prev;
}

LONG KeResetEvent(PKEVENT Event)
{
    KIRQL old = KiAcquireDispatcherLock();
    LONG prev = Event->Header.SignalState;
    Event->Header.SignalState = 0;
    KiReleaseDispatcherLock(old);
    return prev;
}

VOID KeClearEvent(PKEVENT Event) { Event->Header.SignalState = 0; }
LONG KeReadStateEvent(PKEVENT Event) { return Event->Header.SignalState; }

VOID KeInitializeSemaphore(PKSEMAPHORE Sem, LONG Count, LONG Limit)
{
    Sem->Header.Type = SemaphoreObject;
    Sem->Header.SignalState = Count;
    Sem->Limit = Limit;
    InitializeListHead(&Sem->Header.WaitListHead);
}

LONG KeReleaseSemaphore(PKSEMAPHORE Sem, KPRIORITY Increment, LONG Adjustment, BOOLEAN Wait)
{
    UNREFERENCED_PARAMETER(Wait);
    KIRQL old = KiAcquireDispatcherLock();
    LONG prev = Sem->Header.SignalState;
    Sem->Header.SignalState = MIN(prev + Adjustment, Sem->Limit);
    KiWaitTest(&Sem->Header, Increment);
    KiReleaseDispatcherLock(old);
    return prev;
}

/* ------------------------------------------------------------ timers */
VOID KeInitializeTimerEx(PKTIMER Timer, int Type)
{
    Timer->Header.Type = (Type == SynchronizationEvent) ? TimerSynchronizationObject : TimerNotificationObject;
    Timer->Header.SignalState = 0;
    InitializeListHead(&Timer->Header.WaitListHead);
    Timer->Inserted = FALSE;
    Timer->Dpc = NULL;
    Timer->Period = 0;
}

VOID KeInitializeTimer(PKTIMER Timer) { KeInitializeTimerEx(Timer, NotificationEvent); }

VOID KiInsertTimerLocked(PKTIMER Timer)
{
    PLIST_ENTRY e = KiTimerListHead.Flink;
    while (e != &KiTimerListHead &&
           CONTAINING_RECORD(e, KTIMER, TimerListEntry)->DueTime <= Timer->DueTime)
        e = e->Flink;
    InsertTailList(e, &Timer->TimerListEntry);      /* insert before e */
    Timer->Inserted = TRUE;
}

VOID KiRemoveTimerLocked(PKTIMER Timer)
{
    if (Timer->Inserted) {
        RemoveEntryList(&Timer->TimerListEntry);
        Timer->Inserted = FALSE;
    }
}

BOOLEAN KeSetTimerEx(PKTIMER Timer, LARGE_INTEGER DueTime, LONG Period, PKDPC Dpc)
{
    KIRQL old = KiAcquireDispatcherLock();
    BOOLEAN was = Timer->Inserted;
    KiRemoveTimerLocked(Timer);
    Timer->Header.SignalState = 0;
    Timer->Dpc = Dpc;
    Timer->Period = Period;
    Timer->DueTime = KeTickCount + KiTimeoutToTicks(&DueTime);
    KiInsertTimerLocked(Timer);
    KiReleaseDispatcherLock(old);
    return was;
}

BOOLEAN KeSetTimer(PKTIMER Timer, LARGE_INTEGER DueTime, PKDPC Dpc)
{
    return KeSetTimerEx(Timer, DueTime, 0, Dpc);
}

BOOLEAN KeCancelTimer(PKTIMER Timer)
{
    KIRQL old = KiAcquireDispatcherLock();
    BOOLEAN was = Timer->Inserted;
    KiRemoveTimerLocked(Timer);
    KiReleaseDispatcherLock(old);
    return was;
}

static VOID KiTimerExpiration(PKDPC Dpc, PVOID Ctx, PVOID A1, PVOID A2)
{
    UNREFERENCED_PARAMETER(Dpc); UNREFERENCED_PARAMETER(Ctx);
    UNREFERENCED_PARAMETER(A1); UNREFERENCED_PARAMETER(A2);
    KIRQL old = KiAcquireDispatcherLock();
    ULONGLONG now = KeTickCount;
    while (!IsListEmpty(&KiTimerListHead)) {
        PKTIMER t = CONTAINING_RECORD(KiTimerListHead.Flink, KTIMER, TimerListEntry);
        if (t->DueTime > now) break;
        KiRemoveTimerLocked(t);
        t->Header.SignalState = 1;
        KiWaitTest(&t->Header, 0);
        if (t->Period) {
            t->DueTime = now + t->Period;
            KiInsertTimerLocked(t);
        }
        if (t->Dpc)
            KeInsertQueueDpc(t->Dpc, NULL, NULL);
    }
    KiReleaseDispatcherLock(old);
}

VOID KiInitializeTimers(VOID)
{
    InitializeListHead(&KiTimerListHead);
    KeInitializeDpc(&KiTimerExpireDpc, KiTimerExpiration, NULL);
}

/* clock ISR body (IRQ 0, interrupts disabled) */
VOID KiClockInterrupt(VOID)
{
    KiClockInterrupts++;
    if (KiPmPort) {
        ULONG now = KiPmRead();
        KiPmTotal += (now - KiPmLast) & KiPmMask;
        KiPmLast = now;
        ULONGLONG ms = KiPmBaseMs + KiPmTotal * 1000ULL / PM_HZ;
        if (ms > KeTickCount) KeTickCount = ms;          /* never backwards */
    } else {
        KeTickCount++;
    }
    if (!IsListEmpty(&KiTimerListHead) &&
        CONTAINING_RECORD(KiTimerListHead.Flink, KTIMER, TimerListEntry)->DueTime <= KeTickCount)
        KeInsertQueueDpc(&KiTimerExpireDpc, NULL, NULL);
    KiQuantumTick();
}
