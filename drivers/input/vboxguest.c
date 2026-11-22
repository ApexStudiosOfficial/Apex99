/*
 * vboxguest.c - VirtualBox guest device (PCI 80EE:CAFE), mouse integration.
 *
 * Tells the VMM device we can take absolute pointer coordinates. While the
 * host has mouse integration on, the pointer moves 1:1 with the host cursor
 * and is never "captured"; button clicks still arrive through PS/2.
 *
 * Also the HGCM transport (host-guest calls) that Apex Guest Additions' shared
 * clipboard, shared folders and drag and drop use: requests go to the VMM
 * device by physical address; buffers are described as page lists.
 */
#include "inpclass.h"

#define VMMDEV_VERSION                  0x00010003
#define VMMDEV_REQUEST_HEADER_VERSION   0x00010001
#define VMMDevReq_GetMouseStatus        1
#define VMMDevReq_SetMouseStatus        2
#define VMMDevReq_ReportGuestInfo       50
#define VMMDevReq_GetDisplayChangeRequest2 54
#define VMMDevReq_SetGuestCapabilities  56
#define VMMDEV_GUEST_SUPPORTS_GRAPHICS  (1 << 2)
#define VMMDEV_EVENT_DISPLAY_CHANGE_REQUEST (1 << 2)

#define VMMDEV_MOUSE_GUEST_CAN_ABSOLUTE     0x01
#define VMMDEV_MOUSE_HOST_WANTS_ABSOLUTE    0x02
#define VMMDEV_MOUSE_NEW_PROTOCOL           0x10

#pragma pack(push, 4)
typedef struct {
    ULONG Size;
    ULONG Version;
    ULONG RequestType;
    LONG  Rc;
    ULONG Reserved1;
    ULONG Reserved2;
} VMMDEV_HEADER;

typedef struct {
    VMMDEV_HEADER Header;
    ULONG InterfaceVersion;
    ULONG OsType;
} VMMDEV_GUEST_INFO;

typedef struct {
    VMMDEV_HEADER Header;
    ULONG Features;
    LONG X;
    LONG Y;
} VMMDEV_MOUSE_STATUS;
typedef struct {
    VMMDEV_HEADER Header;
    ULONG XRes, YRes, Bpp;
    ULONG EventAck;
    ULONG Display;
} VMMDEV_DISPLAY_CHANGE;

typedef struct {
    VMMDEV_HEADER Header;
    ULONG OrMask, NotMask;
} VMMDEV_GUEST_CAPS;
#pragma pack(pop)

static USHORT VBoxPort;
static BOOLEAN VBoxHgcmOk;
static VMMDEV_MOUSE_STATUS *VBoxMouseReq;
static CONNECT_DATA VBoxMouseClass;
static BOOLEAN VBoxAbsoluteActive;
static VMMDEV_MOUSE_STATUS *VBoxSetReq;
static VMMDEV_DISPLAY_CHANGE *VBoxDisplayReq;
static VOID VBoxInitHeader(VMMDEV_HEADER *h, ULONG Size, ULONG Type);
static VOID VBoxSubmit(PVOID Request);
static volatile ULONG HintW, HintH, HintGen;

/* "Auto-resize guest display": the size VirtualBox's window would like (the shell polls this) */
VOID VBoxGetDisplayHint(PULONG Width, PULONG Height, PULONG Generation)
{
    *Width = HintW;
    *Height = HintH;
    *Generation = HintGen;
}

static VOID VBoxPollDisplay(VOID)
{
    if (!VBoxDisplayReq) return;
    VBoxInitHeader(&VBoxDisplayReq->Header, sizeof(*VBoxDisplayReq), VMMDevReq_GetDisplayChangeRequest2);
    VBoxDisplayReq->XRes = VBoxDisplayReq->YRes = VBoxDisplayReq->Bpp = 0;
    VBoxDisplayReq->EventAck = VMMDEV_EVENT_DISPLAY_CHANGE_REQUEST;
    VBoxDisplayReq->Display = 0;
    VBoxSubmit(VBoxDisplayReq);
    if (VBoxDisplayReq->Header.Rc < 0) return;
    ULONG w = VBoxDisplayReq->XRes, h = VBoxDisplayReq->YRes;
    if (w && h && (w != HintW || h != HintH)) {
        HintW = w;
        HintH = h;
        HintGen++;
        DbgPrint("VBoxGuest: the host would like %ux%u\n", w, h);
    }
}

static VOID VBoxInitHeader(VMMDEV_HEADER *h, ULONG Size, ULONG Type)
{
    h->Size = Size;
    h->Version = VMMDEV_REQUEST_HEADER_VERSION;
    h->RequestType = Type;
    h->Rc = -1;
    h->Reserved1 = h->Reserved2 = 0;
}

static VOID VBoxSubmit(PVOID Request)
{
    WRITE_PORT_ULONG(VBoxPort, (ULONG)MmGetPhysicalAddress(Request));
}

static VOID VBoxPublishAttributes(BOOLEAN Absolute)
{
    APX_MOUSE_ATTRIBUTES a;
    if (!NT_SUCCESS(IoSyncDeviceControl(VBoxMouseClass.ClassDeviceObject, IOCTL_MOUSE_QUERY_ATTRIBUTES,
                                        NULL, 0, &a, sizeof(a), NULL)))
        return;
    a.AbsoluteActive = Absolute;
    IoSyncDeviceControl(VBoxMouseClass.ClassDeviceObject, IOCTL_INTERNAL_MOUSE_SET_ATTRIBUTES,
                        &a, sizeof(a), NULL, 0, NULL);
}

/* a game captured the mouse: ask the host to stop mouse integration (it then
   captures the host pointer and sends movements through PS/2), or to start it again */
VOID VBoxSetMouseRelative(BOOLEAN Relative)
{
    if (!VBoxPort || !VBoxSetReq) return;
    VBoxInitHeader(&VBoxSetReq->Header, sizeof(*VBoxSetReq), VMMDevReq_SetMouseStatus);
    VBoxSetReq->Features = (Relative ? 0 : VMMDEV_MOUSE_GUEST_CAN_ABSOLUTE) | VMMDEV_MOUSE_NEW_PROTOCOL;
    VBoxSetReq->X = VBoxSetReq->Y = 0;
    VBoxSubmit(VBoxSetReq);
    DbgPrint("VBoxGuest: %s mouse requested, rc=%d\n", Relative ? "relative" : "absolute", VBoxSetReq->Header.Rc);
}

static VOID VBoxMousePollThread(PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
    LONG lastX = -1, lastY = -1;
    ULONG lastDisplayPoll = 0;
    for (;;) {
        if ((ULONG)KeQueryTickCount() - lastDisplayPoll >= 300) {
            lastDisplayPoll = (ULONG)KeQueryTickCount();
            VBoxPollDisplay();
        }
        VBoxInitHeader(&VBoxMouseReq->Header, sizeof(*VBoxMouseReq), VMMDevReq_GetMouseStatus);
        VBoxMouseReq->Features = 0;
        VBoxMouseReq->X = VBoxMouseReq->Y = 0;
        VBoxSubmit(VBoxMouseReq);
        if (VBoxMouseReq->Header.Rc >= 0) {
            BOOLEAN abs = (VBoxMouseReq->Features & VMMDEV_MOUSE_HOST_WANTS_ABSOLUTE) != 0;
            if (abs != VBoxAbsoluteActive) {
                VBoxAbsoluteActive = abs;
                VBoxPublishAttributes(abs);
                DbgPrint("VBoxGuest: mouse integration %s\n", abs ? "on" : "off");
                lastX = lastY = -1;
            }
            if (abs && (VBoxMouseReq->X != lastX || VBoxMouseReq->Y != lastY)) {
                lastX = VBoxMouseReq->X;
                lastY = VBoxMouseReq->Y;
                MOUSE_INPUT_DATA m;
                memset(&m, 0, sizeof(m));
                m.Flags = MOUSE_MOVE_ABSOLUTE;
                m.LastX = lastX;                 /* 0..0xFFFF across the screen */
                m.LastY = lastY;
                ULONG used;
                VBoxMouseClass.ClassService(VBoxMouseClass.ClassDeviceObject, &m, &m + 1, &used);
            }
        }
        KeSleepMs(VBoxAbsoluteActive ? 8 : 100);
    }
}

NTSTATUS VBoxGuestDriverEntry(PDRIVER_OBJECT Drv, PUNICODE_STRING Reg)
{
    UNREFERENCED_PARAMETER(Reg);
    PCI_DEVICE_INFO pci;
    if (!HalPciFindDevice(0x80EE, 0xCAFE, &pci))
        return STATUS_NO_SUCH_DEVICE;            /* not running in VirtualBox */
    if (!(pci.Bar[0] & 1))
        return STATUS_NO_SUCH_DEVICE;
    VBoxPort = (USHORT)(pci.Bar[0] & ~3u);
    HalPciEnableBusMaster(&pci);

    VMMDEV_GUEST_INFO *gi = ExAllocatePoolZero(NonPagedPool, sizeof(*gi), 'xoBV');
    VBoxMouseReq = ExAllocatePoolZero(NonPagedPool, sizeof(*VBoxMouseReq), 'xoBV');
    VBoxSetReq = ExAllocatePoolZero(NonPagedPool, sizeof(*VBoxSetReq), 'xoBV');
    VBoxDisplayReq = ExAllocatePoolZero(NonPagedPool, sizeof(*VBoxDisplayReq), 'xoBV');
    if (!gi || !VBoxMouseReq) return STATUS_INSUFFICIENT_RESOURCES;

    VBoxInitHeader(&gi->Header, sizeof(*gi), VMMDevReq_ReportGuestInfo);
    gi->InterfaceVersion = VMMDEV_VERSION;
    gi->OsType = 0;                              /* unknown OS */
    VBoxSubmit(gi);
    DbgPrint("VBoxGuest: VMM device at port %x, guest info rc=%d\n", VBoxPort, gi->Header.Rc);
    /* we can follow the window's size: VirtualBox turns on "Auto-resize guest display" */
    VMMDEV_GUEST_CAPS *caps = ExAllocatePoolZero(NonPagedPool, sizeof(*caps), 'xoBV');
    if (caps) {
        VBoxInitHeader(&caps->Header, sizeof(*caps), VMMDevReq_SetGuestCapabilities);
        caps->OrMask = VMMDEV_GUEST_SUPPORTS_GRAPHICS;
        caps->NotMask = 0;
        VBoxSubmit(caps);
        DbgPrint("VBoxGuest: graphics capability reported, rc=%d\n", caps->Header.Rc);
    }

    NTSTATUS st = InpConnectToClass(POINTER_CLASS_NAME, &VBoxMouseClass);
    if (!NT_SUCCESS(st)) return st;

    VBoxInitHeader(&VBoxMouseReq->Header, sizeof(*VBoxMouseReq), VMMDevReq_SetMouseStatus);
    VBoxMouseReq->Features = VMMDEV_MOUSE_GUEST_CAN_ABSOLUTE | VMMDEV_MOUSE_NEW_PROTOCOL;
    VBoxSubmit(VBoxMouseReq);
    DbgPrint("VBoxGuest: absolute mouse requested, rc=%d\n", VBoxMouseReq->Header.Rc);

    PDEVICE_OBJECT dev;
    if (NT_SUCCESS(IoCreateDevice(Drv, 0, L"\\Device\\VBoxGuest", FILE_DEVICE_UNKNOWN, 0, FALSE, &dev)))
        strcpy(dev->Description, "VirtualBox guest services");

    VBoxHgcmOk = TRUE;
    return PsCreateSystemThread(NULL, VBoxMousePollThread, NULL, 14, "VBoxMouse");
}

/* ------------------------------------------------------------ HGCM */
#define VMMDevReq_HGCMConnect       60
#define VMMDevReq_HGCMDisconnect    61
#define VMMDevReq_HGCMCall32        62
#define VMMDevReq_HGCMCancel2       65
#define VINF_HGCM_ASYNC_EXECUTE     2903
#define HGCM_REQ_DONE               1
#define HGCM_PT_PAGELIST            10

#pragma pack(push, 4)
typedef struct {
    VMMDEV_HEADER Header;
    ULONG Flags;
    LONG Result;
} HGCM_HEADER;
typedef struct {
    HGCM_HEADER Header;
    ULONG LocType;              /* 2: an existing host service */
    CHAR Name[128];
    ULONG ClientId;
} HGCM_CONNECT;
typedef struct {
    HGCM_HEADER Header;
    ULONG ClientId;
} HGCM_DISCONNECT;
typedef struct {
    HGCM_HEADER Header;
    ULONG ClientId, Function, Count;
} HGCM_CALL;
typedef struct {
    ULONG Type;
    union { ULONG V32; ULONGLONG V64; struct { ULONG Size, Offset; } PageList; } u;
} HGCM_PARM;
typedef struct {
    ULONG Flags;                /* 1 to the host, 2 from it, 3 both */
    USHORT FirstOffset, Pages;
    ULONGLONG Page[1];
} HGCM_PAGELIST;
typedef struct {
    VMMDEV_HEADER Header;
    ULONG Flags;
    LONG Result;
    ULONG PhysReqToCancel;
} HGCM_CANCEL2;
#pragma pack(pop)

/* wait for an asynchronous request: the host sets the done flag in our copy */
static LONG VBoxHgcmWait(HGCM_HEADER *h, ULONG TimeoutMs)
{
    if (h->Header.Rc != VINF_HGCM_ASYNC_EXECUTE) return h->Header.Rc;
    ULONG start = (ULONG)KeQueryTickCount();
    ULONG nap = 1;
    while (!(*(volatile ULONG *)&h->Flags & HGCM_REQ_DONE)) {
        if (TimeoutMs != 0xFFFFFFFF && (ULONG)KeQueryTickCount() - start > TimeoutMs) {
            HGCM_CANCEL2 *c = ExAllocatePoolZero(NonPagedPool, sizeof(*c), 'xoBV');
            if (c) {
                VBoxInitHeader(&c->Header, sizeof(*c), VMMDevReq_HGCMCancel2);
                c->PhysReqToCancel = (ULONG)MmGetPhysicalAddress(h);
                VBoxSubmit(c);
                ExFreePool(c);
            }
            for (ULONG i = 0; i < 500 && !(*(volatile ULONG *)&h->Flags & HGCM_REQ_DONE); i++) KeSleepMs(2);
            return -40;          /* VERR_TIMEOUT */
        }
        KeSleepMs(nap);
        if (nap < 16) nap++;
    }
    return 0;
}

BOOLEAN VBoxHgcmAvailable(VOID) { return VBoxPort && VBoxHgcmOk; }

NTSTATUS VBoxHgcmConnect(PCSTR Service, PULONG ClientId)
{
    if (!VBoxPort) return STATUS_NO_SUCH_DEVICE;
    HGCM_CONNECT *r = ExAllocatePoolZero(NonPagedPool, sizeof(*r), 'xoBV');
    if (!r) return STATUS_INSUFFICIENT_RESOURCES;
    VBoxInitHeader(&r->Header.Header, sizeof(*r), VMMDevReq_HGCMConnect);
    r->LocType = 2;
    strncpy(r->Name, Service, sizeof(r->Name) - 1);
    VBoxSubmit(r);
    LONG rc = VBoxHgcmWait(&r->Header, 10000);
    NTSTATUS st = STATUS_UNSUCCESSFUL;
    if (rc >= 0 && r->Header.Result >= 0) { *ClientId = r->ClientId; st = STATUS_SUCCESS; }
    else DbgPrint("VBoxGuest: can't connect to %s (rc %d, result %d)\n", Service, rc, r->Header.Result);
    ExFreePool(r);
    return st;
}

VOID VBoxHgcmDisconnect(ULONG ClientId)
{
    HGCM_DISCONNECT *r = ExAllocatePoolZero(NonPagedPool, sizeof(*r), 'xoBV');
    if (!r) return;
    VBoxInitHeader(&r->Header.Header, sizeof(*r), VMMDevReq_HGCMDisconnect);
    r->ClientId = ClientId;
    VBoxSubmit(r);
    VBoxHgcmWait(&r->Header, 5000);
    ExFreePool(r);
}

/* a call: 32/64-bit values in and out, buffers by address (anything the kernel can see: pool or
   KSEG0, which is physically contiguous). Returns the host function's result (an IPRT code). */
LONG VBoxHgcmCall(ULONG ClientId, ULONG Function, VBOX_HGCM_ARG *Args, ULONG Count, ULONG TimeoutMs)
{
    if (!VBoxPort) return -37;            /* VERR_NOT_SUPPORTED */
    ULONG size = sizeof(HGCM_CALL) + Count * sizeof(HGCM_PARM);
    for (ULONG i = 0; i < Count; i++)
        if (Args[i].Type == VBOX_ARG_BUFFER) {
            ULONG pages = Args[i].Size ? ((((ULONG)Args[i].Buffer & 0xFFF) + Args[i].Size + 0xFFF) >> 12) : 1;
            size += sizeof(HGCM_PAGELIST) + (pages - 1) * 8;
        }
    PUCHAR req = ExAllocatePoolZero(NonPagedPool, size, 'xoBV');
    if (!req) return -8;                  /* VERR_NO_MEMORY */
    HGCM_CALL *c = (HGCM_CALL *)req;
    VBoxInitHeader(&c->Header.Header, size, VMMDevReq_HGCMCall32);
    c->ClientId = ClientId;
    c->Function = Function;
    c->Count = Count;
    HGCM_PARM *p = (HGCM_PARM *)(c + 1);
    ULONG off = sizeof(HGCM_CALL) + Count * sizeof(HGCM_PARM);
    for (ULONG i = 0; i < Count; i++) {
        if (Args[i].Type == VBOX_ARG_U32) { p[i].Type = 1; p[i].u.V32 = (ULONG)Args[i].Value; }
        else if (Args[i].Type == VBOX_ARG_U64) { p[i].Type = 2; p[i].u.V64 = Args[i].Value; }
        else {
            HGCM_PAGELIST *pl = (HGCM_PAGELIST *)(req + off);
            ULONG va = (ULONG)Args[i].Buffer;
            ULONG pages = Args[i].Size ? (((va & 0xFFF) + Args[i].Size + 0xFFF) >> 12) : 1;
            pl->Flags = Args[i].Direction ? Args[i].Direction : 3;
            pl->FirstOffset = (USHORT)(va & 0xFFF);
            pl->Pages = (USHORT)pages;
            for (ULONG k = 0; k < pages; k++) pl->Page[k] = MmGetPhysicalAddress((PVOID)((va & ~0xFFFu) + k * PAGE_SIZE));
            p[i].Type = HGCM_PT_PAGELIST;
            p[i].u.PageList.Size = Args[i].Size;
            p[i].u.PageList.Offset = off;
            off += sizeof(HGCM_PAGELIST) + (pages - 1) * 8;
        }
    }
    VBoxSubmit(req);
    LONG rc = VBoxHgcmWait(&c->Header, TimeoutMs);
    LONG result = rc < 0 ? rc : c->Header.Result;
    if (rc >= 0) {
        for (ULONG i = 0; i < Count; i++) {
            if (Args[i].Type == VBOX_ARG_U32) Args[i].Value = p[i].u.V32;
            else if (Args[i].Type == VBOX_ARG_U64) Args[i].Value = p[i].u.V64;
            else Args[i].Size = p[i].u.PageList.Size;
        }
    }
    if (rc != -40) ExFreePool(req);        /* a cancelled request may still be written: it stays */
    return result;
}
