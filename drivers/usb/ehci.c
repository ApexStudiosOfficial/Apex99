/*
 * ehci.c - USB 2.0 (EHCI) host controller, polled.
 *
 * Control and bulk transfers use the asynchronous schedule, one transfer at a
 * time: a single queue head points at itself, gets the transfer's qTDs, and
 * the schedule is switched on until they're done. Interrupt endpoints
 * (Milestone 23: keyboards, mice, hubs) each get a queue head on the periodic
 * schedule, polled every frame. High-speed devices on the root ports stay
 * here; full- and low-speed ones are handed to the companion controller
 * (OHCI in VirtualBox), as the EHCI spec intends. Behind a high-speed hub,
 * full- and low-speed devices are reached through the hub's transaction
 * translator (split transactions), as on real PCs whose EHCI has a built-in hub.
 */
#include "usb.h"

/* capability registers */
#define CAP_LENGTH      0x00
#define CAP_HCSPARAMS   0x04
#define CAP_HCCPARAMS   0x08
/* operational registers (after CAPLENGTH) */
#define OP_USBCMD       0x00
#define OP_USBSTS       0x04
#define OP_USBINTR      0x08
#define OP_CTRLDSSEG    0x10
#define OP_PERIODICBASE 0x14
#define OP_ASYNCLIST    0x18
#define OP_CONFIGFLAG   0x40
#define OP_PORTSC       0x44

#define CMD_RUN         0x0001
#define CMD_HCRESET     0x0002
#define CMD_PSE         0x0010
#define CMD_ASE         0x0020
#define STS_HALTED      0x1000
#define STS_ASS         0x8000

#define PORT_CCS        0x0001
#define PORT_CSC        0x0002
#define PORT_PE         0x0004
#define PORT_PEC        0x0008
#define PORT_OCC        0x0020
#define PORT_RESET      0x0100
#define PORT_LS_MASK    0x0C00
#define PORT_LS_K       0x0400
#define PORT_POWER      0x1000
#define PORT_OWNER      0x2000
#define PORT_W1C        (PORT_CSC | PORT_PEC | PORT_OCC)

/* qTD token */
#define TOK_ACTIVE      0x80
#define TOK_HALTED      0x40
#define TOK_BUFERR      0x20
#define TOK_BABBLE      0x10
#define TOK_XACTERR     0x08
#define PID_OUT         0
#define PID_IN          1
#define PID_SETUP       2

typedef struct _QTD {
    volatile ULONG Next, AltNext, Token, Buf[5], ExtBuf[5];
    ULONG Pad[3];
} QTD;                                               /* 64 bytes */

typedef struct _QH {
    volatile ULONG Link, Chars, Caps, Current;
    volatile ULONG Next, AltNext, Token, Buf[5], ExtBuf[5];
    ULONG Pad[7];
} QH;                                                /* 96 bytes */

#define MAX_QTD   24
#define QTD_BYTES 0x4000                             /* each qTD moves up to 16 KB (4 whole pages) */

typedef struct _EHCI {
    USB_HC Hc;
    volatile PUCHAR Op;
    QH *Qh;
    QH *IntrHead;                                    /* the periodic schedule: every frame starts here */
    struct _EHCI_PIPE *FirstPipe;
    volatile ULONG *Frames;
    QTD *Td;                                         /* MAX_QTD of them */
    PUCHAR Buffer;                                   /* USB_MAX_TRANSFER bytes, page aligned */
} EHCI;

static inline ULONG OpRd(EHCI *e, ULONG r) { return *(volatile ULONG *)(e->Op + r); }
static inline VOID OpWr(EHCI *e, ULONG r, ULONG v) { *(volatile ULONG *)(e->Op + r) = v; }

static BOOLEAN WaitOp(EHCI *e, ULONG Reg, ULONG Mask, ULONG Want, ULONG Ms)
{
    ULONGLONG end = KeQueryTickCount() + Ms;
    for (;;) {
        if ((OpRd(e, Reg) & Mask) == Want) return TRUE;
        if (KeQueryTickCount() > end) return FALSE;
        KeStallExecutionProcessor(50);
    }
}

/* ------------------------------------------------------------ ports */
static BOOLEAN EhciPortConnected(PUSB_HC Hc, ULONG Port, PBOOLEAN Changed)
{
    EHCI *e = CONTAINING_RECORD(Hc, EHCI, Hc);
    ULONG r = OP_PORTSC + Port * 4, v = OpRd(e, r);
    *Changed = (v & PORT_CSC) != 0;
    if (v & PORT_CSC) OpWr(e, r, (v & ~PORT_W1C) | PORT_CSC);
    if (v & PORT_OWNER) return FALSE;               /* the companion controller has it */
    return (v & PORT_CCS) != 0;
}

static VOID GiveToCompanion(EHCI *e, ULONG r)
{
    OpWr(e, r, (OpRd(e, r) & ~PORT_W1C) | PORT_OWNER);
}

static BOOLEAN EhciPortReset(PUSB_HC Hc, ULONG Port, PUCHAR Speed)
{
    EHCI *e = CONTAINING_RECORD(Hc, EHCI, Hc);
    ULONG r = OP_PORTSC + Port * 4, v = OpRd(e, r);
    if (!(v & PORT_CCS)) return FALSE;
    if ((v & PORT_LS_MASK) == PORT_LS_K) {           /* low speed: not ours */
        DbgPrint("ehci: port %u: low-speed device, handing it to the companion\n", Port + 1);
        GiveToCompanion(e, r);
        return FALSE;
    }
    OpWr(e, r, (v & ~(PORT_W1C | PORT_PE)) | PORT_RESET);
    KeSleepMs(50);
    OpWr(e, r, OpRd(e, r) & ~(PORT_W1C | PORT_RESET));
    ULONGLONG end = KeQueryTickCount() + 50;
    while ((OpRd(e, r) & PORT_RESET) && KeQueryTickCount() < end) KeStallExecutionProcessor(100);
    KeSleepMs(5);
    v = OpRd(e, r);
    if (!(v & PORT_CCS)) return FALSE;
    if (!(v & PORT_PE)) {                            /* full speed: the companion's */
        DbgPrint("ehci: port %u: full-speed device, handing it to the companion\n", Port + 1);
        GiveToCompanion(e, r);
        return FALSE;
    }
    *Speed = USB_SPEED_HIGH;
    return TRUE;
}

/* ------------------------------------------------------------ transfers */
static VOID FillTd(EHCI *e, QTD *t, ULONG Pid, ULONG Toggle, ULONG Offset, ULONG Bytes)
{
    t->Next = 1;
    t->AltNext = 1;
    t->Token = TOK_ACTIVE | (Pid << 8) | (3u << 10) | (Bytes << 16) | (Toggle << 31);
    ULONG p = UsbPhys(e->Buffer) + Offset;
    for (int i = 0; i < 5; i++) {
        t->Buf[i] = i ? (p & ~0xFFFu) + i * 0x1000 : p;
        t->ExtBuf[i] = 0;
    }
}

static VOID Link(EHCI *e, QTD *a, QTD *b) { a->Next = UsbPhys(b); UNREFERENCED_PARAMETER(e); }

/* run qTDs Td[0..Count-1] on one endpoint. Returns how many bytes the data qTDs moved. */
static NTSTATUS Run(EHCI *e, PUSB_DEVICE Dev, UCHAR Endpoint, USHORT MaxPacket, BOOLEAN Control, ULONG Count,
                    ULONG FirstData, ULONG DataCount, PULONG Moved, PUCHAR Toggle, ULONG TimeoutMs)
{
    QH *q = e->Qh;
    /* stop the schedule while we change the queue head */
    OpWr(e, OP_USBCMD, OpRd(e, OP_USBCMD) & ~CMD_ASE);
    if (!WaitOp(e, OP_USBSTS, STS_ASS, 0, 100)) return STATUS_IO_DEVICE_ERROR;
    q->Link = UsbPhys(q) | 2;
    q->Chars = Dev->Address | ((ULONG)(Endpoint & 0xF) << 8) | ((ULONG)Dev->Speed << 12) | (Control ? (1u << 14) : 0) |
               (1u << 15) | ((ULONG)MaxPacket << 16) | (Control && Dev->Speed != USB_SPEED_HIGH ? (1u << 27) : 0);
    q->Caps = 1u << 30;
    if (Dev->Speed != USB_SPEED_HIGH && Dev->TtAddress)   /* split transactions through the hub's TT */
        q->Caps |= ((ULONG)Dev->TtAddress << 16) | ((ULONG)Dev->TtPort << 23);
    q->Current = 0;
    q->Next = UsbPhys(&e->Td[0]);
    q->AltNext = 1;
    q->Token = Toggle ? ((ULONG)*Toggle << 31) : 0;
    for (int i = 0; i < 5; i++) q->Buf[i] = q->ExtBuf[i] = 0;
    UsbBarrier();
    OpWr(e, OP_ASYNCLIST, UsbPhys(q));
    OpWr(e, OP_USBCMD, OpRd(e, OP_USBCMD) | CMD_ASE);

    NTSTATUS st = STATUS_IO_TIMEOUT;
    ULONGLONG end = KeQueryTickCount() + TimeoutMs;
    ULONG moved = 0;
    for (ULONG spin = 0;; spin++) {
        UsbBarrier();
        BOOLEAN done = TRUE;
        moved = 0;
        st = STATUS_SUCCESS;
        for (ULONG i = 0; i < Count; i++) {
            ULONG tok = e->Td[i].Token;
            if (tok & TOK_ACTIVE) { done = FALSE; break; }
            if (tok & TOK_HALTED) {
                st = (tok & (TOK_BABBLE | TOK_BUFERR | TOK_XACTERR)) ? STATUS_IO_DEVICE_ERROR : STATUS_USB_STALL;
                break;
            }
            if (i >= FirstData && i < FirstData + DataCount) {
                ULONG left = (tok >> 16) & 0x7FFF;
                moved += e->Td[i].Pad[0] - left;    /* Pad[0]: what this qTD asked for */
                if (left) {                         /* a short packet ends the data stage */
                    if (Control) { i = FirstData + DataCount - 1; continue; }   /* the status stage still runs */
                    break;
                }
            }
        }
        if (done || st != STATUS_SUCCESS) break;
        if (KeQueryTickCount() > end) { st = STATUS_IO_TIMEOUT; break; }
        if (spin > 200) KeYieldExecution(); else KeStallExecutionProcessor(20);
    }
    OpWr(e, OP_USBCMD, OpRd(e, OP_USBCMD) & ~CMD_ASE);
    WaitOp(e, OP_USBSTS, STS_ASS, 0, 100);
    if (Toggle) *Toggle = (UCHAR)(q->Token >> 31);
    if (st == STATUS_USB_STALL && Toggle) *Toggle = 0;
    *Moved = moved;
    return st;
}

static NTSTATUS EhciControl(PUSB_HC Hc, PUSB_DEVICE Dev, const UCHAR *Setup, PVOID Data, ULONG Length, PULONG Got)
{
    EHCI *e = CONTAINING_RECORD(Hc, EHCI, Hc);
    if (Got) *Got = 0;
    if (Length > USB_MAX_TRANSFER - 0x1000) return STATUS_INVALID_PARAMETER;
    BOOLEAN in = (Setup[0] & 0x80) != 0;
    /* setup packet in the first page, data from the second */
    memcpy(e->Buffer, Setup, 8);
    if (!in && Length) memcpy(e->Buffer + 0x1000, Data, Length);
    ULONG n = 0;
    FillTd(e, &e->Td[n++], PID_SETUP, 0, 0, 8);
    ULONG first = n, count = 0, toggle = 1;
    for (ULONG off = 0; off < Length; off += QTD_BYTES, count++) {
        ULONG b = MIN(QTD_BYTES, Length - off);
        FillTd(e, &e->Td[n], in ? PID_IN : PID_OUT, toggle, 0x1000 + off, b);
        e->Td[n].Pad[0] = b;
        n++;
        toggle ^= ((b + Dev->MaxPacket0 - 1) / Dev->MaxPacket0) & 1;
    }
    FillTd(e, &e->Td[n++], in && Length ? PID_OUT : PID_IN, 1, 0, 0);
    for (ULONG i = 0; i + 1 < n; i++) Link(e, &e->Td[i], &e->Td[i + 1]);
    for (ULONG i = first; i < first + count; i++) e->Td[i].AltNext = UsbPhys(&e->Td[n - 1]);   /* short: go to status */
    ULONG moved;
    NTSTATUS st = Run(e, Dev, 0, Dev->MaxPacket0, TRUE, n, first, count, &moved, NULL, 2000);
    if (NT_SUCCESS(st) && in && Length) memcpy(Data, e->Buffer + 0x1000, MIN(moved, Length));
    if (Got) *Got = moved;
    return st;
}

static NTSTATUS EhciBulk(PUSB_HC Hc, PUSB_DEVICE Dev, UCHAR Endpoint, USHORT MaxPacket, PUCHAR Toggle,
                         PVOID Data, ULONG Length, PULONG Got, ULONG TimeoutMs)
{
    EHCI *e = CONTAINING_RECORD(Hc, EHCI, Hc);
    if (Got) *Got = 0;
    if (Length > USB_MAX_TRANSFER) return STATUS_INVALID_PARAMETER;
    BOOLEAN in = (Endpoint & 0x80) != 0;
    if (!in && Length) memcpy(e->Buffer, Data, Length);
    ULONG n = 0;
    do {
        ULONG off = n * QTD_BYTES, b = MIN(QTD_BYTES, Length - off);
        FillTd(e, &e->Td[n], in ? PID_IN : PID_OUT, 0, off, b);
        e->Td[n].Pad[0] = b;
        n++;
    } while (n * QTD_BYTES < Length);
    for (ULONG i = 0; i + 1 < n; i++) Link(e, &e->Td[i], &e->Td[i + 1]);
    ULONG moved;
    NTSTATUS st = Run(e, Dev, Endpoint, MaxPacket, FALSE, n, 0, n, &moved, Toggle, TimeoutMs);
    if (NT_SUCCESS(st) && in && moved) memcpy(Data, e->Buffer, MIN(moved, Length));
    if (Got) *Got = moved;
    return st;
}

/* ------------------------------------------------------------ interrupt endpoints (Milestone 23) */
typedef struct _EHCI_PIPE {
    QH Qh;                                           /* 32-byte aligned: the page starts with it */
    ULONG Pad[8];
    QTD Td;
    struct _EHCI_PIPE *Prev, *NextPipe;              /* the pipes in schedule order (Prev NULL: after the head) */
    ULONG Length;
    PUCHAR Buf;                                      /* in the same page, from 0x400 */
} EHCI_PIPE;

static VOID ArmIntr(EHCI_PIPE *p)
{
    QTD *t = &p->Td;
    t->Next = t->AltNext = 1;
    t->Token = TOK_ACTIVE | (PID_IN << 8) | (3u << 10) | (p->Length << 16);
    ULONG b = UsbPhys(p->Buf);
    t->Buf[0] = b;
    for (int i = 1; i < 5; i++) t->Buf[i] = (b & ~0xFFFu) + i * 0x1000;
    UsbBarrier();
    p->Qh.Next = UsbPhys(t);                         /* the overlay picks the qTD up */
    p->Qh.Token &= ~(TOK_ACTIVE | TOK_HALTED);
}

static PVOID EhciIntrOpen(PUSB_HC Hc, PUSB_DEVICE Dev, UCHAR Endpoint, USHORT MaxPacket, UCHAR Interval, ULONG Length)
{
    EHCI *e = CONTAINING_RECORD(Hc, EHCI, Hc);
    UNREFERENCED_PARAMETER(Interval);
    if (Length > 0x400) return NULL;
    EHCI_PIPE *p = MmAllocateContiguousMemory(0x1000, 0xFFFFFFFFull);
    if (!p) return NULL;
    memset(p, 0, 0x1000);
    p->Buf = (PUCHAR)p + 0x800;
    p->Length = Length;
    QH *q = &p->Qh;
    q->Chars = Dev->Address | ((ULONG)(Endpoint & 0xF) << 8) | ((ULONG)Dev->Speed << 12) | ((ULONG)MaxPacket << 16);
    q->Caps = (1u << 30) | 0x01;                     /* S-mask: microframe 0 of every frame */
    if (Dev->Speed != USB_SPEED_HIGH)
        q->Caps |= (0x1Cu << 8) | ((ULONG)Dev->TtAddress << 16) | ((ULONG)Dev->TtPort << 23);   /* C-mask, the TT */
    q->Next = q->AltNext = 1;
    q->Token = 0;
    ArmIntr(p);
    /* into the schedule, after the head */
    p->Prev = NULL;
    p->NextPipe = e->FirstPipe;
    if (e->FirstPipe) e->FirstPipe->Prev = p;
    e->FirstPipe = p;
    q->Link = e->IntrHead->Link;
    UsbBarrier();
    e->IntrHead->Link = UsbPhys(q) | 2;
    return p;
}

static NTSTATUS EhciIntrPoll(PUSB_HC Hc, PVOID Pipe, PVOID Data, PULONG Got)
{
    UNREFERENCED_PARAMETER(Hc);
    EHCI_PIPE *p = Pipe;
    UsbBarrier();
    ULONG tok = p->Td.Token;
    if (tok & TOK_ACTIVE) return STATUS_PENDING;
    NTSTATUS st = STATUS_SUCCESS;
    if (tok & TOK_HALTED) st = (tok & (TOK_BABBLE | TOK_BUFERR | TOK_XACTERR)) ? STATUS_IO_DEVICE_ERROR : STATUS_USB_STALL;
    ULONG moved = p->Length - ((tok >> 16) & 0x7FFF);
    if (NT_SUCCESS(st) && Data) memcpy(Data, p->Buf, moved);
    if (Got) *Got = NT_SUCCESS(st) ? moved : 0;
    ArmIntr(p);
    return st;
}

static VOID EhciIntrClose(PUSB_HC Hc, PVOID Pipe)
{
    EHCI *e = CONTAINING_RECORD(Hc, EHCI, Hc);
    EHCI_PIPE *p = Pipe;
    /* unlink: whoever points at it points past it */
    QH *before = p->Prev ? &p->Prev->Qh : e->IntrHead;
    before->Link = p->Qh.Link;
    if (p->NextPipe) p->NextPipe->Prev = p->Prev;
    if (p->Prev) p->Prev->NextPipe = p->NextPipe; else e->FirstPipe = p->NextPipe;
    UsbBarrier();
    KeSleepMs(2);                                    /* the controller may still have it for a frame */
    MmFreeContiguousMemory(p, 0x1000);
}

/* ------------------------------------------------------------ start */
PUSB_HC EhciStart(PPCI_DEVICE_INFO Pci)
{
    ULONG bar = Pci->Bar[0];
    if (bar & 1) return NULL;                        /* EHCI is always memory mapped */
    ULONG phys = bar & ~0xFu;
    if (!phys) return NULL;
    HalPciEnableBusMaster(Pci);
    PUCHAR cap = MmMapIoSpace(phys, 0x1000, MmNonCached);
    if (!cap) return NULL;
    EHCI *e = ExAllocatePoolZero(NonPagedPool, sizeof(EHCI), 'ichE');
    if (!e) return NULL;
    e->Op = cap + *(volatile UCHAR *)(cap + CAP_LENGTH);
    ULONG hcs = *(volatile ULONG *)(cap + CAP_HCSPARAMS), hcc = *(volatile ULONG *)(cap + CAP_HCCPARAMS);

    /* take it from the BIOS (USB legacy support capability) */
    ULONG eecp = (hcc >> 8) & 0xFF;
    for (int guard = 0; eecp >= 0x40 && guard < 8; guard++) {
        ULONG v = HalPciReadConfig(Pci->Bus, Pci->Device, Pci->Function, eecp);
        if ((v & 0xFF) == 1) {
            HalPciWriteConfig(Pci->Bus, Pci->Device, Pci->Function, eecp, v | (1u << 24));
            ULONGLONG end = KeQueryTickCount() + 1000;
            while ((HalPciReadConfig(Pci->Bus, Pci->Device, Pci->Function, eecp) & (1u << 16)) && KeQueryTickCount() < end)
                KeSleepMs(10);
            HalPciWriteConfig(Pci->Bus, Pci->Device, Pci->Function, eecp + 4, 0);   /* no SMIs */
        }
        eecp = (v >> 8) & 0xFF;
    }

    /* stop and reset */
    OpWr(e, OP_USBCMD, OpRd(e, OP_USBCMD) & ~CMD_RUN);
    WaitOp(e, OP_USBSTS, STS_HALTED, STS_HALTED, 50);
    OpWr(e, OP_USBCMD, CMD_HCRESET);
    if (!WaitOp(e, OP_USBCMD, CMD_HCRESET, 0, 250)) {
        DbgPrint("ehci: the controller didn't come out of reset\n");
        ExFreePool(e);
        return NULL;
    }

    PUCHAR mem = MmAllocateContiguousMemory(0x1000, 0xFFFFFFFFull);
    e->Buffer = MmAllocateContiguousMemory(USB_MAX_TRANSFER, 0xFFFFFFFFull);
    if (!mem || !e->Buffer) { ExFreePool(e); return NULL; }
    e->Qh = (QH *)mem;
    e->Td = (QTD *)(mem + 128);
    e->Qh->Link = UsbPhys(e->Qh) | 2;
    e->Qh->Chars = 1u << 15;
    e->Qh->Next = e->Qh->AltNext = 1;
    e->Qh->Token = TOK_HALTED;
    /* the periodic schedule: 1024 frames, each to the (empty) interrupt head */
    PUCHAR pmem = MmAllocateContiguousMemory(0x2000, 0xFFFFFFFFull);
    if (!pmem) { ExFreePool(e); return NULL; }
    memset(pmem, 0, 0x2000);
    e->Frames = (volatile ULONG *)pmem;
    e->IntrHead = (QH *)(pmem + 0x1000);
    e->IntrHead->Link = 1;
    e->IntrHead->Chars = 0;
    e->IntrHead->Caps = 0;                           /* S-mask 0: never runs */
    e->IntrHead->Next = e->IntrHead->AltNext = 1;
    e->IntrHead->Token = TOK_HALTED;
    for (int i = 0; i < 1024; i++) e->Frames[i] = UsbPhys(e->IntrHead) | 2;

    OpWr(e, OP_USBINTR, 0);
    OpWr(e, OP_CTRLDSSEG, 0);
    OpWr(e, OP_PERIODICBASE, UsbPhys((PVOID)e->Frames));
    OpWr(e, OP_ASYNCLIST, UsbPhys(e->Qh));
    OpWr(e, OP_USBSTS, 0x3F);
    OpWr(e, OP_USBCMD, (8u << 16) | CMD_PSE | CMD_RUN);
    WaitOp(e, OP_USBSTS, STS_HALTED, 0, 50);
    OpWr(e, OP_CONFIGFLAG, 1);                        /* every port is ours now (until we hand it on) */
    KeSleepMs(5);

    e->Hc.Name = "EHCI";
    e->Hc.Ports = hcs & 0xF;
    e->Hc.Context = e;
    e->Hc.NextAddress = 1;
    e->Hc.PortConnected = EhciPortConnected;
    e->Hc.PortReset = EhciPortReset;
    e->Hc.Control = EhciControl;
    e->Hc.Bulk = EhciBulk;
    e->Hc.IntrOpen = EhciIntrOpen;
    e->Hc.IntrPoll = EhciIntrPoll;
    e->Hc.IntrClose = EhciIntrClose;
    if (hcs & 0x10)                                   /* port power control */
        for (ULONG p = 0; p < e->Hc.Ports; p++) {
            ULONG r = OP_PORTSC + p * 4;
            OpWr(e, r, (OpRd(e, r) & ~PORT_W1C) | PORT_POWER);
        }
    KeSleepMs(20);
    DbgPrint("ehci: USB 2.0 controller %04x:%04x at %08x, %u ports\n", Pci->VendorId, Pci->DeviceId, phys, e->Hc.Ports);
    return &e->Hc;
}
