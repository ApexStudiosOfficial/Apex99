/*
 * acpi.c - just enough ACPI to power the machine off (\_S5 soft-off),
 * which is what VirtualBox's "ACPI shutdown" path expects of a guest.
 */
#include "../inc/apex.h"
#include "../acpi/apxacpi.h"

#pragma pack(push, 1)
typedef struct { char Sig[8]; UCHAR Checksum; char Oem[6]; UCHAR Rev; ULONG Rsdt; } RSDP;
typedef struct { char Sig[4]; ULONG Length; UCHAR Rev, Checksum; char Oem[6], OemTable[8];
                 ULONG OemRev, CreatorId, CreatorRev; } SDT_HEADER;
#pragma pack(pop)

static USHORT AcpiPm1aCnt, AcpiPm1bCnt;
static USHORT AcpiSlpTypA, AcpiSlpTypB;
static ULONG  AcpiSmiCmd;
static UCHAR  AcpiEnableValue;
static BOOLEAN AcpiReady;
static PKINTERRUPT AcpiSciInt;

static PVOID MapPhys(ULONG Pa, ULONG Len) { return MmMapIoSpace(Pa, Len, MmCached); }

static RSDP *FindRsdp(VOID)
{
    ULONG ebda = (ULONG)(*(USHORT *)MapPhys(0x40E, 2)) << 4;
    ULONG ranges[2][2] = { { ebda, ebda + 1024 }, { 0xE0000, 0x100000 } };
    for (int r = 0; r < 2; r++) {
        if (!ranges[r][0]) continue;
        for (ULONG a = ranges[r][0]; a < ranges[r][1]; a += 16) {
            char *p = MapPhys(a, 20);
            if (memcmp(p, "RSD PTR ", 8) == 0) {
                UCHAR sum = 0;
                for (int i = 0; i < 20; i++) sum += (UCHAR)p[i];
                if (sum == 0) return (RSDP *)p;
            }
        }
    }
    return NULL;
}

VOID HalpAcpiInitialize(VOID)
{
    RSDP *rsdp = FindRsdp();
    if (!rsdp) { DbgPrint("ACPI: no RSDP, soft power-off unavailable\n"); return; }
    SDT_HEADER *rsdt = MapPhys(rsdp->Rsdt, sizeof(SDT_HEADER));
    rsdt = MapPhys(rsdp->Rsdt, rsdt->Length);
    ULONG entries = (rsdt->Length - sizeof(SDT_HEADER)) / 4;
    ULONG *ptrs = (ULONG *)(rsdt + 1);
    UCHAR *fadt = NULL;
    for (ULONG i = 0; i < entries; i++) {
        SDT_HEADER *h = MapPhys(ptrs[i], sizeof(SDT_HEADER));
        if (memcmp(h->Sig, "FACP", 4) == 0) { fadt = MapPhys(ptrs[i], h->Length); break; }
    }
    if (!fadt) { DbgPrint("ACPI: no FADT\n"); return; }

    ULONG dsdtPa = *(ULONG *)(fadt + 40);
    AcpiSmiCmd = *(ULONG *)(fadt + 48);
    AcpiEnableValue = fadt[52];
    AcpiPm1aCnt = (USHORT)*(ULONG *)(fadt + 64);
    AcpiPm1bCnt = (USHORT)*(ULONG *)(fadt + 68);
    /* the PM timer: a 3.579545 MHz counter that keeps counting whatever the CPU and the
       timer interrupts do, which makes it the clock to trust in a virtual machine */
    ULONG pmTmr = *(ULONG *)(fadt + 76);
    ULONG fadtFlags = ((SDT_HEADER *)fadt)->Length >= 116 ? *(ULONG *)(fadt + 112) : 0;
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
        AcpiReady = AcpiPm1aCnt != 0;
        break;
    }
    DbgPrint("ACPI: PM1a_CNT=%04x PM1b_CNT=%04x SLP_TYPa=%x soft-off %s\n",
             AcpiPm1aCnt, AcpiPm1bCnt, AcpiSlpTypA >> 10, AcpiReady ? "available" : "unavailable");
}

BOOLEAN HalpAcpiPowerOff(VOID)
{
    if (!AcpiReady) return FALSE;
    if (AcpiSmiCmd && AcpiEnableValue && !(READ_PORT_USHORT(AcpiPm1aCnt) & 1)) {
        WRITE_PORT_UCHAR(AcpiSmiCmd, AcpiEnableValue);
        for (int i = 0; i < 300 && !(READ_PORT_USHORT(AcpiPm1aCnt) & 1); i++)
            KeStallExecutionProcessor(10000);
    }
    WRITE_PORT_USHORT(AcpiPm1aCnt, AcpiSlpTypA | (1 << 13));
    if (AcpiPm1bCnt)
        WRITE_PORT_USHORT(AcpiPm1bCnt, AcpiSlpTypB | (1 << 13));
    KeStallExecutionProcessor(100000);
    return FALSE;
}
