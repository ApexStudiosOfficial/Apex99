/*
 * dpc.c - Deferred Procedure Calls
 * ISRs queue DPCs; they run at DISPATCH_LEVEL with interrupts enabled as
 * soon as IRQL drops below DISPATCH_LEVEL.
 */
#include "ki.h"

VOID KeInitializeDpc(PKDPC Dpc, PKDEFERRED_ROUTINE Routine, PVOID Context)
{
    Dpc->DeferredRoutine = Routine;
    Dpc->DeferredContext = Context;
    Dpc->Inserted = FALSE;
    Dpc->DpcListEntry.Flink = Dpc->DpcListEntry.Blink = NULL;
}

BOOLEAN KeInsertQueueDpc(PKDPC Dpc, PVOID SystemArgument1, PVOID SystemArgument2)
{
    ULONG f = KiDisableInterrupts();
    if (Dpc->Inserted) {
        KiRestoreInterrupts(f);
        return FALSE;
    }
    Dpc->SystemArgument1 = SystemArgument1;
    Dpc->SystemArgument2 = SystemArgument2;
    Dpc->Inserted = TRUE;
    InsertTailList(&KiPcr.DpcListHead, &Dpc->DpcListEntry);
    KiPcr.DpcPending = 1;
    /* queued from passive/APC level with interrupts on: drain right away */
    if (KiPcr.Irql < DISPATCH_LEVEL && (f & 0x200)) {
        KiDispatchPending();
    }
    KiRestoreInterrupts(f);
    return TRUE;
}

BOOLEAN KeRemoveQueueDpc(PKDPC Dpc)
{
    ULONG f = KiDisableInterrupts();
    BOOLEAN was = Dpc->Inserted;
    if (was) {
        RemoveEntryList(&Dpc->DpcListEntry);
        Dpc->Inserted = FALSE;
    }
    KiRestoreInterrupts(f);
    return was;
}

VOID KiRetireDpcList(VOID)
{
    for (;;) {
        _disable();
        if (IsListEmpty(&KiPcr.DpcListHead)) {
            KiPcr.DpcPending = 0;
            _enable();
            return;
        }
        PLIST_ENTRY e = RemoveHeadList(&KiPcr.DpcListHead);
        PKDPC dpc = CONTAINING_RECORD(e, KDPC, DpcListEntry);
        PVOID a1 = dpc->SystemArgument1, a2 = dpc->SystemArgument2;
        dpc->Inserted = FALSE;
        _enable();
        KiPcr.DpcRoutineActive = 1;
        dpc->DeferredRoutine(dpc, dpc->DeferredContext, a1, a2);
        KiPcr.DpcRoutineActive = 0;
        KiPcr.DpcCount++;
    }
}
