/*
 * pcnet.c - AMD PCnet-PCI II / PCnet-FAST III (Am79C970A / Am79C973), the
 * network adapter VirtualBox gives a VM by default. 32-bit descriptors
 * (SWSTYLE 2), polled by the network thread.
 */
#include "../../kernel/inc/apex.h"

#define RX_COUNT 32             /* 2^5 */
#define TX_COUNT 8              /* 2^3 */
#define BUF      1544

/* 16-bit I/O (WIO) registers */
#define P_RDP   0x10
#define P_RAP   0x12
#define P_RESET 0x14
#define P_BDP   0x16

#define CSR0_INIT 0x0001
#define CSR0_STRT 0x0002
#define CSR0_TDMD 0x0008
#define CSR0_IDON 0x0100

#define OWN 0x80000000u
#define ERR 0x40000000u
#define STP 0x02000000u
#define ENP 0x01000000u

typedef struct { volatile ULONG Addr, Flags, Misc, User; } DESC;

static NET_ADAPTER Pc;
static USHORT Io;
static DESC *Rx, *Tx;
static PUCHAR RxBuf, TxBuf;
static ULONG RxNext, TxNext;

static VOID Csr(ULONG r, USHORT v) { WRITE_PORT_USHORT(Io + P_RAP, (USHORT)r); WRITE_PORT_USHORT(Io + P_RDP, v); }
static USHORT CsrRead(ULONG r) { WRITE_PORT_USHORT(Io + P_RAP, (USHORT)r); return READ_PORT_USHORT(Io + P_RDP); }
static VOID Bcr(ULONG r, USHORT v) { WRITE_PORT_USHORT(Io + P_RAP, (USHORT)r); WRITE_PORT_USHORT(Io + P_BDP, v); }
static USHORT BcrRead(ULONG r) { WRITE_PORT_USHORT(Io + P_RAP, (USHORT)r); return READ_PORT_USHORT(Io + P_BDP); }

static ULONG Phys(PVOID p) { return (ULONG)MmGetPhysicalAddress(p); }

static NTSTATUS PcSend(PNET_ADAPTER a, PVOID Frame, ULONG Length)
{
    UNREFERENCED_PARAMETER(a);
    DESC *d = &Tx[TxNext];
    for (int i = 0; i < 100000 && (d->Flags & OWN); i++) KeStallExecutionProcessor(1);
    if (d->Flags & OWN) return STATUS_DEVICE_BUSY;
    memcpy(TxBuf + TxNext * BUF, Frame, Length);
    d->Misc = 0;
    d->Flags = OWN | STP | ENP | 0xF000 | ((-(LONG)Length) & 0x0FFF);
    TxNext = (TxNext + 1) % TX_COUNT;
    Csr(0, CSR0_TDMD);
    return STATUS_SUCCESS;
}

static VOID PcPoll(PNET_ADAPTER a)
{
    for (int n = 0; n < RX_COUNT; n++) {
        DESC *d = &Rx[RxNext];
        ULONG f = d->Flags;
        if (f & OWN) break;
        if ((f & (STP | ENP)) == (STP | ENP) && !(f & ERR)) {
            ULONG len = d->Misc & 0x0FFF;
            if (len > 4) NetIndicateReceive(a, RxBuf + RxNext * BUF, len - 4);     /* minus the FCS */
        }
        d->Misc = 0;
        d->Flags = OWN | 0xF000 | ((-(LONG)BUF) & 0x0FFF);
        RxNext = (RxNext + 1) % RX_COUNT;
    }
    /* keep the status bits from piling up */
    USHORT csr0 = CsrRead(0);
    if (csr0 & 0xFF00) Csr(0, csr0 & 0xFF00);
}

BOOLEAN PcnetStart(PPCI_DEVICE_INFO Pci)
{
    if (!(Pci->Bar[0] & 1)) return FALSE;
    Io = (USHORT)(Pci->Bar[0] & ~3u);
    HalPciEnableBusMaster(Pci);
    (void)READ_PORT_ULONG(Io + 0x18);                /* reset, in case it's in 32-bit mode */
    (void)READ_PORT_USHORT(Io + P_RESET);
    KeStallExecutionProcessor(100);
    WRITE_PORT_USHORT(Io + P_RAP, 0);                /* back to 16-bit I/O */
    for (int i = 0; i < 6; i++) Pc.Mac[i] = READ_PORT_UCHAR(Io + i);

    Bcr(20, 0x0102);                                 /* SWSTYLE 2: 32-bit structures, SSIZE32 */
    Bcr(2, BcrRead(2) | 0x0002);                     /* ASEL: auto-select the port */

    PUCHAR mem = MmAllocateContiguousMemory(0x1000, 0xFFFFFFFFull);
    RxBuf = MmAllocateContiguousMemory(RX_COUNT * BUF, 0xFFFFFFFFull);
    TxBuf = MmAllocateContiguousMemory(TX_COUNT * BUF, 0xFFFFFFFFull);
    if (!mem || !RxBuf || !TxBuf) return FALSE;
    Rx = (DESC *)mem;                                /* 16-byte aligned */
    Tx = (DESC *)(mem + RX_COUNT * sizeof(DESC));
    PUCHAR init = mem + RX_COUNT * sizeof(DESC) + TX_COUNT * sizeof(DESC);
    for (int i = 0; i < RX_COUNT; i++) {
        Rx[i].Addr = Phys(RxBuf + i * BUF);
        Rx[i].Misc = 0;
        Rx[i].Flags = OWN | 0xF000 | ((-(LONG)BUF) & 0x0FFF);
    }
    for (int i = 0; i < TX_COUNT; i++) { Tx[i].Addr = Phys(TxBuf + i * BUF); Tx[i].Flags = 0; }

    memset(init, 0, 28);
    init[0] = 0; init[1] = 0;                        /* mode: normal */
    init[2] = 5 << 4;                                /* RLEN = log2(32) */
    init[3] = 3 << 4;                                /* TLEN = log2(8) */
    memcpy(init + 4, Pc.Mac, 6);
    memset(init + 12, 0xFF, 8);                      /* logical address filter: all multicast */
    *(PULONG)(init + 20) = Phys(Rx);
    *(PULONG)(init + 24) = Phys(Tx);

    Csr(1, (USHORT)Phys(init));
    Csr(2, (USHORT)(Phys(init) >> 16));
    Csr(3, 0x5F00);                                  /* mask all interrupts: we poll */
    Csr(4, 0x0915);                                  /* auto pad short frames, defaults */
    Csr(0, CSR0_INIT);
    for (int i = 0; i < 100000 && !(CsrRead(0) & CSR0_IDON); i++) KeStallExecutionProcessor(10);
    if (!(CsrRead(0) & CSR0_IDON)) { DbgPrint("pcnet: initialization didn't finish\n"); return FALSE; }
    Csr(0, CSR0_IDON);
    Csr(0, CSR0_STRT);

    USHORT chip = CsrRead(89);
    strcpy(Pc.Name, chip == 0x0262 || Pci->DeviceId == 0x2000 ? "AMD PCnet-FAST III Ethernet" : "AMD PCnet Ethernet");
    Pc.LinkUp = TRUE;
    Pc.Send = PcSend;
    Pc.Poll = PcPoll;
    return NT_SUCCESS(NetRegisterAdapter(&Pc));
}
