/*
 * rtl8169.c - Realtek Gigabit and 2.5 Gigabit Ethernet (Milestone 35): the RTL8111/8168 family
 * (the Ethernet on most motherboards since 2008: 8111B to 8111H, 8111EP/FP, 8411, 8117), the
 * RTL8125 2.5 GbE (8125A/B/D, on most boards since 2020), the RTL8101/8102/8105/8106 Fast Ethernet
 * and the old PCI RTL8169/8110.
 *
 * All of them share the "C+" descriptor rings: a 16-byte descriptor per frame, with an OWN bit
 * the card clears when it's done. ApexOS brings the chip out of its firmware's (DASH/OOB) hands
 * on the 8111G and later and the 8125, resets it, powers its PHY up, starts autonegotiation and
 * sets up one receive ring and one send ring, polled by the network thread like the other cards.
 *
 * Not done: the per-revision PHY tuning and microcode Realtek's own drivers load (they mostly
 * improve power use and long cables); and jumbo frames.
 */
#include "../../kernel/inc/apex.h"

#define RX_COUNT 64
#define TX_COUNT 16
#define BUF      2048

/* registers */
#define R_MAC0      0x00
#define R_MAR0      0x08
#define R_TXDESC    0x20
#define R_CHIPCMD   0x37
#define R_TXPOLL    0x38                /* 8168 (a byte); on the 8125 this is IntrMask */
#define R_IMR       0x3C                /* 8168 (16 bits); on the 8125, IntrStatus */
#define R_ISR       0x3E
#define R_TXCFG     0x40
#define R_RXCFG     0x44
#define R_CFG9346   0x50
#define R_CONFIG2   0x53
#define R_CONFIG5   0x56
#define R_PHYAR     0x60
#define R_PHYSTATUS 0x6C
#define R_PMCH      0x6F
#define R_OCPDR     0xB0                /* the MAC's OCP registers (8168G and later) */
#define R_GPHY_OCP  0xB8                /* the PHY's OCP registers (8168G and later) */
#define R_MCU       0xD3
#define R_RXMAXSIZE 0xDA
#define R_CPCMD     0xE0
#define R_RXDESC    0xE4
#define R_MAXTXPKT  0xEC
#define R_MISC      0xF0
#define R_IMR_8125  0x38
#define R_ISR_8125  0x3C
#define R_TXPOLL_8125 0x90
#define R_RSS_8125  0x4500

#define CMD_RESET   0x10
#define CMD_RXEN    0x08
#define CMD_TXEN    0x04

#define DESC_OWN    0x80000000u
#define DESC_EOR    0x40000000u
#define DESC_FS     0x20000000u
#define DESC_LS     0x10000000u

typedef struct { volatile ULONG Opts1, Opts2; volatile ULONGLONG Addr; } DESC;

/* the chips, by the version bits in TxConfig (bits 20-30) */
enum { G_8169, G_8101, G_8168B, G_8168C, G_8168D, G_8168E, G_8168EVL, G_8168F, G_8168G, G_8168H, G_8168EP, G_8125A, G_8125B };
static const struct { USHORT Mask, Value; UCHAR Gen; PCSTR Name; } Versions[] = {
    { 0x7cf, 0x6c9, G_8125B, "Realtek RTL8127A 10GbE" },
    { 0x7cf, 0x64a, G_8125B, "Realtek RTL8126A 5GbE" }, { 0x7cf, 0x649, G_8125B, "Realtek RTL8126A 5GbE" },
    { 0x7cf, 0x681, G_8125B, "Realtek RTL8125BP 2.5GbE" }, { 0x7cf, 0x708, G_8125B, "Realtek RTL8125CP 2.5GbE" },
    { 0x7cf, 0x68a, G_8125B, "Realtek RTL8125K 2.5GbE" }, { 0x7cf, 0x689, G_8125B, "Realtek RTL8125D 2.5GbE" },
    { 0x7cf, 0x688, G_8125B, "Realtek RTL8125D 2.5GbE" }, { 0x7cf, 0x641, G_8125B, "Realtek RTL8125B 2.5GbE" },
    { 0x7cf, 0x609, G_8125A, "Realtek RTL8125A 2.5GbE" },
    { 0x7cf, 0x54b, G_8168EP, "Realtek RTL8168FP/8117 Gigabit" }, { 0x7cf, 0x54a, G_8168EP, "Realtek RTL8168FP/8117 Gigabit" },
    { 0x7cf, 0x502, G_8168EP, "Realtek RTL8111EP Gigabit" },
    { 0x7cf, 0x541, G_8168H, "Realtek RTL8111H Gigabit" }, { 0x7cf, 0x6c0, G_8168H, "Realtek RTL8168M Gigabit" },
    { 0x7cf, 0x5c8, G_8168G, "Realtek RTL8411B Gigabit" }, { 0x7cf, 0x509, G_8168G, "Realtek RTL8111GU Gigabit" },
    { 0x7cf, 0x4c0, G_8168G, "Realtek RTL8111G Gigabit" },
    { 0x7c8, 0x488, G_8168EVL, "Realtek RTL8411 Gigabit" },
    { 0x7cf, 0x481, G_8168F, "Realtek RTL8111F Gigabit" }, { 0x7cf, 0x480, G_8168F, "Realtek RTL8111F Gigabit" },
    { 0x7c8, 0x2c8, G_8168EVL, "Realtek RTL8111E-VL Gigabit" },
    { 0x7cf, 0x2c1, G_8168E, "Realtek RTL8111E Gigabit" }, { 0x7c8, 0x2c0, G_8168E, "Realtek RTL8111E Gigabit" },
    { 0x7cf, 0x281, G_8168D, "Realtek RTL8111D Gigabit" }, { 0x7c8, 0x280, G_8168D, "Realtek RTL8111D Gigabit" },
    { 0x7cf, 0x28a, G_8168D, "Realtek RTL8111DP Gigabit" }, { 0x7cf, 0x28b, G_8168D, "Realtek RTL8111DP Gigabit" },
    { 0x7cf, 0x3c9, G_8168C, "Realtek RTL8111CP Gigabit" }, { 0x7cf, 0x3c8, G_8168C, "Realtek RTL8111CP Gigabit" },
    { 0x7c8, 0x3c8, G_8168C, "Realtek RTL8111CP Gigabit" }, { 0x7cf, 0x3c0, G_8168C, "Realtek RTL8111C Gigabit" },
    { 0x7cf, 0x3c2, G_8168C, "Realtek RTL8111C Gigabit" }, { 0x7cf, 0x3c3, G_8168C, "Realtek RTL8111C Gigabit" },
    { 0x7c8, 0x3c0, G_8168C, "Realtek RTL8111C Gigabit" },
    { 0x7c8, 0x380, G_8168B, "Realtek RTL8111B Gigabit" }, { 0x7c8, 0x300, G_8168B, "Realtek RTL8111B Gigabit" },
    { 0x7c8, 0x448, G_8101, "Realtek RTL8106E Fast Ethernet" }, { 0x7c8, 0x440, G_8101, "Realtek RTL8402 Fast Ethernet" },
    { 0x7cf, 0x409, G_8101, "Realtek RTL8105E Fast Ethernet" }, { 0x7c8, 0x408, G_8101, "Realtek RTL8105E Fast Ethernet" },
    { 0x7cf, 0x349, G_8101, "Realtek RTL8102E Fast Ethernet" }, { 0x7cf, 0x249, G_8101, "Realtek RTL8102E Fast Ethernet" },
    { 0x7cf, 0x348, G_8101, "Realtek RTL8102E Fast Ethernet" }, { 0x7cf, 0x248, G_8101, "Realtek RTL8102E Fast Ethernet" },
    { 0x7cf, 0x240, G_8101, "Realtek RTL8401 Fast Ethernet" }, { 0x7c8, 0x348, G_8101, "Realtek RTL8103E Fast Ethernet" },
    { 0x7c8, 0x248, G_8101, "Realtek RTL8103E Fast Ethernet" }, { 0x7c8, 0x340, G_8101, "Realtek RTL8101E Fast Ethernet" },
    { 0xfc8, 0x980, G_8169, "Realtek RTL8169SC Gigabit" }, { 0xfc8, 0x180, G_8169, "Realtek RTL8169SC Gigabit" },
    { 0xfc8, 0x100, G_8169, "Realtek RTL8169SB Gigabit" }, { 0xfc8, 0x040, G_8169, "Realtek RTL8110S Gigabit" },
    { 0xfc8, 0x008, G_8169, "Realtek RTL8169S Gigabit" },
};

static NET_ADAPTER A;
static volatile PUCHAR Mmio;
static DESC *Rx, *Tx;
static PUCHAR RxBuf, TxBuf;
static ULONG RxNext, TxNext;
static int Gen;

static UCHAR R8(ULONG r) { return *(volatile UCHAR *)(Mmio + r); }
static USHORT R16(ULONG r) { return *(volatile USHORT *)(Mmio + r); }
static ULONG R32(ULONG r) { return *(volatile ULONG *)(Mmio + r); }
static VOID W8(ULONG r, UCHAR v) { *(volatile UCHAR *)(Mmio + r) = v; }
static VOID W16(ULONG r, USHORT v) { *(volatile USHORT *)(Mmio + r) = v; }
static VOID W32(ULONG r, ULONG v) { *(volatile ULONG *)(Mmio + r) = v; }
static ULONGLONG Phys(PVOID p) { return (ULONGLONG)MmGetPhysicalAddress(p); }
static VOID Sleep(ULONG Ms) { for (ULONG i = 0; i < Ms; i++) KeStallExecutionProcessor(1000); }
static BOOLEAN Is8125(VOID) { return Gen >= G_8125A; }
static BOOLEAN OcpPhy(VOID) { return Gen >= G_8168G; }

BOOLEAN RtlSupports(USHORT VendorId, USHORT DeviceId)
{
    if (VendorId == 0x10EC)
        return DeviceId == 0x8168 || DeviceId == 0x8161 || DeviceId == 0x8162 || DeviceId == 0x8136 || DeviceId == 0x8169 ||
               DeviceId == 0x8167 || DeviceId == 0x8125 || DeviceId == 0x3000 || DeviceId == 0x8126 || DeviceId == 0x8127 ||
               DeviceId == 0x5000 || DeviceId == 0x2502 || DeviceId == 0x2600;
    /* the same chips under other names */
    return (VendorId == 0x1186 && (DeviceId == 0x4300 || DeviceId == 0x4302)) ||      /* D-Link DGE-528T/530T */
           (VendorId == 0x1259 && DeviceId == 0xC107) ||                               /* Allied Telesyn */
           (VendorId == 0x1737 && DeviceId == 0x1032) ||                               /* Linksys EG1032 */
           (VendorId == 0x16EC && DeviceId == 0x0116);                                 /* US Robotics */
}

/* ------------------------------------------------------------ the MAC's and the PHY's OCP registers */
static VOID MacOcpWrite(ULONG Reg, USHORT Data) { W32(R_OCPDR, DESC_OWN | (Reg << 15) | Data); }
static USHORT MacOcpRead(ULONG Reg) { W32(R_OCPDR, Reg << 15); return (USHORT)R32(R_OCPDR); }

static VOID WaitFifoReady(VOID)
{
    for (int i = 0; i < 420 && !(R8(R_MCU) & 0x02); i++) KeStallExecutionProcessor(100);    /* LINK_LIST_RDY */
}

static VOID PhyOcpWrite(ULONG Reg, USHORT Data)
{
    W32(R_GPHY_OCP, DESC_OWN | (Reg << 15) | Data);
    for (int i = 0; i < 100 && (R32(R_GPHY_OCP) & DESC_OWN); i++) KeStallExecutionProcessor(10);
}

static USHORT PhyOcpRead(ULONG Reg)
{
    W32(R_GPHY_OCP, Reg << 15);
    for (int i = 0; i < 100 && !(R32(R_GPHY_OCP) & DESC_OWN); i++) KeStallExecutionProcessor(10);
    return (USHORT)R32(R_GPHY_OCP);
}

/* a standard MII register of the PHY */
static VOID MdioWrite(ULONG Reg, USHORT Data)
{
    if (OcpPhy()) { PhyOcpWrite(0xA400 + Reg * 2, Data); return; }
    W32(R_PHYAR, DESC_OWN | ((Reg & 0x1F) << 16) | Data);
    for (int i = 0; i < 100 && (R32(R_PHYAR) & DESC_OWN); i++) KeStallExecutionProcessor(25);
    KeStallExecutionProcessor(20);
}

static USHORT MdioRead(ULONG Reg)
{
    if (OcpPhy()) return PhyOcpRead(0xA400 + Reg * 2);
    W32(R_PHYAR, (Reg & 0x1F) << 16);
    for (int i = 0; i < 100 && !(R32(R_PHYAR) & DESC_OWN); i++) KeStallExecutionProcessor(25);
    KeStallExecutionProcessor(20);
    return (USHORT)R32(R_PHYAR);
}

/* ------------------------------------------------------------ frames */
static VOID GiveRx(ULONG i)
{
    Rx[i].Addr = Phys(RxBuf + i * BUF);
    Rx[i].Opts2 = 0;
    KeMemoryBarrier();
    Rx[i].Opts1 = DESC_OWN | (i == RX_COUNT - 1 ? DESC_EOR : 0) | BUF;
}

static NTSTATUS RSend(PNET_ADAPTER a, PVOID Frame, ULONG Length)
{
    UNREFERENCED_PARAMETER(a);
    DESC *d = &Tx[TxNext];
    if (d->Opts1 & DESC_OWN) {
        for (int i = 0; i < 100000 && (d->Opts1 & DESC_OWN); i++) KeStallExecutionProcessor(1);
        if (d->Opts1 & DESC_OWN) return STATUS_DEVICE_BUSY;
    }
    if (Length > BUF) return STATUS_INVALID_PARAMETER;
    ULONG len = Length < 60 ? 60 : Length;                     /* the 8168 doesn't pad short frames itself */
    memcpy(TxBuf + TxNext * BUF, Frame, Length);
    if (len > Length) memset(TxBuf + TxNext * BUF + Length, 0, len - Length);
    d->Addr = Phys(TxBuf + TxNext * BUF);
    d->Opts2 = 0;
    KeMemoryBarrier();
    d->Opts1 = DESC_OWN | DESC_FS | DESC_LS | (TxNext == TX_COUNT - 1 ? DESC_EOR : 0) | len;
    TxNext = (TxNext + 1) % TX_COUNT;
    KeMemoryBarrier();
    if (Is8125()) W16(R_TXPOLL_8125, 1);
    else W8(R_TXPOLL, 0x40);                                   /* normal-priority queue */
    return STATUS_SUCCESS;
}

static VOID RPoll(PNET_ADAPTER a)
{
    for (int n = 0; n < RX_COUNT; n++) {
        DESC *d = &Rx[RxNext];
        ULONG o = d->Opts1;
        if (o & DESC_OWN) break;
        ULONG len = o & 0x3FFF;
        /* a whole frame (first and last) without errors (RES); its length counts the CRC */
        if ((o & (DESC_FS | DESC_LS)) == (DESC_FS | DESC_LS) && !(o & (1u << 21)) && len > 4)
            NetIndicateReceive(a, RxBuf + RxNext * BUF, len - 4);
        GiveRx(RxNext);
        RxNext = (RxNext + 1) % RX_COUNT;
    }
    /* acknowledge what the card raised (it has no interrupt here) */
    if (Is8125()) W32(R_ISR_8125, R32(R_ISR_8125));
    else W16(R_ISR, R16(R_ISR));
    a->LinkUp = (R8(R_PHYSTATUS) & 0x02) != 0;
}

BOOLEAN RtlStart(PPCI_DEVICE_INFO Pci)
{
    /* the registers: the first memory BAR (BAR 2 on most; the 8169 has them in BAR 1) */
    ULONGLONG phys = 0;
    for (int b = 0; b < 6 && !phys; b++) {
        ULONG v = Pci->Bar[b];
        if (!v || (v & 1)) continue;
        phys = v & ~0xFull;
        if ((v & 6) == 4 && b < 5) phys |= (ULONGLONG)Pci->Bar[b + 1] << 32;
    }
    if (!phys) return FALSE;
    HalPciEnableBusMaster(Pci);
    Mmio = MmMapIoSpace(phys, 0x10000, MmNonCached);
    if (!Mmio) return FALSE;

    ULONG xid = (R32(R_TXCFG) >> 20) & 0xFCF;
    PCSTR name = NULL;
    for (ULONG i = 0; i < ARRAYSIZE(Versions) && !name; i++)
        if ((xid & Versions[i].Mask) == Versions[i].Value) { Gen = Versions[i].Gen; name = Versions[i].Name; }
    if (!name) {
        /* a newer one than this list: the 8125's ways for the 2.5 GbE IDs, the 8168H's for the rest */
        Gen = (Pci->DeviceId == 0x8125 || Pci->DeviceId == 0x3000 || Pci->DeviceId == 0x8126 || Pci->DeviceId == 0x8127) ? G_8125B : G_8168H;
        name = Gen >= G_8125A ? "Realtek 2.5GbE" : "Realtek Gigabit Ethernet";
        DbgPrint("rtl8169: unknown chip version %03x, treated like the %s\n", xid, Gen >= G_8125A ? "8125B" : "8111H");
    }

    /* quiet: no interrupts; then take the chip from its firmware (8111G and later, the 8125) */
    W8(R_CFG9346, 0xC0);                                       /* unlock the configuration registers */
    if (Is8125()) { W32(R_IMR_8125, 0); W32(R_ISR_8125, 0xFFFFFFFF); }
    else { W16(R_IMR, 0); W16(R_ISR, 0xFFFF); }
    if (Gen >= G_8168G) {
        W32(R_MISC, R32(R_MISC) | (1u << 19));                 /* gate the receive path while it's set up */
        for (int i = 0; i < 42 && !(R32(R_TXCFG) & (1u << 11)); i++) Sleep(1);
        for (int i = 0; i < 42 && (R8(R_MCU) & 0x30) != 0x30; i++) Sleep(1);
        W8(R_CHIPCMD, R8(R_CHIPCMD) & ~(CMD_RXEN | CMD_TXEN));
        Sleep(1);
        W8(R_MCU, R8(R_MCU) & ~0x80);                          /* not out-of-band any more: the OS has it */
        MacOcpWrite(0xE8DE, MacOcpRead(0xE8DE) & ~(1u << 14));
        WaitFifoReady();
        if (Is8125()) {
            MacOcpWrite(0xC0AA, 0x07D0);
            MacOcpWrite(0xC0A6, 0x0150);
            MacOcpWrite(0xC01E, 0x5555);
        } else MacOcpWrite(0xE8DE, MacOcpRead(0xE8DE) | (1u << 15));
        WaitFifoReady();
    }
    /* reset */
    W8(R_CHIPCMD, CMD_RESET);
    for (int i = 0; i < 100 && (R8(R_CHIPCMD) & CMD_RESET); i++) KeStallExecutionProcessor(100);
    W8(R_CFG9346, 0xC0);

    for (int i = 0; i < 6; i++) A.Mac[i] = R8(R_MAC0 + i);

    /* the PHY: powered up, autonegotiating */
    if (Gen >= G_8168G) W8(R_PMCH, R8(R_PMCH) | 0xC0);
    else if (Gen >= G_8168E) W8(R_PMCH, R8(R_PMCH) | 0x80);
    if (!OcpPhy()) MdioWrite(0x1F, 0);                         /* page 0 */
    USHORT bmcr = MdioRead(0);
    MdioWrite(0, (USHORT)((bmcr & ~0x0800) | 0x1000 | 0x0200));   /* not powered down; autonegotiate, and again */

    PUCHAR mem = MmAllocateContiguousMemory(0x2000, 0xFFFFFFFFull);
    RxBuf = MmAllocateContiguousMemory(RX_COUNT * BUF, 0xFFFFFFFFull);
    TxBuf = MmAllocateContiguousMemory(TX_COUNT * BUF, 0xFFFFFFFFull);
    if (!mem || !RxBuf || !TxBuf) return FALSE;
    memset(mem, 0, 0x2000);
    Rx = (DESC *)mem;
    Tx = (DESC *)(mem + 0x1000);
    for (ULONG i = 0; i < RX_COUNT; i++) GiveRx(i);
    Tx[TX_COUNT - 1].Opts1 = DESC_EOR;

    /* the chip's settings */
    USHORT cp = R16(R_CPCMD) & 0x2063;                         /* keep the chip's own bits; no VLAN, no checksums */
    if (Gen == G_8169) cp |= 0x0008;                           /* PCI multiple read/write */
    W16(R_CPCMD, cp);
    if (Gen >= G_8168B && Gen <= G_8168F) W8(R_MAXTXPKT, 8064 >> 7);
    W16(R_RXMAXSIZE, BUF);
    W32(R_TXDESC, (ULONG)Phys(Tx));
    W32(R_TXDESC + 4, (ULONG)(Phys(Tx) >> 32));
    W32(R_RXDESC, (ULONG)Phys(Rx));
    W32(R_RXDESC + 4, (ULONG)(Phys(Rx) >> 32));
    if (Is8125()) W32(R_RSS_8125, 0);
    W8(R_CHIPCMD, CMD_TXEN | CMD_RXEN);
    ULONG rx = 7u << 8;                                        /* unlimited DMA bursts */
    if (Gen == G_8169 || Gen == G_8168B || Gen == G_8101) rx |= 7u << 13;
    else if (Gen <= G_8168F) rx |= (1u << 15) | (1u << 14);
    else if (Gen <= G_8168EP) rx |= (1u << 15) | (1u << 14) | (1u << 11);
    else rx |= 8u << 27 | (Gen >= G_8125B ? 1u << 11 : 0);
    W32(R_RXCFG, rx | 0x0E);                                   /* our address, multicasts, broadcasts */
    W32(R_TXCFG, (7u << 8) | (3u << 24) | (Gen >= G_8168EVL ? 1u << 7 : 0));
    W32(R_MAR0, 0xFFFFFFFF);
    W32(R_MAR0 + 4, 0xFFFFFFFF);
    if (Gen >= G_8168G) W32(R_MISC, R32(R_MISC) & ~(1u << 19));   /* receiving again */
    W8(R_CFG9346, 0x00);

    strncpy(A.Name, name, sizeof(A.Name) - 1);
    A.LinkUp = (R8(R_PHYSTATUS) & 0x02) != 0;
    A.Send = RSend;
    A.Poll = RPoll;
    DbgPrint("rtl8169: %s (%04x, version %03x), %02x:%02x:%02x:%02x:%02x:%02x, link %s\n", name, Pci->DeviceId, xid,
             A.Mac[0], A.Mac[1], A.Mac[2], A.Mac[3], A.Mac[4], A.Mac[5], A.LinkUp ? "up" : "down");
    return NT_SUCCESS(NetRegisterAdapter(&A));
}
