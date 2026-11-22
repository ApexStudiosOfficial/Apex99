/*
 * igb.c - Intel's Gigabit and 2.5 Gigabit Ethernet with "advanced" descriptors (Milestone 35):
 *   - the I225 and I226 (2.5 GbE, on most motherboards since 2020), and the I220/I221
 *   - the I210 and I211 (on many gaming and server boards), the I350 and I354
 *   - the 82575, 82576 (QEMU's "igb") and 82580
 * One receive queue and one send queue, polled by the network thread like the others. The chip's
 * own NVM autoload sets its address and its PHY; ApexOS resets the MAC, asks for the link and
 * sets up the queues.
 */
#include "../../kernel/inc/apex.h"

#define RX_COUNT 64
#define TX_COUNT 16
#define BUF      2048

#define R_CTRL     0x0000
#define R_STATUS   0x0008
#define R_EECD     0x0010
#define R_CTRL_EXT 0x0018
#define R_MDIC     0x0020
#define R_ICR      0x1500
#define R_IMC      0x150C
#define R_EIMC     0x1528
#define R_RCTL     0x0100
#define R_TCTL     0x0400
#define R_RDBAL    0xC000
#define R_RDBAH    0xC004
#define R_RDLEN    0xC008
#define R_SRRCTL   0xC00C
#define R_RDH      0xC010
#define R_RDT      0xC018
#define R_RXDCTL   0xC028
#define R_TDBAL    0xE000
#define R_TDBAH    0xE004
#define R_TDLEN    0xE008
#define R_TDH      0xE010
#define R_TDT      0xE018
#define R_TXDCTL   0xE028
#define R_MTA      0x5200
#define R_RAL      0x5400
#define R_RAH      0x5404

#define CTRL_SLU   (1u << 6)
#define CTRL_GIO_MASTER_DISABLE (1u << 2)
#define CTRL_RST   (1u << 26)
#define STATUS_LU  (1u << 1)
#define STATUS_GIO_MASTER_ENABLE (1u << 19)
#define QUEUE_ENABLE (1u << 25)

/* the advanced descriptors: read format, then what the chip writes back */
typedef union { struct { volatile ULONGLONG Packet, Header; } Read;
                struct { volatile ULONG Info, Rss; volatile ULONG Status; volatile USHORT Length, Vlan; } Wb; } RXD;
typedef union { struct { volatile ULONGLONG Buffer; volatile ULONG CmdTypeLen, Olinfo; } Read;
                struct { volatile ULONGLONG Rsvd; volatile ULONG Nxtseq, Status; } Wb; } TXD;

static NET_ADAPTER A;
static volatile PUCHAR Mmio;
static RXD *Rx;
static TXD *Tx;
static PUCHAR RxBuf, TxBuf;
static ULONG RxNext, TxNext;
static BOOLEAN TxUsed[TX_COUNT];

static ULONG Rd(ULONG r) { return *(volatile ULONG *)(Mmio + r); }
static VOID Wr(ULONG r, ULONG v) { *(volatile ULONG *)(Mmio + r) = v; }
static ULONGLONG Phys(PVOID p) { return (ULONGLONG)MmGetPhysicalAddress(p); }
static VOID Sleep(ULONG Ms) { for (ULONG i = 0; i < Ms; i++) KeStallExecutionProcessor(1000); }

/* the internal PHY's registers (address 1) through MDIC; -1 when it doesn't answer */
static LONG Mdic(ULONG Reg, LONG Write)
{
    Wr(R_MDIC, (Write >= 0 ? (ULONG)Write | (1u << 26) : (2u << 26)) | (Reg << 16) | (1u << 21));
    for (int i = 0; i < 2000; i++) {
        ULONG v = Rd(R_MDIC);
        if (v & (1u << 28)) return (v & (1u << 30)) ? -1 : (LONG)(v & 0xFFFF);
        KeStallExecutionProcessor(5);
    }
    return -1;
}

static const struct { USHORT Id; PCSTR Name; } Chips[] = {
    { 0x15F2, "Intel Ethernet Controller I225-LM" }, { 0x15F3, "Intel Ethernet Controller I225-V" },
    { 0x15F8, "Intel Ethernet Controller I225-I" }, { 0x15F7, "Intel Ethernet Controller I220-V" },
    { 0x3100, "Intel Ethernet Controller I225-K" }, { 0x3101, "Intel Ethernet Controller I225-K" },
    { 0x3102, "Intel Ethernet Controller I226-K" }, { 0x5502, "Intel Ethernet Controller I225-LMvP" },
    { 0x5503, "Intel Ethernet Controller I226-LMvP" }, { 0x0D9F, "Intel Ethernet Controller I225-IT" },
    { 0x125B, "Intel Ethernet Controller I226-LM" }, { 0x125C, "Intel Ethernet Controller I226-V" },
    { 0x125D, "Intel Ethernet Controller I226-IT" }, { 0x125E, "Intel Ethernet Controller I221-V" },
    { 0x125F, "Intel Ethernet Controller I226" }, { 0x15FD, "Intel Ethernet Controller I225" },
    { 0x1533, "Intel Ethernet Controller I210" }, { 0x1536, "Intel Ethernet Controller I210 (fiber)" },
    { 0x1537, "Intel Ethernet Controller I210 (SerDes)" }, { 0x1538, "Intel Ethernet Controller I210 (SGMII)" },
    { 0x157B, "Intel Ethernet Controller I210" }, { 0x157C, "Intel Ethernet Controller I210 (SerDes)" },
    { 0x1539, "Intel Ethernet Controller I211" },
    { 0x1521, "Intel Ethernet Controller I350" }, { 0x1522, "Intel Ethernet Controller I350 (fiber)" },
    { 0x1523, "Intel Ethernet Controller I350 (SerDes)" }, { 0x1524, "Intel Ethernet Controller I350 (SGMII)" },
    { 0x1F40, "Intel Ethernet Connection I354" }, { 0x1F41, "Intel Ethernet Connection I354" },
    { 0x1F45, "Intel Ethernet Connection I354 2.5 GbE" },
    { 0x10A7, "Intel 82575EB Gigabit" }, { 0x10A9, "Intel 82575EB Gigabit (fiber)" }, { 0x10D6, "Intel 82575GB Quad Gigabit" },
    { 0x10C9, "Intel 82576 Gigabit" }, { 0x10E6, "Intel 82576 Gigabit (fiber)" }, { 0x10E7, "Intel 82576 Gigabit (SerDes)" },
    { 0x10E8, "Intel 82576 Quad Gigabit" }, { 0x1526, "Intel 82576 Quad Gigabit" }, { 0x150A, "Intel 82576NS Gigabit" },
    { 0x1518, "Intel 82576NS Gigabit (SerDes)" }, { 0x150D, "Intel 82576 Quad Gigabit (SerDes)" },
    { 0x150E, "Intel 82580 Gigabit" }, { 0x150F, "Intel 82580 Gigabit (fiber)" }, { 0x1510, "Intel 82580 Gigabit (SerDes)" },
    { 0x1511, "Intel 82580 Gigabit (SGMII)" }, { 0x1516, "Intel 82580 Dual Gigabit" }, { 0x1527, "Intel 82580 Quad Gigabit (fiber)" },
};

BOOLEAN IgbSupports(USHORT DeviceId)
{
    for (ULONG i = 0; i < ARRAYSIZE(Chips); i++) if (Chips[i].Id == DeviceId) return TRUE;
    return FALSE;
}

static NTSTATUS ISend(PNET_ADAPTER a, PVOID Frame, ULONG Length)
{
    UNREFERENCED_PARAMETER(a);
    TXD *d = &Tx[TxNext];
    if (TxUsed[TxNext] && !(d->Wb.Status & 1)) {
        for (int i = 0; i < 100000 && !(d->Wb.Status & 1); i++) KeStallExecutionProcessor(1);
        if (!(d->Wb.Status & 1)) return STATUS_DEVICE_BUSY;
    }
    if (Length > BUF) return STATUS_INVALID_PARAMETER;
    memcpy(TxBuf + TxNext * BUF, Frame, Length);
    d->Read.Buffer = Phys(TxBuf + TxNext * BUF);
    /* a data descriptor: end of packet, insert the FCS, report status */
    d->Read.CmdTypeLen = Length | (3u << 20) | (1u << 29) | (1u << 24) | (1u << 25) | (1u << 27);
    d->Read.Olinfo = Length << 14;
    TxUsed[TxNext] = TRUE;
    TxNext = (TxNext + 1) % TX_COUNT;
    KeMemoryBarrier();
    Wr(R_TDT, TxNext);
    return STATUS_SUCCESS;
}

static VOID GiveRx(ULONG i)
{
    Rx[i].Read.Packet = Phys(RxBuf + i * BUF);
    Rx[i].Read.Header = 0;
}

static VOID IPoll(PNET_ADAPTER a)
{
    for (int n = 0; n < RX_COUNT; n++) {
        RXD *d = &Rx[RxNext];
        ULONG st = d->Wb.Status;
        if (!(st & 1)) break;                                      /* DD */
        ULONG len = d->Wb.Length;
        /* whole frames only (EOP) without errors (bits 20 and up of the status are errors) */
        if ((st & 2) && !(st & 0xFFF00000u) && len) NetIndicateReceive(a, RxBuf + RxNext * BUF, len);
        GiveRx(RxNext);
        KeMemoryBarrier();
        Wr(R_RDT, RxNext);
        RxNext = (RxNext + 1) % RX_COUNT;
    }
    a->LinkUp = (Rd(R_STATUS) & STATUS_LU) != 0;
}

BOOLEAN IgbStart(PPCI_DEVICE_INFO Pci)
{
    if (Pci->Bar[0] & 1) return FALSE;
    PCSTR name = "Intel Ethernet";
    for (ULONG i = 0; i < ARRAYSIZE(Chips); i++) if (Chips[i].Id == Pci->DeviceId) name = Chips[i].Name;
    ULONGLONG phys = Pci->Bar[0] & ~0xFull;
    if ((Pci->Bar[0] & 6) == 4) phys |= (ULONGLONG)Pci->Bar[1] << 32;
    HalPciEnableBusMaster(Pci);
    Mmio = MmMapIoSpace(phys, 0x20000, MmNonCached);
    if (!Mmio) return FALSE;

    /* quiet: no interrupts, no DMA; then reset */
    Wr(R_IMC, 0xFFFFFFFF);
    Wr(R_EIMC, 0xFFFFFFFF);
    Wr(R_CTRL, Rd(R_CTRL) | CTRL_GIO_MASTER_DISABLE);
    for (int i = 0; i < 800 && (Rd(R_STATUS) & STATUS_GIO_MASTER_ENABLE); i++) KeStallExecutionProcessor(100);
    Wr(R_RCTL, 0);
    Wr(R_TCTL, 1u << 3);
    Rd(R_STATUS);
    Sleep(10);
    Wr(R_CTRL, Rd(R_CTRL) | CTRL_RST);
    Sleep(20);
    for (int i = 0; i < 1000 && (Rd(R_CTRL) & CTRL_RST); i++) KeStallExecutionProcessor(100);
    /* the NVM's autoload */
    for (int i = 0; i < 100 && !(Rd(R_EECD) & (1u << 9)); i++) Sleep(1);
    Wr(R_IMC, 0xFFFFFFFF);
    Wr(R_EIMC, 0xFFFFFFFF);
    Rd(R_ICR);
    Wr(R_CTRL, (Rd(R_CTRL) | CTRL_SLU) & ~CTRL_GIO_MASTER_DISABLE);
    Wr(R_CTRL_EXT, Rd(R_CTRL_EXT) | (1u << 28));                   /* the driver is loaded (DRV_LOAD) */
    /* the PHY: powered up, and negotiating the link afresh */
    LONG bmcr = Mdic(0, -1);
    if (bmcr >= 0) Mdic(0, (bmcr & ~0x0800) | 0x1000 | 0x0200);

    ULONG ral = Rd(R_RAL), rah = Rd(R_RAH);
    for (int i = 0; i < 4; i++) A.Mac[i] = (UCHAR)(ral >> (i * 8));
    A.Mac[4] = (UCHAR)rah;
    A.Mac[5] = (UCHAR)(rah >> 8);
    if (!(ral | (rah & 0xFFFF))) {
        /* a blank NVM: a made-up, locally administered address */
        ULONG r = (ULONG)KeQueryTickCount() * 2654435761u;
        A.Mac[0] = 0x02; A.Mac[1] = 0x41; A.Mac[2] = (UCHAR)r; A.Mac[3] = (UCHAR)(r >> 8); A.Mac[4] = (UCHAR)(r >> 16); A.Mac[5] = (UCHAR)(r >> 24);
        Wr(R_RAL, A.Mac[0] | A.Mac[1] << 8 | A.Mac[2] << 16 | (ULONG)A.Mac[3] << 24);
    }
    Wr(R_RAH, A.Mac[4] | A.Mac[5] << 8 | 0x80000000u);
    for (int i = 0; i < 128; i++) Wr(R_MTA + i * 4, 0);

    PUCHAR mem = MmAllocateContiguousMemory(0x2000, 0xFFFFFFFFull);
    RxBuf = MmAllocateContiguousMemory(RX_COUNT * BUF, 0xFFFFFFFFull);
    TxBuf = MmAllocateContiguousMemory(TX_COUNT * BUF, 0xFFFFFFFFull);
    if (!mem || !RxBuf || !TxBuf) return FALSE;
    memset(mem, 0, 0x2000);
    Rx = (RXD *)mem;
    Tx = (TXD *)(mem + 0x1000);
    for (ULONG i = 0; i < RX_COUNT; i++) GiveRx(i);

    /* receive: one 2 KB buffer a frame, advanced descriptors */
    Wr(R_RXDCTL, 0);
    Wr(R_RDBAL, (ULONG)Phys(Rx));
    Wr(R_RDBAH, (ULONG)(Phys(Rx) >> 32));
    Wr(R_RDLEN, RX_COUNT * sizeof(RXD));
    Wr(R_SRRCTL, 2 | (1u << 25));
    Wr(R_RDH, 0);
    Wr(R_RDT, 0);
    Wr(R_RXDCTL, QUEUE_ENABLE | (8 << 16) | (8 << 8) | 8);
    for (int i = 0; i < 100 && !(Rd(R_RXDCTL) & QUEUE_ENABLE); i++) Sleep(1);
    Wr(R_RDT, RX_COUNT - 1);
    /* enable, broadcasts, strip the CRC, 2 KB buffers */
    Wr(R_RCTL, (1u << 1) | (1u << 15) | (1u << 26));

    /* send */
    Wr(R_TXDCTL, 0);
    Wr(R_TDBAL, (ULONG)Phys(Tx));
    Wr(R_TDBAH, (ULONG)(Phys(Tx) >> 32));
    Wr(R_TDLEN, TX_COUNT * sizeof(TXD));
    Wr(R_TDH, 0);
    Wr(R_TDT, 0);
    Wr(R_TXDCTL, QUEUE_ENABLE | (1 << 16) | (1 << 8) | 8);
    for (int i = 0; i < 100 && !(Rd(R_TXDCTL) & QUEUE_ENABLE); i++) Sleep(1);
    Wr(R_TCTL, (1u << 1) | (1u << 3) | (0x0Fu << 4) | (0x40u << 12));

    strncpy(A.Name, name, sizeof(A.Name) - 1);
    A.LinkUp = (Rd(R_STATUS) & STATUS_LU) != 0;
    A.Send = ISend;
    A.Poll = IPoll;
    DbgPrint("igb: %s (%04x), %02x:%02x:%02x:%02x:%02x:%02x, link %s\n", name, Pci->DeviceId,
             A.Mac[0], A.Mac[1], A.Mac[2], A.Mac[3], A.Mac[4], A.Mac[5], A.LinkUp ? "up" : "down");
    return NT_SUCCESS(NetRegisterAdapter(&A));
}
