/*
 * kiinit.c - kernel initialization (KiInitializeKernel, phase 0 and phase 1)
 */
#include "ki.h"
#include "../../apexwin/apxwin.h"

#ifndef APEX_BUILD_NUMBER
#define APEX_BUILD_NUMBER 1
#endif

PLOADER_PARAMETER_BLOCK KeLoaderBlock;
ULONG NtBuildNumber = APEX_BUILD_NUMBER;
const char *NtVersionString = "Apex99 0." APEX_MILESTONE_STR " (Milestone " APEX_MILESTONE_STR ", " APEX_ARCH_NAME ")";
KPROCESSOR_INFO KeProcessorInfo;

extern UCHAR KiBootStackTop[];
extern VOID KiIdleLoop(VOID);

PVOID KeFindBootModule(PCSTR Name, PULONG Size)
{
    for (ULONG i = 0; i < KeLoaderBlock->ModuleCount; i++) {
        BOOT_MODULE *m = &KeLoaderBlock->Modules[i];
        if (_stricmp(m->Name, Name) == 0) {
            if (Size) *Size = m->Size;
            return (PVOID)(MM_KSEG0_BASE + m->PhysicalBase);
        }
    }
    if (Size) *Size = 0;
    return NULL;
}

BOOLEAN KeHasBootOption(PCSTR Option)
{
    return strstr(KeLoaderBlock->CommandLine, Option) != NULL;
}

static VOID KiDetectProcessor(VOID)
{
    ULONG r[4];
    __cpuid(r, 0);
    memcpy(KeProcessorInfo.VendorString + 0, &r[1], 4);
    memcpy(KeProcessorInfo.VendorString + 4, &r[3], 4);
    memcpy(KeProcessorInfo.VendorString + 8, &r[2], 4);
    KeProcessorInfo.VendorString[12] = 0;
    ULONG maxLeaf = r[0];
    if (maxLeaf >= 1) {
        __cpuid(r, 1);
        KeProcessorInfo.Stepping = r[0] & 0xF;
        KeProcessorInfo.Model = (r[0] >> 4) & 0xF;
        KeProcessorInfo.Family = (r[0] >> 8) & 0xF;
        if (KeProcessorInfo.Family == 0xF) KeProcessorInfo.Family += (r[0] >> 20) & 0xFF;
        if (KeProcessorInfo.Family >= 6) KeProcessorInfo.Model += ((r[0] >> 16) & 0xF) << 4;
        KeProcessorInfo.FeatureEcx = r[2];
        KeProcessorInfo.FeatureEdx = r[3];
    }
    __cpuid(r, 0x80000000);
    if (r[0] >= 0x80000004) {
        ULONG *b = (ULONG *)KeProcessorInfo.BrandString;
        for (ULONG leaf = 0; leaf < 3; leaf++) {
            __cpuid(r, 0x80000002 + leaf);
            b[leaf * 4 + 0] = r[0]; b[leaf * 4 + 1] = r[1];
            b[leaf * 4 + 2] = r[2]; b[leaf * 4 + 3] = r[3];
        }
        KeProcessorInfo.BrandString[48] = 0;
        /* trim leading spaces */
        char *s = KeProcessorInfo.BrandString;
        while (*s == ' ') s++;
        memmove(KeProcessorInfo.BrandString, s, strlen(s) + 1);
    }
    if (!KeProcessorInfo.BrandString[0]) {
        _snprintf(KeProcessorInfo.BrandString, sizeof(KeProcessorInfo.BrandString),
                  "%s family %u model %u", KeProcessorInfo.VendorString,
                  KeProcessorInfo.Family, KeProcessorInfo.Model);
    }
}

static VOID KiCalibrateTsc(VOID)
{
    if (!(KeProcessorInfo.FeatureEdx & (1 << 4))) return;    /* no TSC */
    /* Milestone 32: the first tick, but not for ever - on many Intel PCs started through UEFI the
       8254 is gated off (or its IRQ 0 never arrives), and then the local APIC timer takes over */
    ULONGLONG t0 = KeQueryTickCount(), limit = __rdtsc() + 0x80000000ull;   /* 0.5 - 1 s */
    BOOLEAN pit = HalIsPitCounting();
    while (KeQueryTickCount() == t0 && pit && __rdtsc() < limit) YieldProcessor();
    if (KeQueryTickCount() == t0) {
        ULONGLONG hz = HalEstimateTscHz();
        DbgPrint("Ke: no clock tick (the 8254 %s); the TSC runs at about %u MHz\n",
                 pit ? "counts, but its interrupt doesn't come" : "isn't counting", (ULONG)(hz / 1000000));
        if (!HalStartLapicClock(1000, hz / 1000))
            KeBugCheckEx(HAL_INITIALIZATION_FAILED, 0x434C4B, 0, 0, 0);    /* 'CLK': no clock at all */
        t0 = KeQueryTickCount();
        while (KeQueryTickCount() == t0) YieldProcessor();
    }
    ULONGLONG c0 = __rdtsc();
    ULONGLONG start = KeQueryTickCount();
    while (KeQueryTickCount() < start + 50) YieldProcessor();
    ULONGLONG c1 = __rdtsc();
    KeProcessorInfo.TscPerMs = (c1 - c0) / 50;
}

/* how the clock is doing: lost timer interrupts show as interrupts < milliseconds */
static VOID KiClockReport(PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
    static const ULONG at[] = { 30, 60, 120, 300 };
    for (ULONG i = 0; i < ARRAYSIZE(at); i++) {
        while (KeQueryTickCount() < at[i] * 1000ULL) KeSleepMs(1000);
        DbgPrint("Ke: clock at %u ms: %u timer interrupts\n", (ULONG)KeQueryTickCount(), KiClockInterrupts);
    }
}

/* Phase 1 runs in the System thread with interrupts and scheduling enabled. */
static VOID Phase1Initialization(PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
    KiCalibrateTsc();
    DbgPrint("Ke: phase 1, CPU \"%s\" ~%u MHz\n", KeProcessorInfo.BrandString,
             (ULONG)(KeProcessorInfo.TscPerMs / 1000));

    BOOLEAN graphics = NT_SUCCESS(ApxwInitialize());
    if (graphics)
        ApxwStartSplash();

    HalpAcpiInitialize();
    KeStartProcessors();
    PsCreateSystemThread(NULL, KiClockReport, NULL, 4, "ClockReport");
    IoInitSystem(graphics ? ApxwSplashStatus : NULL);
    if (KeHasBootOption("/FSTEST")) {
        extern VOID IoFileSystemSelfTest(VOID);
        IoFileSystemSelfTest();
    }

    if (graphics)
        ApxwStartDesktop();
    else
        KeBugCheckEx(PHASE1_INITIALIZATION_FAILED, 0x4E4F4746, 0, 0, 0);   /* 'NOGF' */
    DbgPrint("Ke: phase 1 complete, System thread exiting\n");
}

BOOT_EFI_INFO KeEfiInfo;
BOOLEAN KeBootedFromUefi(VOID) { return KeEfiInfo.Magic == LOADER_EFI_MAGIC; }

VOID KiInitializeKernel(PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    KeLoaderBlock = LoaderBlock;
    {
        BOOT_EFI_INFO *e = (BOOT_EFI_INFO *)((PUCHAR)LoaderBlock + (LOADER_EFI_PHYS - LOADER_BLOCK_PHYS));
        if (e->Magic == LOADER_EFI_MAGIC) KeEfiInfo = *e;
    }
    KiInitializeGdt(KiBootStackTop);
    KiInitializeIdt();
    KdInitSystem();
    DbgPrint("\n%s, build %u\n", NtVersionString, NtBuildNumber);
    DbgPrint("Boot options: %s\n", LoaderBlock->CommandLine);

    if (LoaderBlock->Magic != LOADER_BLOCK_MAGIC)
        KeBugCheckEx(PHASE0_INITIALIZATION_FAILED, 0, LoaderBlock->Magic, 0, 0);

    KiDetectProcessor();
    KiInitializeFpu();
    MmInitSystem(LoaderBlock);

    BOOT_FRAMEBUFFER *fb = &LoaderBlock->Framebuffer;
    DbgPrint("Ke: framebuffer %ux%ux%u pitch %u at %08x (VBE mode %x)\n",
             fb->Width, fb->Height, fb->BitsPerPixel, fb->Pitch, fb->PhysicalBase, fb->VbeMode);
    if (fb->PhysicalBase)
        InbvInitialize(MmMapIoSpace(fb->PhysicalBase, fb->Pitch * fb->Height, MmWriteCombined));
    { extern BOOLEAN KdBootLogOn; KdBootLogOn = KeHasBootOption("/BOOTLOG"); }

    ExInitializePool();
    KiInitializeScheduler();
    KiInitializeTimers();
    KiCreateIdleThread(KiBootStackTop);
    HalInitSystemPhase0();
    ObInitSystem();

    if (!NT_SUCCESS(PsCreateSystemThread(NULL, Phase1Initialization, NULL, 12, "System")))
        KeBugCheckEx(PHASE0_INITIALIZATION_FAILED, 3, 0, 0, 0);

    HalInitializeClock(1000);
    HalEnableSystemInterrupt(0);
    DbgPrint("Ke: phase 0 complete, enabling interrupts\n");

    KeLowerIrql(PASSIVE_LEVEL);         /* switches to the System thread */
    KiIdleLoop();
}
