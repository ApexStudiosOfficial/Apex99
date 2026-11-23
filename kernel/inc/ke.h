/*
 * ke.h - Kernel (Ke), HAL, kernel debugger output (Kd) and boot video (Inbv)
 */
#ifndef _KE_H_
#define _KE_H_

#include "../../boot/inc/arc.h"

/* ------------------------------------------------------------ IRQL */
#define PASSIVE_LEVEL   0
#define LOW_LEVEL       0
#define APC_LEVEL       1
#define DISPATCH_LEVEL  2
#define DEVICE_LEVEL    3       /* lowest DIRQL: at or above, interrupts are off */
#define CLOCK_LEVEL     28
#define HIGH_LEVEL      31

#define KernelMode      0
#define UserMode        1

KIRQL   KeGetCurrentIrql(VOID);
VOID    KeRaiseIrql(KIRQL NewIrql, PKIRQL OldIrql);
VOID    KeLowerIrql(KIRQL NewIrql);
KIRQL   KeRaiseIrqlToDpcLevel(VOID);

/* ------------------------------------------------------------ trap frame */
#ifdef __x86_64__
/* x86-64 (kernel/ke/amd64/trap.asm): the same names, each a whole 64-bit register (Eax is RAX,
   Eip is RIP...), so code written for x86 reads and writes the full registers */
typedef struct _KTRAP_FRAME {
    ULONGLONG Gs, Fs, Es, Ds;
    ULONGLONG R15, R14, R13, R12, R11, R10, R9, R8;
    union { ULONGLONG Rdi, Edi; };
    union { ULONGLONG Rsi, Esi; };
    union { ULONGLONG Rbp, Ebp; };
    ULONGLONG TempEsp;
    union { ULONGLONG Rbx, Ebx; };
    union { ULONGLONG Rdx, Edx; };
    union { ULONGLONG Rcx, Ecx; };
    union { ULONGLONG Rax, Eax; };
    ULONGLONG Vector, ErrorCode;
    union { ULONGLONG Rip, Eip; };
    ULONGLONG SegCs;
    union { ULONGLONG RFlags, EFlags; };
    union { ULONGLONG Rsp, HardwareEsp; };  /* always pushed in long mode */
    ULONGLONG HardwareSegSs;
} KTRAP_FRAME, *PKTRAP_FRAME;
#else
typedef struct _KTRAP_FRAME {
    ULONG Gs, Fs, Es, Ds;
    ULONG Edi, Esi, Ebp, TempEsp, Ebx, Edx, Ecx, Eax;
    ULONG Vector, ErrorCode;
    ULONG Eip, SegCs, EFlags;
    ULONG HardwareEsp, HardwareSegSs;   /* only valid when coming from ring 3 */
} KTRAP_FRAME, *PKTRAP_FRAME;
#endif

/* ------------------------------------------------------------ DPC */
typedef struct _KDPC *PKDPC;
typedef VOID (*PKDEFERRED_ROUTINE)(PKDPC Dpc, PVOID DeferredContext, PVOID SystemArgument1, PVOID SystemArgument2);

typedef struct _KDPC {
    LIST_ENTRY DpcListEntry;
    PKDEFERRED_ROUTINE DeferredRoutine;
    PVOID DeferredContext;
    PVOID SystemArgument1;
    PVOID SystemArgument2;
    BOOLEAN Inserted;
} KDPC;

VOID    KeInitializeDpc(PKDPC Dpc, PKDEFERRED_ROUTINE Routine, PVOID Context);
BOOLEAN KeInsertQueueDpc(PKDPC Dpc, PVOID SystemArgument1, PVOID SystemArgument2);
BOOLEAN KeRemoveQueueDpc(PKDPC Dpc);

/* ------------------------------------------------------------ dispatcher objects */
typedef enum _KOBJECTS {
    EventNotificationObject = 0,
    EventSynchronizationObject = 1,
    MutantObject = 2,
    SemaphoreObject = 5,
    ThreadObject = 6,
    TimerNotificationObject = 8,
    TimerSynchronizationObject = 9,
} KOBJECTS;

/* 32-bit code inside 64-bit ApexOS (WoW64, apexwin/wow) keeps kernel objects in its own memory
   with the 64-bit kernel's layout, so the kernel works on them where they are */
#ifdef APEX_WOW64
typedef struct { ULONGLONG Flink, Blink; } __attribute__((aligned(8))) KLIST_ENTRY;
#define KPOINTER(T)     ULONGLONG __attribute__((aligned(8)))
#define KQUAD           ULONGLONG __attribute__((aligned(8)))
#else
typedef LIST_ENTRY KLIST_ENTRY;
#define KPOINTER(T)     T
#define KQUAD           ULONGLONG
#endif

typedef struct _DISPATCHER_HEADER {
    UCHAR Type;
    UCHAR Reserved[3];
    LONG  SignalState;
    KLIST_ENTRY WaitListHead;
} DISPATCHER_HEADER;

typedef enum _EVENT_TYPE { NotificationEvent, SynchronizationEvent } EVENT_TYPE;
typedef enum _WAIT_TYPE { WaitAll, WaitAny } WAIT_TYPE;
typedef enum _KWAIT_REASON { Executive, UserRequest, WrQueue, DelayExecution } KWAIT_REASON;

typedef struct _KEVENT { DISPATCHER_HEADER Header; } KEVENT, *PKEVENT;
typedef struct _KSEMAPHORE { DISPATCHER_HEADER Header; LONG Limit; } KSEMAPHORE, *PKSEMAPHORE;

typedef struct _KTIMER {
    DISPATCHER_HEADER Header;
    KQUAD DueTime;                  /* in clock ticks (ms) */
    KLIST_ENTRY TimerListEntry;
    KPOINTER(PKDPC) Dpc;
    LONG Period;                    /* ms, 0 = one shot */
    BOOLEAN Inserted;
} KTIMER, *PKTIMER;

typedef struct _KTHREAD *PKTHREAD;

typedef struct _KWAIT_BLOCK {
    LIST_ENTRY WaitListEntry;
    PKTHREAD Thread;
    PVOID Object;
    NTSTATUS WaitKey;
    BOOLEAN Linked;
} KWAIT_BLOCK, *PKWAIT_BLOCK;

#define THREAD_WAIT_OBJECTS     4
#define MAXIMUM_WAIT_OBJECTS    8

typedef VOID (*PKSTART_ROUTINE)(PVOID StartContext);

typedef enum _KTHREAD_STATE {
    Initialized, Ready, Running, Standby, Terminated, Waiting
} KTHREAD_STATE;

#ifdef APEX_WOW64
/* WoW64: what 32-bit code sees of a thread (apexwin/wow/wowabi.h, WOW_KTHREAD) */
typedef struct _KTHREAD {
    ULONG Real;                             /* the 64-bit KTHREAD (in the low 4 GB) */
    ULONG ThreadId;
    PVOID W32Thread;
    PVOID AddressSpace;
    PVOID StackBase;
    ULONG StackSize;
    ULONGLONG CycleTicks;
} KTHREAD, ETHREAD, *PETHREAD;
#else
typedef struct _KTHREAD {
    DISPATCHER_HEADER Header;               /* signalled on termination */
    ULONG_PTR KernelStack;                  /* saved ESP/RSP while switched out */
    PVOID StackBase;                        /* lowest address of the stack */
    ULONG StackSize;
    UCHAR State;
    CHAR  Priority;
    CHAR  BasePriority;
    UCHAR Quantum;
    LIST_ENTRY ReadyListEntry;
    LIST_ENTRY ThreadListEntry;
    KWAIT_BLOCK WaitBlock[MAXIMUM_WAIT_OBJECTS + 1];   /* +1: timeout block */
    ULONG WaitCount;
    NTSTATUS WaitStatus;
    KTIMER Timer;
    PKSTART_ROUTINE StartRoutine;
    PVOID StartContext;
    ULONG ThreadId;
    ULONGLONG CycleTicks;                   /* clock ticks spent running */
    CHAR  Name[24];
    ULONG TlsBase;                          /* POSIX threads: the base of their %gs segment */
    ULONG TebBase;                          /* Windows programs: their TEB, the base of %fs */
    PVOID W32Thread;                        /* Windows programs: apexwin/w32's data */
    PVOID AddressSpace;                     /* Windows programs: their low 2 GB (MM_SPACE), or NULL */
    PVOID PxThread;                         /* POSIX threads: kernel/px's data */
    PVOID Px64Thread;                       /* 64-bit Linux programs: kernel/px64's data (Milestone 39) */
    PVOID GlContext;                        /* Apex GL: the thread's current context */
    PVOID WowThread;                        /* WoW64: what 32-bit code sees of this thread (WOW_KTHREAD) */
    ULONGLONG ReadySince;                   /* KeTickCount when it last became ready (starvation boosts) */
    UCHAR HogQuanta;                        /* whole quanta run in a row without waiting */
    BOOLEAN NoBoost;                        /* demoted for hogging: no more boosts */
    BOOLEAN Starved;                        /* running on a starvation boost (back to base after one quantum) */
    UCHAR FpuArea[512 + 16];                /* x87/SSE state (FXSAVE), switched with the thread */
} KTHREAD, ETHREAD, *PETHREAD;
#endif

#define LOW_PRIORITY            0
#define LOW_REALTIME_PRIORITY   16
#define HIGH_PRIORITY           31
#define THREAD_PRIORITY_NORMAL  8

extern volatile ULONG KeStarvationBoosts;   /* ready threads lifted after waiting too long (Milestone 27) */

VOID    KeInitializeEvent(PKEVENT Event, EVENT_TYPE Type, BOOLEAN State);
LONG    KeSetEvent(PKEVENT Event, KPRIORITY Increment, BOOLEAN Wait);
LONG    KeResetEvent(PKEVENT Event);
VOID    KeClearEvent(PKEVENT Event);
LONG    KeReadStateEvent(PKEVENT Event);
VOID    KeInitializeSemaphore(PKSEMAPHORE Sem, LONG Count, LONG Limit);
LONG    KeReleaseSemaphore(PKSEMAPHORE Sem, KPRIORITY Increment, LONG Adjustment, BOOLEAN Wait);

VOID    KeInitializeTimer(PKTIMER Timer);
VOID    KeInitializeTimerEx(PKTIMER Timer, int Type);
BOOLEAN KeSetTimerEx(PKTIMER Timer, LARGE_INTEGER DueTime, LONG Period, PKDPC Dpc);
BOOLEAN KeSetTimer(PKTIMER Timer, LARGE_INTEGER DueTime, PKDPC Dpc);
BOOLEAN KeCancelTimer(PKTIMER Timer);

NTSTATUS KeWaitForSingleObject(PVOID Object, KWAIT_REASON Reason, KPROCESSOR_MODE Mode,
                               BOOLEAN Alertable, PLARGE_INTEGER Timeout);
NTSTATUS KeWaitForMultipleObjects(ULONG Count, PVOID Object[], WAIT_TYPE WaitType,
                                  KWAIT_REASON Reason, KPROCESSOR_MODE Mode,
                                  BOOLEAN Alertable, PLARGE_INTEGER Timeout,
                                  PKWAIT_BLOCK WaitBlockArray);
NTSTATUS KeDelayExecutionThread(KPROCESSOR_MODE Mode, BOOLEAN Alertable, PLARGE_INTEGER Interval);
VOID     KeSleepMs(ULONG Milliseconds);       /* ApexOS convenience */

/* relative NT time helpers: 100 ns units, negative = relative */
#define KE_MS_TO_RELATIVE(ms)   ((LONGLONG)(ms) * -10000LL)

PKTHREAD KeGetCurrentThread(VOID);
VOID     KeSetThreadTeb(PVOID Teb);               /* Windows programs: %fs points at this thread's TEB */
NTSTATUS PsCreateSystemThread(PKTHREAD *ThreadOut, PKSTART_ROUTINE Start, PVOID Context,
                              CHAR Priority, PCSTR Name);
VOID     PsTerminateSystemThread(NTSTATUS Status) DECLSPEC_NORETURN;
KPRIORITY KeSetPriorityThread(PKTHREAD Thread, KPRIORITY Priority);
ULONG    KeEnumerateThreads(PKTHREAD *Array, ULONG Max);

/* a snapshot of one thread, for Task Manager */
typedef struct _THREAD_SNAPSHOT {
    ULONG ThreadId;
    CHAR Name[24];
    UCHAR State;
    CHAR Priority;
    BOOLEAN Idle;
    ULONGLONG CycleTicks;       /* clock ticks spent running */
    ULONG StackSize;
} THREAD_SNAPSHOT;
ULONG KeSnapshotThreads(THREAD_SNAPSHOT *Out, ULONG Max);
VOID     KeYieldExecution(VOID);
extern BOOLEAN KeSseEnabled;              /* SSE/SSE2 usable (CR4.OSFXSR set) */

/* ------------------------------------------------------------ time */
extern volatile ULONGLONG KeTickCount;   /* ms since boot */
ULONGLONG KeQueryTickCount(VOID);
ULONG    KeQueryTimeIncrement(VOID);
VOID     KeStallExecutionProcessor(ULONG Microseconds);

/* ------------------------------------------------------------ interrupts */
struct _KINTERRUPT;
typedef BOOLEAN (*PKSERVICE_ROUTINE)(struct _KINTERRUPT *Interrupt, PVOID ServiceContext);

typedef struct _KINTERRUPT {
    LIST_ENTRY InterruptListEntry;
    PKSERVICE_ROUTINE ServiceRoutine;
    PVOID ServiceContext;
    ULONG Vector;
    ULONG Irq;
    ULONG Count;
    BOOLEAN Connected;
} KINTERRUPT, *PKINTERRUPT;

#define PRIMARY_VECTOR_BASE 0x30        /* PIC IRQs land at 0x30-0x3F, like NT */

NTSTATUS IoConnectInterrupt(PKINTERRUPT *InterruptObject, PKSERVICE_ROUTINE ServiceRoutine,
                            PVOID ServiceContext, ULONG Irq);
VOID     IoDisconnectInterrupt(PKINTERRUPT Interrupt);
BOOLEAN  KeSynchronizeExecution(PKINTERRUPT Interrupt, BOOLEAN (*Routine)(PVOID), PVOID Context);
ULONG    KeGetInterruptCount(ULONG Irq);

/* ------------------------------------------------------------ bugcheck */
#define IRQL_NOT_LESS_OR_EQUAL              0x0000000A
#define KMODE_EXCEPTION_NOT_HANDLED         0x0000001E
#define PHASE0_INITIALIZATION_FAILED        0x00000031
#define PHASE1_INITIALIZATION_FAILED        0x00000032
#define HAL_INITIALIZATION_FAILED           0x0000005C
#define NO_MORE_SYSTEM_PTES                 0x0000003F
#define PAGE_FAULT_IN_NONPAGED_AREA         0x00000050
#define BAD_POOL_HEADER                     0x00000019
#define MANUALLY_INITIATED_CRASH            0x000000E2
#define UNEXPECTED_KERNEL_MODE_TRAP         0x0000007F
#define INACCESSIBLE_BOOT_DEVICE            0x0000007B
#define ATTEMPTED_SWITCH_FROM_DPC           0x000000B8
#define APEX_ASSERTION_FAILURE              0x000000AF

VOID KeBugCheck(ULONG Code) DECLSPEC_NORETURN;
VOID KeBugCheckEx(ULONG Code, ULONG_PTR P1, ULONG_PTR P2, ULONG_PTR P3, ULONG_PTR P4) DECLSPEC_NORETURN;
VOID KiBugCheckWithFrame(ULONG Code, ULONG_PTR P1, ULONG_PTR P2, ULONG_PTR P3, ULONG_PTR P4,
                         PKTRAP_FRAME Frame) DECLSPEC_NORETURN;

#define ASSERT(e) do { if (!(e)) KeBugCheckEx(APEX_ASSERTION_FAILURE, (ULONG_PTR)__LINE__, \
                       (ULONG_PTR)__FILE__, (ULONG_PTR)#e, 0); } while (0)

/* ------------------------------------------------------------ processor info */
typedef struct _KPROCESSOR_INFO {
    CHAR  VendorString[13];
    CHAR  BrandString[49];
    ULONG Family, Model, Stepping;
    ULONG FeatureEdx, FeatureEcx;
    ULONGLONG TscPerMs;
    ULONG ProcessorCount;           /* in the ACPI tables (Milestone 27) */
    ULONG ProcessorsOnline;         /* started and taking work, this one included */
} KPROCESSOR_INFO;
/* the other processors (mp.c): work split across all of them. Routine must only compute on kernel
   memory: no waiting, no locks, no allocating, no I/O. Runs serially when there's one processor. */
typedef VOID (*KPARALLEL_ROUTINE)(PVOID Context, ULONG Index);
VOID KeParallelFor(ULONG Count, KPARALLEL_ROUTINE Routine, PVOID Context);
VOID KeStartProcessors(VOID);
extern ULONG KeHelperPieces;
ULONG KeRunSelfTests(VOID (*Out)(PCSTR Line));   /* selftest.c: the number that failed */
ULONG KeParallelSlots(VOID);         /* how many may run at once (for per-worker scratch space) */
ULONG KeCurrentProcessorSlot(VOID);  /* 0 on the boot processor, 1.. on the others */
extern ULONG MmKernelCr3;
VOID MmSetLowIdentity(BOOLEAN On);
VOID MiInitializePatOnThisProcessor(VOID);
extern KPROCESSOR_INFO KeProcessorInfo;

/* ------------------------------------------------------------ system info */
extern PLOADER_PARAMETER_BLOCK KeLoaderBlock;
extern BOOT_EFI_INFO KeEfiInfo;                    /* Magic == LOADER_EFI_MAGIC when started through UEFI */
BOOLEAN KeBootedFromUefi(VOID);
extern ULONG NtBuildNumber;
extern const char *NtVersionString;

PVOID KeFindBootModule(PCSTR Name, PULONG Size);   /* "\APEX\FONTS\APXUI.FNT" */
BOOLEAN KeHasBootOption(PCSTR Option);             /* "/NOSOUND" ... */

/* ------------------------------------------------------------ HAL */
VOID    HalInitSystemPhase0(VOID);
VOID    HalEnableSystemInterrupt(ULONG Irq);
VOID    HalDisableSystemInterrupt(ULONG Irq);
VOID    HalEndOfInterrupt(ULONG Irq);
BOOLEAN HalIsSpuriousInterrupt(ULONG Irq);
VOID    HalInitializeClock(ULONG HertzRate);
BOOLEAN HalIsPitCounting(VOID);
ULONGLONG HalEstimateTscHz(VOID);
BOOLEAN HalStartLapicClock(ULONG HertzRate, ULONGLONG TscPerMs);
VOID    HalReturnToFirmware(int Routine) DECLSPEC_NORETURN;   /* 0 = reboot, 1 = power off */
#define HalRebootRoutine    0
#define HalPowerDownRoutine 1

typedef struct _TIME_FIELDS {
    SHORT Year, Month, Day, Hour, Minute, Second, Milliseconds, Weekday;
} TIME_FIELDS, *PTIME_FIELDS;
BOOLEAN HalQueryRealTimeClock(PTIME_FIELDS Time);
BOOLEAN HalSetRealTimeClock(PTIME_FIELDS Time);
VOID    HalCpuPowerInit(VOID);                          /* cpupower.c (Milestone 36) */
PCSTR   HalCpuPowerDescribe(VOID);           /* local time, like Windows keeps it */

/* PCI configuration space */
typedef struct _PCI_DEVICE_INFO {
    UCHAR Bus, Device, Function, Reserved;
    USHORT VendorId, DeviceId;
    UCHAR ClassCode, SubClass, ProgIf, RevisionId;
    UCHAR InterruptLine, InterruptPin, HeaderType, Reserved2;
    ULONG Bar[6];
} PCI_DEVICE_INFO, *PPCI_DEVICE_INFO;

ULONG   HalPciReadConfig(ULONG Bus, ULONG Dev, ULONG Fn, ULONG Offset);
VOID    HalPciWriteConfig(ULONG Bus, ULONG Dev, ULONG Fn, ULONG Offset, ULONG Value);
ULONG   HalPciEnumerate(PPCI_DEVICE_INFO Out, ULONG Max);
BOOLEAN HalPciFindDevice(USHORT Vendor, USHORT Device, PPCI_DEVICE_INFO Out);
VOID    HalPciEnableBusMaster(PPCI_DEVICE_INFO Dev);
const char *HalPciClassName(UCHAR Class, UCHAR SubClass);

/* ACPI (power off) */
VOID    HalpAcpiInitialize(VOID);
VOID    KiUsePmTimer(USHORT Port, BOOLEAN Bits32);
ULONGLONG KeQueryInterruptTimeNs(VOID);     /* ns since boot, from the PM timer when there is one */
extern ULONG KiClockInterrupts;
BOOLEAN HalpAcpiPowerOff(VOID);
PVOID   HalpAcpiFindTable(PCSTR Signature);
VOID    HalpAcpiReleaseSci(VOID);                 /* ACPICA took the SCI over (Milestone 35) */
VOID    HalpAcpiSignalButtons(ULONG Bits);        /* 0x100 power, 0x200 sleep, from ACPICA's fixed events */
ULONG   HalAcpiPollButtons(VOID);                 /* 1 = power button pressed, 2 = sleep button, 0 = neither */
VOID    HalpAcpiReset(VOID);                      /* the FADT reset register (restart on real PCs) */

/* ------------------------------------------------------------ Kd (debug output) */
VOID  KdInitSystem(VOID);
ULONG DbgPrint(PCSTR Format, ...);
ULONG KdReadLog(PCHAR Buffer, ULONG Size);  /* copy of the in-memory kernel log */
/* the event log (Event Viewer): every line of kernel output, with a time and a level */
enum { KD_EVENT_INFO, KD_EVENT_WARNING, KD_EVENT_ERROR };
typedef struct _KD_EVENT {
    ULONG Number;
    ULONGLONG TimeMs;                   /* since boot */
    UCHAR Level;
    CHAR Source[24];
    CHAR Text[132];
} KD_EVENT;
VOID  KdLogEvent(UCHAR Level, PCSTR Source, PCSTR Text);
UCHAR KdClassifyEvent(PCSTR Text);
ULONG KdReadEvents(KD_EVENT *Out, ULONG Max);   /* oldest first, the newest Max */
VOID  KdClearEvents(VOID);
#define KdPrint(x) DbgPrint x

/* ------------------------------------------------------------ Inbv (boot video, used by bugcheck) */
VOID    InbvInitialize(PVOID FrameBufferVa);
BOOLEAN InbvIsAvailable(VOID);
VOID    InbvSolidColorFill(ULONG Left, ULONG Top, ULONG Right, ULONG Bottom, ULONG Rgb);
VOID    InbvDrawString(ULONG X, ULONG Y, PCSTR Text, ULONG Rgb, ULONG Scale);
ULONG   InbvScreenWidth(VOID);
ULONG   InbvScreenHeight(VOID);
PVOID   InbvFrameBuffer(VOID);
ULONG   InbvScreenPitch(VOID);
VOID    InbvSetMode(PVOID FrameBuffer, ULONG Width, ULONG Height, ULONG Pitch);
VOID    InbvBltBuffer(const ULONG *Bits, ULONG Width, ULONG Height, ULONG Stride);   /* 32-bit pixels, Stride in pixels */

/* ------------------------------------------------------------ the stop screen and crash record (Milestone 27) */
typedef struct _KE_PANIC_INFO {
    ULONG Code;
    PCSTR Name;                         /* IRQL_NOT_LESS_OR_EQUAL ... */
    ULONG_PTR Parameters[4];
    ULONG Percent;                      /* the crash record being saved: 0 - 100 */
    ULONG SecondsLeft;                  /* until the restart; 0xFFFFFFFF: no restart (/NOREBOOTONCRASH) */
    BOOLEAN Saved;                      /* the crash record reached the disk */
    PCSTR Culprit;                      /* "Function+0x1A" of the code that stopped, or NULL */
} KE_PANIC_INFO;
typedef VOID (*PKE_PANIC_PAINTER)(const KE_PANIC_INFO *Info);
extern PKE_PANIC_PAINTER KePanicPainter;    /* apexwin/crashscreen.c: the theme's stop screen */
extern volatile BOOLEAN KeBugCheckInProgress;

#define CRASH_FRAMES 16
/* 8 KB, in the 16 sectors in front of disk 0's first partition (IoWriteCrashRecord) */
typedef struct _CRASH_RECORD {
    CHAR Magic[8];                      /* "APXCRSH2" */
    ULONG Version;                      /* 1; 0 = cleared */
    ULONG Code;
    ULONGLONG Parameters[4];
    USHORT Year, Month, Day, Hour, Minute, Second;
    ULONGLONG UptimeMs;
    ULONG Irql;
    ULONG Bits;                         /* 32 or 64 */
    CHAR Name[48];
    CHAR Thread[32];
    CHAR Detail[320];                   /* registers, or the failed assertion */
    ULONG KernelStamp;                  /* the kernel's PE stamp: frames can be named by the same kernel only */
    ULONG FrameCount;
    ULONGLONG Frames[CRASH_FRAMES];
    ULONG LogLength;
    CHAR Log[0x1D98];                   /* the end of the kernel log */
} __attribute__((packed)) CRASH_RECORD;
_Static_assert(sizeof(CRASH_RECORD) == 0x2000, "the crash record is 16 sectors");

/* kesym.c (Milestone 35): the kernel's function names, from APEXKRNL.SYM */
ULONG    KeKernelStamp(VOID);
BOOLEAN  KeIsKernelCode(ULONG_PTR Address);
NTSTATUS KeLoadKernelSymbols(PCWSTR Path);
BOOLEAN  KeLookupSymbol(ULONG_PTR Address, PCHAR Out, ULONG OutSize);
BOOLEAN  KeLookupReturnAddress(ULONG_PTR Address, PCHAR Out, ULONG OutSize);
ULONG_PTR KeFunctionStart(ULONG_PTR ReturnAddress);
ULONG    KeCaptureStack(ULONG_PTR Sp, ULONG_PTR Pc, ULONGLONG *Frames, ULONG Max);

#endif
