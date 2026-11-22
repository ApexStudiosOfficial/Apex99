/*
 * ohci.c - USB 1.1 (OHCI) host controller, polled.
 *
 * VirtualBox's USB 1.1 controller, and the companion of its EHCI. One
 * endpoint descriptor carries one transfer at a time on the control or the
 * bulk list; we start the list and watch the descriptors retire.
 */
#include "usb.h"

#define HC_REVISION     0x00
#define HC_CONTROL      0x04
#define HC_CMDSTATUS    0x08
#define HC_INTSTATUS    0x0C
#define HC_INTDISABLE   0x14
#define HC_HCCA         0x18
#define HC_CTRLHEAD     0x20
#define HC_CTRLCUR      0x24
#define HC_BULKHEAD     0x28
#define HC_BULKCUR      0x2C
#define HC_FMINTERVAL   0x34
#define HC_PERIODSTART  0x40
#define HC_LSTHRESHOLD  0x44
#define HC_RHDESCA      0x48
#define HC_RHDESCB      0x4C
#define HC_RHSTATUS     0x50
#define HC_RHPORT       0x54

#define CTL_CBSR3       0x0003
#define CTL_PLE         0x0004
#define CTL_CLE         0x0010
#define CTL_BLE         0x0020
#define CTL_HCFS_MASK   0x00C0
#define CTL_OPERATIONAL 0x0080
#define CTL_IR          0x0100
#define CMD_HCR         0x0001
#define CMD_CLF         0x0002
#define CMD_BLF         0x0004
#define CMD_OCR         0x0008

#define RH_CCS          0x00000001
#define RH_PES          0x00000002
#define RH_PRS          0x00000010
#define RH_PPS          0x00000100
#define RH_LSDA         0x00000200
#define RH_CSC          0x00010000
#define RH_PRSC         0x00100000

#define TD_SETUP        (0u << 19)
#define TD_OUT          (1u << 19)
#define TD_IN           (2u << 19)
#define TD_NOINT        (7u << 21)
#define TD_DATA0        (2u << 24)
#define TD_DATA1        (3u << 24)
#define TD_TOGGLE_ED    (0u << 24)
#define TD_CC_NEW       (0xFu << 28)

#define CC_OK           0
#define CC_STALL        4
#define CC_UNDERRUN     9

typedef struct _ED { volatile ULONG Info, Tail, Head, Next; } ED;
typedef struct _TD { volatile ULONG Info, Cbp, Next, End; ULONG Start, Asked, Pad[2]; } TD;   /* 32 bytes; HC uses 16 */

#define MAX_TD 24

typedef struct _OHCI {
    USB_HC Hc;
    volatile PUCHAR Regs;
    ED *Ed;
    ED *IntrHead;                                    /* every HCCA interrupt slot starts here (Milestone 23) */
    struct _OHCI_PIPE *FirstPipe;
    TD *Td;                                          /* MAX_TD, the last one is the tail */
    PUCHAR Buffer;
} OHCI;

static inline ULONG Rd(OHCI *o, ULONG r) { return *(volatile ULONG *)(o->Regs + r); }
static inline VOID Wr(OHCI *o, ULONG r, ULONG v) { *(volatile ULONG *)(o->Regs + r) = v; }

/* ------------------------------------------------------------ ports */
static BOOLEAN OhciPortConnected(PUSB_HC Hc, ULONG Port, PBOOLEAN Changed)
{
    OHCI *o = CONTAINING_RECORD(Hc, OHCI, Hc);
    ULONG r = HC_RHPORT + Port * 4, v = Rd(o, r);
    *Changed = (v & RH_CSC) != 0;
    if (v & RH_CSC) Wr(o, r, RH_CSC);
    return (v & RH_CCS) != 0;
}

static BOOLEAN OhciPortReset(PUSB_HC Hc, ULONG Port, PUCHAR Speed)
{
    OHCI *o = CONTAINING_RECORD(Hc, OHCI, Hc);
    ULONG r = HC_RHPORT + Port * 4;
    if (!(Rd(o, r) & RH_CCS)) return FALSE;
    Wr(o, r, RH_PRS);                                /* SetPortReset */
    ULONGLONG end = KeQueryTickCount() + 100;
    while (!(Rd(o, r) & RH_PRSC) && KeQueryTickCount() < end) KeSleepMs(2);
    Wr(o, r, RH_PRSC);
    KeSleepMs(10);
    ULONG v = Rd(o, r);
    if (!(v & RH_CCS)) return FALSE;
    if (!(v & RH_PES)) { Wr(o, r, RH_PES); KeSleepMs(2); v = Rd(o, r); }   /* SetPortEnable */
    if (!(v & RH_PES)) return FALSE;
    *Speed = (v & RH_LSDA) ? USB_SPEED_LOW : USB_SPEED_FULL;
    return TRUE;
}

/* ------------------------------------------------------------ transfers */
static VOID FillTd(OHCI *o, TD *t, ULONG Dir, ULONG Toggle, ULONG Offset, ULONG Bytes)
{
    t->Info = Dir | TD_NOINT | Toggle | TD_CC_NEW;
    ULONG p = UsbPhys(o->Buffer) + Offset;
    t->Cbp = Bytes ? p : 0;
    t->End = Bytes ? p + Bytes - 1 : 0;
    t->Next = 0;
    t->Start = p;
    t->Asked = Bytes;
}

/* run Td[0..Count-1] (the tail TD is Td[MAX_TD-1]) on the control or bulk list */
static NTSTATUS Run(OHCI *o, PUSB_DEVICE Dev, UCHAR Endpoint, USHORT MaxPacket, BOOLEAN Control, ULONG Count,
                    ULONG FirstData, ULONG DataCount, PULONG Moved, PUCHAR Toggle, ULONG TimeoutMs)
{
    ED *ed = o->Ed;
    TD *tail = &o->Td[MAX_TD - 1];
    for (ULONG i = 0; i < Count; i++) o->Td[i].Next = UsbPhys(i + 1 < Count ? &o->Td[i + 1] : tail);
    ULONG listBit = Control ? CTL_CLE : CTL_BLE;
    Wr(o, HC_CONTROL, Rd(o, HC_CONTROL) & ~(CTL_CLE | CTL_BLE));
    KeSleepMs(1);                                    /* let the controller let go of the old list */
    ed->Info = Dev->Address | ((ULONG)(Endpoint & 0xF) << 7) | (Dev->Speed == USB_SPEED_LOW ? (1u << 13) : 0) |
               ((ULONG)MaxPacket << 16);             /* direction from the TDs */
    ed->Tail = UsbPhys(tail);
    ed->Head = UsbPhys(&o->Td[0]) | (Toggle && *Toggle ? 2 : 0);
    ed->Next = 0;
    UsbBarrier();
    if (Control) { Wr(o, HC_CTRLHEAD, UsbPhys(ed)); Wr(o, HC_CTRLCUR, 0); }
    else { Wr(o, HC_BULKHEAD, UsbPhys(ed)); Wr(o, HC_BULKCUR, 0); }
    Wr(o, HC_CONTROL, Rd(o, HC_CONTROL) | listBit);
    Wr(o, HC_CMDSTATUS, Control ? CMD_CLF : CMD_BLF);

    NTSTATUS st = STATUS_IO_TIMEOUT;
    ULONGLONG end = KeQueryTickCount() + TimeoutMs;
    for (ULONG spin = 0;; spin++) {
        UsbBarrier();
        ULONG head = ed->Head;
        if ((head & ~0xFu) == UsbPhys(tail)) { st = STATUS_SUCCESS; break; }
        if (head & 1) { st = STATUS_SUCCESS; break; }        /* halted: the TDs say why */
        if (KeQueryTickCount() > end) break;
        if (spin > 200) KeYieldExecution(); else KeStallExecutionProcessor(20);
        if ((spin & 0xFF) == 0xFF) Wr(o, HC_CMDSTATUS, Control ? CMD_CLF : CMD_BLF);
    }
    Wr(o, HC_CONTROL, Rd(o, HC_CONTROL) & ~listBit);
    KeSleepMs(1);
    ULONG moved = 0;
    if (st == STATUS_SUCCESS) {
        for (ULONG i = 0; i < Count; i++) {
            ULONG cc = o->Td[i].Info >> 28;
            if (cc == TD_CC_NEW >> 28 || cc == 0xE) continue;    /* never ran: the transfer ended before it */
            BOOLEAN data = i >= FirstData && i < FirstData + DataCount;
            if (cc == CC_UNDERRUN && data) {                       /* a short packet */
                ULONG cbp = o->Td[i].Cbp;
                moved += cbp ? cbp - o->Td[i].Start : o->Td[i].Asked;
                if (Control) continue;
                break;
            }
            if (cc != CC_OK) { st = cc == CC_STALL ? STATUS_USB_STALL : STATUS_IO_DEVICE_ERROR; break; }
            if (data) moved += o->Td[i].Asked;
        }
        /* a short IN data stage halts the ED before the status stage ran: run that by itself */
        if (Control && NT_SUCCESS(st) && (ed->Head & 1) && (o->Td[Count - 1].Info >> 28) == (TD_CC_NEW >> 28)) {
            TD *s = &o->Td[Count - 1];
            ed->Head = UsbPhys(s);
            s->Next = UsbPhys(tail);
            UsbBarrier();
            Wr(o, HC_CTRLHEAD, UsbPhys(ed));
            Wr(o, HC_CTRLCUR, 0);
            Wr(o, HC_CONTROL, Rd(o, HC_CONTROL) | CTL_CLE);
            Wr(o, HC_CMDSTATUS, CMD_CLF);
            ULONGLONG e2 = KeQueryTickCount() + 500;
            while (((ed->Head & ~0xFu) != UsbPhys(tail)) && !(ed->Head & 1) && KeQueryTickCount() < e2) KeStallExecutionProcessor(50);
            Wr(o, HC_CONTROL, Rd(o, HC_CONTROL) & ~CTL_CLE);
            KeSleepMs(1);
        }
    }
    if (Toggle) *Toggle = st == STATUS_USB_STALL ? 0 : (UCHAR)((ed->Head >> 1) & 1);
    ed->Head &= ~1u;
    *Moved = moved;
    return st;
}

static NTSTATUS OhciControl(PUSB_HC Hc, PUSB_DEVICE Dev, const UCHAR *Setup, PVOID Data, ULONG Length, PULONG Got)
{
    OHCI *o = CONTAINING_RECORD(Hc, OHCI, Hc);
    if (Got) *Got = 0;
    if (Length > 0x1000 * (MAX_TD - 4)) return STATUS_INVALID_PARAMETER;
    BOOLEAN in = (Setup[0] & 0x80) != 0;
    memcpy(o->Buffer, Setup, 8);
    if (!in && Length) memcpy(o->Buffer + 0x1000, Data, Length);
    ULONG n = 0;
    FillTd(o, &o->Td[n++], TD_SETUP, TD_DATA0, 0, 8);
    ULONG first = n, count = 0;
    ULONG toggle = 1;
    for (ULONG off = 0; off < Length; off += 0x1000, count++) {
        ULONG b = MIN(0x1000u, Length - off);
        FillTd(o, &o->Td[n++], in ? TD_IN : TD_OUT, toggle ? TD_DATA1 : TD_DATA0, 0x1000 + off, b);
        toggle ^= ((b + Dev->MaxPacket0 - 1) / Dev->MaxPacket0) & 1;
    }
    FillTd(o, &o->Td[n++], in && Length ? TD_OUT : TD_IN, TD_DATA1, 0, 0);
    ULONG moved;
    NTSTATUS st = Run(o, Dev, 0, Dev->MaxPacket0, TRUE, n, first, count, &moved, NULL, 2000);
    if (NT_SUCCESS(st) && in && Length) memcpy(Data, o->Buffer + 0x1000, MIN(moved, Length));
    if (Got) *Got = moved;
    return st;
}

static NTSTATUS OhciBulk(PUSB_HC Hc, PUSB_DEVICE Dev, UCHAR Endpoint, USHORT MaxPacket, PUCHAR Toggle,
                         PVOID Data, ULONG Length, PULONG Got, ULONG TimeoutMs)
{
    OHCI *o = CONTAINING_RECORD(Hc, OHCI, Hc);
    if (Got) *Got = 0;
    if (Length > 0x1000 * (MAX_TD - 1)) return STATUS_INVALID_PARAMETER;
    BOOLEAN in = (Endpoint & 0x80) != 0;
    if (!in && Length) memcpy(o->Buffer, Data, Length);
    ULONG n = 0;
    do {
        ULONG off = n * 0x1000, b = MIN(0x1000u, Length - off);
        FillTd(o, &o->Td[n++], in ? TD_IN : TD_OUT, TD_TOGGLE_ED, off, b);
    } while (n * 0x1000 < Length);
    ULONG moved;
    NTSTATUS st = Run(o, Dev, Endpoint, MaxPacket, FALSE, n, 0, n, &moved, Toggle, TimeoutMs);
    if (NT_SUCCESS(st) && in && moved) memcpy(Data, o->Buffer, MIN(moved, Length));
    if (Got) *Got = moved;
    return st;
}

/* ------------------------------------------------------------ interrupt endpoints (Milestone 23) */
typedef struct _OHCI_PIPE {
    ED Ed;                                           /* 16-byte aligned: the page starts with it */
    TD Td, Tail;
    struct _OHCI_PIPE *Prev, *NextPipe;
    ULONG Length;
    PUCHAR Buf;
} OHCI_PIPE;

static VOID ArmIntr(OHCI_PIPE *p)
{
    TD *t = &p->Td;
    ULONG b = UsbPhys(p->Buf);
    t->Info = TD_IN | TD_NOINT | TD_TOGGLE_ED | TD_CC_NEW | (1u << 18);   /* rounding: short packets are fine */
    t->Cbp = b;
    t->End = b + p->Length - 1;
    t->Next = UsbPhys(&p->Tail);
    UsbBarrier();
    p->Ed.Head = UsbPhys(t) | (p->Ed.Head & 2);      /* keep the toggle */
}

static PVOID OhciIntrOpen(PUSB_HC Hc, PUSB_DEVICE Dev, UCHAR Endpoint, USHORT MaxPacket, UCHAR Interval, ULONG Length)
{
    OHCI *o = CONTAINING_RECORD(Hc, OHCI, Hc);
    UNREFERENCED_PARAMETER(Interval);
    if (Length > 0x400) return NULL;
    OHCI_PIPE *p = MmAllocateContiguousMemory(0x1000, 0xFFFFFFFFull);
    if (!p) return NULL;
    memset(p, 0, 0x1000);
    p->Buf = (PUCHAR)p + 0x800;
    p->Length = Length;
    p->Ed.Info = Dev->Address | ((ULONG)(Endpoint & 0xF) << 7) | (2u << 11) /* IN */ |
                 (Dev->Speed == USB_SPEED_LOW ? (1u << 13) : 0) | ((ULONG)MaxPacket << 16);
    p->Ed.Tail = UsbPhys(&p->Tail);
    p->Ed.Head = 0;
    ArmIntr(p);
    p->NextPipe = o->FirstPipe;
    if (o->FirstPipe) o->FirstPipe->Prev = p;
    o->FirstPipe = p;
    p->Ed.Next = o->IntrHead->Next;
    UsbBarrier();
    o->IntrHead->Next = UsbPhys(&p->Ed);
    return p;
}

static NTSTATUS OhciIntrPoll(PUSB_HC Hc, PVOID Pipe, PVOID Data, PULONG Got)
{
    UNREFERENCED_PARAMETER(Hc);
    OHCI_PIPE *p = Pipe;
    UsbBarrier();
    ULONG head = p->Ed.Head;
    if ((head & ~0xFu) != UsbPhys(&p->Tail) && !(head & 1)) return STATUS_PENDING;
    ULONG cc = p->Td.Info >> 28;
    NTSTATUS st = cc == CC_OK || cc == CC_UNDERRUN ? STATUS_SUCCESS : cc == CC_STALL ? STATUS_USB_STALL : STATUS_IO_DEVICE_ERROR;
    ULONG cbp = p->Td.Cbp, moved = cbp ? cbp - UsbPhys(p->Buf) : p->Length;
    if (NT_SUCCESS(st) && Data) memcpy(Data, p->Buf, moved);
    if (Got) *Got = NT_SUCCESS(st) ? moved : 0;
    p->Ed.Head &= ~1u;                               /* not halted any more */
    ArmIntr(p);
    return st;
}

static VOID OhciIntrClose(PUSB_HC Hc, PVOID Pipe)
{
    OHCI *o = CONTAINING_RECORD(Hc, OHCI, Hc);
    OHCI_PIPE *p = Pipe;
    ED *before = p->Prev ? &p->Prev->Ed : o->IntrHead;
    before->Next = p->Ed.Next;
    if (p->NextPipe) p->NextPipe->Prev = p->Prev;
    if (p->Prev) p->Prev->NextPipe = p->NextPipe; else o->FirstPipe = p->NextPipe;
    UsbBarrier();
    KeSleepMs(2);
    MmFreeContiguousMemory(p, 0x1000);
}

/* ------------------------------------------------------------ start */
PUSB_HC OhciStart(PPCI_DEVICE_INFO Pci)
{
    ULONG bar = Pci->Bar[0];
    if (bar & 1) return NULL;
    ULONG phys = bar & ~0xFu;
    if (!phys) return NULL;
    HalPciEnableBusMaster(Pci);
    PUCHAR regs = MmMapIoSpace(phys, 0x1000, MmNonCached);
    if (!regs) return NULL;
    OHCI *o = ExAllocatePoolZero(NonPagedPool, sizeof(OHCI), 'ichO');
    if (!o) return NULL;
    o->Regs = regs;
    if ((Rd(o, HC_REVISION) & 0xFF) != 0x10) DbgPrint("ohci: unexpected revision %02x\n", Rd(o, HC_REVISION) & 0xFF);

    /* take it from the BIOS */
    if (Rd(o, HC_CONTROL) & CTL_IR) {
        Wr(o, HC_CMDSTATUS, CMD_OCR);
        ULONGLONG end = KeQueryTickCount() + 1000;
        while ((Rd(o, HC_CONTROL) & CTL_IR) && KeQueryTickCount() < end) KeSleepMs(10);
    }
    ULONG fmi = Rd(o, HC_FMINTERVAL) & 0x3FFF;
    if (!fmi) fmi = 0x2EDF;
    Wr(o, HC_CMDSTATUS, CMD_HCR);
    ULONGLONG end = KeQueryTickCount() + 50;
    while ((Rd(o, HC_CMDSTATUS) & CMD_HCR) && KeQueryTickCount() < end) KeStallExecutionProcessor(10);
    if (Rd(o, HC_CMDSTATUS) & CMD_HCR) { DbgPrint("ohci: the controller didn't reset\n"); ExFreePool(o); return NULL; }

    PUCHAR mem = MmAllocateContiguousMemory(0x1000, 0xFFFFFFFFull);
    o->Buffer = MmAllocateContiguousMemory(USB_MAX_TRANSFER, 0xFFFFFFFFull);
    if (!mem || !o->Buffer) { ExFreePool(o); return NULL; }
    /* page layout: HCCA (256 bytes), the ED, then the TDs */
    o->Ed = (ED *)(mem + 256);
    o->Td = (TD *)(mem + 512);
    o->Ed->Info = 1u << 14;                          /* skip until used */
    o->IntrHead = (ED *)(mem + 512 + MAX_TD * sizeof(TD));
    o->IntrHead->Info = 1u << 14;                    /* skipped: only a list head */
    o->IntrHead->Next = 0;
    for (int i = 0; i < 32; i++) ((volatile ULONG *)mem)[i] = UsbPhys(o->IntrHead);   /* the HCCA's interrupt table */

    Wr(o, HC_HCCA, UsbPhys(mem));
    Wr(o, HC_CTRLHEAD, 0);
    Wr(o, HC_BULKHEAD, 0);
    Wr(o, HC_INTDISABLE, 0xFFFFFFFF);
    Wr(o, HC_INTSTATUS, 0xFFFFFFFF);
    ULONG fsmps = ((fmi - 210) * 6) / 7;
    Wr(o, HC_FMINTERVAL, ((Rd(o, HC_FMINTERVAL) & 0x80000000) ^ 0x80000000) | (fsmps << 16) | fmi);
    Wr(o, HC_PERIODSTART, fmi * 9 / 10);
    Wr(o, HC_LSTHRESHOLD, 0x628);
    Wr(o, HC_CONTROL, CTL_OPERATIONAL | CTL_CBSR3 | CTL_PLE);
    KeSleepMs(5);

    ULONG da = Rd(o, HC_RHDESCA);
    o->Hc.Name = "OHCI";
    o->Hc.Ports = MIN(da & 0xFF, 15u);
    o->Hc.Context = o;
    o->Hc.NextAddress = 1;
    o->Hc.PortConnected = OhciPortConnected;
    o->Hc.PortReset = OhciPortReset;
    o->Hc.Control = OhciControl;
    o->Hc.Bulk = OhciBulk;
    o->Hc.IntrOpen = OhciIntrOpen;
    o->Hc.IntrPoll = OhciIntrPoll;
    o->Hc.IntrClose = OhciIntrClose;
    /* power the ports */
    if (!(da & (1u << 9))) {
        Wr(o, HC_RHSTATUS, 1u << 16);                /* SetGlobalPower */
        for (ULONG p = 0; p < o->Hc.Ports; p++) Wr(o, HC_RHPORT + p * 4, RH_PPS);
    }
    KeSleepMs(MAX(20u, ((da >> 24) & 0xFF) * 2));
    DbgPrint("ohci: USB 1.1 controller %04x:%04x at %08x, %u ports\n", Pci->VendorId, Pci->DeviceId, phys, o->Hc.Ports);
    return &o->Hc;
}
