/*
 * acpi.c - the ACPI the kernel needs before (and without) ACPICA: the tables, soft-off (\_S5),
 * the PM timer, the power and sleep buttons, and the FADT reset register.
 *
 * Milestone 32: on real laptops the firmware leaves general-purpose events (GPEs) enabled that no
 * one handles; once the SCI is unmasked they fire for ever (an SCI storm). So every GPE is turned
 * off here, and only the fixed power and sleep button events are left on. Milestone 35: ACPICA
 * (kernel/acpi) takes the SCI over when it starts (HalpAcpiReleaseSci) and reports the buttons
 * back through HalpAcpiSignalButtons; HalAcpiPollButtons is what the desktop asks either way.
 * When started through UEFI the RSDP comes from the firmware (KeEfiInfo), not the BIOS area.
 */
#include "../inc/apex.h"
#include "../acpi/apxacpi.h"

#pragma pack(push, 1)
typedef struct { char Sig[8]; UCHAR Checksum; char Oem[6]; UCHAR Rev; ULONG Rsdt; ULONG Length; ULONGLONG Xsdt; UCHAR XChecksum, Reserved[3]; } RSDP;
typedef struct { char Sig[4]; ULONG Length; UCHAR Rev, Checksum; char Oem[6], OemTable[8];
                 ULONG OemRev, CreatorId, CreatorRev; } SDT_HEADER;
#pragma pack(pop)

#define PM1_PWRBTN  0x0100
#define PM1_SLPBTN  0x0200

static PKINTERRUPT AcpiSciInt;
static BOOLEAN AcpiReady;                   /* \_S5 found */
static BOOLEAN AcpiSmiValid;
static UCHAR  AcpiEnableValue;
static ULONG  AcpiSmiCmd;
static USHORT AcpiSlpTypB, AcpiSlpTypA;
static volatile LONG AcpiButtons;           /* PM1 status bits seen: 0x100 power, 0x200 sleep */
static USHORT AcpiPm1bEn, AcpiPm1aEn;       /* the PM1 enable registers */
static BOOLEAN AcpiResetValid;
static ULONGLONG AcpiResetAddress;
static UCHAR  AcpiResetValue, AcpiResetSpace;   /* 0 memory, 1 I/O */
static USHORT AcpiPm1bSts, AcpiPm1aSts;     /* the PM1 status registers */
static USHORT AcpiPm1aCnt, AcpiPm1bCnt;

static PVOID MapPhys(ULONGLONG Pa, ULONG Len) { return MmMapIoSpace((ULONG_PTR)Pa, Len, MmCached); }

static RSDP *FindRsdp(VOID)
{
    if (KeBootedFromUefi() && KeEfiInfo.Rsdp) {
        RSDP *r = MapPhys(KeEfiInfo.Rsdp, sizeof(RSDP));
        if (r && !memcmp(r->Sig, "RSD PTR ", 8)) return r;
    }
    ULONG ebda = (ULONG)(*(USHORT *)MapPhys(0x40E, 2)) << 4;
    ULONG ranges[2][2] = { { ebda, ebda + 1024 }, { 0xE0000, 0x100000 } };
    for (int r = 0; r < 2; r++) {
        if (!ranges[r][0]) continue;
        for (ULONG a = ranges[r][0]; a < ranges[r][1]; a += 16) {
            char *p = MapPhys(a, 20);
            if (memcmp(p, "RSD PTR ", 8)) continue;
            UCHAR sum = 0;
            for (int i = 0; i < 20; i++) sum += (UCHAR)p[i];
            if (!sum) return MapPhys(a, sizeof(RSDP));
        }
    }
    return NULL;
}

/* a table by its signature, from the XSDT (ACPI 2.0+, below 4 GB) or the RSDT */
PVOID HalpAcpiFindTable(PCSTR Signature)
{
    RSDP *rsdp = FindRsdp();
    if (!rsdp) return NULL;
    BOOLEAN x = rsdp->Rev >= 2 && rsdp->Xsdt && rsdp->Xsdt < 0x100000000ull;
    ULONGLONG pa = x ? rsdp->Xsdt : rsdp->Rsdt;
    if (!pa) return NULL;
    SDT_HEADER *t = MapPhys(pa, sizeof(SDT_HEADER));
    t = MapPhys(pa, t->Length);
    ULONG size = x ? 8 : 4, n = (t->Length - sizeof(SDT_HEADER)) / size;
    PUCHAR e = (PUCHAR)(t + 1);
    for (ULONG i = 0; i < n; i++) {
        ULONGLONG a = x ? *(ULONGLONG *)(e + i * 8) : *(ULONG *)(e + i * 4);
        if (!a || a >= 0x100000000ull) continue;
        SDT_HEADER *h = MapPhys(a, sizeof(SDT_HEADER));
        if (!memcmp(h->Sig, Signature, 4)) return MapPhys(a, h->Length);
    }
    return NULL;
}

static USHORT Pm1Status(VOID)
{
    USHORT v = READ_PORT_USHORT(AcpiPm1aSts);
    if (AcpiPm1bSts) v |= READ_PORT_USHORT(AcpiPm1bSts);
    return v;
}

static VOID Pm1Clear(USHORT Bits)
{
    WRITE_PORT_USHORT(AcpiPm1aSts, Bits);          /* write 1 to clear */
    if (AcpiPm1bSts) WRITE_PORT_USHORT(AcpiPm1bSts, Bits);
}

/* the SCI, until ACPICA has it: only the buttons are enabled, so only they can raise it */
static BOOLEAN AcpiSci(PKINTERRUPT Interrupt, PVOID Context)
{
    UNREFERENCED_PARAMETER(Interrupt); UNREFERENCED_PARAMETER(Context);
    USHORT st = Pm1Status() & (PM1_PWRBTN | PM1_SLPBTN);
    if (!st) return FALSE;
    Pm1Clear(st);
    __atomic_or_fetch(&AcpiButtons, st, __ATOMIC_SEQ_CST);
    return TRUE;
}

/* every general-purpose event off and its status cleared (one GPE block) */
static VOID GpeOff(ULONG Block, ULONG Base, UCHAR Len)
{
    if (!Base || Base > 0xFFFF || !Len) return;
    ULONG half = Len / 2;
    for (ULONG i = 0; i < half; i++) {
        WRITE_PORT_UCHAR((USHORT)(Base + half + i), 0x00);      /* enable */
        WRITE_PORT_UCHAR((USHORT)(Base + i), 0xFF);             /* status */
    }
    DbgPrint("ACPI: GPE%u block at %04x: %u events turned off\n", Block, Base, half * 8);
}

VOID HalpAcpiInitialize(VOID)
{
    RSDP *rsdp = FindRsdp();
    if (!rsdp) { DbgPrint("ACPI: no RSDP, soft power-off unavailable\n"); return; }
    UCHAR *fadt = HalpAcpiFindTable("FACP");
    if (!fadt) { DbgPrint("ACPI: no FADT\n"); return; }
    ULONG flen = ((SDT_HEADER *)fadt)->Length;

    ULONG dsdtPa = *(ULONG *)(fadt + 40);
    USHORT sci = *(USHORT *)(fadt + 46);
    AcpiSmiCmd = *(ULONG *)(fadt + 48);
    AcpiEnableValue = fadt[52];
    AcpiSmiValid = AcpiSmiCmd && AcpiSmiCmd < 0x10000 && AcpiEnableValue;
    ULONG pm1aEvt = *(ULONG *)(fadt + 56), pm1bEvt = *(ULONG *)(fadt + 60);
    AcpiPm1aCnt = (USHORT)*(ULONG *)(fadt + 64);
    AcpiPm1bCnt = (USHORT)*(ULONG *)(fadt + 68);
    ULONG gpe0 = *(ULONG *)(fadt + 80), gpe1 = *(ULONG *)(fadt + 84);
    UCHAR evtLen = fadt[88], gpe0Len = fadt[92], gpe1Len = fadt[93];
    ULONG fadtFlags = flen >= 116 ? *(ULONG *)(fadt + 112) : 0;
    /* the reset register (FADT flag RESET_REG_SUP): how real PCs want to be restarted */
    if ((fadtFlags & (1 << 10)) && flen >= 129) {
        AcpiResetSpace = fadt[116];
        AcpiResetAddress = *(ULONGLONG *)(fadt + 120);
        AcpiResetValue = fadt[128];
        AcpiResetValid = AcpiResetAddress && AcpiResetSpace <= 1;
    }
    /* the PM timer: a 3.579545 MHz counter that keeps counting whatever the CPU and the
       timer interrupts do, which makes it the clock to trust in a virtual machine */
    ULONG pmTmr = *(ULONG *)(fadt + 76);
    if (pmTmr && pmTmr < 0x10000 && fadt[91] == 4 && !KeHasBootOption("/NOPMTIMER"))
        KiUsePmTimer((USHORT)pmTmr, (fadtFlags & (1 << 8)) != 0);

    SDT_HEADER *dsdt = MapPhys(dsdtPa, sizeof(SDT_HEADER));
    UCHAR *aml = MapPhys(dsdtPa, dsdt->Length);
    ULONG len = dsdt->Length;
    for (ULONG i = sizeof(SDT_HEADER); i + 8 < len; i++) {
        if (memcmp(aml + i, "_S5_", 4) != 0) continue;
        BOOLEAN nameOp = aml[i - 1] == 0x08 || (aml[i - 2] == 0x08 && aml[i - 1] == '\\');
        if (!nameOp || aml[i + 4] != 0x12) continue;
        UCHAR *p = aml + i + 5;
        p += ((*p & 0xC0) >> 6) + 2;          /* PkgLength + NumElements */
        if (*p == 0x0A) p++;
        AcpiSlpTypA = (USHORT)(*p << 10);
        p++;
        if (*p == 0x0A) p++;
        AcpiSlpTypB = (USHORT)(*p << 10);
        break;
    }
    AcpiReady = AcpiPm1aCnt != 0;

    /* into ACPI mode, if the firmware left us in legacy mode */
    BOOLEAN acpiMode = AcpiPm1aCnt && (READ_PORT_USHORT(AcpiPm1aCnt) & 1);
    if (AcpiPm1aCnt && !acpiMode && AcpiSmiValid && !KeHasBootOption("/NOACPIMODE")) {
        WRITE_PORT_UCHAR((USHORT)AcpiSmiCmd, AcpiEnableValue);
        for (int i = 0; i < 300 && !(READ_PORT_USHORT(AcpiPm1aCnt) & 1); i++)
            KeStallExecutionProcessor(10000);
        acpiMode = (READ_PORT_USHORT(AcpiPm1aCnt) & 1) != 0;
    }

    /* the fixed events: the power and sleep buttons only */
    if (pm1aEvt && pm1aEvt < 0x10000 && evtLen >= 4) {
        AcpiPm1aSts = (USHORT)pm1aEvt;
        AcpiPm1aEn = (USHORT)(pm1aEvt + evtLen / 2);
        if (pm1bEvt && pm1bEvt < 0x10000) { AcpiPm1bSts = (USHORT)pm1bEvt; AcpiPm1bEn = (USHORT)(pm1bEvt + evtLen / 2); }
        WRITE_PORT_USHORT(AcpiPm1aEn, 0);
        if (AcpiPm1bEn) WRITE_PORT_USHORT(AcpiPm1bEn, 0);
        Pm1Clear(0xFFFF);
        GpeOff(0, gpe0, gpe0Len);
        GpeOff(1, gpe1, gpe1Len);
        if (sci >= 1 && sci <= 15 && sci != 2 && NT_SUCCESS(IoConnectInterrupt(&AcpiSciInt, AcpiSci, NULL, sci))) {
            WRITE_PORT_USHORT(AcpiPm1aEn, PM1_PWRBTN | PM1_SLPBTN);
            if (AcpiPm1bEn) WRITE_PORT_USHORT(AcpiPm1bEn, PM1_PWRBTN | PM1_SLPBTN);
            DbgPrint("ACPI: SCI on IRQ %u, power and sleep buttons enabled\n", sci);
        }
    }
    DbgPrint("ACPI: %s mode, power button %s, reset register %s\n", acpiMode ? "ACPI" : "legacy",
             AcpiPm1aSts ? "watched" : "not found",
             AcpiResetValid ? (AcpiResetSpace ? "(I/O)" : "(memory)") : "none");
    DbgPrint("ACPI: PM1a_CNT=%04x PM1b_CNT=%04x SLP_TYPa=%x soft-off %s\n",
             AcpiPm1aCnt, AcpiPm1bCnt, AcpiSlpTypA >> 10, AcpiReady ? "available" : "unavailable");
}

/* ACPICA (kernel/acpi) has its own SCI handler now */
VOID HalpAcpiReleaseSci(VOID)
{
    if (!AcpiSciInt) return;
    IoDisconnectInterrupt(AcpiSciInt);
    AcpiSciInt = NULL;
}

VOID HalpAcpiSignalButtons(ULONG Bits)
{
    __atomic_or_fetch(&AcpiButtons, (LONG)(Bits & (PM1_PWRBTN | PM1_SLPBTN)), __ATOMIC_SEQ_CST);
}

ULONG HalAcpiPollButtons(VOID)
{
    ULONG b = (ULONG)__atomic_exchange_n(&AcpiButtons, 0, __ATOMIC_SEQ_CST) & 0xFFFF;
    if (!AcpiMgrRunning() && AcpiPm1aSts) {          /* no interrupt on some machines: look */
        USHORT st = Pm1Status() & (PM1_PWRBTN | PM1_SLPBTN);
        if (st) { Pm1Clear(st); b |= st; }
    }
    if (!(b & (PM1_PWRBTN | PM1_SLPBTN))) return 0;
    if (b & PM1_PWRBTN) { DbgPrint("ACPI: %s button pressed\n", "power"); return 1; }
    DbgPrint("ACPI: %s button pressed\n", "sleep");
    return 2;
}

BOOLEAN HalpAcpiPowerOff(VOID)
{
    if (AcpiMgrRunning()) { AcpiMgrPowerOff(); return FALSE; }
    if (!AcpiReady) return FALSE;
    if (AcpiSmiValid && !(READ_PORT_USHORT(AcpiPm1aCnt) & 1)) {
        WRITE_PORT_UCHAR((USHORT)AcpiSmiCmd, AcpiEnableValue);
        for (int i = 0; i < 300 && !(READ_PORT_USHORT(AcpiPm1aCnt) & 1); i++)
            KeStallExecutionProcessor(10000);
    }
    WRITE_PORT_USHORT(AcpiPm1aCnt, AcpiSlpTypA | (1 << 13));
    if (AcpiPm1bCnt)
        WRITE_PORT_USHORT(AcpiPm1bCnt, AcpiSlpTypB | (1 << 13));
    KeStallExecutionProcessor(100000);
    return FALSE;
}

VOID HalpAcpiReset(VOID)
{
    if (AcpiMgrRunning()) AcpiMgrRestart();
    if (!AcpiResetValid) return;
    if (AcpiResetSpace == 1) WRITE_PORT_UCHAR((USHORT)AcpiResetAddress, AcpiResetValue);
    else {
        volatile UCHAR *r = MmMapIoSpace((ULONG_PTR)AcpiResetAddress, 1, MmNonCached);
        if (r) *r = AcpiResetValue;
    }
    KeStallExecutionProcessor(100000);
}
