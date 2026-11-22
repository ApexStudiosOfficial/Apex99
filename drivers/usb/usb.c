/*
 * usb.c - the USB bus (Milestone 23; usbhub and usbccgp in NT): host controllers, hubs and the
 * devices on them.
 *
 * At start-up the USB thread finds the host controllers on the PCI bus (xHCI first, then EHCI so
 * its companions only see what it hands them, then OHCI), and keeps an eye on their ports and on
 * every hub's ports. A device that's plugged in is reset, given an address, read (its device and
 * configuration descriptors), configured, and offered to the class drivers: mass storage
 * (usbstor.c) and HID (usbhid.c). Hubs are handled here: powered, their ports watched through
 * their interrupt endpoint, and the devices behind them treated like any other, at any depth.
 */
#include "usb.h"

#define MAX_HC 8

static PDRIVER_OBJECT UsbDriver;
static PUSB_HC Controllers[MAX_HC];
static ULONG ControllerCount;
static PUSB_DEVICE RootDevice[MAX_HC][32];           /* what's on each root port */
static BOOLEAN RootTried[MAX_HC][32];
static PUSB_DEVICE Devices[USB_MAX_DEVICES];
FAST_MUTEX UsbLock;                                  /* one transfer at a time, everywhere */
PUCHAR UsbScratch;

static const USB_CLASS *const Classes[] = { &UsbStorClass, &UsbHidClass };

/* ------------------------------------------------------------ requests */
NTSTATUS UsbRequest(PUSB_DEVICE Dev, UCHAR Type, UCHAR Req, USHORT Value, USHORT Index, PVOID Data, USHORT Length, PULONG Got)
{
    UCHAR setup[8] = { Type, Req, (UCHAR)Value, (UCHAR)(Value >> 8), (UCHAR)Index, (UCHAR)(Index >> 8),
                       (UCHAR)Length, (UCHAR)(Length >> 8) };
    NTSTATUS st = STATUS_UNSUCCESSFUL;
    for (int tries = 0; tries < 3; tries++) {
        st = Dev->Hc->Control(Dev->Hc, Dev, setup, Data, Length, Got);
        if (NT_SUCCESS(st) || st == STATUS_USB_STALL) break;
        KeSleepMs(10);
    }
    return st;
}

NTSTATUS UsbClearHalt(PUSB_DEVICE Dev, UCHAR Ep)
{
    return UsbRequest(Dev, 0x02, 1 /* CLEAR_FEATURE */, 0 /* ENDPOINT_HALT */, Ep, NULL, 0, NULL);
}

PUCHAR UsbFindInterface(PUSB_DEVICE Dev, UCHAR Class, LONG SubClass, LONG Protocol)
{
    PUCHAR c = Dev->Config;
    for (ULONG o = 0; c && o + 2 <= Dev->ConfigLength && c[o] >= 2; o += c[o]) {
        PUCHAR x = c + o;
        if (x[1] != 4 || x[0] < 9 || x[3] != 0) continue;            /* interfaces, alternate setting 0 */
        if (x[5] == Class && (SubClass < 0 || x[6] == SubClass) && (Protocol < 0 || x[7] == Protocol)) return x;
    }
    return NULL;
}

PUCHAR UsbFindEndpoint(PUSB_DEVICE Dev, PUCHAR Interface, UCHAR Type, BOOLEAN In)
{
    PUCHAR end = Dev->Config + Dev->ConfigLength;
    for (PUCHAR x = Interface + Interface[0]; x + 2 <= end && x[0] >= 2; x += x[0]) {
        if (x[1] == 4) break;                                          /* the next interface */
        if (x[1] == 5 && x[0] >= 7 && (x[3] & 3) == Type && ((x[2] & 0x80) != 0) == In) return x;
    }
    return NULL;
}

/* ------------------------------------------------------------ hubs */
static NTSTATUS HubPortStatus(PUSB_DEVICE Hub, ULONG Port, PULONG Status)
{
    ULONG got = 0;
    NTSTATUS st = UsbRequest(Hub, 0xA3, 0 /* GET_STATUS */, 0, (USHORT)Port, UsbScratch, 4, &got);
    *Status = NT_SUCCESS(st) && got == 4 ? *(PULONG)UsbScratch : 0;
    return st;
}

static VOID HubFeature(PUSB_DEVICE Hub, ULONG Port, USHORT Feature, BOOLEAN Set)
{
    UsbRequest(Hub, 0x23, Set ? 3 : 1, Feature, (USHORT)Port, NULL, 0, NULL);
}

static VOID Detach(PUSB_DEVICE Dev);
static PUSB_DEVICE Attach(PUSB_HC Hc, ULONG RootPort, PUSB_DEVICE Parent, ULONG HubPort, UCHAR Speed);

/* a hub was configured: its descriptor, power on every port */
static NTSTATUS HubStart(PUSB_DEVICE d)
{
    ULONG got;
    BOOLEAN ss = d->Speed == USB_SPEED_SUPER;
    NTSTATUS st = UsbRequest(d, 0xA0, 6, ss ? 0x2A00 : 0x2900, 0, UsbScratch, 16, &got);
    if (!NT_SUCCESS(st) || got < 7) return STATUS_UNSUCCESSFUL;
    d->HubPorts = MIN(UsbScratch[2], (UCHAR)USB_MAX_HUB_PORTS);
    USHORT chars = UsbScratch[3] | (UsbScratch[4] << 8);
    UCHAR powerOn = UsbScratch[5];
    if (d->Hc->SetHub) d->Hc->SetHub(d->Hc, d, d->HubPorts, (UCHAR)((chars >> 5) & 3), d->Protocol == 2);
    if (ss) UsbRequest(d, 0x20, 12 /* SET_HUB_DEPTH */, d->Depth, 0, NULL, 0, NULL);
    for (ULONG p = 1; p <= d->HubPorts; p++) HubFeature(d, p, 8 /* PORT_POWER */, TRUE);
    KeSleepMs(MAX(100u, powerOn * 2u));
    PUCHAR itf = UsbFindInterface(d, 9, -1, -1), ep = itf ? UsbFindEndpoint(d, itf, 3, TRUE) : NULL;
    if (ep && d->Hc->IntrOpen) {
        d->HubEp = ep[2];
        d->HubMps = ep[4];
        d->HubPipe = d->Hc->IntrOpen(d->Hc, d, ep[2], ep[4] | ((ep[5] & 7) << 8), ep[6], MAX(1u, (d->HubPorts + 8u) / 8));
    }
    d->IsHub = TRUE;
    DbgPrint("usb: hub with %u ports (%s)\n", d->HubPorts, ss ? "USB 3" : d->Speed == USB_SPEED_HIGH ? "USB 2" : "USB 1.1");
    return STATUS_SUCCESS;
}

/* a hub's ports: what came and went (UsbLock held) */
static VOID WatchHub(PUSB_DEVICE Hub)
{
    if (Hub->HubPipe) {                                                /* the status change bitmap */
        UCHAR bits[4] = { 0 };
        ULONG got = 0;
        NTSTATUS st = Hub->Hc->IntrPoll(Hub->Hc, Hub->HubPipe, bits, &got);
        BOOLEAN untried = FALSE;
        for (ULONG p = 1; p <= Hub->HubPorts; p++) if (!Hub->Children[p - 1] && !Hub->ChildTried[p - 1]) untried = TRUE;
        if (st == STATUS_PENDING && !untried) return;                  /* nothing changed */
    }
    BOOLEAN ss = Hub->Speed == USB_SPEED_SUPER;
    for (ULONG p = 1; p <= Hub->HubPorts; p++) {
        ULONG s;
        if (!NT_SUCCESS(HubPortStatus(Hub, p, &s))) continue;
        USHORT status = (USHORT)s, change = (USHORT)(s >> 16);
        BOOLEAN connected = (status & 1) != 0;
        if (change & 1) { HubFeature(Hub, p, 16 /* C_PORT_CONNECTION */, FALSE); Hub->ChildTried[p - 1] = FALSE; }
        if (change & 2) HubFeature(Hub, p, 17, FALSE);
        if (change & 8) HubFeature(Hub, p, 19, FALSE);
        if (change & 16) HubFeature(Hub, p, 20, FALSE);
        PUSB_DEVICE child = Hub->Children[p - 1];
        if (child && (!connected || (change & 1))) { Detach(child); Hub->Children[p - 1] = NULL; }
        if (!connected) { Hub->ChildTried[p - 1] = TRUE; continue; }   /* a connection will show as a change */
        if (Hub->Children[p - 1] || Hub->ChildTried[p - 1]) continue;
        Hub->ChildTried[p - 1] = TRUE;
        KeSleepMs(100);
        HubFeature(Hub, p, 4 /* PORT_RESET */, TRUE);
        ULONGLONG until = KeQueryTickCount() + 500;
        do { KeSleepMs(10); HubPortStatus(Hub, p, &s); } while (!((s >> 16) & 16) && KeQueryTickCount() < until);
        HubFeature(Hub, p, 20 /* C_PORT_RESET */, FALSE);
        KeSleepMs(20);
        HubPortStatus(Hub, p, &s);
        if (!(s & 2)) { DbgPrint("usb: hub port %u: the device didn't come up\n", p); continue; }
        UCHAR speed = ss ? USB_SPEED_SUPER : (s & 0x200) ? USB_SPEED_LOW : (s & 0x400) ? USB_SPEED_HIGH : USB_SPEED_FULL;
        Hub->Children[p - 1] = Attach(Hub->Hc, Hub->Port, Hub, p, speed);
    }
}

/* ------------------------------------------------------------ devices */
static VOID TrimCopy(PCHAR Out, ULONG Size, const UCHAR *In, ULONG Len)
{
    ULONG n = 0;
    for (ULONG i = 0; i < Len && n + 1 < Size; i++) Out[n++] = In[i] >= 32 && In[i] < 127 ? (CHAR)In[i] : ' ';
    while (n && Out[n - 1] == ' ') n--;
    Out[n] = 0;
}

static VOID ProductName(PUSB_DEVICE d, UCHAR Index)
{
    ULONG got;
    d->Product[0] = 0;
    if (!Index || !NT_SUCCESS(UsbRequest(d, 0x80, 6, 0x0300 | Index, 0x0409, UsbScratch, 128, &got)) || got < 4) return;
    ULONG n = MIN((ULONG)UsbScratch[0], got);
    CHAR a[64];
    ULONG k = 0;
    for (ULONG i = 2; i + 1 < n && k + 1 < sizeof(a); i += 2) a[k++] = UsbScratch[i + 1] ? '?' : (CHAR)UsbScratch[i];
    TrimCopy(d->Product, sizeof(d->Product), (const UCHAR *)a, k);
}

/* reset done: address, descriptors, configuration, a class driver (UsbLock held) */
static PUSB_DEVICE Attach(PUSB_HC Hc, ULONG RootPort, PUSB_DEVICE Parent, ULONG HubPort, UCHAR Speed)
{
    PUSB_DEVICE d = ExAllocatePoolZero(NonPagedPool, sizeof(USB_DEVICE), 'veDU');
    if (!d) return NULL;
    d->Hc = Hc;
    d->Port = (UCHAR)RootPort;
    d->Speed = Speed;
    d->Parent = Parent;
    d->HubPort = (UCHAR)HubPort;
    d->Depth = Parent ? Parent->Depth + 1 : 0;
    d->Route = Parent ? Parent->Route | ((ULONG)MIN(HubPort, 15u) << (4 * Parent->Depth)) : 0;
    if (Parent && Speed != USB_SPEED_HIGH && Speed != USB_SPEED_SUPER) {
        /* full or low speed: the nearest high-speed hub up the chain translates */
        if (Parent->Speed == USB_SPEED_HIGH) { d->TtAddress = Parent->Address; d->TtPort = (UCHAR)HubPort; }
        else { d->TtAddress = Parent->TtAddress; d->TtPort = Parent->TtPort; }
    }
    d->MaxPacket0 = Speed == USB_SPEED_SUPER ? 512 : Speed == USB_SPEED_HIGH ? 64 : 8;
    PCSTR where = Hc->Name;
    ULONG got;
    NTSTATUS st;
    if (Hc->Address) {
        st = Hc->Address(Hc, d);
        if (!NT_SUCCESS(st)) { DbgPrint("usb: %s port %u: no address (%08x)\n", where, RootPort + 1, st); ExFreePool(d); return NULL; }
        st = UsbRequest(d, 0x80, 6, 0x0100, 0, UsbScratch, 8, &got);
    } else {
        st = UsbRequest(d, 0x80, 6 /* GET_DESCRIPTOR */, 0x0100, 0, UsbScratch, 8, &got);
        if (!NT_SUCCESS(st) || got < 8) { DbgPrint("usb: %s port %u: no answer (%08x)\n", where, RootPort + 1, st); ExFreePool(d); return NULL; }
        d->MaxPacket0 = UsbScratch[7] ? UsbScratch[7] : 8;
        UCHAR addr = Hc->NextAddress;
        Hc->NextAddress = Hc->NextAddress >= 127 ? 1 : Hc->NextAddress + 1;
        st = UsbRequest(d, 0x00, 5 /* SET_ADDRESS */, addr, 0, NULL, 0, NULL);
        if (!NT_SUCCESS(st)) { DbgPrint("usb: %s port %u: SET_ADDRESS failed (%08x)\n", where, RootPort + 1, st); ExFreePool(d); return NULL; }
        KeSleepMs(10);
        d->Address = addr;
    }
    st = UsbRequest(d, 0x80, 6, 0x0100, 0, UsbScratch, 18, &got);
    if (!NT_SUCCESS(st) || got < 18) goto fail;
    d->Vid = UsbScratch[8] | (UsbScratch[9] << 8);
    d->Pid = UsbScratch[10] | (UsbScratch[11] << 8);
    d->Class = UsbScratch[4]; d->SubClass = UsbScratch[5]; d->Protocol = UsbScratch[6];
    UCHAR iProduct = UsbScratch[15];
    st = UsbRequest(d, 0x80, 6, 0x0200, 0, UsbScratch, 9, &got);
    if (!NT_SUCCESS(st) || got < 9) goto fail;
    d->ConfigValue = UsbScratch[5];
    USHORT total = MIN((USHORT)(UsbScratch[2] | (UsbScratch[3] << 8)), (USHORT)2048);
    d->Config = ExAllocatePoolWithTag(NonPagedPool, total, 'gfCU');
    if (!d->Config) goto fail;
    st = UsbRequest(d, 0x80, 6, 0x0200, 0, UsbScratch, total, &got);
    if (!NT_SUCCESS(st)) goto fail;
    memcpy(d->Config, UsbScratch, got);
    d->ConfigLength = got;
    ProductName(d, iProduct);
    st = UsbRequest(d, 0x00, 9 /* SET_CONFIGURATION */, d->ConfigValue, 0, NULL, 0, NULL);
    if (!NT_SUCCESS(st)) goto fail;
    if (Hc->Configure && !NT_SUCCESS(Hc->Configure(Hc, d))) goto fail;
    d->Present = TRUE;
    for (ULONG i = 0; i < USB_MAX_DEVICES; i++) if (!Devices[i]) { Devices[i] = d; break; }

    if (d->Class == 9) {                                               /* a hub */
        if (d->Depth < 5 && NT_SUCCESS(HubStart(d))) return d;
        DbgPrint("usb: a hub too deep or that didn't start\n");
        return d;
    }
    for (ULONG i = 0; i < ARRAYSIZE(Classes); i++)
        if (Classes[i]->Wants(d)) {
            d->Driver = Classes[i];
            if (NT_SUCCESS(Classes[i]->Attach(d))) break;
            d->Driver = NULL;
        }
    if (!d->Driver)
        DbgPrint("usb: %s port %u: %s %04x:%04x (class %02x) has no driver\n", where, RootPort + 1, d->Product[0] ? d->Product : "device",
                 d->Vid, d->Pid, d->Class);
    return d;
fail:
    DbgPrint("usb: %s port %u: device %04x:%04x didn't configure (%08x)\n", where, RootPort + 1, d->Vid, d->Pid, st);
    if (Hc->Release) Hc->Release(Hc, d);
    if (d->Config) ExFreePool(d->Config);
    ExFreePool(d);
    return NULL;
}

/* unplugged (UsbLock held): the hub's children first, then the class driver */
static VOID Detach(PUSB_DEVICE d)
{
    if (!d) return;
    for (ULONG p = 0; p < USB_MAX_HUB_PORTS; p++) if (d->Children[p]) { Detach(d->Children[p]); d->Children[p] = NULL; }
    d->Present = FALSE;
    if (d->Driver) d->Driver->Detach(d);
    if (d->HubPipe && d->Hc->IntrClose) d->Hc->IntrClose(d->Hc, d->HubPipe);
    if (d->Hc->Release) d->Hc->Release(d->Hc, d);
    for (ULONG i = 0; i < USB_MAX_DEVICES; i++) if (Devices[i] == d) Devices[i] = NULL;
    DbgPrint("usb: %s %04x:%04x was unplugged\n", d->Product[0] ? d->Product : "device", d->Vid, d->Pid);
    if (d->Config) ExFreePool(d->Config);
    ExFreePool(d);
}

/* ------------------------------------------------------------ the USB thread */
static VOID RootPortChanged(ULONG h, ULONG p, BOOLEAN Connected)
{
    PUSB_HC hc = Controllers[h];
    ExAcquireFastMutex(&UsbLock);
    if (RootDevice[h][p]) { Detach(RootDevice[h][p]); RootDevice[h][p] = NULL; }
    ExReleaseFastMutex(&UsbLock);
    if (!Connected) return;
    KeSleepMs(150);                                   /* let the plug settle */
    ExAcquireFastMutex(&UsbLock);
    UCHAR speed = USB_SPEED_FULL;
    if (hc->PortReset(hc, p, &speed)) RootDevice[h][p] = Attach(hc, p, NULL, 0, speed);
    ExReleaseFastMutex(&UsbLock);
    RootTried[h][p] = TRUE;
}

static VOID UsbThread(PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    PCI_DEVICE_INFO *pci = ExAllocatePoolWithTag(NonPagedPool, sizeof(PCI_DEVICE_INFO) * 64, 'bsU ');
    if (!pci) PsTerminateSystemThread(STATUS_INSUFFICIENT_RESOURCES);
    ULONG n = HalPciEnumerate(pci, 64);
    /* xHCI, then EHCI before its companions */
    for (int pass = 0; pass < 3; pass++)
        for (ULONG i = 0; i < n && ControllerCount < MAX_HC; i++) {
            if (pci[i].ClassCode != 0x0C || pci[i].SubClass != 0x03) continue;
            UCHAR pi = pci[i].ProgIf;
            PUSB_HC hc = NULL;
            if (pass == 0 && pi == 0x30) hc = XhciStart(&pci[i]);
            else if (pass == 1 && pi == 0x20) hc = EhciStart(&pci[i]);
            else if (pass == 2 && pi == 0x10) hc = OhciStart(&pci[i]);
            else if (pass == 2 && pi == 0x00) DbgPrint("usb: UHCI controller %04x:%04x: not supported\n", pci[i].VendorId, pci[i].DeviceId);
            if (hc) Controllers[ControllerCount++] = hc;
        }
    ExFreePool(pci);
    if (!ControllerCount) {
        DbgPrint("usb: no USB controller to use\n");
        PsTerminateSystemThread(STATUS_SUCCESS);
    }
    UsbHidStart();
    for (ULONG round = 0;; round++) {
        for (ULONG h = 0; h < ControllerCount; h++) {
            PUSB_HC hc = Controllers[h];
            for (ULONG p = 0; p < MIN(hc->Ports, 32u); p++) {
                BOOLEAN changed;
                ExAcquireFastMutex(&UsbLock);
                BOOLEAN connected = hc->PortConnected(hc, p, &changed);
                ExReleaseFastMutex(&UsbLock);
                if (changed) RootTried[h][p] = FALSE;
                if (changed && RootDevice[h][p]) RootPortChanged(h, p, connected);
                else if (connected && !RootDevice[h][p] && !RootTried[h][p]) RootPortChanged(h, p, TRUE);
                else if (!connected && RootDevice[h][p]) RootPortChanged(h, p, FALSE);
            }
        }
        ExAcquireFastMutex(&UsbLock);
        for (ULONG i = 0; i < USB_MAX_DEVICES; i++) if (Devices[i] && Devices[i]->IsHub && Devices[i]->Present) WatchHub(Devices[i]);
        ExReleaseFastMutex(&UsbLock);
        if (round % 2 == 0) UsbStorService();
        KeSleepMs(250);
    }
}

NTSTATUS UsbDriverEntry(PDRIVER_OBJECT Drv, PUNICODE_STRING Reg)
{
    UNREFERENCED_PARAMETER(Reg);
    UsbDriver = Drv;
    ExInitializeFastMutex(&UsbLock);
    UsbScratch = MmAllocateContiguousMemory(0x1000, 0xFFFFFFFFull);
    if (!UsbScratch) return STATUS_INSUFFICIENT_RESOURCES;
    UsbStorInitialize(Drv);
    /* everything else happens on the USB thread, so a slow or odd controller never holds up start-up */
    return PsCreateSystemThread(NULL, UsbThread, NULL, 9, "Usb");
}
