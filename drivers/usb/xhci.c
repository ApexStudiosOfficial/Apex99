/*
 * xhci.c - USB 3 (xHCI) host controllers (Milestone 23), polled
 *
 * The only USB controller of PCs since about 2015, and VirtualBox's and QEMU's USB 3 controller.
 * All speeds share its ports (no companion controllers): low, full, high and SuperSpeed devices,
 * and hubs of every kind. The controller keeps the devices' state in contexts and gives them their
 * addresses itself (Enable Slot, Address Device); transfers are TRBs on a ring per endpoint and
 * the results arrive on the event ring, which is read here, interrupts off.
 *
 * Control and bulk transfers go through a 64 KB bounce buffer (aligned to 64 KB, so one TRB covers
 * any transfer); each interrupt endpoint has a small buffer and one TRB kept on its ring.
 */
#include "usb.h"

/* operational registers */
#define OP_USBCMD    0x00
#define OP_USBSTS    0x04
#define OP_PAGESIZE  0x08
#define OP_DNCTRL    0x14
#define OP_CRCR      0x18
#define OP_DCBAAP    0x30
#define OP_CONFIG    0x38
#define OP_PORTSC    0x400
#define CMD_RUN      1u
#define CMD_HCRST    2u
#define STS_HCH      1u
#define STS_CNR      (1u << 11)

#define PS_CCS       (1u << 0)
#define PS_PED       (1u << 1)
#define PS_PR        (1u << 4)
#define PS_PP        (1u << 9)
#define PS_CSC       (1u << 17)
#define PS_PEC       (1u << 18)
#define PS_PRC       (1u << 21)
#define PS_W1C       (0x7Fu << 17)
#define PS_SPEED(v)  (((v) >> 10) & 0xF)

/* TRB types */
enum { TRB_NORMAL = 1, TRB_SETUP = 2, TRB_DATA = 3, TRB_STATUS = 4, TRB_LINK = 6, TRB_ENABLE_SLOT = 9, TRB_DISABLE_SLOT = 10,
       TRB_ADDRESS = 11, TRB_CONFIGURE = 12, TRB_EVALUATE = 13, TRB_RESET_EP = 14, TRB_SET_DEQUEUE = 16,
       TRB_TRANSFER_EVENT = 32, TRB_COMMAND_EVENT = 33, TRB_PORT_EVENT = 34 };
#define TRB_IOC      (1u << 5)
#define TRB_ISP      (1u << 2)
#define TRB_IDT      (1u << 6)
#define TRB_DIR_IN   (1u << 16)
enum { CC_SUCCESS = 1, CC_TRANSACTION = 4, CC_STALL = 6, CC_SHORT = 13 };

#define RING_TRBS    256

typedef struct { volatile ULONG P0, P1, Status, Control; } TRB;

typedef struct _RING {
    TRB *Base;
    ULONG Enq;
    UCHAR Cycle;
} RING;

typedef struct _XSLOT {
    PUCHAR Out;                     /* the device context the controller keeps */
    PUCHAR In;                      /* the input context we fill */
    RING Ep[32];                    /* by DCI; Base NULL: not set up */
    /* the last transfer event per DCI */
    volatile UCHAR Done[32], Code[32];
    volatile ULONG Residual[32];
    ULONGLONG DonePtr[32];
} XSLOT;

typedef struct _XPIPE {
    PUSB_DEVICE Dev;
    ULONG Dci;
    ULONG Length;
    PUCHAR Buf;
    ULONGLONG Trb;                  /* the TRB armed, physical */
    BOOLEAN Armed;
} XPIPE;

typedef struct _XHCI {
    USB_HC Hc;
    volatile PUCHAR Cap, Op, Rt, Db;
    ULONG MaxSlots, CtxSize;
    PULONGLONG Dcbaa;
    RING Cmd;
    TRB *Events;
    ULONG EvDeq;
    UCHAR EvCycle;
    volatile BOOLEAN CmdDone;
    volatile UCHAR CmdCode, CmdSlot;
    PUCHAR Bounce;                  /* 64 KB, 64 KB aligned */
    XSLOT *Slots[256];
} XHCI;

static inline ULONG Rd(volatile PUCHAR b, ULONG r) { return *(volatile ULONG *)(b + r); }
static inline VOID Wr(volatile PUCHAR b, ULONG r, ULONG v) { *(volatile ULONG *)(b + r) = v; }
static inline VOID Wr64(volatile PUCHAR b, ULONG r, ULONGLONG v) { Wr(b, r, (ULONG)v); Wr(b, r + 4, (ULONG)(v >> 32)); }
static inline ULONGLONG Phys(PVOID p) { return MmGetPhysicalAddress(p); }

static PVOID Alloc(ULONG Bytes)
{
    PVOID p = MmAllocateContiguousMemory(Bytes, 0xFFFFFFFFull);
    if (p) memset(p, 0, Bytes);
    return p;
}

/* ------------------------------------------------------------ rings */
static BOOLEAN RingInit(RING *r)
{
    r->Base = Alloc(RING_TRBS * sizeof(TRB));
    if (!r->Base) return FALSE;
    r->Enq = 0;
    r->Cycle = 1;
    TRB *l = &r->Base[RING_TRBS - 1];                        /* the link back to the start, toggling the cycle */
    ULONGLONG b = Phys(r->Base);
    l->P0 = (ULONG)b; l->P1 = (ULONG)(b >> 32); l->Status = 0;
    l->Control = (TRB_LINK << 10) | (1u << 1);
    return TRUE;
}

/* a TRB on the ring; returns its physical address */
static ULONGLONG RingPut(RING *r, ULONG P0, ULONG P1, ULONG Status, ULONG Control)
{
    TRB *t = &r->Base[r->Enq];
    t->P0 = P0; t->P1 = P1; t->Status = Status;
    UsbBarrier();
    t->Control = (Control & ~1u) | r->Cycle;
    ULONGLONG at = Phys(t);
    if (++r->Enq == RING_TRBS - 1) {                         /* hand the link to the controller and wrap */
        TRB *l = &r->Base[RING_TRBS - 1];
        l->Control = (l->Control & ~1u) | r->Cycle;
        r->Cycle ^= 1;
        r->Enq = 0;
    }
    return at;
}

/* ------------------------------------------------------------ events */
static VOID ProcessEvents(XHCI *x)
{
    for (int n = 0; n < RING_TRBS; n++) {
        TRB *e = &x->Events[x->EvDeq];
        ULONG c = e->Control;
        if ((c & 1) != x->EvCycle) break;
        ULONG type = (c >> 10) & 0x3F, code = e->Status >> 24;
        if (type == TRB_COMMAND_EVENT) { x->CmdCode = (UCHAR)code; x->CmdSlot = (UCHAR)(c >> 24); x->CmdDone = TRUE; }
        else if (type == TRB_TRANSFER_EVENT) {
            ULONG slot = c >> 24, dci = (c >> 16) & 0x1F;
            XSLOT *s = slot < 256 ? x->Slots[slot] : NULL;
            if (s) {
                s->Code[dci] = (UCHAR)code;
                s->Residual[dci] = e->Status & 0xFFFFFF;
                s->DonePtr[dci] = e->P0 | (ULONGLONG)e->P1 << 32;
                s->Done[dci] = TRUE;
            }
        }
        if (++x->EvDeq == RING_TRBS) { x->EvDeq = 0; x->EvCycle ^= 1; }
        Wr64(x->Rt, 0x20 + 0x18, Phys(&x->Events[x->EvDeq]) | 8);   /* ERDP, clearing the busy bit */
    }
}

static BOOLEAN Wait(XHCI *x, volatile UCHAR *Flag, ULONG Ms)
{
    ULONGLONG until = KeQueryTickCount() + Ms;
    for (ULONG spin = 0;; spin++) {
        ProcessEvents(x);
        if (*Flag) return TRUE;
        if (KeQueryTickCount() > until) return FALSE;
        if (spin > 400) KeYieldExecution(); else KeStallExecutionProcessor(20);
    }
}

static UCHAR Command(XHCI *x, ULONG P0, ULONG P1, ULONG Status, ULONG Control, PUCHAR Slot)
{
    x->CmdDone = FALSE;
    RingPut(&x->Cmd, P0, P1, Status, Control);
    Wr(x->Db, 0, 0);
    if (!Wait(x, (volatile UCHAR *)&x->CmdDone, 2000)) { DbgPrint("xhci: command %u timed out\n", (Control >> 10) & 0x3F); return 0; }
    if (Slot) *Slot = x->CmdSlot;
    return x->CmdCode;
}

/* ------------------------------------------------------------ ports */
static BOOLEAN XhciPortConnected(PUSB_HC Hc, ULONG Port, PBOOLEAN Changed)
{
    XHCI *x = CONTAINING_RECORD(Hc, XHCI, Hc);
    ULONG r = OP_PORTSC + Port * 0x10, v = Rd(x->Op, r);
    *Changed = (v & PS_CSC) != 0;
    if (v & (PS_CSC | PS_PEC)) Wr(x->Op, r, (v & ~(PS_PED | PS_W1C)) | (v & (PS_CSC | PS_PEC)));
    ProcessEvents(x);                                          /* port status change events pile up otherwise */
    return (v & PS_CCS) != 0;
}

static UCHAR SpeedOf(ULONG Id) { return Id == 2 ? USB_SPEED_LOW : Id == 3 ? USB_SPEED_HIGH : Id >= 4 ? USB_SPEED_SUPER : USB_SPEED_FULL; }

static BOOLEAN XhciPortReset(PUSB_HC Hc, ULONG Port, PUCHAR Speed)
{
    XHCI *x = CONTAINING_RECORD(Hc, XHCI, Hc);
    ULONG r = OP_PORTSC + Port * 0x10, v = Rd(x->Op, r);
    if (!(v & PS_CCS)) return FALSE;
    if (!(v & PS_PED) || PS_SPEED(v) < 4) {                    /* USB 2 ports need a reset; USB 3 ones train by themselves */
        Wr(x->Op, r, (v & ~(PS_PED | PS_W1C)) | PS_PR);
        ULONGLONG until = KeQueryTickCount() + 200;
        while (!(Rd(x->Op, r) & PS_PRC) && KeQueryTickCount() < until) KeSleepMs(2);
        v = Rd(x->Op, r);
        Wr(x->Op, r, (v & ~(PS_PED | PS_W1C)) | PS_PRC);
        KeSleepMs(10);
    }
    v = Rd(x->Op, r);
    ProcessEvents(x);
    if (!(v & PS_PED)) return FALSE;
    *Speed = SpeedOf(PS_SPEED(v));
    return TRUE;
}

/* ------------------------------------------------------------ contexts */
static PULONG Ctx(XHCI *x, PUCHAR Base, ULONG Index) { return (PULONG)(Base + Index * x->CtxSize); }
/* input context: 0 the input control, 1 the slot, 2.. the endpoints (DCI + 1) */
static PULONG InSlot(XHCI *x, XSLOT *s) { return Ctx(x, s->In, 1); }
static PULONG InEp(XHCI *x, XSLOT *s, ULONG Dci) { return Ctx(x, s->In, Dci + 1); }

static ULONG XSpeed(UCHAR S) { return S == USB_SPEED_LOW ? 2 : S == USB_SPEED_HIGH ? 3 : S == USB_SPEED_SUPER ? 4 : 1; }

static VOID FillEp(XHCI *x, XSLOT *s, ULONG Dci, ULONG Type, ULONG MaxPacket, ULONG Interval, ULONG AvgLength)
{
    PULONG e = InEp(x, s, Dci);
    memset(e, 0, x->CtxSize);
    e[0] = Interval << 16;
    e[1] = (3u << 1) | (Type << 3) | (MaxPacket << 16);        /* 3 errors allowed */
    ULONGLONG deq = Phys(s->Ep[Dci].Base) | s->Ep[Dci].Cycle;
    e[2] = (ULONG)deq; e[3] = (ULONG)(deq >> 32);
    e[4] = AvgLength;
}

static NTSTATUS XhciAddress(PUSB_HC Hc, PUSB_DEVICE Dev)
{
    XHCI *x = CONTAINING_RECORD(Hc, XHCI, Hc);
    UCHAR slot = 0;
    if (Command(x, 0, 0, 0, TRB_ENABLE_SLOT << 10, &slot) != CC_SUCCESS || !slot || slot > x->MaxSlots) return STATUS_INSUFFICIENT_RESOURCES;
    XSLOT *s = ExAllocatePoolZero(NonPagedPool, sizeof(XSLOT), 'tlsX');
    if (!s) return STATUS_INSUFFICIENT_RESOURCES;
    s->Out = Alloc(0x1000);
    s->In = Alloc(0x1000);
    if (!s->Out || !s->In || !RingInit(&s->Ep[1])) return STATUS_INSUFFICIENT_RESOURCES;
    x->Slots[slot] = s;
    Dev->Slot = slot;
    Dev->HcData = s;
    x->Dcbaa[slot] = Phys(s->Out);

    PULONG ic = Ctx(x, s->In, 0);
    ic[0] = 0; ic[1] = 3;                                      /* add the slot and EP0 */
    PULONG sc = InSlot(x, s);
    memset(sc, 0, x->CtxSize);
    sc[0] = (Dev->Route & 0xFFFFF) | (XSpeed(Dev->Speed) << 20) | (1u << 27);
    PUSB_DEVICE root = Dev;
    while (root->Parent) root = root->Parent;
    sc[1] = (ULONG)(root->Port + 1) << 16;
    if (Dev->TtAddress && Dev->Parent) {                       /* behind a high-speed hub: its slot and port */
        PUSB_DEVICE hub = Dev->Parent;
        while (hub && hub->Speed != USB_SPEED_HIGH) hub = hub->Parent;
        if (hub) sc[2] = hub->Slot | ((ULONG)Dev->TtPort << 8);
    }
    FillEp(x, s, 1, 4, Dev->MaxPacket0, 0, 8);
    UCHAR cc = Command(x, (ULONG)Phys(s->In), (ULONG)(Phys(s->In) >> 32), 0, (TRB_ADDRESS << 10) | ((ULONG)slot << 24), NULL);
    if (cc != CC_SUCCESS) { DbgPrint("xhci: Address Device failed (%u)\n", cc); return STATUS_IO_DEVICE_ERROR; }
    Dev->Address = (UCHAR)Ctx(x, s->Out, 0)[3];
    KeSleepMs(2);
    /* full speed: the device says its real endpoint 0 packet size in the first 8 bytes */
    if (Dev->Speed == USB_SPEED_FULL) {
        UCHAR setup[8] = { 0x80, 6, 0, 1, 0, 0, 8, 0 };
        ULONG got = 0;
        if (NT_SUCCESS(Hc->Control(Hc, Dev, setup, UsbScratch, 8, &got)) && got == 8 && UsbScratch[7] && UsbScratch[7] != Dev->MaxPacket0) {
            Dev->MaxPacket0 = UsbScratch[7];
            ic[0] = 0; ic[1] = 2;                              /* EP0 only */
            PULONG e = InEp(x, s, 1);
            e[1] = (e[1] & 0xFFFF) | ((ULONG)Dev->MaxPacket0 << 16);
            Command(x, (ULONG)Phys(s->In), (ULONG)(Phys(s->In) >> 32), 0, (TRB_EVALUATE << 10) | ((ULONG)slot << 24), NULL);
        }
    }
    return STATUS_SUCCESS;
}

static VOID XhciRelease(PUSB_HC Hc, PUSB_DEVICE Dev)
{
    XHCI *x = CONTAINING_RECORD(Hc, XHCI, Hc);
    if (!Dev->Slot) return;
    Command(x, 0, 0, 0, (TRB_DISABLE_SLOT << 10) | (Dev->Slot << 24), NULL);
    XSLOT *s = x->Slots[Dev->Slot];
    x->Slots[Dev->Slot] = NULL;
    x->Dcbaa[Dev->Slot] = 0;
    if (s) {
        for (int i = 0; i < 32; i++) if (s->Ep[i].Base) MmFreeContiguousMemory(s->Ep[i].Base, RING_TRBS * sizeof(TRB));
        if (s->Out) MmFreeContiguousMemory(s->Out, 0x1000);
        if (s->In) MmFreeContiguousMemory(s->In, 0x1000);
        ExFreePool(s);
    }
    Dev->Slot = 0;
}

static VOID SlotFromOutput(XHCI *x, XSLOT *s)
{
    memcpy(InSlot(x, s), Ctx(x, s->Out, 0), x->CtxSize);
    InSlot(x, s)[3] = 0;
}

/* the configuration was set: rings and contexts for its endpoints (alternate setting 0) */
static NTSTATUS XhciConfigure(PUSB_HC Hc, PUSB_DEVICE Dev)
{
    XHCI *x = CONTAINING_RECORD(Hc, XHCI, Hc);
    XSLOT *s = Dev->HcData;
    if (!s) return STATUS_INVALID_PARAMETER;
    PULONG ic = Ctx(x, s->In, 0);
    ic[0] = 0; ic[1] = 1;
    SlotFromOutput(x, s);
    ULONG maxDci = 1;
    BOOLEAN alt0 = FALSE;
    for (ULONG o = 0; o + 2 <= Dev->ConfigLength && Dev->Config[o] >= 2; o += Dev->Config[o]) {
        PUCHAR d = Dev->Config + o;
        if (d[1] == 4 && d[0] >= 9) alt0 = d[3] == 0;
        if (d[1] != 5 || d[0] < 7 || !alt0) continue;
        UCHAR ep = d[2], type = d[3] & 3;
        if (type == 1) continue;                               /* isochronous: not used */
        ULONG dci = (ep & 0xF) * 2 + ((ep & 0x80) ? 1 : 0);
        if (dci < 2 || dci > 31) continue;
        if (!s->Ep[dci].Base && !RingInit(&s->Ep[dci])) return STATUS_INSUFFICIENT_RESOURCES;
        ULONG mps = d[4] | ((d[5] & 7) << 8);
        ULONG xtype = (ep & 0x80) ? (type == 2 ? 6 : 7) : (type == 2 ? 2 : 3);
        ULONG interval = 0;
        if (type == 3) {
            UCHAR bi = d[6] ? d[6] : 1;
            if (Dev->Speed == USB_SPEED_HIGH || Dev->Speed == USB_SPEED_SUPER) interval = MIN(bi - 1u, 15u);
            else { ULONG frames = bi * 8, e = 0; while ((1u << (e + 1)) <= frames && e < 10) e++; interval = MAX(3u, e); }
        }
        FillEp(x, s, dci, xtype, mps, interval, type == 3 ? MIN(mps, 64u) : 3072);
        if (type == 3) InEp(x, s, dci)[4] |= MIN(mps, 64u) << 16;     /* max ESIT payload */
        ic[1] |= 1u << dci;
        if (dci > maxDci) maxDci = dci;
    }
    PULONG sc = InSlot(x, s);
    sc[0] = (sc[0] & ~(0x1Fu << 27)) | (MAX(maxDci, (sc[0] >> 27) & 0x1F) << 27);
    UCHAR cc = Command(x, (ULONG)Phys(s->In), (ULONG)(Phys(s->In) >> 32), 0, (TRB_CONFIGURE << 10) | (Dev->Slot << 24), NULL);
    if (cc != CC_SUCCESS) { DbgPrint("xhci: Configure Endpoint failed (%u)\n", cc); return STATUS_IO_DEVICE_ERROR; }
    return STATUS_SUCCESS;
}

/* a hub: the slot context says so, with its ports and its transaction translator */
static NTSTATUS XhciSetHub(PUSB_HC Hc, PUSB_DEVICE Dev, UCHAR Ports, UCHAR ThinkTime, BOOLEAN MultiTt)
{
    XHCI *x = CONTAINING_RECORD(Hc, XHCI, Hc);
    XSLOT *s = Dev->HcData;
    if (!s) return STATUS_INVALID_PARAMETER;
    PULONG ic = Ctx(x, s->In, 0);
    ic[0] = 0; ic[1] = 1;
    SlotFromOutput(x, s);
    PULONG sc = InSlot(x, s);
    sc[0] |= (1u << 26) | (MultiTt ? (1u << 25) : 0);
    sc[1] = (sc[1] & 0x00FFFFFF) | ((ULONG)Ports << 24);
    if (Dev->Speed == USB_SPEED_HIGH) sc[2] = (sc[2] & ~(3u << 16)) | ((ULONG)ThinkTime << 16);
    UCHAR cc = Command(x, (ULONG)Phys(s->In), (ULONG)(Phys(s->In) >> 32), 0, (TRB_EVALUATE << 10) | (Dev->Slot << 24), NULL);
    if (cc != CC_SUCCESS) cc = Command(x, (ULONG)Phys(s->In), (ULONG)(Phys(s->In) >> 32), 0, (TRB_CONFIGURE << 10) | (Dev->Slot << 24), NULL);
    return cc == CC_SUCCESS ? STATUS_SUCCESS : STATUS_IO_DEVICE_ERROR;
}

/* ------------------------------------------------------------ transfers */
/* a halted endpoint: reset it and point it past what was queued */
static VOID ResetEndpoint(XHCI *x, PUSB_DEVICE Dev, ULONG Dci)
{
    XSLOT *s = Dev->HcData;
    Command(x, 0, 0, 0, (TRB_RESET_EP << 10) | (Dci << 16) | (Dev->Slot << 24), NULL);
    RING *r = &s->Ep[Dci];
    ULONGLONG deq = Phys(&r->Base[r->Enq]) | r->Cycle;
    Command(x, (ULONG)deq, (ULONG)(deq >> 32), 0, (TRB_SET_DEQUEUE << 10) | (Dci << 16) | (Dev->Slot << 24), NULL);
}

static NTSTATUS Finish(XHCI *x, PUSB_DEVICE Dev, ULONG Dci, ULONGLONG LastTrb, ULONG TimeoutMs)
{
    XSLOT *s = Dev->HcData;
    ULONGLONG until = KeQueryTickCount() + TimeoutMs;
    for (ULONG spin = 0;; spin++) {
        ProcessEvents(x);
        if (s->Done[Dci]) {
            s->Done[Dci] = FALSE;
            UCHAR cc = s->Code[Dci];
            if (cc == CC_SUCCESS && s->DonePtr[Dci] != LastTrb) continue;   /* an earlier TRB's event */
            if (cc == CC_SUCCESS || cc == CC_SHORT) return STATUS_SUCCESS;
            ResetEndpoint(x, Dev, Dci);
            return cc == CC_STALL ? STATUS_USB_STALL : STATUS_IO_DEVICE_ERROR;
        }
        if (KeQueryTickCount() > until) { ResetEndpoint(x, Dev, Dci); return STATUS_IO_TIMEOUT; }
        if (spin > 400) KeYieldExecution(); else KeStallExecutionProcessor(20);
    }
}

static NTSTATUS XhciControl(PUSB_HC Hc, PUSB_DEVICE Dev, const UCHAR *Setup, PVOID Data, ULONG Length, PULONG Got)
{
    XHCI *x = CONTAINING_RECORD(Hc, XHCI, Hc);
    XSLOT *s = Dev->HcData;
    if (Got) *Got = 0;
    if (!s || Length > 0x10000) return STATUS_INVALID_PARAMETER;
    BOOLEAN in = (Setup[0] & 0x80) != 0;
    if (!in && Length) memcpy(x->Bounce, Data, Length);
    RING *r = &s->Ep[1];
    ULONG trt = !Length ? 0 : in ? 3 : 2;
    RingPut(r, Setup[0] | Setup[1] << 8 | Setup[2] << 16 | (ULONG)Setup[3] << 24, Setup[4] | Setup[5] << 8 | Setup[6] << 16 | (ULONG)Setup[7] << 24,
            8, (TRB_SETUP << 10) | TRB_IDT | (trt << 16));
    s->Residual[1] = 0;
    BOOLEAN shortData = FALSE;
    ULONGLONG dataTrb = 0;
    if (Length) {
        ULONGLONG b = Phys(x->Bounce);
        dataTrb = RingPut(r, (ULONG)b, (ULONG)(b >> 32), Length, (TRB_DATA << 10) | TRB_ISP | (in ? TRB_DIR_IN : 0));
    }
    ULONGLONG st = RingPut(r, 0, 0, 0, (TRB_STATUS << 10) | TRB_IOC | (in && Length ? 0 : TRB_DIR_IN));
    s->Done[1] = FALSE;
    Wr(x->Db, Dev->Slot * 4, 1);
    /* a short data stage reports first, then the status stage */
    ULONG residual = 0;
    ULONGLONG until = KeQueryTickCount() + 2000;
    NTSTATUS result = STATUS_IO_TIMEOUT;
    for (ULONG spin = 0;; spin++) {
        ProcessEvents(x);
        if (s->Done[1]) {
            s->Done[1] = FALSE;
            UCHAR cc = s->Code[1];
            if (s->DonePtr[1] == dataTrb && cc == CC_SHORT) { residual = s->Residual[1]; shortData = TRUE; continue; }
            if (cc == CC_SUCCESS || cc == CC_SHORT) { if (s->DonePtr[1] != st) continue; result = STATUS_SUCCESS; }
            else { result = cc == CC_STALL ? STATUS_USB_STALL : STATUS_IO_DEVICE_ERROR; ResetEndpoint(x, Dev, 1); }
            break;
        }
        if (KeQueryTickCount() > until) { ResetEndpoint(x, Dev, 1); break; }
        if (spin > 400) KeYieldExecution(); else KeStallExecutionProcessor(20);
    }
    ULONG moved = Length - (shortData ? MIN(residual, Length) : 0);
    if (NT_SUCCESS(result) && in && moved) memcpy(Data, x->Bounce, moved);
    if (Got) *Got = NT_SUCCESS(result) ? moved : 0;
    return result;
}

static NTSTATUS XhciBulk(PUSB_HC Hc, PUSB_DEVICE Dev, UCHAR Endpoint, USHORT MaxPacket, PUCHAR Toggle,
                         PVOID Data, ULONG Length, PULONG Got, ULONG TimeoutMs)
{
    XHCI *x = CONTAINING_RECORD(Hc, XHCI, Hc);
    UNREFERENCED_PARAMETER(MaxPacket); UNREFERENCED_PARAMETER(Toggle);   /* the controller keeps the toggles */
    XSLOT *s = Dev->HcData;
    if (Got) *Got = 0;
    ULONG dci = (Endpoint & 0xF) * 2 + ((Endpoint & 0x80) ? 1 : 0);
    if (!s || !s->Ep[dci].Base || Length > USB_MAX_TRANSFER) return STATUS_INVALID_PARAMETER;
    BOOLEAN in = (Endpoint & 0x80) != 0;
    if (!in && Length) memcpy(x->Bounce, Data, Length);
    ULONGLONG b = Phys(x->Bounce);
    s->Done[dci] = FALSE;
    ULONGLONG trb = RingPut(&s->Ep[dci], (ULONG)b, (ULONG)(b >> 32), Length, (TRB_NORMAL << 10) | TRB_IOC | TRB_ISP);
    Wr(x->Db, Dev->Slot * 4, dci);
    NTSTATUS st = Finish(x, Dev, dci, trb, TimeoutMs);
    ULONG moved = NT_SUCCESS(st) ? Length - MIN(s->Residual[dci], Length) : 0;
    if (NT_SUCCESS(st) && in && moved) memcpy(Data, x->Bounce, moved);
    if (Got) *Got = moved;
    return st;
}

/* ------------------------------------------------------------ interrupt endpoints */
static VOID QueueIntr(XHCI *x, XPIPE *p)
{
    XSLOT *s = p->Dev->HcData;
    ULONGLONG b = Phys(p->Buf);
    s->Done[p->Dci] = FALSE;
    p->Trb = RingPut(&s->Ep[p->Dci], (ULONG)b, (ULONG)(b >> 32), p->Length, (TRB_NORMAL << 10) | TRB_IOC | TRB_ISP);
    p->Armed = TRUE;
    Wr(x->Db, p->Dev->Slot * 4, p->Dci);
}

static PVOID XhciIntrOpen(PUSB_HC Hc, PUSB_DEVICE Dev, UCHAR Endpoint, USHORT MaxPacket, UCHAR Interval, ULONG Length)
{
    XHCI *x = CONTAINING_RECORD(Hc, XHCI, Hc);
    UNREFERENCED_PARAMETER(MaxPacket); UNREFERENCED_PARAMETER(Interval);
    XSLOT *s = Dev->HcData;
    ULONG dci = (Endpoint & 0xF) * 2 + 1;
    if (!s || !s->Ep[dci].Base) return NULL;
    XPIPE *p = ExAllocatePoolZero(NonPagedPool, sizeof(XPIPE), 'epiX');
    if (!p) return NULL;
    p->Dev = Dev;
    p->Dci = dci;
    p->Length = MIN(Length, 64u);
    p->Buf = Alloc(0x1000);
    if (!p->Buf) { ExFreePool(p); return NULL; }
    QueueIntr(x, p);
    return p;
}

static NTSTATUS XhciIntrPoll(PUSB_HC Hc, PVOID Pipe, PVOID Data, PULONG Got)
{
    XHCI *x = CONTAINING_RECORD(Hc, XHCI, Hc);
    XPIPE *p = Pipe;
    XSLOT *s = p->Dev->HcData;
    if (!s) return STATUS_DEVICE_NOT_CONNECTED;
    ProcessEvents(x);
    if (!s->Done[p->Dci]) return STATUS_PENDING;
    s->Done[p->Dci] = FALSE;
    UCHAR cc = s->Code[p->Dci];
    NTSTATUS st = STATUS_SUCCESS;
    ULONG moved = p->Length - MIN(s->Residual[p->Dci], p->Length);
    if (cc != CC_SUCCESS && cc != CC_SHORT) {
        ResetEndpoint(x, p->Dev, p->Dci);
        st = cc == CC_STALL ? STATUS_USB_STALL : STATUS_IO_DEVICE_ERROR;
        moved = 0;
    }
    if (moved && Data) memcpy(Data, p->Buf, moved);
    if (Got) *Got = moved;
    QueueIntr(x, p);
    return st;
}

static VOID XhciIntrClose(PUSB_HC Hc, PVOID Pipe)
{
    UNREFERENCED_PARAMETER(Hc);
    XPIPE *p = Pipe;
    /* the endpoint goes with the slot (Disable Slot); the buffer may still be the TRB's until then */
    MmFreeContiguousMemory(p->Buf, 0x1000);
    ExFreePool(p);
}

/* ------------------------------------------------------------ start */
static VOID Handoff(XHCI *x)
{
    ULONG off = (Rd(x->Cap, 0x10) >> 16) * 4;
    for (int guard = 0; off && guard < 32; guard++) {
        volatile PUCHAR c = x->Cap + off;
        ULONG v = Rd(c, 0);
        if ((v & 0xFF) == 1) {                                  /* USB legacy support */
            Wr(c, 0, v | (1u << 24));
            ULONGLONG until = KeQueryTickCount() + 1000;
            while ((Rd(c, 0) & (1u << 16)) && KeQueryTickCount() < until) KeSleepMs(10);
            Wr(c, 4, Rd(c, 4) & 0x000E1FEE);                    /* SMIs off */
        }
        ULONG next = (v >> 8) & 0xFF;
        if (!next) break;
        off += next * 4;
    }
}

PUSB_HC XhciStart(PPCI_DEVICE_INFO Pci)
{
    ULONGLONG bar = Pci->Bar[0] & ~0xFull;
    if (((Pci->Bar[0] >> 1) & 3) == 2) bar |= (ULONGLONG)Pci->Bar[1] << 32;
    if (!bar || (Pci->Bar[0] & 1)) return NULL;
    HalPciEnableBusMaster(Pci);
    XHCI *x = ExAllocatePoolZero(NonPagedPool, sizeof(XHCI), 'ichX');
    if (!x) return NULL;
    x->Cap = MmMapIoSpace(bar, 0x10000, MmNonCached);
    if (!x->Cap) { ExFreePool(x); return NULL; }
    x->Op = x->Cap + (Rd(x->Cap, 0) & 0xFF);
    x->Rt = x->Cap + (Rd(x->Cap, 0x18) & ~0x1Fu);
    x->Db = x->Cap + (Rd(x->Cap, 0x14) & ~3u);
    ULONG hcs1 = Rd(x->Cap, 4), hcs2 = Rd(x->Cap, 8), hcc1 = Rd(x->Cap, 0x10);
    x->MaxSlots = MIN(hcs1 & 0xFF, 64u);
    x->CtxSize = (hcc1 & 4) ? 64 : 32;
    ULONG ports = hcs1 >> 24;
    Handoff(x);

    /* stop, reset */
    Wr(x->Op, OP_USBCMD, Rd(x->Op, OP_USBCMD) & ~CMD_RUN);
    ULONGLONG until = KeQueryTickCount() + 100;
    while (!(Rd(x->Op, OP_USBSTS) & STS_HCH) && KeQueryTickCount() < until) KeSleepMs(1);
    Wr(x->Op, OP_USBCMD, CMD_HCRST);
    until = KeQueryTickCount() + 1000;
    while ((Rd(x->Op, OP_USBCMD) & CMD_HCRST) && KeQueryTickCount() < until) KeSleepMs(1);
    while ((Rd(x->Op, OP_USBSTS) & STS_CNR) && KeQueryTickCount() < until) KeSleepMs(1);
    if (Rd(x->Op, OP_USBSTS) & STS_CNR) { DbgPrint("xhci: the controller didn't come out of reset\n"); return NULL; }

    /* the device context array (with the scratchpad pages the controller wants), the command ring, the event ring */
    x->Dcbaa = Alloc(0x1000);
    if (!x->Dcbaa || !RingInit(&x->Cmd)) return NULL;
    ULONG scratch = ((hcs2 >> 27) & 0x1F) | (((hcs2 >> 21) & 0x1F) << 5);
    if (scratch) {
        PULONGLONG arr = Alloc(0x1000);
        if (!arr) return NULL;
        for (ULONG i = 0; i < scratch && i < 512; i++) { PVOID pg = Alloc(0x1000); if (!pg) return NULL; arr[i] = Phys(pg); }
        x->Dcbaa[0] = Phys(arr);
    }
    x->Events = Alloc(RING_TRBS * sizeof(TRB));
    PULONGLONG erst = Alloc(0x1000);
    PUCHAR bounce = Alloc(0x20000);
    if (!x->Events || !erst || !bounce) return NULL;
    x->Bounce = (PUCHAR)(((ULONG_PTR)bounce + 0xFFFF) & ~(ULONG_PTR)0xFFFF);   /* no TRB crosses a 64 KB boundary */
    erst[0] = Phys(x->Events);
    erst[1] = RING_TRBS;
    x->EvCycle = 1;
    Wr(x->Op, OP_CONFIG, x->MaxSlots);
    Wr64(x->Op, OP_DCBAAP, Phys(x->Dcbaa));
    Wr64(x->Op, OP_CRCR, Phys(x->Cmd.Base) | 1);
    Wr(x->Rt, 0x20 + 0x08, 1);                                  /* ERSTSZ */
    Wr64(x->Rt, 0x20 + 0x18, Phys(x->Events));                  /* ERDP */
    Wr64(x->Rt, 0x20 + 0x10, Phys(erst));                       /* ERSTBA */
    Wr(x->Rt, 0x20, 0);                                         /* IMAN: no interrupts, polled */
    Wr(x->Op, OP_DNCTRL, 0);
    Wr(x->Op, OP_USBCMD, CMD_RUN);
    until = KeQueryTickCount() + 100;
    while ((Rd(x->Op, OP_USBSTS) & STS_HCH) && KeQueryTickCount() < until) KeSleepMs(1);

    /* power the ports */
    for (ULONG p = 0; p < ports; p++) {
        ULONG r = OP_PORTSC + p * 0x10, v = Rd(x->Op, r);
        if (!(v & PS_PP)) Wr(x->Op, r, (v & ~(PS_PED | PS_W1C)) | PS_PP);
    }
    KeSleepMs(50);

    x->Hc.Name = "xHCI";
    x->Hc.Ports = ports;
    x->Hc.Context = x;
    x->Hc.PortConnected = XhciPortConnected;
    x->Hc.PortReset = XhciPortReset;
    x->Hc.Address = XhciAddress;
    x->Hc.Release = XhciRelease;
    x->Hc.Configure = XhciConfigure;
    x->Hc.SetHub = XhciSetHub;
    x->Hc.Control = XhciControl;
    x->Hc.Bulk = XhciBulk;
    x->Hc.IntrOpen = XhciIntrOpen;
    x->Hc.IntrPoll = XhciIntrPoll;
    x->Hc.IntrClose = XhciIntrClose;
    DbgPrint("xhci: USB 3 controller %04x:%04x at %llx, %u ports, %u slots, %u-byte contexts%s\n", Pci->VendorId, Pci->DeviceId, bar,
             ports, x->MaxSlots, x->CtxSize, scratch ? ", scratchpad" : "");
    return &x->Hc;
}
