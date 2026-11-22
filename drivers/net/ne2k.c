/*
 * ne2k.c - NE2000-compatible network adapter (Realtek RTL8029 on PCI, as in
 * QEMU and v86). Programmed I/O through the card's 16 KB buffer: transmit
 * pages 0x40-0x45, receive ring 0x46-0x7F.
 */
#include "../../kernel/inc/apex.h"

#define NE_CR       0x00
#define NE_PSTART   0x01
#define NE_PSTOP    0x02
#define NE_BNRY     0x03
#define NE_TPSR     0x04
#define NE_TBCR0    0x05
#define NE_TBCR1    0x06
#define NE_ISR      0x07
#define NE_RSAR0    0x08
#define NE_RSAR1    0x09
#define NE_RBCR0    0x0A
#define NE_RBCR1    0x0B
#define NE_RCR      0x0C
#define NE_TCR      0x0D
#define NE_DCR      0x0E
#define NE_IMR      0x0F
#define NE_DATA     0x10
#define NE_RESET    0x1F
#define NE_P1_PAR   0x01        /* page 1 */
#define NE_P1_CURR  0x07
#define NE_P1_MAR   0x08

#define CR_STOP     0x01
#define CR_START    0x02
#define CR_TXP      0x04
#define CR_RREAD    0x08
#define CR_RWRITE   0x10
#define CR_NODMA    0x20
#define CR_PAGE1    0x40

#define ISR_PRX     0x01
#define ISR_PTX     0x02
#define ISR_RXE     0x04
#define ISR_TXE     0x08
#define ISR_OVW     0x10
#define ISR_RDC     0x40
#define ISR_RST     0x80

#define TX_PAGE     0x40
#define RX_START    0x46
#define RX_STOP     0x80

static NET_ADAPTER Ne;
static USHORT Io;
static UCHAR NextPacket;

static inline UCHAR In(ULONG r) { return READ_PORT_UCHAR(Io + r); }
static inline VOID Out(ULONG r, UCHAR v) { WRITE_PORT_UCHAR(Io + r, v); }

static BOOLEAN WaitIsr(UCHAR Bit)
{
    for (int i = 0; i < 100000; i++) if (In(NE_ISR) & Bit) { Out(NE_ISR, Bit); return TRUE; }
    return FALSE;
}

static VOID RemoteRead(USHORT Addr, PUCHAR Buf, ULONG Len)
{
    ULONG words = (Len + 1) / 2;
    Out(NE_CR, CR_NODMA | CR_START);
    Out(NE_RBCR0, (UCHAR)(words * 2));
    Out(NE_RBCR1, (UCHAR)((words * 2) >> 8));
    Out(NE_RSAR0, (UCHAR)Addr);
    Out(NE_RSAR1, (UCHAR)(Addr >> 8));
    Out(NE_CR, CR_RREAD | CR_START);
    for (ULONG i = 0; i < words; i++) {
        USHORT w = READ_PORT_USHORT(Io + NE_DATA);
        Buf[i * 2] = (UCHAR)w;
        if (i * 2 + 1 < Len) Buf[i * 2 + 1] = (UCHAR)(w >> 8);
    }
    WaitIsr(ISR_RDC);
}

static NTSTATUS Ne2kSend(PNET_ADAPTER a, PVOID Frame, ULONG Length)
{
    UNREFERENCED_PARAMETER(a);
    PUCHAR f = Frame;
    for (int i = 0; i < 100000 && (In(NE_CR) & CR_TXP); i++) { }
    ULONG words = (Length + 1) / 2;
    Out(NE_ISR, ISR_RDC);
    Out(NE_RBCR0, (UCHAR)(words * 2));
    Out(NE_RBCR1, (UCHAR)((words * 2) >> 8));
    Out(NE_RSAR0, 0);
    Out(NE_RSAR1, TX_PAGE);
    Out(NE_CR, CR_RWRITE | CR_START);
    for (ULONG i = 0; i < words; i++) {
        USHORT w = f[i * 2] | (i * 2 + 1 < Length ? f[i * 2 + 1] << 8 : 0);
        WRITE_PORT_USHORT(Io + NE_DATA, w);
    }
    WaitIsr(ISR_RDC);
    Out(NE_TPSR, TX_PAGE);
    Out(NE_TBCR0, (UCHAR)Length);
    Out(NE_TBCR1, (UCHAR)(Length >> 8));
    Out(NE_CR, CR_NODMA | CR_TXP | CR_START);
    return STATUS_SUCCESS;
}

static VOID Ne2kPoll(PNET_ADAPTER a)
{
    static UCHAR frame[1536];
    if (In(NE_ISR) & ISR_OVW) Out(NE_ISR, ISR_OVW);
    for (int guard = 0; guard < 64; guard++) {
        Out(NE_CR, CR_NODMA | CR_START | CR_PAGE1);
        UCHAR curr = In(NE_P1_CURR);
        Out(NE_CR, CR_NODMA | CR_START);
        if (curr == NextPacket) break;
        UCHAR hdr[4];
        RemoteRead((USHORT)(NextPacket << 8), hdr, 4);
        ULONG len = (hdr[2] | (hdr[3] << 8));
        UCHAR next = hdr[1];
        if (len < 4 || next < RX_START || next >= RX_STOP) {
            /* the ring is confused: start it over */
            NextPacket = curr;
            Out(NE_BNRY, curr == RX_START ? RX_STOP - 1 : curr - 1);
            break;
        }
        len -= 4;
        if (len <= sizeof(frame) && (hdr[0] & 1)) {
            ULONG addr = (NextPacket << 8) + 4, first = MIN(len, (ULONG)(RX_STOP << 8) - addr);
            RemoteRead((USHORT)addr, frame, first);
            if (first < len) RemoteRead(RX_START << 8, frame + first, len - first);
            NetIndicateReceive(a, frame, len);
        }
        NextPacket = next;
        Out(NE_BNRY, next == RX_START ? RX_STOP - 1 : next - 1);
    }
    Out(NE_ISR, ISR_PRX | ISR_PTX | ISR_RXE | ISR_TXE);
}

static BOOLEAN Ne2kIsr(PKINTERRUPT Interrupt, PVOID Context)
{
    UNREFERENCED_PARAMETER(Interrupt); UNREFERENCED_PARAMETER(Context);
    UCHAR isr = In(NE_ISR);
    if (!(isr & (ISR_PRX | ISR_PTX | ISR_RXE | ISR_TXE | ISR_OVW))) return FALSE;
    Out(NE_ISR, isr & (ISR_PTX | ISR_TXE));
    Out(NE_IMR, 0);                       /* the thread re-enables after polling */
    NetSignal();
    return TRUE;
}

static VOID Ne2kPollAndArm(PNET_ADAPTER a)
{
    Ne2kPoll(a);
    Out(NE_IMR, ISR_PRX | ISR_RXE | ISR_OVW);
}

BOOLEAN Ne2kStart(PPCI_DEVICE_INFO Pci)
{
    if (!(Pci->Bar[0] & 1)) return FALSE;
    Io = (USHORT)(Pci->Bar[0] & ~3u);
    HalPciEnableBusMaster(Pci);
    Out(NE_RESET, In(NE_RESET));
    if (!WaitIsr(ISR_RST)) DbgPrint("ne2k: no reset acknowledge\n");
    Out(NE_CR, CR_NODMA | CR_STOP);
    Out(NE_DCR, 0x49);                    /* word transfers, normal, FIFO 8 */
    Out(NE_RBCR0, 0);
    Out(NE_RBCR1, 0);
    Out(NE_RCR, 0x20);                    /* monitor while setting up */
    Out(NE_TCR, 0x02);                    /* loopback */
    Out(NE_ISR, 0xFF);
    Out(NE_IMR, 0);

    /* the station address PROM: each byte twice */
    UCHAR prom[32];
    RemoteRead(0, prom, 32);
    for (int i = 0; i < 6; i++) Ne.Mac[i] = prom[i * 2];

    Out(NE_CR, CR_NODMA | CR_STOP);
    Out(NE_PSTART, RX_START);
    Out(NE_PSTOP, RX_STOP);
    Out(NE_BNRY, RX_START);
    Out(NE_CR, CR_NODMA | CR_STOP | CR_PAGE1);
    for (int i = 0; i < 6; i++) Out(NE_P1_PAR + i, Ne.Mac[i]);
    for (int i = 0; i < 8; i++) Out(NE_P1_MAR + i, 0xFF);
    NextPacket = RX_START + 1;
    Out(NE_P1_CURR, NextPacket);
    Out(NE_CR, CR_NODMA | CR_START);
    Out(NE_BNRY, RX_START);
    Out(NE_ISR, 0xFF);
    Out(NE_TCR, 0x00);
    Out(NE_RCR, 0x04);                    /* our address and broadcasts */

    strcpy(Ne.Name, "Realtek RTL8029 (NE2000) Ethernet");
    Ne.LinkUp = TRUE;
    Ne.Irq = Pci->InterruptLine;
    Ne.Send = Ne2kSend;
    Ne.Poll = Ne2kPollAndArm;
    if (Ne.Irq && Ne.Irq < 16) IoConnectInterrupt(NULL, Ne2kIsr, NULL, Ne.Irq);
    Out(NE_IMR, ISR_PRX | ISR_RXE | ISR_OVW);
    return NT_SUCCESS(NetRegisterAdapter(&Ne));
}
