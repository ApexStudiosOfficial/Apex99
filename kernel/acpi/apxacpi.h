/*
 * apxacpi.h - between ApexOS and ACPICA (Milestone 35). ACPICA's headers and ApexOS's both define
 * BOOLEAN, UINT32 and so on, so the two sides never include each other's: they meet here, in plain
 * C types. kernel/hal/acpiglue.c (ApexOS's side) gives ACPICA's OS layer (kernel/acpi/oslapex.c)
 * the kernel's services; kernel/acpi/acpimgr.c (ACPICA's side) gives ApexOS the answers.
 */
#ifndef APXACPI_H
#define APXACPI_H

/* ---------------------------------------------------------------- kernel services, for ACPICA */
void *ApxAlloc(unsigned long Size);
void ApxFree(void *P);
void *ApxMap(unsigned long long Pa, unsigned long Len);
unsigned long long ApxPhys(void *Va);
unsigned long ApxThreadId(void);
void ApxSleepMs(unsigned long Ms);
void ApxStallUs(unsigned long Us);
unsigned long long ApxTime100ns(void);
void *ApxSemCreate(unsigned long Max, unsigned long Initial);
void ApxSemDelete(void *S);
int ApxSemWait(void *S, unsigned long Units, unsigned long Ms);        /* 0 ok, -1 timed out; Ms 0xFFFF: for ever */
void ApxSemSignal(void *S, unsigned long Units);
void *ApxLockCreate(void);
void ApxLockDelete(void *L);
unsigned long ApxLockAcquire(void *L);
void ApxLockRelease(void *L, unsigned long Flags);
int ApxQueueWork(void (*Fn)(void *), void *Ctx);
void ApxWaitWork(void);
int ApxStartThread(void (*Fn)(void *), void *Ctx, const char *Name);
int ApxConnectIrq(unsigned long Irq, int (*Isr)(void *), void *Ctx, void **Handle);
void ApxDisconnectIrq(void *Handle);
unsigned long ApxPciRead(unsigned long Seg, unsigned long Bus, unsigned long Dev, unsigned long Fn, unsigned long Reg, unsigned long Width);
void ApxPciWrite(unsigned long Seg, unsigned long Bus, unsigned long Dev, unsigned long Fn, unsigned long Reg, unsigned long long Value, unsigned long Width);
unsigned long ApxInPort(unsigned long Port, unsigned long Width);
void ApxOutPort(unsigned long Port, unsigned long Value, unsigned long Width);
void ApxPrint(const char *Text);
unsigned long long ApxRsdp(void);
int ApxBootOption(const char *Option);
void ApxReleaseOldSci(void);                    /* the HAL's own SCI handler steps aside for ACPICA's */
void ApxButtonPressed(unsigned long Bits);      /* 0x100 power, 0x200 sleep (as HalAcpiPollButtons reports them) */
void ApxFatal(const char *What);

/* ---------------------------------------------------------------- ACPICA's answers, for ApexOS */
typedef struct _APX_POWER_STATUS {
    int Batteries;              /* how many batteries are present */
    int Percent;                /* their charge, 0-100; -1 unknown */
    int Charging, Discharging;  /* 1 when so */
    int OnAc;                   /* 1 on mains power (or no battery), 0 on battery, -1 unknown */
    int MinutesLeft;            /* on battery: the estimate; -1 unknown */
    int Critical;               /* the battery is at its critical level */
    char Model[32];             /* the first battery's model and maker, from _BIF/_BIX */
    char Maker[32];
    unsigned long DesignMwh, FullMwh, NowMwh, RateMw;
    int LidOpen;                /* 1 open, 0 shut, -1 no lid */
    int ThermalZones;
    int TempTenthsC;            /* the hottest thermal zone, tenths of a degree; -1 none */
    int CriticalTenthsC;        /* its critical trip point; -1 none */
    unsigned long Events;       /* bumped whenever something above changed */
} APX_POWER_STATUS;

int  AcpiMgrStart(void);                        /* 1 when ACPICA runs the machine */
int  AcpiMgrRunning(void);
void AcpiMgrPowerStatus(APX_POWER_STATUS *Out);
int  AcpiMgrPowerOff(void);                     /* returns only if it didn't work */
int  AcpiMgrCanSleep(void);                     /* S3 is there */
int  AcpiMgrSleep(void);                        /* S3; returns after waking: 0 ok, -1 not done */
int  AcpiMgrRestart(void);
void AcpiMgrDescribe(char *Out, unsigned long Size);   /* for System Information */
int  AcpiMgrBrightness(void);                   /* the built-in screen's brightness, 0-100; -1 none (ACPI _BCL/_BCM) */
int  AcpiMgrSetBrightness(int Percent);         /* 0 ok */
unsigned long AcpiMgrBrightnessEvents(void);    /* bumped when the brightness keys changed it */
/* the processor's idle states (Milestone 36): from the first processor's _CST, after telling the
   firmware (_OSC/_PDC) that ApexOS can use MWAIT. Only "FFixedHW" (MWAIT) states are listed. */
typedef struct { unsigned char Type; unsigned long Hint; unsigned long LatencyUs; unsigned long PowerMw; } APX_CSTATE;
int  AcpiMgrIdleStates(APX_CSTATE *Out, int Max, unsigned long PdcCaps);

#endif
