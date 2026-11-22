/*
 * ki.h - Kernel-internal definitions (processor control region, scheduler)
 */
#ifndef _KI_H_
#define _KI_H_

#include "../inc/apex.h"

/* GDT selectors, same values NT uses */
#define KGDT_R0_CODE    0x08
#define KGDT_R0_DATA    0x10
#define KGDT_R3_CODE    0x18
#define KGDT_R3_DATA    0x20
#define KGDT_TSS        0x28
#define KGDT_R0_PCR     0x30
#ifdef __x86_64__
#define KGDT_R0_CODE32  0x18            /* 32-bit programs (compatibility mode) */
#define KGDT_TSS64      0x48            /* the 64-bit TSS takes two slots */
#endif

#ifdef __x86_64__
typedef struct _KTSS {
    ULONG Reserved0;
    ULONGLONG Rsp0, Rsp1, Rsp2;
    ULONGLONG Reserved1;
    ULONGLONG Ist[7];
    ULONGLONG Reserved2;
    USHORT Reserved3, IoMapBase;
} __attribute__((packed)) KTSS;
#else
typedef struct _KTSS {
    USHORT Backlink, R0;
    ULONG Esp0;
    USHORT Ss0, R1;
    ULONG NotUsed1[4];
    ULONG CR3, Eip, EFlags, Eax, Ecx, Edx, Ebx, Esp, Ebp, Esi, Edi;
    USHORT Es, R2, Cs, R3, Ss, R4, Ds, R5, Fs, R6, Gs, R7;
    USHORT LDT, R8;
    USHORT Flags, IoMapBase;
} __attribute__((packed)) KTSS;
#endif

/* Processor Control Region: one per CPU, reachable through FS like on NT */
typedef struct _KPCR {
    struct _KPCR *Self;
    PKTHREAD CurrentThread;
    PKTHREAD IdleThread;
    KIRQL Irql;
    UCHAR Reserved[3];
    volatile ULONG DpcPending;
    volatile ULONG ReschedulePending;
    volatile ULONG DpcRoutineActive;
    LIST_ENTRY DpcListHead;
    KTSS *Tss;
    ULONG InterruptCount;
    ULONG ContextSwitches;
    ULONG DpcCount;
} KPCR, *PKPCR;

extern KPCR KiPcr;

/* trap.asm */
VOID KiInitializeFpu(VOID);
VOID KiSetTlsDescriptor(ULONG Base);
#define KGDT_TLS 0x38                   /* POSIX threads' %gs (selector 0x3B, DPL 3) */
#define KGDT_TEB 0x40                   /* Windows programs' %fs: the thread's TEB */
VOID KiSetTebDescriptor(ULONG Base);
VOID KiSetIdtGate(ULONG Vector, ULONG_PTR Handler, BOOLEAN Trap);
extern VOID KiSwapContext(ULONG_PTR *OldEspSave, ULONG_PTR NewEsp);
extern VOID KiThreadStartupThunk(VOID);
extern ULONG_PTR KiTrapStubTable[];

/* scheduler internals (thread.c) */
VOID  KiInitializeScheduler(VOID);
VOID  KiReadyThread(PKTHREAD Thread);
NTSTATUS KiSwapThread(VOID);                 /* block current thread, run something else */
VOID  KiDispatchPending(VOID);               /* called at DISPATCH with IF=0 */
VOID  KiQuantumTick(VOID);
PKTHREAD KiCreateIdleThread(PVOID StackTop);

/* dispatcher lock = raise to DISPATCH with interrupts disabled */
KIRQL KiAcquireDispatcherLock(VOID);
VOID  KiReleaseDispatcherLock(KIRQL OldIrql);

/* wait.c internals */
VOID  KiWaitTest(DISPATCHER_HEADER *Object, KPRIORITY Increment);
VOID  KiInitializeTimers(VOID);
VOID  KiClockTimerCheck(ULONGLONG Now);
VOID  KiInsertTimerLocked(PKTIMER Timer);
VOID  KiRemoveTimerLocked(PKTIMER Timer);

/* dpc.c */
VOID  KiRetireDpcList(VOID);

/* interrupt.c */
VOID  KiInitializeIdt(VOID);
VOID  KiInitializeGdt(PVOID BootStackTop);
VOID  KiSetKernelStack(ULONG_PTR Esp0);

/* bugcheck.c */
VOID  KiInitializeBugcheck(VOID);

#endif
