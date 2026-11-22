/*
 * ac97.c - Intel ICH AC'97 audio miniport (VirtualBox "ICH AC97" controller)
 *
 * Uses the PCM-out bus master with a 32-entry buffer descriptor list as a
 * ring. A high-priority pump thread keeps a few buffers queued ahead of the
 * hardware, so no interrupt handling is needed.
 */
#include "../../kernel/inc/apex.h"

#define AC97_RATE           48000
#define AC97_BDL_ENTRIES    32
#define AC97_FRAMES         512                 /* per buffer: ~10.7 ms */
#define AC97_AHEAD          12                  /* buffers queued ahead (~128 ms): room for a late wake-up */

/* native audio mixer (NAM) registers */
#define NAM_RESET           0x00
#define NAM_MASTER_VOL      0x02
#define NAM_HEADPHONE_VOL   0x04
#define NAM_PCM_OUT_VOL     0x18
/* native audio bus master (NABM) registers, PCM out box at 0x10 */
#define PO_BDBAR            0x10
#define PO_CIV              0x14
#define PO_LVI              0x15
#define PO_SR               0x16
#define PO_CR               0x1B
#define GLOB_CNT            0x2C
#define GLOB_STA            0x30

typedef struct { ULONG Address; USHORT Samples; USHORT Flags; } AC97_BDL;

extern PCI_DEVICE_INFO PciDevices[];
extern ULONG PciDeviceCount;

static USHORT Nam, Nabm;
static AC97_BDL *Bdl;
static PUCHAR Buffers;
static ULONG NextFill;
static AUD_MINIPORT Ac97Miniport;

static VOID Ac97Fill(ULONG Index)
{
    AudMixerRender((PSHORT)(Buffers + Index * AC97_FRAMES * 4), AC97_FRAMES);
}

static VOID Ac97PumpThread(PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
    for (;;) {
        UCHAR civ = READ_PORT_UCHAR(Nabm + PO_CIV) & 31;
        while (((NextFill - civ) & 31) < AC97_AHEAD) {
            Ac97Fill(NextFill);
            WRITE_PORT_UCHAR(Nabm + PO_LVI, (UCHAR)NextFill);
            NextFill = (NextFill + 1) & 31;
        }
        USHORT sr = READ_PORT_USHORT(Nabm + PO_SR);
        if (sr & 0x1C)
            WRITE_PORT_USHORT(Nabm + PO_SR, sr & 0x1C);            /* clear status bits */
        if (sr & 0x01)                                             /* DMA halted: restart */
            WRITE_PORT_UCHAR(Nabm + PO_CR, 0x01);
        KeSleepMs(4);
    }
}

NTSTATUS Ac97DriverEntry(PDRIVER_OBJECT Drv, PUNICODE_STRING Reg)
{
    UNREFERENCED_PARAMETER(Reg);
    PPCI_DEVICE_INFO pci = NULL;
    for (ULONG i = 0; i < PciDeviceCount; i++)
        if (PciDevices[i].ClassCode == 0x04 && PciDevices[i].SubClass == 0x01 &&
            (PciDevices[i].Bar[0] & 1) && (PciDevices[i].Bar[1] & 1)) {
            pci = &PciDevices[i];
            break;
        }
    if (!pci) return STATUS_NO_SUCH_DEVICE;

    Nam = (USHORT)(pci->Bar[0] & ~3u);
    Nabm = (USHORT)(pci->Bar[1] & ~3u);
    HalPciEnableBusMaster(pci);

    WRITE_PORT_ULONG(Nabm + GLOB_CNT, 0x00000002);                 /* cold reset deasserted */
    for (int i = 0; i < 100 && !(READ_PORT_ULONG(Nabm + GLOB_STA) & 0x100); i++)
        KeSleepMs(5);                                              /* primary codec ready */
    WRITE_PORT_USHORT(Nam + NAM_RESET, 0);
    KeSleepMs(10);
    WRITE_PORT_USHORT(Nam + NAM_MASTER_VOL, 0x0000);               /* 0 dB, unmuted */
    WRITE_PORT_USHORT(Nam + NAM_HEADPHONE_VOL, 0x0000);
    WRITE_PORT_USHORT(Nam + NAM_PCM_OUT_VOL, 0x0808);              /* 0 dB */

    WRITE_PORT_UCHAR(Nabm + PO_CR, 0x02);                          /* reset PCM out box */
    for (int i = 0; i < 50 && (READ_PORT_UCHAR(Nabm + PO_CR) & 0x02); i++)
        KeSleepMs(1);

    ULONG bytes = AC97_BDL_ENTRIES * sizeof(AC97_BDL) + AC97_BDL_ENTRIES * AC97_FRAMES * 4;
    PUCHAR mem = MmAllocateContiguousMemory(bytes, 0xFFFFFFFFull);
    if (!mem) return STATUS_INSUFFICIENT_RESOURCES;
    Bdl = (AC97_BDL *)mem;
    Buffers = mem + AC97_BDL_ENTRIES * sizeof(AC97_BDL);
    for (ULONG i = 0; i < AC97_BDL_ENTRIES; i++) {
        Bdl[i].Address = (ULONG)MmGetPhysicalAddress(Buffers + i * AC97_FRAMES * 4);
        Bdl[i].Samples = AC97_FRAMES * 2;                          /* 16-bit samples, L+R */
        Bdl[i].Flags = 0;
    }
    WRITE_PORT_ULONG(Nabm + PO_BDBAR, (ULONG)MmGetPhysicalAddress(Bdl));

    strcpy(Ac97Miniport.Name, "Intel ICH AC'97 audio");
    Ac97Miniport.SampleRate = AC97_RATE;
    if (!NT_SUCCESS(AudRegisterMiniport(&Ac97Miniport)))
        return STATUS_UNSUCCESSFUL;

    for (NextFill = 0; NextFill < AC97_AHEAD; NextFill++)
        Ac97Fill(NextFill);
    WRITE_PORT_UCHAR(Nabm + PO_LVI, AC97_AHEAD - 1);
    WRITE_PORT_UCHAR(Nabm + PO_CR, 0x01);                          /* run */

    PDEVICE_OBJECT dev;
    if (NT_SUCCESS(IoCreateDevice(Drv, 0, L"\\Device\\Ac97Wave", FILE_DEVICE_SOUND, 0, FALSE, &dev)))
        strcpy(dev->Description, "Intel ICH AC'97 audio");
    DbgPrint("Ac97: %04x:%04x NAM %x NABM %x, codec status %08x\n", pci->VendorId, pci->DeviceId,
             Nam, Nabm, READ_PORT_ULONG(Nabm + GLOB_STA));
    return PsCreateSystemThread(NULL, Ac97PumpThread, NULL, 24, "Ac97Pump");
}
