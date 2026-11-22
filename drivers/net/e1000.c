/*
 * e1000.c - Intel PRO/1000 (82540EM "PRO/1000 MT Desktop" and relatives),
 * VirtualBox's other usual network adapter. Legacy descriptors, polled by
 * the network thread.
 *
 * Milestone 35: the PRO/1000 that's on real motherboards too - the 82571 to 82583 cards, the
 * ICH8 to ICH10 chipsets' 82566/82567, and the "Intel Ethernet Connection" in every Intel
 * chipset since 2010: 82577/82578/82579 and the I217, I218 and I219 (PCH). Same descriptors;
 * the PCH ones bring their PHY out of its low-power state (ULP) and SMBus mode first, the way the
 * firmware (or the Management Engine) expects, and get their address from the NVM's autoload.
 */
#include "../../kernel/inc/apex.h"

#define RX_COUNT 32
#define TX_COUNT 8
#define BUF      2048

#define R_CTRL   0x0000
#define R_STATUS 0x0008
#define R_EERD   0x0014
#define R_IMC    0x00D8
#define R_RCTL   0x0100
#define R_TCTL   0x0400
#define R_TIPG   0x0410
#define R_RDBAL  0x2800
#define R_RDBAH  0x2804
#define R_RDLEN  0x2808
#define R_RDH    0x2810
#define R_RDT    0x2818
#define R_TDBAL  0x3800
#define R_TDBAH  0x3804
#define R_TDLEN  0x3808
#define R_TDH    0x3810
#define R_TDT    0x3818
#define R_MTA    0x5200
#define R_RAL    0x5400
#define R_RAH    0x5404
#define R_CTRL_EXT 0x0018
#define R_MDIC   0x0020
#define R_FEXTNVM3 0x003C
#define R_ICR    0x00C0
#define R_EXTCNF 0x0F00
#define R_IOSFPC 0x0F28
#define R_TARC0  0x3840
#define R_H2ME   0x5B50
#define R_FWSM   0x5B54

#define CTRL_SLU        (1u << 6)
#define CTRL_RST        (1u << 26)
#define CTRL_LANPHYPC_OVERRIDE (1u << 16)
#define CTRL_LANPHYPC_VALUE    (1u << 17)
#define CTRL_EXT_LPCD   (1u << 2)
#define CTRL_EXT_FORCE_SMBUS (1u << 11)
#define STATUS_LAN_INIT_DONE (1u << 9)
#define FWSM_FW_VALID   (1u << 15)
#define FWSM_ULP_CFG_DONE (1u << 10)
#define H2ME_ULP        (1u << 11)
#define H2ME_ENFORCE    (1u << 12)
#define EXTCNF_SWFLAG   (1u << 5)

/* the families: how the chip is brought up */
enum { FAM_8254X, FAM_8257X, FAM_ICH, FAM_PCH, FAM_LPT, FAM_SPT };
static int Family;

typedef struct { volatile ULONGLONG Addr; volatile USHORT Length, Checksum; volatile UCHAR Status, Errors; volatile USHORT Special; } RXD;
typedef struct { volatile ULONGLONG Addr; volatile USHORT Length; volatile UCHAR Cso, Cmd, Status, Css; volatile USHORT Special; } TXD;

static NET_ADAPTER E;
static volatile PUCHAR Mmio;
static RXD *Rx;
static TXD *Tx;
static PUCHAR RxBuf, TxBuf;
static ULONG RxNext, TxNext;

static ULONG Rd(ULONG r) { return *(volatile ULONG *)(Mmio + r); }
static VOID Wr(ULONG r, ULONG v) { *(volatile ULONG *)(Mmio + r) = v; }
static ULONG Phys(PVOID p) { return (ULONG)MmGetPhysicalAddress(p); }

static NTSTATUS ESend(PNET_ADAPTER a, PVOID Frame, ULONG Length)
{
    UNREFERENCED_PARAMETER(a);
    TXD *d = &Tx[TxNext];
    if (d->Cmd && !(d->Status & 1)) {
        for (int i = 0; i < 100000 && !(d->Status & 1); i++) KeStallExecutionProcessor(1);
        if (!(d->Status & 1)) return STATUS_DEVICE_BUSY;
    }
    memcpy(TxBuf + TxNext * BUF, Frame, Length);
    d->Addr = Phys(TxBuf + TxNext * BUF);
    d->Length = (USHORT)Length;
    d->Cso = 0;
    d->Status = 0;
    d->Cmd = 0x01 | 0x02 | 0x08;                     /* end of packet, insert FCS, report status */
    TxNext = (TxNext + 1) % TX_COUNT;
    Wr(R_TDT, TxNext);
    return STATUS_SUCCESS;
}

static VOID EPoll(PNET_ADAPTER a)
{
    for (int n = 0; n < RX_COUNT; n++) {
        RXD *d = &Rx[RxNext];
        if (!(d->Status & 1)) break;
        if ((d->Status & 2) && !d->Errors && d->Length) NetIndicateReceive(a, RxBuf + RxNext * BUF, d->Length);
        d->Status = 0;
        Wr(R_RDT, RxNext);
        RxNext = (RxNext + 1) % RX_COUNT;
    }
    a->LinkUp = (Rd(R_STATUS) & 2) != 0;
}

static USHORT EepromRead(ULONG Word)
{
    /* the 8254x: address at bit 8, done at bit 4; the 8257x: address at bit 2, done at bit 1 */
    BOOLEAN e = Family == FAM_8257X;
    Wr(R_EERD, (Word << (e ? 2 : 8)) | 1);
    for (int i = 0; i < 10000; i++) {
        ULONG v = Rd(R_EERD);
        if (v & (e ? 2 : 0x10)) return (USHORT)(v >> 16);
        KeStallExecutionProcessor(5);
    }
    return 0;
}

/* ------------------------------------------------------------ the PCH's PHY (82577 to I219) */
static VOID Sleep(ULONG Ms) { for (ULONG i = 0; i < Ms; i++) KeStallExecutionProcessor(1000); }

static BOOLEAN SwFlag(BOOLEAN Take)
{
    if (!Take) { Wr(R_EXTCNF, Rd(R_EXTCNF) & ~EXTCNF_SWFLAG); return TRUE; }
    for (int i = 0; i < 100; i++) {
        Wr(R_EXTCNF, Rd(R_EXTCNF) | EXTCNF_SWFLAG);
        if (Rd(R_EXTCNF) & EXTCNF_SWFLAG) return TRUE;
        Sleep(1);
    }
    return FALSE;
}

/* a PHY register (the PCH's PHY is at address 2); -1 when the PHY doesn't answer */
static LONG PhyRead(ULONG Reg)
{
    Wr(R_MDIC, (Reg << 16) | (2u << 21) | (2u << 26));
    for (int i = 0; i < 2000; i++) {
        ULONG v = Rd(R_MDIC);
        if (v & (1u << 28)) return (v & (1u << 30)) ? -1 : (LONG)(v & 0xFFFF);
        KeStallExecutionProcessor(5);
    }
    return -1;
}

static BOOLEAN PhyAnswers(VOID)
{
    BOOLEAN ok = FALSE;
    if (!SwFlag(TRUE)) return FALSE;
    for (int t = 0; t < 2 && !ok; t++) {
        LONG id1 = PhyRead(2), id2 = PhyRead(3);
        ok = id1 > 0 && id1 != 0xFFFF && id2 > 0 && id2 != 0xFFFF;
    }
    SwFlag(FALSE);
    return ok;
}

/* power-cycle the PHY through LANPHYPC: it comes back out of ULP and SMBus mode */
static VOID ToggleLanPhyPc(VOID)
{
    Wr(R_FEXTNVM3, (Rd(R_FEXTNVM3) & ~0x0C000000u) | 0x08000000u);     /* PHY config counter: 50 ms */
    ULONG c = Rd(R_CTRL);
    Wr(R_CTRL, (c | CTRL_LANPHYPC_OVERRIDE) & ~CTRL_LANPHYPC_VALUE);
    Rd(R_STATUS);
    KeStallExecutionProcessor(20);
    Wr(R_CTRL, c & ~(CTRL_LANPHYPC_OVERRIDE | CTRL_LANPHYPC_VALUE));
    Rd(R_STATUS);
    if (Family >= FAM_LPT) {
        for (int i = 0; i < 20 && !(Rd(R_CTRL_EXT) & CTRL_EXT_LPCD); i++) Sleep(5);
        Sleep(30);
    } else Sleep(50);
}

static VOID PchWakePhy(VOID)
{
    BOOLEAN me = (Rd(R_FWSM) & FWSM_FW_VALID) != 0;
    /* ULP: with the Management Engine there, it takes the PHY out of it when asked */
    if (Family >= FAM_LPT && me) {
        Wr(R_H2ME, (Rd(R_H2ME) & ~H2ME_ULP) | H2ME_ENFORCE);
        for (int i = 0; i < 250 && (Rd(R_FWSM) & FWSM_ULP_CFG_DONE); i++) Sleep(10);
        Wr(R_H2ME, Rd(R_H2ME) & ~H2ME_ENFORCE);
    }
    if (PhyAnswers()) goto done;
    if (Family >= FAM_LPT) {
        Wr(R_CTRL_EXT, Rd(R_CTRL_EXT) | CTRL_EXT_FORCE_SMBUS);
        Sleep(50);
        if (PhyAnswers()) goto done;
    }
    DbgPrint("e1000: the PHY isn't answering; power-cycling it (LANPHYPC)\n");
    ToggleLanPhyPc();
    if (Family >= FAM_LPT && !PhyAnswers()) {
        Wr(R_CTRL_EXT, Rd(R_CTRL_EXT) & ~CTRL_EXT_FORCE_SMBUS);
        if (!PhyAnswers()) DbgPrint("e1000: the PHY still isn't answering\n");
    }
done:
    /* the PHY talks to the MAC over PCIe, not SMBus, while ApexOS has it (unless the ME owns it) */
    if (Family >= FAM_LPT && !me) Wr(R_CTRL_EXT, Rd(R_CTRL_EXT) & ~CTRL_EXT_FORCE_SMBUS);
}

/* which family a device is, and its name */
static const struct { USHORT Id; UCHAR Family; PCSTR Name; } Chips[] = {
    { 0x100E, FAM_8254X, "Intel PRO/1000 MT Desktop" }, { 0x100F, FAM_8254X, "Intel PRO/1000 MT" },
    { 0x1004, FAM_8254X, "Intel PRO/1000 T Server" }, { 0x1015, FAM_8254X, "Intel PRO/1000 MT Mobile" },
    { 0x105E, FAM_8257X, "Intel PRO/1000 PT (82571EB)" }, { 0x10A4, FAM_8257X, "Intel PRO/1000 PT Quad (82571EB)" },
    { 0x10BC, FAM_8257X, "Intel PRO/1000 PT Quad (82571EB)" }, { 0x10D5, FAM_8257X, "Intel PRO/1000 PT Quad (82571PT)" },
    { 0x107D, FAM_8257X, "Intel PRO/1000 PT (82572EI)" }, { 0x10B9, FAM_8257X, "Intel PRO/1000 PT (82572EI)" },
    { 0x108B, FAM_8257X, "Intel PRO/1000 (82573E)" }, { 0x108C, FAM_8257X, "Intel PRO/1000 (82573E)" },
    { 0x109A, FAM_8257X, "Intel PRO/1000 PL (82573L)" }, { 0x10D3, FAM_8257X, "Intel 82574L Gigabit" },
    { 0x10F6, FAM_8257X, "Intel 82574L Gigabit" }, { 0x150C, FAM_8257X, "Intel 82583V Gigabit" },
    { 0x1049, FAM_ICH, "Intel 82566MM Gigabit" }, { 0x104A, FAM_ICH, "Intel 82566DM Gigabit" },
    { 0x104B, FAM_ICH, "Intel 82566DC Gigabit" }, { 0x104C, FAM_ICH, "Intel 82562V 10/100" },
    { 0x104D, FAM_ICH, "Intel 82566MC Gigabit" }, { 0x10C4, FAM_ICH, "Intel 82562GT 10/100" },
    { 0x10C5, FAM_ICH, "Intel 82562G 10/100" }, { 0x1501, FAM_ICH, "Intel 82567V-3 Gigabit" },
    { 0x10BD, FAM_ICH, "Intel 82566DM-2 Gigabit" }, { 0x10E5, FAM_ICH, "Intel 82567LM-4 Gigabit" },
    { 0x10F5, FAM_ICH, "Intel 82567LM Gigabit" }, { 0x10BF, FAM_ICH, "Intel 82567LF Gigabit" },
    { 0x10CB, FAM_ICH, "Intel 82567V Gigabit" }, { 0x294C, FAM_ICH, "Intel 82566DC-2 Gigabit" },
    { 0x10C0, FAM_ICH, "Intel 82562V-2 10/100" }, { 0x10C2, FAM_ICH, "Intel 82562G-2 10/100" },
    { 0x10C3, FAM_ICH, "Intel 82562GT-2 10/100" }, { 0x10CC, FAM_ICH, "Intel 82567LM-2 Gigabit" },
    { 0x10CD, FAM_ICH, "Intel 82567LF-2 Gigabit" }, { 0x10CE, FAM_ICH, "Intel 82567V-2 Gigabit" },
    { 0x10DE, FAM_ICH, "Intel 82567LM-3 Gigabit" }, { 0x10DF, FAM_ICH, "Intel 82567LF-3 Gigabit" },
    { 0x1525, FAM_ICH, "Intel 82567V-4 Gigabit" },
    { 0x10EA, FAM_PCH, "Intel 82577LM Gigabit" }, { 0x10EB, FAM_PCH, "Intel 82577LC Gigabit" },
    { 0x10EF, FAM_PCH, "Intel 82578DM Gigabit" }, { 0x10F0, FAM_PCH, "Intel 82578DC Gigabit" },
    { 0x1502, FAM_PCH, "Intel 82579LM Gigabit" }, { 0x1503, FAM_PCH, "Intel 82579V Gigabit" },
    { 0x153A, FAM_LPT, "Intel Ethernet Connection I217-LM" }, { 0x153B, FAM_LPT, "Intel Ethernet Connection I217-V" },
    { 0x155A, FAM_LPT, "Intel Ethernet Connection I218-LM" }, { 0x1559, FAM_LPT, "Intel Ethernet Connection I218-V" },
    { 0x15A0, FAM_LPT, "Intel Ethernet Connection (2) I218-LM" }, { 0x15A1, FAM_LPT, "Intel Ethernet Connection (2) I218-V" },
    { 0x15A2, FAM_LPT, "Intel Ethernet Connection (3) I218-LM" }, { 0x15A3, FAM_LPT, "Intel Ethernet Connection (3) I218-V" },
    { 0x156F, FAM_SPT, "Intel Ethernet Connection I219-LM" }, { 0x1570, FAM_SPT, "Intel Ethernet Connection I219-V" },
    { 0x15B7, FAM_SPT, "Intel Ethernet Connection (2) I219-LM" }, { 0x15B8, FAM_SPT, "Intel Ethernet Connection (2) I219-V" },
    { 0x15B9, FAM_SPT, "Intel Ethernet Connection (3) I219-LM" }, { 0x15D7, FAM_SPT, "Intel Ethernet Connection (4) I219-LM" },
    { 0x15D8, FAM_SPT, "Intel Ethernet Connection (4) I219-V" }, { 0x15E3, FAM_SPT, "Intel Ethernet Connection (5) I219-LM" },
    { 0x15D6, FAM_SPT, "Intel Ethernet Connection (5) I219-V" }, { 0x15BD, FAM_SPT, "Intel Ethernet Connection (6) I219-LM" },
    { 0x15BE, FAM_SPT, "Intel Ethernet Connection (6) I219-V" }, { 0x15BB, FAM_SPT, "Intel Ethernet Connection (7) I219-LM" },
    { 0x15BC, FAM_SPT, "Intel Ethernet Connection (7) I219-V" }, { 0x15DF, FAM_SPT, "Intel Ethernet Connection (8) I219-LM" },
    { 0x15E0, FAM_SPT, "Intel Ethernet Connection (8) I219-V" }, { 0x15E1, FAM_SPT, "Intel Ethernet Connection (9) I219-LM" },
    { 0x15E2, FAM_SPT, "Intel Ethernet Connection (9) I219-V" }, { 0x0D4E, FAM_SPT, "Intel Ethernet Connection (10) I219-LM" },
    { 0x0D4F, FAM_SPT, "Intel Ethernet Connection (10) I219-V" }, { 0x0D4C, FAM_SPT, "Intel Ethernet Connection (11) I219-LM" },
    { 0x0D4D, FAM_SPT, "Intel Ethernet Connection (11) I219-V" }, { 0x0D53, FAM_SPT, "Intel Ethernet Connection (12) I219-LM" },
    { 0x0D55, FAM_SPT, "Intel Ethernet Connection (12) I219-V" }, { 0x15FB, FAM_SPT, "Intel Ethernet Connection (13) I219-LM" },
    { 0x15FC, FAM_SPT, "Intel Ethernet Connection (13) I219-V" }, { 0x15F9, FAM_SPT, "Intel Ethernet Connection (14) I219-LM" },
    { 0x15FA, FAM_SPT, "Intel Ethernet Connection (14) I219-V" }, { 0x15F4, FAM_SPT, "Intel Ethernet Connection (15) I219-LM" },
    { 0x15F5, FAM_SPT, "Intel Ethernet Connection (15) I219-V" }, { 0x1A1E, FAM_SPT, "Intel Ethernet Connection (16) I219-LM" },
    { 0x1A1F, FAM_SPT, "Intel Ethernet Connection (16) I219-V" }, { 0x1A1C, FAM_SPT, "Intel Ethernet Connection (17) I219-LM" },
    { 0x1A1D, FAM_SPT, "Intel Ethernet Connection (17) I219-V" }, { 0x550A, FAM_SPT, "Intel Ethernet Connection (18) I219-LM" },
    { 0x550B, FAM_SPT, "Intel Ethernet Connection (18) I219-V" }, { 0x550C, FAM_SPT, "Intel Ethernet Connection (19) I219-LM" },
    { 0x550D, FAM_SPT, "Intel Ethernet Connection (19) I219-V" }, { 0x550E, FAM_SPT, "Intel Ethernet Connection (20) I219-LM" },
    { 0x550F, FAM_SPT, "Intel Ethernet Connection (20) I219-V" }, { 0x5510, FAM_SPT, "Intel Ethernet Connection (21) I219-LM" },
    { 0x5511, FAM_SPT, "Intel Ethernet Connection (21) I219-V" }, { 0x0DC7, FAM_SPT, "Intel Ethernet Connection (22) I219-LM" },
    { 0x0DC8, FAM_SPT, "Intel Ethernet Connection (22) I219-V" }, { 0x0DC5, FAM_SPT, "Intel Ethernet Connection (23) I219-LM" },
    { 0x0DC6, FAM_SPT, "Intel Ethernet Connection (23) I219-V" }, { 0x57A0, FAM_SPT, "Intel Ethernet Connection (24) I219-LM" },
    { 0x57A1, FAM_SPT, "Intel Ethernet Connection (24) I219-V" }, { 0x57B3, FAM_SPT, "Intel Ethernet Connection (25) I219-LM" },
    { 0x57B4, FAM_SPT, "Intel Ethernet Connection (25) I219-V" }, { 0x57B7, FAM_SPT, "Intel Ethernet Connection (27) I219-LM" },
    { 0x57B8, FAM_SPT, "Intel Ethernet Connection (27) I219-V" }, { 0x57B9, FAM_SPT, "Intel Ethernet Connection (29) I219-LM" },
    { 0x57BA, FAM_SPT, "Intel Ethernet Connection (29) I219-V" },
};

BOOLEAN E1000Supports(USHORT DeviceId)
{
    for (ULONG i = 0; i < ARRAYSIZE(Chips); i++) if (Chips[i].Id == DeviceId) return TRUE;
    return FALSE;
}

BOOLEAN E1000Start(PPCI_DEVICE_INFO Pci)
{
    if (Pci->Bar[0] & 1) return FALSE;
    PCSTR name = "Intel PRO/1000 Ethernet";
    Family = FAM_8254X;
    for (ULONG i = 0; i < ARRAYSIZE(Chips); i++)
        if (Chips[i].Id == Pci->DeviceId) { Family = Chips[i].Family; name = Chips[i].Name; }
    ULONGLONG phys = Pci->Bar[0] & ~0xFull;
    if ((Pci->Bar[0] & 6) == 4) phys |= (ULONGLONG)Pci->Bar[1] << 32;      /* a 64-bit BAR */
    HalPciEnableBusMaster(Pci);
    Mmio = MmMapIoSpace(phys, 0x20000, MmNonCached);
    if (!Mmio) return FALSE;
    Wr(R_IMC, 0xFFFFFFFF);
    BOOLEAN pch = Family >= FAM_ICH;
    if (Family >= FAM_PCH) PchWakePhy();
    /* stop receiving and sending, then reset the MAC */
    Wr(R_RCTL, 0);
    Wr(R_TCTL, 1u << 3);
    Rd(R_STATUS);
    Sleep(10);
    if (pch) SwFlag(TRUE);                            /* the firmware isn't using the PHY just now */
    Wr(R_CTRL, Rd(R_CTRL) | CTRL_RST);
    Sleep(pch ? 20 : 2);
    for (int i = 0; i < 1000 && (Rd(R_CTRL) & CTRL_RST); i++) KeStallExecutionProcessor(100);
    if (pch) {
        /* the NVM's autoload (the address, the PHY's settings) */
        for (int i = 0; i < 1500 && !(Rd(R_STATUS) & STATUS_LAN_INIT_DONE); i++) KeStallExecutionProcessor(150);
        Wr(R_STATUS, Rd(R_STATUS) & ~STATUS_LAN_INIT_DONE);
        SwFlag(FALSE);
        if (Family >= FAM_LPT && !(Rd(R_FWSM) & FWSM_FW_VALID)) Wr(R_CTRL_EXT, Rd(R_CTRL_EXT) & ~CTRL_EXT_FORCE_SMBUS);
    }
    Wr(R_IMC, 0xFFFFFFFF);
    Rd(R_ICR);
    Wr(R_CTRL, (Rd(R_CTRL) | CTRL_SLU | (1u << 5)) & ~((1u << 3) | (1u << 31)));   /* link up, auto speed */
    if (Family == FAM_SPT) {
        /* the I219's transmit-hang fixes (Sunrise Point and later) */
        Wr(R_IOSFPC, Rd(R_IOSFPC) | 0x00010000);
        Wr(R_TARC0, Rd(R_TARC0) | 0x30000000);
    }

    ULONG ral = Rd(R_RAL), rah = Rd(R_RAH);
    if (ral || (rah & 0xFFFF)) {
        for (int i = 0; i < 4; i++) E.Mac[i] = (UCHAR)(ral >> (i * 8));
        E.Mac[4] = (UCHAR)rah; E.Mac[5] = (UCHAR)(rah >> 8);
    } else if (!pch) {
        for (int i = 0; i < 3; i++) { USHORT w = EepromRead(i); E.Mac[i * 2] = (UCHAR)w; E.Mac[i * 2 + 1] = (UCHAR)(w >> 8); }
        Wr(R_RAL, E.Mac[0] | E.Mac[1] << 8 | E.Mac[2] << 16 | (ULONG)E.Mac[3] << 24);
    }
    Wr(R_RAH, E.Mac[4] | E.Mac[5] << 8 | 0x80000000u);   /* address valid */
    for (int i = 0; i < 128; i++) Wr(R_MTA + i * 4, 0);

    PUCHAR mem = MmAllocateContiguousMemory(0x1000, 0xFFFFFFFFull);
    RxBuf = MmAllocateContiguousMemory(RX_COUNT * BUF, 0xFFFFFFFFull);
    TxBuf = MmAllocateContiguousMemory(TX_COUNT * BUF, 0xFFFFFFFFull);
    if (!mem || !RxBuf || !TxBuf) return FALSE;
    Rx = (RXD *)mem;
    Tx = (TXD *)(mem + 0x800);
    for (int i = 0; i < RX_COUNT; i++) { Rx[i].Addr = Phys(RxBuf + i * BUF); Rx[i].Status = 0; }
    memset(Tx, 0, TX_COUNT * sizeof(TXD));

    Wr(R_RDBAL, Phys(Rx));
    Wr(R_RDBAH, 0);
    Wr(R_RDLEN, RX_COUNT * sizeof(RXD));
    Wr(R_RDH, 0);
    Wr(R_RDT, RX_COUNT - 1);
    Wr(R_RCTL, (1u << 1) | (1u << 15) | (1u << 26));      /* enable, broadcasts, strip the CRC, 2 KB buffers */
    Wr(R_TDBAL, Phys(Tx));
    Wr(R_TDBAH, 0);
    Wr(R_TDLEN, TX_COUNT * sizeof(TXD));
    Wr(R_TDH, 0);
    Wr(R_TDT, 0);
    Wr(R_TCTL, (1u << 1) | (1u << 3) | (0x0Fu << 4) | (0x40u << 12));
    Wr(R_TIPG, 10 | (8 << 10) | (6 << 20));

    strncpy(E.Name, name, sizeof(E.Name) - 1);
    DbgPrint("e1000: %s (%04x), %02x:%02x:%02x:%02x:%02x:%02x\n", name, Pci->DeviceId, E.Mac[0], E.Mac[1], E.Mac[2], E.Mac[3], E.Mac[4], E.Mac[5]);
    E.LinkUp = (Rd(R_STATUS) & 2) != 0;
    E.Send = ESend;
    E.Poll = EPoll;
    return NT_SUCCESS(NetRegisterAdapter(&E));
}
