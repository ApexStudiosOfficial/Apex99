/*
 * usbstor.c - USB mass storage (usbstor + disk in NT): USB sticks, card readers and USB hard disks
 * on any controller and behind hubs (the bus is usb.c, Milestone 23).
 *
 * A drive is spoken to with the Bulk-Only Transport (SCSI commands wrapped in CBW/CSW packets).
 * Each drive becomes \Device\UsbDisk<n> and gets the next free drive letter; pulling it out takes
 * the letter away again. A partitioned stick (MBR or GPT) shows its first partition, like Windows.
 */
#include "usb.h"

#define MAX_DISKS  8

typedef struct _USB_DISK {
    BOOLEAN Present, MediaKnown, WriteProtected, Changed;
    BOOLEAN NeedLetter, Gone;          /* the USB thread gives or takes the letter (outside UsbLock) */
    PUSB_DEVICE Dev;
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
static USB_DISK Disks[MAX_DISKS];
#define Scratch UsbScratch

static NTSTATUS ClearHalt(USB_DISK *d, UCHAR Ep)
{
    if (Ep & 0x80) d->ToggleIn = 0; else d->ToggleOut = 0;
    return UsbClearHalt(d->Dev, Ep);
}

static VOID ResetRecovery(USB_DISK *d)
{
    UsbRequest(d->Dev, 0x21, 0xFF /* Bulk-Only Mass Storage Reset */, 0, d->Interface, NULL, 0, NULL);
    KeSleepMs(10);
    ClearHalt(d, d->EpIn);
    ClearHalt(d, d->EpOut);
}

/* ------------------------------------------------------------ Bulk-Only Transport */
#define BOT_FAILED ((NTSTATUS)0xC0010005)          /* the command ran but failed: ask for sense data */

static NTSTATUS Bot(USB_DISK *d, const UCHAR *Cdb, UCHAR CdbLen, PVOID Data, ULONG Length, BOOLEAN In, PULONG Got)
{
    PUSB_HC hc = d->Dev->Hc;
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
    NTSTATUS st = hc->Bulk(hc, d->Dev, d->EpOut, d->MpsOut, &d->ToggleOut, cbw, 31, NULL, 2000);
    if (!NT_SUCCESS(st)) {
        if (st == STATUS_USB_STALL) ClearHalt(d, d->EpOut);
        ResetRecovery(d);
        return st;
    }
    if (Length) {
        UCHAR ep = In ? d->EpIn : d->EpOut;
        st = hc->Bulk(hc, d->Dev, ep, In ? d->MpsIn : d->MpsOut, In ? &d->ToggleIn : &d->ToggleOut, Data, Length, &got, 10000);
        if (st == STATUS_USB_STALL) ClearHalt(d, ep);
        else if (!NT_SUCCESS(st)) { ResetRecovery(d); return st; }
    }
    ULONG cg = 0;
    st = hc->Bulk(hc, d->Dev, d->EpIn, d->MpsIn, &d->ToggleIn, csw, 13, &cg, 5000);
    if (st == STATUS_USB_STALL) {
        ClearHalt(d, d->EpIn);
        st = hc->Bulk(hc, d->Dev, d->EpIn, d->MpsIn, &d->ToggleIn, csw, 13, &cg, 5000);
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

/* sectors of the whole medium, for the partition table (UsbLock held) */
static NTSTATUS MediaReadSector(PVOID Ctx, ULONGLONG Lba, ULONG Count, PVOID Buf)
{
    USB_DISK *d = Ctx;
    UCHAR cdb[10] = { 0x28, 0, (UCHAR)(Lba >> 24), (UCHAR)(Lba >> 16), (UCHAR)(Lba >> 8), (UCHAR)Lba, 0, (UCHAR)(Count >> 8), (UCHAR)Count, 0 };
    ULONG got;
    NTSTATUS st = Scsi(d, cdb, 10, Scratch + 0x800, Count * 512, TRUE, &got);
    if (NT_SUCCESS(st) && got < Count * 512) st = STATUS_IO_DEVICE_ERROR;
    if (NT_SUCCESS(st)) memcpy(Buf, Scratch + 0x800, Count * 512);
    return st;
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
    IoFindVolumeOnMediaEx(MediaReadSector, d, d->MediaSectors, &d->StartLba, &d->Sectors);   /* MBR or GPT (Milestone 23) */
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
static BOOLEAN ParseConfig(PUSB_DEVICE Dev, USB_DISK *d)
{
    /* mass storage, SCSI (6) or SFF-8070i (5) or ATAPI (2) command set, Bulk-Only Transport */
    PUCHAR itf = UsbFindInterface(Dev, 0x08, 0x06, 0x50);
    if (!itf) itf = UsbFindInterface(Dev, 0x08, 0x05, 0x50);
    if (!itf) itf = UsbFindInterface(Dev, 0x08, 0x02, 0x50);
    if (!itf) return FALSE;
    PUCHAR in = UsbFindEndpoint(Dev, itf, 2, TRUE), out = UsbFindEndpoint(Dev, itf, 2, FALSE);
    if (!in || !out) return FALSE;
    d->Interface = itf[2];
    d->EpIn = in[2]; d->MpsIn = in[4] | ((in[5] & 7) << 8);
    d->EpOut = out[2]; d->MpsOut = out[4] | ((out[5] & 7) << 8);
    return TRUE;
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
        if (d->Present || d->Gone) continue;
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

static BOOLEAN UsbStorWants(PUSB_DEVICE Dev)
{
    USB_DISK probe;
    return ParseConfig(Dev, &probe);
}

/* configured (UsbLock held) */
static NTSTATUS UsbStorAttach(PUSB_DEVICE Dev)
{
    USB_DISK *d = NewDisk();
    if (!d) return STATUS_INSUFFICIENT_RESOURCES;
    PDEVICE_OBJECT keep = d->Device;
    ULONG num = d->Number;
    memset(d, 0, sizeof(*d));
    d->Device = keep;
    d->Number = num;
    d->Dev = Dev;
    ParseConfig(Dev, d);
    d->BlockSize = 512;
    Dev->DriverData = d;
    /* INQUIRY: vendor and product */
    ULONG got;
    UCHAR inq[6] = { 0x12, 0, 0, 0, 36, 0 };
    if (NT_SUCCESS(Scsi(d, inq, 6, Scratch, 36, TRUE, &got)) && got >= 32) {
        CHAR v[12], p[20];
        TrimCopy(v, Scratch + 8, 8);
        TrimCopy(p, Scratch + 16, 16);
        _snprintf(d->Model, sizeof(d->Model), "%s%s%s", v, v[0] ? " " : "", p);
    } else _snprintf(d->Model, sizeof(d->Model), "USB drive %04x:%04x", Dev->Vid, Dev->Pid);
    _snprintf(d->Device->Description, sizeof(d->Device->Description), "%s", d->Model);
    d->Present = TRUE;
    /* many drives need a moment (and report "medium changed" first) */
    for (int i = 0; i < 10 && !NT_SUCCESS(CheckMedia(d)); i++) KeSleepMs(100);
    d->Changed = FALSE;
    d->NeedLetter = TRUE;
    static PCSTR const speeds[] = { "full", "low", "high", "super" };
    DbgPrint("usb: %s port %u: %s (%04x:%04x, %s speed) is UsbDisk%u\n", Dev->Hc->Name, Dev->Port + 1, d->Model, Dev->Vid, Dev->Pid,
             speeds[Dev->Speed & 3], d->Number);
    return STATUS_SUCCESS;
}

static VOID UsbStorDetach(PUSB_DEVICE Dev)
{
    USB_DISK *d = Dev->DriverData;
    if (!d) return;
    d->Present = FALSE;
    d->MediaKnown = FALSE;
    d->NeedLetter = FALSE;
    d->Gone = TRUE;                    /* the letter goes on the USB thread, outside the lock */
    d->Dev = NULL;
}

/* the USB thread, without UsbLock: letters for new drives, away for unplugged ones */
VOID UsbStorService(VOID)
{
    for (ULONG i = 0; i < MAX_DISKS; i++) {
        USB_DISK *d = &Disks[i];
        if (d->Gone) {
            WCHAR letter = d->Letter;
            d->Letter = 0;
            IoMediaChanged(d->Device);
            if (letter) IoDeleteDriveLetter(letter);
            DbgPrint("usb: UsbDisk%u (%c:) was unplugged\n", d->Number, letter ? (CHAR)letter : '-');
            d->Gone = FALSE;
        }
        if (d->NeedLetter && d->Present) {
            d->NeedLetter = FALSE;
            IoMediaChanged(d->Device);
            WCHAR l = IoFreeDriveLetter('D');
            if (!l) continue;
            WCHAR name[32];
            CHAR a[32];
            _snprintf(a, sizeof(a), "\\Device\\UsbDisk%u", i);
            RtlAnsiToUnicode(name, ARRAYSIZE(name), a);
            d->Letter = l;
            IoAssignDriveLetter(l, name);
        }
    }
}

const USB_CLASS UsbStorClass = { "Mass storage", UsbStorWants, UsbStorAttach, UsbStorDetach };

VOID UsbStorInitialize(PDRIVER_OBJECT Driver)
{
    UsbDriver = Driver;
    for (int i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++) Driver->MajorFunction[i] = UsbDispatch;
}
