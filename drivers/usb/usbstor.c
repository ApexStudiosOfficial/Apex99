/*
 * usbstor.c - USB bus logic and USB mass storage (usbhub + usbstor + disk in NT).
 *
 * At start-up the USB thread finds the host controllers on the PCI bus
 * (EHCI first, so its companions only see what it hands them), then keeps
 * an eye on their ports. When a USB drive is plugged in, it gets an address
 * and its configuration, then it's spoken to with the Bulk-Only Transport
 * (SCSI commands wrapped in CBW/CSW packets). Each drive becomes
 * \Device\UsbDisk<n> and gets the next free drive letter; pulling it out
 * takes the letter away again. A partitioned stick shows its first
 * partition, like Windows does.
 */
#include "usb.h"

#define MAX_HC     4
#define MAX_DISKS  4

typedef struct _USB_DISK {
    BOOLEAN Present, MediaKnown, WriteProtected, Changed;
    PUSB_HC Hc;
    USB_DEVICE Dev;
    UCHAR Interface, EpIn, EpOut, ToggleIn, ToggleOut;
    USHORT MpsIn, MpsOut;
    ULONG Tag;
    ULONG Number;
    WCHAR Letter;
    ULONG BlockSize;
    ULONGLONG MediaSectors, StartLba, Sectors;
    CHAR Model[48];
    PDEVICE_OBJECT Device;
} USB_DISK;

static PDRIVER_OBJECT UsbDriver;
static PUSB_HC Controllers[MAX_HC];
static ULONG ControllerCount;
static USB_DISK Disks[MAX_DISKS];
static FAST_MUTEX UsbLock;                          /* one transfer at a time, everywhere */
static PUCHAR Scratch;                              /* descriptors, sense data, sector 0 */
/* per controller and port: which disk is there (-1 none), and whether we already tried it */
static CHAR PortDisk[MAX_HC][16];
static BOOLEAN PortTried[MAX_HC][16];

/* ------------------------------------------------------------ control requests */
static NTSTATUS Request(PUSB_DEVICE Dev, UCHAR Type, UCHAR Req, USHORT Value, USHORT Index, PVOID Data, USHORT Length, PULONG Got)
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

static NTSTATUS ClearHalt(USB_DISK *d, UCHAR Ep)
{
    if (Ep & 0x80) d->ToggleIn = 0; else d->ToggleOut = 0;
    return Request(&d->Dev, 0x02, 1 /* CLEAR_FEATURE */, 0 /* ENDPOINT_HALT */, Ep, NULL, 0, NULL);
}

static VOID ResetRecovery(USB_DISK *d)
{
    Request(&d->Dev, 0x21, 0xFF /* Bulk-Only Mass Storage Reset */, 0, d->Interface, NULL, 0, NULL);
    KeSleepMs(10);
    ClearHalt(d, d->EpIn);
    ClearHalt(d, d->EpOut);
}

/* ------------------------------------------------------------ Bulk-Only Transport */
#define BOT_FAILED ((NTSTATUS)0xC0010005)          /* the command ran but failed: ask for sense data */

static NTSTATUS Bot(USB_DISK *d, const UCHAR *Cdb, UCHAR CdbLen, PVOID Data, ULONG Length, BOOLEAN In, PULONG Got)
{
    PUSB_HC hc = d->Hc;
    UCHAR cbw[31] = { 0 }, csw[13];
    ULONG tag = ++d->Tag, got = 0;
    *(PULONG)cbw = 0x43425355;
    *(PULONG)(cbw + 4) = tag;
    *(PULONG)(cbw + 8) = Length;
    cbw[12] = In ? 0x80 : 0x00;
    cbw[13] = 0;
    cbw[14] = CdbLen;
    memcpy(cbw + 15, Cdb, CdbLen);
    if (Got) *Got = 0;
    NTSTATUS st = hc->Bulk(hc, &d->Dev, d->EpOut, d->MpsOut, &d->ToggleOut, cbw, 31, NULL, 2000);
    if (!NT_SUCCESS(st)) {
        if (st == STATUS_USB_STALL) ClearHalt(d, d->EpOut);
        ResetRecovery(d);
        return st;
    }
    if (Length) {
        UCHAR ep = In ? d->EpIn : d->EpOut;
        st = hc->Bulk(hc, &d->Dev, ep, In ? d->MpsIn : d->MpsOut, In ? &d->ToggleIn : &d->ToggleOut, Data, Length, &got, 10000);
        if (st == STATUS_USB_STALL) ClearHalt(d, ep);
        else if (!NT_SUCCESS(st)) { ResetRecovery(d); return st; }
    }
    ULONG cg = 0;
    st = hc->Bulk(hc, &d->Dev, d->EpIn, d->MpsIn, &d->ToggleIn, csw, 13, &cg, 5000);
    if (st == STATUS_USB_STALL) {
        ClearHalt(d, d->EpIn);
        st = hc->Bulk(hc, &d->Dev, d->EpIn, d->MpsIn, &d->ToggleIn, csw, 13, &cg, 5000);
    }
    if (!NT_SUCCESS(st) || cg != 13 || *(PULONG)csw != 0x53425355 || *(PULONG)(csw + 4) != tag) {
        ResetRecovery(d);
        return NT_SUCCESS(st) ? STATUS_IO_DEVICE_ERROR : st;
    }
    if (Got) *Got = got;
    if (csw[12] == 0) return STATUS_SUCCESS;
    if (csw[12] == 2) { ResetRecovery(d); return STATUS_IO_DEVICE_ERROR; }
    return BOT_FAILED;
}

/* sense key of the last failed command: 2 not ready, 6 media changed, 7 write protected */
static UCHAR Sense(USB_DISK *d)
{
    UCHAR cdb[6] = { 0x03, 0, 0, 0, 18, 0 };
    memset(Scratch, 0, 18);
    ULONG got;
    if (!NT_SUCCESS(Bot(d, cdb, 6, Scratch, 18, TRUE, &got)) || got < 3) return 0;
    return Scratch[2] & 0x0F;
}

static NTSTATUS Scsi(USB_DISK *d, const UCHAR *Cdb, UCHAR CdbLen, PVOID Data, ULONG Length, BOOLEAN In, PULONG Got)
{
    NTSTATUS st = Bot(d, Cdb, CdbLen, Data, Length, In, Got);
    if (st != BOT_FAILED) return st;
    UCHAR key = Sense(d);
    return key == 2 ? STATUS_NO_MEDIA_IN_DEVICE : key == 6 ? STATUS_VERIFY_REQUIRED
         : key == 7 ? STATUS_MEDIA_WRITE_PROTECTED : STATUS_IO_DEVICE_ERROR;
}

/* find out what's in the drive (card readers have empty slots; a stick always has its "medium") */
static NTSTATUS CheckMedia(USB_DISK *d)
{
    UCHAR tur[6] = { 0 };
    NTSTATUS st = STATUS_SUCCESS;
    for (int i = 0; i < 4; i++) {
        st = Scsi(d, tur, 6, NULL, 0, FALSE, NULL);
        if (st != STATUS_VERIFY_REQUIRED) break;
        if (d->MediaKnown) d->Changed = TRUE;
        d->MediaKnown = FALSE;
    }
    if (!NT_SUCCESS(st)) {
        if (d->MediaKnown) d->Changed = TRUE;
        d->MediaKnown = FALSE;
        return st == STATUS_VERIFY_REQUIRED ? STATUS_NO_MEDIA_IN_DEVICE : st;
    }
    if (d->MediaKnown) return STATUS_SUCCESS;
    UCHAR cap[10] = { 0x25 };
    ULONG got;
    st = Scsi(d, cap, 10, Scratch, 8, TRUE, &got);
    if (!NT_SUCCESS(st) || got < 8) return NT_SUCCESS(st) ? STATUS_IO_DEVICE_ERROR : st;
    ULONG last = ((ULONG)Scratch[0] << 24) | (Scratch[1] << 16) | (Scratch[2] << 8) | Scratch[3];
    ULONG block = ((ULONG)Scratch[4] << 24) | (Scratch[5] << 16) | (Scratch[6] << 8) | Scratch[7];
    if (block != 512) {
        DbgPrint("usbstor: UsbDisk%u: %u-byte sectors are not supported\n", d->Number, block);
        return STATUS_NOT_SUPPORTED;
    }
    d->BlockSize = 512;
    d->MediaSectors = (ULONGLONG)last + 1;
    /* MODE SENSE(6): the header's device-specific byte, bit 7 = write protected */
    UCHAR ms[6] = { 0x1A, 0, 0x3F, 0, 4, 0 };
    d->WriteProtected = NT_SUCCESS(Scsi(d, ms, 6, Scratch, 4, TRUE, &got)) && got >= 3 && (Scratch[2] & 0x80);
    UCHAR rd[10] = { 0x28, 0, 0, 0, 0, 0, 0, 0, 1, 0 };
    st = Scsi(d, rd, 10, Scratch, 512, TRUE, &got);
    if (!NT_SUCCESS(st)) return st;
    if (got < 512) return STATUS_IO_DEVICE_ERROR;
    IoFindVolumeOnMedia(Scratch, d->MediaSectors, &d->StartLba, &d->Sectors);
    d->MediaKnown = TRUE;
    DbgPrint("usbstor: UsbDisk%u: %u MB%s, volume at sector %u\n", d->Number, (ULONG)(d->MediaSectors / 2048),
             d->WriteProtected ? " (write-protected)" : "", (ULONG)d->StartLba);
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------ the disk device */
static NTSTATUS DiskIo(USB_DISK *d, BOOLEAN Write, ULONGLONG Offset, ULONG Length, PUCHAR Buf)
{
    if ((Offset & 511) || (Length & 511)) return STATUS_INVALID_PARAMETER;
    if (!d->Present) return STATUS_DEVICE_NOT_CONNECTED;
    NTSTATUS st = CheckMedia(d);
    if (!NT_SUCCESS(st)) return st;
    ULONGLONG lba = Offset / 512;
    ULONG count = Length / 512;
    if (lba + count > d->Sectors) return STATUS_END_OF_FILE;
    if (Write && d->WriteProtected) return STATUS_MEDIA_WRITE_PROTECTED;
    lba += d->StartLba;
    while (count && NT_SUCCESS(st)) {
        ULONG n = MIN(count, 64u);                   /* 32 KB per command */
        UCHAR cdb[10] = { Write ? 0x2A : 0x28, 0, (UCHAR)(lba >> 24), (UCHAR)(lba >> 16), (UCHAR)(lba >> 8), (UCHAR)lba,
                          0, (UCHAR)(n >> 8), (UCHAR)n, 0 };
        ULONG got = 0;
        st = Scsi(d, cdb, 10, Buf, n * 512, !Write, &got);
        if (NT_SUCCESS(st) && got < n * 512) st = STATUS_IO_DEVICE_ERROR;
        lba += n; count -= n; Buf += n * 512;
    }
    if (st == STATUS_VERIFY_REQUIRED || st == STATUS_NO_MEDIA_IN_DEVICE) {
        d->MediaKnown = FALSE;
        d->Changed = TRUE;
        st = STATUS_NO_MEDIA_IN_DEVICE;
    }
    if (!NT_SUCCESS(st)) DbgPrint("usbstor: %s of UsbDisk%u failed (%08x)\n", Write ? "write" : "read", d->Number, st);
    return st;
}

static NTSTATUS UsbDispatch(PDEVICE_OBJECT Dev, PIRP Irp)
{
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    USB_DISK *d = *(USB_DISK **)Dev->DeviceExtension;
    NTSTATUS st = STATUS_SUCCESS;
    ULONG_PTR info = 0;
    BOOLEAN changed = FALSE;
    switch (sp->MajorFunction) {
    case IRP_MJ_READ:
    case IRP_MJ_WRITE:
        ExAcquireFastMutex(&UsbLock);
        st = DiskIo(d, sp->MajorFunction == IRP_MJ_WRITE, (ULONGLONG)sp->Parameters.Read.ByteOffset.QuadPart,
                    sp->Parameters.Read.Length, Irp->SystemBuffer);
        changed = d->Changed; d->Changed = FALSE;
        ExReleaseFastMutex(&UsbLock);
        if (NT_SUCCESS(st)) info = sp->Parameters.Read.Length;
        break;
    case IRP_MJ_DEVICE_CONTROL:
        if (sp->Parameters.DeviceIoControl.IoControlCode == IOCTL_DISK_GET_LENGTH_INFO &&
            sp->Parameters.DeviceIoControl.OutputBufferLength >= 8) {
            ExAcquireFastMutex(&UsbLock);
            st = d->Present ? CheckMedia(d) : STATUS_DEVICE_NOT_CONNECTED;
            changed = d->Changed; d->Changed = FALSE;
            ExReleaseFastMutex(&UsbLock);
            if (NT_SUCCESS(st)) { *(PULONGLONG)Irp->UserBuffer = d->Sectors * 512; info = 8; }
        } else st = STATUS_INVALID_DEVICE_REQUEST;
        break;
    case IRP_MJ_CREATE: case IRP_MJ_CLOSE: case IRP_MJ_CLEANUP: case IRP_MJ_FLUSH_BUFFERS:
        break;
    default:
        st = STATUS_INVALID_DEVICE_REQUEST;
    }
    /* outside our lock: this takes the cache's */
    if (changed) IoMediaChanged(Dev);
    Irp->IoStatus.Status = st;
    Irp->IoStatus.Information = info;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return st;
}

/* ------------------------------------------------------------ plugging in */
static BOOLEAN ParseConfig(PUCHAR Cfg, ULONG Len, USB_DISK *d)
{
    BOOLEAN inStorage = FALSE, found = FALSE;
    for (ULONG o = 0; o + 2 <= Len && Cfg[o] >= 2; o += Cfg[o]) {
        PUCHAR x = Cfg + o;
        if (x[1] == 4 && x[0] >= 9) {                /* interface */
            if (found) break;
            /* mass storage, SCSI (6) or SFF-8070i (5) or ATAPI (2) command set, Bulk-Only Transport */
            inStorage = x[5] == 0x08 && (x[6] == 0x06 || x[6] == 0x05 || x[6] == 0x02) && x[7] == 0x50;
            if (inStorage) { d->Interface = x[2]; d->EpIn = d->EpOut = 0; }
        } else if (x[1] == 5 && x[0] >= 7 && inStorage && (x[3] & 3) == 2) {   /* bulk endpoint */
            USHORT mps = x[4] | ((x[5] & 7) << 8);
            if (x[2] & 0x80) { d->EpIn = x[2]; d->MpsIn = mps; }
            else { d->EpOut = x[2]; d->MpsOut = mps; }
            if (d->EpIn && d->EpOut) found = TRUE;
        }
    }
    return found;
}

static VOID TrimCopy(PCHAR Out, const UCHAR *In, ULONG Len)
{
    ULONG n = 0;
    for (ULONG i = 0; i < Len; i++) Out[n++] = In[i] >= 32 && In[i] < 127 ? (CHAR)In[i] : ' ';
    while (n && Out[n - 1] == ' ') n--;
    Out[n] = 0;
}

static USB_DISK *NewDisk(VOID)
{
    for (ULONG i = 0; i < MAX_DISKS; i++) {
        USB_DISK *d = &Disks[i];
        if (d->Present) continue;
        if (!d->Device) {
            WCHAR name[32];
            CHAR a[32];
            _snprintf(a, sizeof(a), "\\Device\\UsbDisk%u", i);
            RtlAnsiToUnicode(name, ARRAYSIZE(name), a);
            if (!NT_SUCCESS(IoCreateDevice(UsbDriver, sizeof(PVOID), name, FILE_DEVICE_DISK, FILE_REMOVABLE_MEDIA, FALSE, &d->Device)))
                return NULL;
            *(USB_DISK **)d->Device->DeviceExtension = d;
            d->Device->SectorSize = 512;
            IoAllocateVpb(d->Device);
        }
        d->Number = i;
        return d;
    }
    return NULL;
}

/* called with UsbLock held; returns the new disk's index or -1 */
static int Attach(ULONG HcIndex, ULONG Port)
{
    PUSB_HC hc = Controllers[HcIndex];
    UCHAR speed = USB_SPEED_FULL;
    if (!hc->PortReset(hc, Port, &speed)) return -1;
    USB_DEVICE dev = { hc, (UCHAR)Port, 0, speed, speed == USB_SPEED_HIGH ? 64 : 8 };
    if (speed == USB_SPEED_LOW) { DbgPrint("usb: %s port %u: a low-speed device (not a drive)\n", hc->Name, Port + 1); return -1; }
    ULONG got;
    NTSTATUS st = Request(&dev, 0x80, 6 /* GET_DESCRIPTOR */, 0x0100, 0, Scratch, 8, &got);
    if (!NT_SUCCESS(st) || got < 8) { DbgPrint("usb: %s port %u: no answer (%08x)\n", hc->Name, Port + 1, st); return -1; }
    dev.MaxPacket0 = Scratch[7] ? Scratch[7] : 8;
    UCHAR addr = hc->NextAddress;
    hc->NextAddress = hc->NextAddress >= 127 ? 1 : hc->NextAddress + 1;
    st = Request(&dev, 0x00, 5 /* SET_ADDRESS */, addr, 0, NULL, 0, NULL);
    if (!NT_SUCCESS(st)) { DbgPrint("usb: %s port %u: SET_ADDRESS failed (%08x)\n", hc->Name, Port + 1, st); return -1; }
    KeSleepMs(10);
    dev.Address = addr;
    st = Request(&dev, 0x80, 6, 0x0100, 0, Scratch, 18, &got);
    if (!NT_SUCCESS(st) || got < 18) return -1;
    USHORT vid = Scratch[8] | (Scratch[9] << 8), pid = Scratch[10] | (Scratch[11] << 8);
    UCHAR devClass = Scratch[4];
    st = Request(&dev, 0x80, 6, 0x0200, 0, Scratch, 9, &got);
    if (!NT_SUCCESS(st) || got < 9) return -1;
    UCHAR cfgValue = Scratch[5];
    USHORT total = MIN((USHORT)(Scratch[2] | (Scratch[3] << 8)), (USHORT)1024);
    st = Request(&dev, 0x80, 6, 0x0200, 0, Scratch, total, &got);
    if (!NT_SUCCESS(st)) return -1;
    USB_DISK probe;
    memset(&probe, 0, sizeof(probe));
    if (!ParseConfig(Scratch, got, &probe)) {
        DbgPrint("usb: %s port %u: device %04x:%04x (class %02x) isn't a USB drive\n", hc->Name, Port + 1, vid, pid, devClass);
        return -1;
    }
    st = Request(&dev, 0x00, 9 /* SET_CONFIGURATION */, cfgValue, 0, NULL, 0, NULL);
    if (!NT_SUCCESS(st)) return -1;

    USB_DISK *d = NewDisk();
    if (!d) return -1;
    PDEVICE_OBJECT keep = d->Device;
    ULONG num = d->Number;
    *d = probe;
    d->Device = keep;
    d->Number = num;
    d->Hc = hc;
    d->Dev = dev;
    d->BlockSize = 512;
    /* INQUIRY: vendor and product */
    UCHAR inq[6] = { 0x12, 0, 0, 0, 36, 0 };
    if (NT_SUCCESS(Scsi(d, inq, 6, Scratch, 36, TRUE, &got)) && got >= 32) {
        CHAR v[12], p[20];
        TrimCopy(v, Scratch + 8, 8);
        TrimCopy(p, Scratch + 16, 16);
        _snprintf(d->Model, sizeof(d->Model), "%s%s%s", v, v[0] ? " " : "", p);
    } else _snprintf(d->Model, sizeof(d->Model), "USB drive %04x:%04x", vid, pid);
    _snprintf(d->Device->Description, sizeof(d->Device->Description), "%s", d->Model);
    d->Present = TRUE;
    /* many drives need a moment (and report "medium changed" first) */
    for (int i = 0; i < 10 && !NT_SUCCESS(CheckMedia(d)); i++) KeSleepMs(100);
    d->Changed = FALSE;
    DbgPrint("usb: %s port %u: %s (%04x:%04x, %s speed) is UsbDisk%u\n", hc->Name, Port + 1, d->Model, vid, pid,
             speed == USB_SPEED_HIGH ? "high" : "full", d->Number);
    return (int)d->Number;
}

/* ------------------------------------------------------------ the USB thread */
static VOID PortChanged(ULONG h, ULONG p, BOOLEAN Connected)
{
    PUSB_HC hc = Controllers[h];
    int old = PortDisk[h][p];
    if (old >= 0) {
        USB_DISK *d = &Disks[old];
        ExAcquireFastMutex(&UsbLock);
        d->Present = FALSE;
        d->MediaKnown = FALSE;
        WCHAR letter = d->Letter;
        d->Letter = 0;
        ExReleaseFastMutex(&UsbLock);
        PortDisk[h][p] = -1;
        IoMediaChanged(d->Device);
        if (letter) IoDeleteDriveLetter(letter);
        DbgPrint("usb: %s port %u: UsbDisk%u (%c:) was unplugged\n", hc->Name, p + 1, d->Number, letter ? (CHAR)letter : '-');
    }
    if (!Connected) return;
    KeSleepMs(150);                                   /* let the plug settle */
    ExAcquireFastMutex(&UsbLock);
    int n = Attach(h, p);
    ExReleaseFastMutex(&UsbLock);
    PortTried[h][p] = TRUE;
    if (n < 0) return;
    PortDisk[h][p] = (CHAR)n;
    USB_DISK *d = &Disks[n];
    IoMediaChanged(d->Device);
    WCHAR l = IoFreeDriveLetter('D');
    if (!l) return;
    WCHAR name[32];
    CHAR a[32];
    _snprintf(a, sizeof(a), "\\Device\\UsbDisk%u", n);
    RtlAnsiToUnicode(name, ARRAYSIZE(name), a);
    d->Letter = l;
    IoAssignDriveLetter(l, name);
}

static VOID UsbThread(PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    PCI_DEVICE_INFO *pci = ExAllocatePoolWithTag(NonPagedPool, sizeof(PCI_DEVICE_INFO) * 64, 'bsU ');
    if (!pci) PsTerminateSystemThread(STATUS_INSUFFICIENT_RESOURCES);
    ULONG n = HalPciEnumerate(pci, 64);
    /* EHCI before its companions; xHCI isn't supported yet */
    for (int pass = 0; pass < 2; pass++)
        for (ULONG i = 0; i < n && ControllerCount < MAX_HC; i++) {
            if (pci[i].ClassCode != 0x0C || pci[i].SubClass != 0x03) continue;
            UCHAR pi = pci[i].ProgIf;
            PUSB_HC hc = NULL;
            if (pass == 0 && pi == 0x20) hc = EhciStart(&pci[i]);
            else if (pass == 1 && pi == 0x10) hc = OhciStart(&pci[i]);
            else if (pass == 1 && pi == 0x30) DbgPrint("usb: USB 3.0 (xHCI) controller %04x:%04x: not supported yet\n", pci[i].VendorId, pci[i].DeviceId);
            else if (pass == 1 && pi == 0x00) DbgPrint("usb: UHCI controller %04x:%04x: not supported yet\n", pci[i].VendorId, pci[i].DeviceId);
            if (hc) Controllers[ControllerCount++] = hc;
        }
    ExFreePool(pci);
    if (!ControllerCount) {
        DbgPrint("usb: no USB controller to use\n");
        PsTerminateSystemThread(STATUS_SUCCESS);
    }
    for (;;) {
        for (ULONG h = 0; h < ControllerCount; h++) {
            PUSB_HC hc = Controllers[h];
            for (ULONG p = 0; p < MIN(hc->Ports, 16u); p++) {
                BOOLEAN changed;
                ExAcquireFastMutex(&UsbLock);
                BOOLEAN connected = hc->PortConnected(hc, p, &changed);
                ExReleaseFastMutex(&UsbLock);
                if (changed) PortTried[h][p] = FALSE;
                if (changed && PortDisk[h][p] >= 0) PortChanged(h, p, connected);
                else if (connected && PortDisk[h][p] < 0 && !PortTried[h][p]) PortChanged(h, p, TRUE);
                else if (!connected && PortDisk[h][p] >= 0) PortChanged(h, p, FALSE);
            }
        }
        KeSleepMs(500);
    }
}

NTSTATUS UsbDriverEntry(PDRIVER_OBJECT Drv, PUNICODE_STRING Reg)
{
    UNREFERENCED_PARAMETER(Reg);
    UsbDriver = Drv;
    for (int i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++) Drv->MajorFunction[i] = UsbDispatch;
    ExInitializeFastMutex(&UsbLock);
    for (int h = 0; h < MAX_HC; h++) for (int p = 0; p < 16; p++) PortDisk[h][p] = -1;
    Scratch = MmAllocateContiguousMemory(0x1000, 0xFFFFFFFFull);
    if (!Scratch) return STATUS_INSUFFICIENT_RESOURCES;
    /* everything else happens on the USB thread, so a slow or odd controller never holds up start-up */
    return PsCreateSystemThread(NULL, UsbThread, NULL, 9, "Usb");
}
