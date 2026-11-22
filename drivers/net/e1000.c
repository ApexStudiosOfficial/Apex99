/*
 * e1000.c - Intel PRO/1000 (82540EM "PRO/1000 MT Desktop" and relatives),
 * VirtualBox's other usual network adapter. Legacy descriptors, polled by
 * the network thread.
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
    Wr(R_EERD, (Word << 8) | 1);
    for (int i = 0; i < 10000; i++) {
        ULONG v = Rd(R_EERD);
        if (v & 0x10) return (USHORT)(v >> 16);
        KeStallExecutionProcessor(5);
    }
    return 0;
}

BOOLEAN E1000Start(PPCI_DEVICE_INFO Pci)
{
    if (Pci->Bar[0] & 1) return FALSE;
    ULONG phys = Pci->Bar[0] & ~0xFu;
    HalPciEnableBusMaster(Pci);
    Mmio = MmMapIoSpace(phys, 0x20000, MmNonCached);
    if (!Mmio) return FALSE;
    Wr(R_IMC, 0xFFFFFFFF);
    Wr(R_CTRL, Rd(R_CTRL) | (1u << 26));             /* reset */
    KeStallExecutionProcessor(2000);
    for (int i = 0; i < 1000 && (Rd(R_CTRL) & (1u << 26)); i++) KeStallExecutionProcessor(100);
    Wr(R_IMC, 0xFFFFFFFF);
    Wr(R_CTRL, (Rd(R_CTRL) | (1u << 6) | (1u << 5)) & ~((1u << 3) | (1u << 31)));   /* link up, auto speed */

    ULONG ral = Rd(R_RAL), rah = Rd(R_RAH);
    if (ral || (rah & 0xFFFF)) {
        for (int i = 0; i < 4; i++) E.Mac[i] = (UCHAR)(ral >> (i * 8));
        E.Mac[4] = (UCHAR)rah; E.Mac[5] = (UCHAR)(rah >> 8);
    } else {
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

    strcpy(E.Name, "Intel PRO/1000 MT Ethernet");
    E.LinkUp = (Rd(R_STATUS) & 2) != 0;
    E.Send = ESend;
    E.Poll = EPoll;
    return NT_SUCCESS(NetRegisterAdapter(&E));
}
