/*
 * atapi.c - IDE/ATA storage driver (the counterpart of NT's atapi.sys +
 * disk.sys + partmgr), using PIO with polling.
 *
 *   ATA hard disks   \Device\Harddisk<n>\Partition0   (whole disk)
 *                    \Device\HarddiskVolume<v>        (one per MBR partition)
 *                    \Device\Harddisk<n>\Partition<p> -> symbolic link to the volume
 *   ATAPI CD/DVD     \Device\CdRom<n>
 *   ATAPI removable  \Device\Removable<n>  (Iomega Zip, LS-120 SuperDisk...: SCSI-style
 *                    disks with 512-byte sectors whose medium can be swapped)
 *
 * Drive letters: the first hard disk partition gets C:, CD drives follow, then
 * removable drives.
 */
#include "../../kernel/inc/apex.h"

#define ATA_REG_DATA        0
#define ATA_REG_ERROR       1
#define ATA_REG_FEATURES    1
#define ATA_REG_SECCOUNT    2
#define ATA_REG_LBA0        3
#define ATA_REG_LBA1        4
#define ATA_REG_LBA2        5
#define ATA_REG_DRIVE       6
#define ATA_REG_STATUS      7
#define ATA_REG_COMMAND     7

#define ATA_SR_ERR  0x01
#define ATA_SR_DRQ  0x08
#define ATA_SR_DF   0x20
#define ATA_SR_BSY  0x80

#define ATA_CMD_READ_PIO        0x20
#define ATA_CMD_READ_PIO_EXT    0x24
#define ATA_CMD_WRITE_PIO       0x30
#define ATA_CMD_WRITE_PIO_EXT   0x34
#define ATA_CMD_FLUSH           0xE7
#define ATA_CMD_FLUSH_EXT       0xEA
#define ATA_CMD_PACKET          0xA0
#define ATA_CMD_IDENTIFY_PACKET 0xA1
#define ATA_CMD_IDENTIFY        0xEC

typedef struct _ATA_CHANNEL {
    USHORT Base, Ctrl;
    FAST_MUTEX Lock;
    /* a disk or CD drive behind another controller (AHCI, NVMe: Milestones 23, 37): its transfers */
    PVOID Port;
    NTSTATUS (*Transfer)(PVOID Port, BOOLEAN Write, ULONGLONG Lba, ULONG Count, PUCHAR Buf);
    NTSTATUS (*Packet)(PVOID Port, UCHAR *Cdb, PUCHAR Buf, ULONG MaxBytes, PULONG Got, BOOLEAN Write);
} ATA_CHANNEL;

typedef enum { AtaDisk, AtaCdRom, AtaVolume, AtaRemovable } ATA_KIND;

typedef struct _ATA_EXTENSION {
    ATA_KIND Kind;
    ATA_CHANNEL *Channel;
    UCHAR Slave;
    BOOLEAN Lba48;
    ULONGLONG Sectors;              /* in device sectors */
    ULONG SectorSize;
    ULONG Number;                   /* disk / cdrom number */
    CHAR Model[44];
    /* volumes */
    PDEVICE_OBJECT Disk;            /* parent disk device */
    ULONGLONG StartLba;
    ULONG PartitionNumber;
    UCHAR PartitionType;            /* the MBR's type byte (0xEF: an EFI system partition, no letter) */
    /* removable: the volume on the medium in the drive (StartLba above), the whole medium */
    ULONGLONG MediaSectors;
    BOOLEAN MediaKnown, WriteProtected;
    BOOLEAN DiscChanged;            /* CD-ROM: the drive said UNIT ATTENTION (a new disc) since the last check */
    BOOLEAN DiscEmpty;              /* CD-ROM: the last check found no disc */
    PUCHAR RamImage;                /* CD-ROM: the disc image the boot manager read into memory (a USB boot) */
} ATA_EXTENSION, *PATA_EXTENSION;

VOID AhciScan(VOID);
VOID NvmeScan(VOID);
static ATA_CHANNEL AtaChannels[2] = { { 0x1F0, 0x3F6 }, { 0x170, 0x376 } };
static ATA_CHANNEL AtaRamChannel;    /* the RAM disc's lock (it has no ports) */
static PDRIVER_OBJECT AtaDriver;
static PDEVICE_OBJECT AtaDisks[4], AtaCdRoms[4], AtaRemovables[4];
static ULONG AtaDiskCount, AtaCdRomCount, AtaVolumeCount, AtaRemovableCount;

/* ------------------------------------------------------------ low level */
static inline UCHAR AtaIn(ATA_CHANNEL *c, ULONG r) { return READ_PORT_UCHAR(c->Base + r); }
static inline VOID AtaOut(ATA_CHANNEL *c, ULONG r, UCHAR v) { WRITE_PORT_UCHAR(c->Base + r, v); }
static inline VOID AtaDelay(ATA_CHANNEL *c) { for (int i = 0; i < 4; i++) (void)READ_PORT_UCHAR(c->Ctrl); }

static BOOLEAN AtaWaitNotBusy(ATA_CHANNEL *c, ULONG TimeoutMs)
{
    ULONGLONG end = KeQueryTickCount() + TimeoutMs;
    for (ULONG spin = 0;; spin++) {
        UCHAR s = READ_PORT_UCHAR(c->Ctrl);
        if (s == 0xFF) return FALSE;
        if (!(s & ATA_SR_BSY)) return TRUE;
        if (spin > 1000) {
            if (KeQueryTickCount() > end) return FALSE;
            if ((spin & 0x3F) == 0) KeYieldExecution();
        }
    }
}

/* wait for DRQ after BSY clears; returns status or 0xFF on timeout */
static UCHAR AtaWaitDrq(ATA_CHANNEL *c)
{
    if (!AtaWaitNotBusy(c, 5000)) return 0xFF;
    ULONGLONG end = KeQueryTickCount() + 5000;
    for (ULONG spin = 0;; spin++) {
        UCHAR s = AtaIn(c, ATA_REG_STATUS);
        if (s & (ATA_SR_ERR | ATA_SR_DF)) return s;
        if (s & ATA_SR_DRQ) return s;
        if (spin > 1000 && KeQueryTickCount() > end) return 0xFF;
    }
}

static VOID AtaSelect(ATA_CHANNEL *c, UCHAR Slave, UCHAR LbaHigh4)
{
    AtaOut(c, ATA_REG_DRIVE, 0xE0 | (Slave << 4) | (LbaHigh4 & 0x0F));
    AtaDelay(c);
}

static VOID AtaReadIdentify(ATA_CHANNEL *c, USHORT *Id)
{
    for (int i = 0; i < 256; i++) Id[i] = READ_PORT_USHORT(c->Base);
}

static VOID AtaModelString(USHORT *Id, PCHAR Out)
{
    for (int i = 0; i < 20; i++) {
        Out[i * 2] = (CHAR)(Id[27 + i] >> 8);
        Out[i * 2 + 1] = (CHAR)(Id[27 + i] & 0xFF);
    }
    Out[40] = 0;
    for (int i = 39; i >= 0 && (Out[i] == ' ' || Out[i] == 0); i--) Out[i] = 0;
}

/* returns 0 none, 1 ATA, 2 ATAPI */
static int AtaIdentify(ATA_CHANNEL *c, UCHAR Slave, USHORT *Id)
{
    AtaSelect(c, Slave, 0);
    if (AtaIn(c, ATA_REG_STATUS) == 0xFF) return 0;      /* floating bus */
    AtaOut(c, ATA_REG_SECCOUNT, 0);
    AtaOut(c, ATA_REG_LBA0, 0);
    AtaOut(c, ATA_REG_LBA1, 0);
    AtaOut(c, ATA_REG_LBA2, 0);
    AtaOut(c, ATA_REG_COMMAND, ATA_CMD_IDENTIFY);
    AtaDelay(c);
    if (AtaIn(c, ATA_REG_STATUS) == 0) return 0;
    if (!AtaWaitNotBusy(c, 1000)) return 0;
    UCHAR mid = AtaIn(c, ATA_REG_LBA1), hi = AtaIn(c, ATA_REG_LBA2);
    if ((mid == 0x14 && hi == 0xEB) || (mid == 0x69 && hi == 0x96)) {
        AtaOut(c, ATA_REG_COMMAND, ATA_CMD_IDENTIFY_PACKET);
        AtaDelay(c);
        UCHAR s = AtaWaitDrq(c);
        if (s == 0xFF || (s & ATA_SR_ERR)) return 0;
        AtaReadIdentify(c, Id);
        return 2;
    }
    if (mid || hi) return 0;                             /* SATA or unknown */
    UCHAR s = AtaWaitDrq(c);
    if (s == 0xFF || (s & ATA_SR_ERR)) return 0;
    AtaReadIdentify(c, Id);
    return 1;
}

static NTSTATUS AtaPioTransfer(PATA_EXTENSION x, BOOLEAN Write, ULONGLONG Lba, ULONG Count, PUCHAR Buf)
{
    ATA_CHANNEL *c = x->Channel;
    if (c->Transfer) return c->Transfer(c->Port, Write, Lba, Count, Buf);      /* AHCI, NVMe */
    while (Count) {
        ULONG n = MIN(Count, x->Lba48 ? 256u : 256u);
        BOOLEAN ext = x->Lba48 && (Lba + n > 0x0FFFFFFF);
        if (!AtaWaitNotBusy(c, 5000)) return STATUS_IO_DEVICE_ERROR;
        if (ext) {
            AtaSelect(c, x->Slave, 0);
            AtaOut(c, ATA_REG_SECCOUNT, (UCHAR)((n >> 8) & 0xFF));
            AtaOut(c, ATA_REG_LBA0, (UCHAR)(Lba >> 24));
            AtaOut(c, ATA_REG_LBA1, (UCHAR)(Lba >> 32));
            AtaOut(c, ATA_REG_LBA2, (UCHAR)(Lba >> 40));
            AtaOut(c, ATA_REG_SECCOUNT, (UCHAR)(n & 0xFF));
            AtaOut(c, ATA_REG_LBA0, (UCHAR)Lba);
            AtaOut(c, ATA_REG_LBA1, (UCHAR)(Lba >> 8));
            AtaOut(c, ATA_REG_LBA2, (UCHAR)(Lba >> 16));
            AtaOut(c, ATA_REG_COMMAND, Write ? ATA_CMD_WRITE_PIO_EXT : ATA_CMD_READ_PIO_EXT);
        } else {
            AtaSelect(c, x->Slave, (UCHAR)(Lba >> 24));
            AtaOut(c, ATA_REG_SECCOUNT, (UCHAR)(n & 0xFF));         /* 0 means 256 */
            AtaOut(c, ATA_REG_LBA0, (UCHAR)Lba);
            AtaOut(c, ATA_REG_LBA1, (UCHAR)(Lba >> 8));
            AtaOut(c, ATA_REG_LBA2, (UCHAR)(Lba >> 16));
            AtaOut(c, ATA_REG_COMMAND, Write ? ATA_CMD_WRITE_PIO : ATA_CMD_READ_PIO);
        }
        AtaDelay(c);
        for (ULONG i = 0; i < n; i++) {
            UCHAR s = AtaWaitDrq(c);
            if (s == 0xFF || (s & (ATA_SR_ERR | ATA_SR_DF)) || !(s & ATA_SR_DRQ)) {
                DbgPrint("atapi: %s error at LBA %u, status %02x error %02x\n", Write ? "write" : "read",
                         (ULONG)(Lba + i), s, AtaIn(c, ATA_REG_ERROR));
                return STATUS_IO_DEVICE_ERROR;
            }
            PUSHORT w = (PUSHORT)(Buf + i * 512);
            if (Write) {
                for (int k = 0; k < 256; k++) WRITE_PORT_USHORT(c->Base, w[k]);
            } else {
                __asm__ volatile("rep insw" : "+D"(w) : "d"(c->Base), "c"(256) : "memory");
            }
        }
        if (Write) {
            AtaWaitNotBusy(c, 5000);
            AtaOut(c, ATA_REG_COMMAND, ext ? ATA_CMD_FLUSH_EXT : ATA_CMD_FLUSH);
            AtaDelay(c);
            if (!AtaWaitNotBusy(c, 10000)) return STATUS_IO_DEVICE_ERROR;
        }
        Lba += n;
        Buf += n * 512;
        Count -= n;
    }
    return STATUS_SUCCESS;
}

/* one ATAPI command; data goes in (Write = FALSE) or out. Sense keys: 2 not ready, 6 unit attention, 7 protected */
static NTSTATUS AtapiPacketEx(PATA_EXTENSION x, UCHAR *Packet, PUCHAR Buf, ULONG MaxBytes, PULONG Got, BOOLEAN Write)
{
    ATA_CHANNEL *c = x->Channel;
    if (Got) *Got = 0;
    if (c->Packet) {                                       /* a SATA DVD drive (AHCI) */
        NTSTATUS st = c->Packet(c->Port, Packet, Buf, MaxBytes, Got, Write);
        if (st == STATUS_VERIFY_REQUIRED) x->DiscChanged = TRUE;
        return st;
    }
    if (!AtaWaitNotBusy(c, 5000)) return STATUS_IO_DEVICE_ERROR;
    AtaOut(c, ATA_REG_DRIVE, 0xA0 | (x->Slave << 4));
    AtaDelay(c);
    AtaOut(c, ATA_REG_FEATURES, 0);                       /* PIO */
    AtaOut(c, ATA_REG_LBA1, 2048 & 0xFF);
    AtaOut(c, ATA_REG_LBA2, 2048 >> 8);
    AtaOut(c, ATA_REG_COMMAND, ATA_CMD_PACKET);
    AtaDelay(c);
    UCHAR s = AtaWaitDrq(c);
    if (s == 0xFF || (s & ATA_SR_ERR)) return STATUS_IO_DEVICE_ERROR;
    for (int i = 0; i < 6; i++)
        WRITE_PORT_USHORT(c->Base, Packet[i * 2] | (Packet[i * 2 + 1] << 8));
    ULONG total = 0;
    for (;;) {
        AtaDelay(c);
        if (!AtaWaitNotBusy(c, 10000)) return STATUS_IO_DEVICE_ERROR;
        s = AtaIn(c, ATA_REG_STATUS);
        if (s & ATA_SR_ERR) {
            UCHAR sense = AtaIn(c, ATA_REG_ERROR) >> 4;
            if (sense == 6) x->DiscChanged = TRUE;           /* remembered even when a retry hides it */
            return sense == 2 ? STATUS_NO_MEDIA_IN_DEVICE : sense == 6 ? STATUS_VERIFY_REQUIRED
                 : sense == 7 ? STATUS_MEDIA_WRITE_PROTECTED : STATUS_IO_DEVICE_ERROR;
        }
        if (!(s & ATA_SR_DRQ)) break;
        ULONG bytes = AtaIn(c, ATA_REG_LBA1) | (AtaIn(c, ATA_REG_LBA2) << 8);
        if (!bytes) bytes = 2;
        for (ULONG k = 0; k < bytes / 2; k++) {
            if (Write) {
                USHORT w = total + 1 < MaxBytes ? (USHORT)(Buf[total] | (Buf[total + 1] << 8)) : 0;
                WRITE_PORT_USHORT(c->Base, w);
            } else {
                USHORT w = READ_PORT_USHORT(c->Base);
                if (total + 1 < MaxBytes) { Buf[total] = (UCHAR)w; Buf[total + 1] = (UCHAR)(w >> 8); }
            }
            total += 2;
        }
    }
    if (Got) *Got = MIN(total, MaxBytes);
    return STATUS_SUCCESS;
}

static NTSTATUS AtapiPacket(PATA_EXTENSION x, UCHAR *Packet, PUCHAR Buf, ULONG MaxBytes, PULONG Got)
{
    return AtapiPacketEx(x, Packet, Buf, MaxBytes, Got, FALSE);
}

/* REQUEST SENSE: reading the sense data clears a pending UNIT ATTENTION (some drives keep
   failing every command with it until the sense is read) */
static VOID AtapiClearSense(PATA_EXTENSION x)
{
    UCHAR pkt[12] = { 0x03, 0, 0, 0, 18, 0, 0, 0, 0, 0, 0, 0 }, sense[18];
    ULONG got;
    AtapiPacket(x, pkt, sense, sizeof(sense), &got);
}

static NTSTATUS AtapiRead(PATA_EXTENSION x, ULONG Lba, ULONG Count, PUCHAR Buf)
{
    while (Count) {
        ULONG n = MIN(Count, 16u);
        UCHAR pkt[12] = { 0x28, 0, (UCHAR)(Lba >> 24), (UCHAR)(Lba >> 16), (UCHAR)(Lba >> 8), (UCHAR)Lba,
                          0, (UCHAR)(n >> 8), (UCHAR)n, 0, 0, 0 };
        ULONG got;
        NTSTATUS st = AtapiPacket(x, pkt, Buf, n * 2048, &got);
        /* the first commands after a media change report NOT READY (the tray is closing) and then
           UNIT ATTENTION: keep asking for a moment before giving up */
        for (int tries = 0; !NT_SUCCESS(st) && tries < 12; tries++) {
            if (st != STATUS_VERIFY_REQUIRED && st != STATUS_NO_MEDIA_IN_DEVICE && tries) break;
            if (st == STATUS_NO_MEDIA_IN_DEVICE) KeSleepMs(100);
            else AtapiClearSense(x);
            st = AtapiPacket(x, pkt, Buf, n * 2048, &got);
        }
        if (!NT_SUCCESS(st)) return st;
        if (got < n * 2048) return STATUS_IO_DEVICE_ERROR;
        Lba += n;
        Buf += n * 2048;
        Count -= n;
    }
    return STATUS_SUCCESS;
}

static VOID AtapiReadCapacity(PATA_EXTENSION x)
{
    UCHAR pkt[12] = { 0x25, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    UCHAR buf[8];
    ULONG got;
    x->Sectors = 0;
    for (int tries = 0; tries < 3; tries++) {
        if (NT_SUCCESS(AtapiPacket(x, pkt, buf, 8, &got)) && got == 8) {
            x->Sectors = (((ULONG)buf[0] << 24) | (buf[1] << 16) | (buf[2] << 8) | buf[3]) + 1;
            return;
        }
    }
}

/* a disc swapped since the last look? TEST UNIT READY: UNIT ATTENTION means a new disc (the file
   system and the cached sectors belong to the old one), NOT READY means none */
static NTSTATUS AtapiCheckVerify(PDEVICE_OBJECT Dev, PBOOLEAN Changed)
{
    PATA_EXTENSION x = Dev->DeviceExtension;
    UCHAR tur[12] = { 0 };
    NTSTATUS st = STATUS_SUCCESS;
    for (int i = 0; i < 4; i++) {                        /* a swap reads NOT READY, then UNIT ATTENTION, then ready */
        st = AtapiPacket(x, tur, NULL, 0, NULL);
        if (st != STATUS_VERIFY_REQUIRED && st != STATUS_NO_MEDIA_IN_DEVICE) break;
        if (st == STATUS_VERIFY_REQUIRED) AtapiClearSense(x);
        if (st == STATUS_NO_MEDIA_IN_DEVICE && i >= 1 && !x->DiscChanged) break;     /* really empty */
    }
    BOOLEAN empty = st == STATUS_NO_MEDIA_IN_DEVICE;
    *Changed = x->DiscChanged || empty != x->DiscEmpty;
    x->DiscChanged = FALSE;
    x->DiscEmpty = empty;
    if (*Changed) {
        DbgPrint("atapi: CdRom%u: %s\n", x->Number, empty ? "the disc was taken out" : "a new disc is in the drive");
        AtapiReadCapacity(x);
    }
    return empty ? STATUS_NO_MEDIA_IN_DEVICE : STATUS_SUCCESS;
}

/* ------------------------------------------------------------ removable ATAPI disks (Zip) */
static NTSTATUS RmTransfer(PATA_EXTENSION x, BOOLEAN Write, ULONG Lba, ULONG Count, PUCHAR Buf)
{
    while (Count) {
        ULONG n = MIN(Count, 64u);
        UCHAR pkt[12] = { Write ? 0x2A : 0x28, 0, (UCHAR)(Lba >> 24), (UCHAR)(Lba >> 16), (UCHAR)(Lba >> 8), (UCHAR)Lba,
                          0, (UCHAR)(n >> 8), (UCHAR)n, 0, 0, 0 };
        ULONG got;
        NTSTATUS st = AtapiPacketEx(x, pkt, Buf, n * 512, &got, Write);
        if (!NT_SUCCESS(st)) return st;
        if (got < n * 512) return STATUS_IO_DEVICE_ERROR;
        Lba += n; Buf += n * 512; Count -= n;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS RmReadSector(PVOID Context, ULONGLONG Lba, ULONG Count, PVOID Buffer)
{
    return RmTransfer(Context, FALSE, (ULONG)Lba, Count, Buffer);
}

/* is there a disk, and is it the one we know? (called with the channel lock held) */
static NTSTATUS RmCheckMedia(PDEVICE_OBJECT Dev)
{
    PATA_EXTENSION x = Dev->DeviceExtension;
    UCHAR tur[12] = { 0 };
    NTSTATUS st = STATUS_SUCCESS;
    for (int i = 0; i < 3; i++) {
        st = AtapiPacket(x, tur, NULL, 0, NULL);
        if (st != STATUS_VERIFY_REQUIRED) break;
        /* unit attention: a disk went in or out */
        if (x->MediaKnown) DbgPrint("atapi: the disk in Removable%u was changed\n", x->Number);
        x->MediaKnown = FALSE;
        IoMediaChanged(Dev);
    }
    if (!NT_SUCCESS(st)) {
        if (x->MediaKnown) IoMediaChanged(Dev);
        x->MediaKnown = FALSE;
        return st == STATUS_VERIFY_REQUIRED || st == STATUS_IO_DEVICE_ERROR ? STATUS_NO_MEDIA_IN_DEVICE : st;
    }
    if (x->MediaKnown) return STATUS_SUCCESS;
    UCHAR cap[12] = { 0x25, 0 }, buf[8];
    ULONG got;
    st = AtapiPacket(x, cap, buf, 8, &got);
    if (!NT_SUCCESS(st) || got < 8) return STATUS_NO_MEDIA_IN_DEVICE;
    ULONG block = ((ULONG)buf[4] << 24) | (buf[5] << 16) | (buf[6] << 8) | buf[7];
    if (block != 512) { DbgPrint("atapi: Removable%u: %u-byte sectors are not supported\n", x->Number, block); return STATUS_NOT_SUPPORTED; }
    x->MediaSectors = (((ULONG)buf[0] << 24) | (buf[1] << 16) | (buf[2] << 8) | buf[3]) + 1ull;
    /* MODE SENSE(10), header: byte 3 bit 7 = write protected */
    UCHAR ms[12] = { 0x5A, 0, 0x3F, 0, 0, 0, 0, 0, 8, 0, 0, 0 }, hdr[8] = { 0 };
    x->WriteProtected = NT_SUCCESS(AtapiPacket(x, ms, hdr, 8, &got)) && got >= 4 && (hdr[3] & 0x80);
    UCHAR *s0 = ExAllocatePoolWithTag(NonPagedPool, 512, 'mRtA');
    if (!s0) return STATUS_INSUFFICIENT_RESOURCES;
    st = RmTransfer(x, FALSE, 0, 1, s0);
    if (NT_SUCCESS(st)) {
        IoFindVolumeOnMediaEx(RmReadSector, x, x->MediaSectors, &x->StartLba, &x->Sectors);   /* GPT too (Milestone 38) */
        x->MediaKnown = TRUE;
        DbgPrint("atapi: Removable%u: %u MB disk%s, volume at sector %u\n", x->Number, (ULONG)(x->MediaSectors / 2048),
                 x->WriteProtected ? " (write-protected)" : "", (ULONG)x->StartLba);
    }
    ExFreePool(s0);
    return st;
}

static NTSTATUS RmIo(PDEVICE_OBJECT Dev, BOOLEAN Write, ULONGLONG Lba, ULONG Count, PUCHAR Buf)
{
    PATA_EXTENSION x = Dev->DeviceExtension;
    NTSTATUS st = RmCheckMedia(Dev);
    if (!NT_SUCCESS(st)) return st;
    if (Lba + Count > x->Sectors) return STATUS_END_OF_FILE;
    if (Write && x->WriteProtected) return STATUS_MEDIA_WRITE_PROTECTED;
    st = RmTransfer(x, Write, (ULONG)(x->StartLba + Lba), Count, Buf);
    if (st == STATUS_VERIFY_REQUIRED || st == STATUS_NO_MEDIA_IN_DEVICE) {
        x->MediaKnown = FALSE;                  /* swapped under us: make the file system look again */
        IoMediaChanged(Dev);
        st = STATUS_NO_MEDIA_IN_DEVICE;
    }
    return st;
}

/* ------------------------------------------------------------ dispatch */
static NTSTATUS AtaDoIo(PDEVICE_OBJECT Dev, BOOLEAN Write, ULONGLONG Offset, ULONG Length, PUCHAR Buf)
{
    PATA_EXTENSION x = Dev->DeviceExtension;
    ULONG ss = x->SectorSize;
    if ((Offset % ss) || (Length % ss)) return STATUS_INVALID_PARAMETER;
    ULONGLONG lba = Offset / ss;
    ULONG count = Length / ss;
    if (x->Kind == AtaVolume) {
        if (lba + count > x->Sectors) return STATUS_END_OF_FILE;
        return AtaDoIo(x->Disk, Write, (x->StartLba + lba) * 512, Length, Buf);
    }
    if (lba + count > x->Sectors && x->Kind == AtaDisk) return STATUS_END_OF_FILE;
    if (x->RamImage) {
        if (Write) return STATUS_MEDIA_WRITE_PROTECTED;
        if (lba + count > x->Sectors) return STATUS_END_OF_FILE;
        memcpy(Buf, x->RamImage + lba * ss, Length);
        return STATUS_SUCCESS;
    }
    NTSTATUS st;
    ExAcquireFastMutex(&x->Channel->Lock);
    if (x->Kind == AtaRemovable) st = RmIo(Dev, Write, lba, count, Buf);
    else if (x->Kind == AtaCdRom) st = Write ? STATUS_MEDIA_WRITE_PROTECTED : AtapiRead(x, (ULONG)lba, count, Buf);
    else st = AtaPioTransfer(x, Write, lba, count, Buf);
    ExReleaseFastMutex(&x->Channel->Lock);
    return st;
}

static NTSTATUS AtaDispatch(PDEVICE_OBJECT Dev, PIRP Irp)
{
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    PATA_EXTENSION x = Dev->DeviceExtension;
    NTSTATUS st = STATUS_SUCCESS;
    ULONG_PTR info = 0;
    switch (sp->MajorFunction) {
    case IRP_MJ_READ:
    case IRP_MJ_WRITE:
        st = AtaDoIo(Dev, sp->MajorFunction == IRP_MJ_WRITE, (ULONGLONG)sp->Parameters.Read.ByteOffset.QuadPart,
                     sp->Parameters.Read.Length, Irp->SystemBuffer);
        if (NT_SUCCESS(st)) info = sp->Parameters.Read.Length;
        break;
    case IRP_MJ_DEVICE_CONTROL:
        if (sp->Parameters.DeviceIoControl.IoControlCode == IOCTL_DISK_GET_LENGTH_INFO &&
            sp->Parameters.DeviceIoControl.OutputBufferLength >= 8) {
            if (x->Kind == AtaCdRom && !x->RamImage) AtapiReadCapacity(x);
            if (x->Kind == AtaRemovable) {
                ExAcquireFastMutex(&x->Channel->Lock);
                st = RmCheckMedia(Dev);
                ExReleaseFastMutex(&x->Channel->Lock);
            }
            *(PULONGLONG)Irp->UserBuffer = NT_SUCCESS(st) ? x->Sectors * x->SectorSize : 0;
            info = NT_SUCCESS(st) ? 8 : 0;
        } else if (sp->Parameters.DeviceIoControl.IoControlCode == IOCTL_STORAGE_CHECK_VERIFY && x->Kind == AtaCdRom) {
            if (x->RamImage) break;                        /* the same disc for as long as ApexOS runs */
            BOOLEAN changed = FALSE;
            ExAcquireFastMutex(&x->Channel->Lock);
            st = AtapiCheckVerify(Dev, &changed);
            ExReleaseFastMutex(&x->Channel->Lock);
            if (changed) IoMediaChanged(Dev);              /* forget the old disc's file system and sectors */
            if (NT_SUCCESS(st) && changed) st = STATUS_VERIFY_REQUIRED;
        } else {
            st = STATUS_INVALID_DEVICE_REQUEST;
        }
        break;
    case IRP_MJ_CREATE: case IRP_MJ_CLOSE: case IRP_MJ_CLEANUP: case IRP_MJ_FLUSH_BUFFERS:
        break;
    default:
        st = STATUS_INVALID_DEVICE_REQUEST;
    }
    Irp->IoStatus.Status = st;
    Irp->IoStatus.Information = info;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return st;
}

/* ------------------------------------------------------------ partitions
   Each MBR primary partition is a volume device, \Device\HarddiskVolumeN (N counts up and is
   never reused), with \Device\HarddiskD\PartitionP linking to it. Setup and Disk Management
   change the partition table while the system runs: a deleted partition's volume is marked
   gone (its I/O fails) and loses its drive letter; a new one gets the next volume number. */
#define ATA_MAX_VOLUMES 32
static PDEVICE_OBJECT AtaVolumes[ATA_MAX_VOLUMES];
static BOOLEAN AtaLettersAssigned;

static PDEVICE_OBJECT AtaFindVolume(ULONG Disk, ULONG Partition)
{
    for (ULONG i = 0; i < AtaVolumeCount; i++) {
        PATA_EXTENSION vx = AtaVolumes[i]->DeviceExtension;
        if (vx->Number == Disk && vx->PartitionNumber == Partition && vx->Sectors) return AtaVolumes[i];
    }
    return NULL;
}

static VOID AtaVolumeName(PDEVICE_OBJECT Vol, PWCHAR Out, ULONG Chars)
{
    CHAR a[48];
    for (ULONG i = 0; i < AtaVolumeCount; i++)
        if (AtaVolumes[i] == Vol) {
            _snprintf(a, sizeof(a), "\\Device\\HarddiskVolume%u", i + 1);
            RtlAnsiToUnicode(Out, Chars, a);
            return;
        }
    Out[0] = 0;
}

/* the drive letter that points at a volume, 0 if none */
static WCHAR AtaVolumeLetter(PDEVICE_OBJECT Vol)
{
    for (WCHAR l = 'C'; l <= 'Z'; l++) {
        WCHAR link[] = L"\\GLOBAL??\\X:", rem[8];
        link[10] = l;
        PVOID obj;
        if (!NT_SUCCESS(ObReferenceObjectByPath(link, &obj, rem, ARRAYSIZE(rem)))) continue;
        BOOLEAN me = obj == Vol;
        ObDereferenceObject(obj);
        if (me) return l;
    }
    return 0;
}

static PDEVICE_OBJECT AtaCreateVolume(PDEVICE_OBJECT Disk, ULONG Slot, ULONGLONG Start, ULONGLONG Count, UCHAR Type)
{
    PATA_EXTENSION dx = Disk->DeviceExtension;
    if (AtaVolumeCount >= ATA_MAX_VOLUMES) return NULL;
    WCHAR name[48], link[48];
    CHAR a[48];
    _snprintf(a, sizeof(a), "\\Device\\HarddiskVolume%u", AtaVolumeCount + 1);
    RtlAnsiToUnicode(name, ARRAYSIZE(name), a);
    PDEVICE_OBJECT vol;
    if (!NT_SUCCESS(IoCreateDevice(AtaDriver, sizeof(ATA_EXTENSION), name, FILE_DEVICE_DISK, 0, FALSE, &vol)))
        return NULL;
    AtaVolumes[AtaVolumeCount++] = vol;
    PATA_EXTENSION vx = vol->DeviceExtension;
    vx->Kind = AtaVolume;
    vx->Disk = Disk;
    vx->StartLba = Start;
    vx->Sectors = Count;
    vx->SectorSize = 512;
    vx->Number = dx->Number;
    vx->PartitionNumber = Slot;
    vx->PartitionType = Type;
    strcpy(vx->Model, dx->Model);
    vol->SectorSize = 512;
    IoAllocateVpb(vol);
    _snprintf(vol->Description, sizeof(vol->Description), "Disk %u partition %u (%u MB)", dx->Number, Slot, (ULONG)(Count / 2048));
    _snprintf(a, sizeof(a), "\\Device\\Harddisk%u\\Partition%u", dx->Number, Slot);
    RtlAnsiToUnicode(link, ARRAYSIZE(link), a);
    ObDeleteObjectName(link);
    ObCreateSymbolicLink(link, name);
    DbgPrint("atapi: disk %u partition %u type %02x, %u MB at LBA %u -> %S\n", dx->Number, Slot, Type, (ULONG)(Count / 2048), (ULONG)Start, name);
    return vol;
}

static NTSTATUS AtaReadSector(PVOID Ctx, ULONGLONG Lba, ULONG Count, PVOID Buf)
{
    return AtaDoIo((PDEVICE_OBJECT)Ctx, FALSE, Lba * 512, Count * 512, Buf);
}

/* MBR (primary and logical) and GPT partitions (Milestone 23) */
static VOID AtaScanPartitions(PDEVICE_OBJECT Disk)
{
    PATA_EXTENSION dx = Disk->DeviceExtension;
    IO_PARTITION p[IO_MAX_PARTITIONS];
    BOOLEAN gpt;
    ULONG n = IoReadPartitions(AtaReadSector, Disk, dx->Sectors, p, IO_MAX_PARTITIONS, &gpt);
    if (!n) { DbgPrint("atapi: disk %u has no partition table\n", dx->Number); return; }
    if (gpt) DbgPrint("atapi: disk %u is a GPT disk\n", dx->Number);
    for (ULONG i = 0; i < n; i++) {
        PDEVICE_OBJECT vol = AtaCreateVolume(Disk, p[i].Slot, p[i].Start, p[i].Count, p[i].Type);
        /* volumes that appear after startup get a letter straight away */
        if (vol && AtaLettersAssigned) {
            WCHAR name[48], l = IoFreeDriveLetter('C');
            AtaVolumeName(vol, name, ARRAYSIZE(name));
            if (l) IoAssignDriveLetter(l, name);
        }
    }
}

/* after \SystemRoot is known: the system's volume is C:, the others follow the CD drives */
VOID IoAssignHardDiskLetters(PCWSTR SystemVolume)
{
    WCHAR name[48];
    if (SystemVolume)
        for (ULONG i = 0; i < AtaVolumeCount; i++) {
            AtaVolumeName(AtaVolumes[i], name, ARRAYSIZE(name));
            if (!_wcsicmp(name, SystemVolume)) IoAssignDriveLetter('C', name);
        }
    for (ULONG i = 0; i < AtaVolumeCount; i++) {
        PATA_EXTENSION vx = AtaVolumes[i]->DeviceExtension;
        if (!vx->Sectors || AtaVolumeLetter(AtaVolumes[i])) continue;
        if (SystemVolume && vx->PartitionType == 0xEF) continue;    /* "System Reserved": hidden, like Windows' */
        WCHAR l = IoFreeDriveLetter('C');
        AtaVolumeName(AtaVolumes[i], name, ARRAYSIZE(name));
        if (l) IoAssignDriveLetter(l, name);
    }
    AtaLettersAssigned = TRUE;
}

static PDEVICE_OBJECT AtaDiskByNumber(ULONG Disk)
{
    return Disk < AtaDiskCount ? AtaDisks[Disk] : NULL;
}

NTSTATUS IoQueryDiskLayout(ULONG DiskNumber, DISK_LAYOUT *Out)
{
    PDEVICE_OBJECT disk = AtaDiskByNumber(DiskNumber);
    if (!disk) return STATUS_NO_SUCH_DEVICE;
    PATA_EXTENSION dx = disk->DeviceExtension;
    memset(Out, 0, sizeof(*Out));
    Out->Disk = DiskNumber;
    Out->Sectors = dx->Sectors;
    strcpy(Out->Model, dx->Model);
    UCHAR mbr[512];
    NTSTATUS st = AtaDoIo(disk, FALSE, 0, 512, mbr);
    if (!NT_SUCCESS(st)) return st;
    if (mbr[510] != 0x55 || mbr[511] != 0xAA) return STATUS_SUCCESS;
    Out->Initialized = TRUE;
    IO_PARTITION p[IO_MAX_PARTITIONS];
    BOOLEAN gpt;
    ULONG n = IoReadPartitions(AtaReadSector, disk, dx->Sectors, p, IO_MAX_PARTITIONS, &gpt);
    Out->Gpt = gpt;
    for (ULONG i = 0; i < n && Out->Count < ARRAYSIZE(Out->Partitions); i++) {
        DISK_PARTITION *d = &Out->Partitions[Out->Count++];
        d->Number = p[i].Slot;
        d->Type = p[i].Type;
        d->Active = p[i].Active;
        d->StartLba = p[i].Start;
        d->Sectors = p[i].Count;
        PDEVICE_OBJECT vol = AtaFindVolume(DiskNumber, p[i].Slot);
        if (vol) {
            AtaVolumeName(vol, d->DeviceName, ARRAYSIZE(d->DeviceName));
            d->Letter = AtaVolumeLetter(vol);
        }
    }
    /* in the order they lie on the disk */
    for (ULONG i = 1; i < Out->Count; i++)
        for (ULONG j = i; j > 0 && Out->Partitions[j].StartLba < Out->Partitions[j - 1].StartLba; j--) {
            DISK_PARTITION t = Out->Partitions[j];
            Out->Partitions[j] = Out->Partitions[j - 1];
            Out->Partitions[j - 1] = t;
        }
    return STATUS_SUCCESS;
}

static NTSTATUS AtaWriteMbr(PDEVICE_OBJECT Disk, PUCHAR Mbr)
{
    NTSTATUS st = AtaDoIo(Disk, TRUE, 0, 512, Mbr);
    CcPurgeDevice(Disk);
    return st;
}

static VOID AtaNewMbr(PUCHAR Mbr)
{
    memset(Mbr, 0, 512);
    Mbr[0] = 0xCD; Mbr[1] = 0x18;               /* "int 18h": no bootable disk, the BIOS tries the next device */
    Mbr[2] = 0xEB; Mbr[3] = 0xFE;
    *(PULONG)(Mbr + 440) = (ULONG)KeQueryTickCount() * 2654435761u ^ 0x41504558;
    Mbr[510] = 0x55; Mbr[511] = 0xAA;
}

NTSTATUS IoCreatePartition(ULONG DiskNumber, ULONGLONG StartLba, ULONGLONG Sectors, PULONG Number)
{
    PDEVICE_OBJECT disk = AtaDiskByNumber(DiskNumber);
    if (!disk) return STATUS_NO_SUCH_DEVICE;
    PATA_EXTENSION dx = disk->DeviceExtension;
    if (StartLba < 1 || !Sectors || StartLba + Sectors > MIN(dx->Sectors, 0xFFFFFFFFull)) return STATUS_INVALID_PARAMETER;
    UCHAR mbr[512];
    NTSTATUS st = AtaDoIo(disk, FALSE, 0, 512, mbr);
    if (!NT_SUCCESS(st)) return st;
    if (mbr[510] != 0x55 || mbr[511] != 0xAA) AtaNewMbr(mbr);
    for (int p = 0; p < 4; p++) if (mbr[446 + p * 16 + 4] == 0xEE) return STATUS_NOT_SUPPORTED;   /* GPT: left as it is */
    int slot = -1;
    for (int p = 0; p < 4; p++) {
        PUCHAR e = mbr + 446 + p * 16;
        ULONG s = *(PULONG)(e + 8), n = *(PULONG)(e + 12);
        if (!e[4] || !n) { if (slot < 0) slot = p; continue; }
        if (StartLba < (ULONGLONG)s + n && (ULONGLONG)s < StartLba + Sectors) return STATUS_INVALID_PARAMETER;  /* overlaps */
    }
    if (slot < 0) return STATUS_DISK_FULL;           /* four primary partitions already */
    PUCHAR e = mbr + 446 + slot * 16;
    memset(e, 0, 16);
    e[1] = 0xFE; e[2] = 0xFF; e[3] = 0xFF;                /* CHS: use LBA */
    e[4] = 0x0C;                                           /* FAT32 (LBA) */
    e[5] = 0xFE; e[6] = 0xFF; e[7] = 0xFF;
    *(PULONG)(e + 8) = (ULONG)StartLba;
    *(PULONG)(e + 12) = (ULONG)Sectors;
    st = AtaWriteMbr(disk, mbr);
    if (!NT_SUCCESS(st)) return st;
    PDEVICE_OBJECT vol = AtaCreateVolume(disk, slot + 1, (ULONG)StartLba, (ULONG)Sectors, 0x0C);
    if (!vol) return STATUS_INSUFFICIENT_RESOURCES;
    /* whatever was there before is not a file system now */
    UCHAR zero[512];
    memset(zero, 0, sizeof(zero));
    AtaDoIo(vol, TRUE, 0, 512, zero);
    WCHAR name[48], l = IoFreeDriveLetter('C');
    AtaVolumeName(vol, name, ARRAYSIZE(name));
    if (l) IoAssignDriveLetter(l, name);
    if (Number) *Number = slot + 1;
    return STATUS_SUCCESS;
}

NTSTATUS IoDeletePartition(ULONG DiskNumber, ULONG Number)
{
    PDEVICE_OBJECT disk = AtaDiskByNumber(DiskNumber);
    if (!disk || Number < 1 || Number > 4) return STATUS_NO_SUCH_DEVICE;
    UCHAR mbr[512];
    NTSTATUS st = AtaDoIo(disk, FALSE, 0, 512, mbr);
    if (!NT_SUCCESS(st)) return st;
    if (mbr[510] != 0x55 || mbr[511] != 0xAA) return STATUS_NOT_FOUND;
    PUCHAR e = mbr + 446 + (Number - 1) * 16;
    if (!e[4]) return STATUS_NOT_FOUND;
    PDEVICE_OBJECT vol = AtaFindVolume(DiskNumber, Number);
    memset(e, 0, 16);
    st = AtaWriteMbr(disk, mbr);
    if (!NT_SUCCESS(st)) return st;
    if (vol) {
        WCHAR l = AtaVolumeLetter(vol);
        if (l) IoDeleteDriveLetter(l);
        IoMediaChanged(vol);
        ((PATA_EXTENSION)vol->DeviceExtension)->Sectors = 0;     /* gone: its I/O fails from now on */
        CHAR a[48];
        WCHAR link[48];
        _snprintf(a, sizeof(a), "\\Device\\Harddisk%u\\Partition%u", DiskNumber, Number);
        RtlAnsiToUnicode(link, ARRAYSIZE(link), a);
        ObDeleteObjectName(link);
    }
    DbgPrint("atapi: disk %u partition %u deleted\n", DiskNumber, Number);
    return STATUS_SUCCESS;
}

extern NTSTATUS FatFormatVolume(PDEVICE_OBJECT Volume, ULONGLONG Sectors, ULONG HiddenSectors, PCSTR Label);
extern NTSTATUS ExFatFormatVolume(PDEVICE_OBJECT Volume, ULONGLONG Sectors, ULONGLONG HiddenSectors, PCSTR Label);
extern NTSTATUS NtfsFormatVolume(PDEVICE_OBJECT Volume, ULONGLONG Sectors, ULONGLONG HiddenSectors, PCSTR Label);

NTSTATUS IoFormatPartitionEx(ULONG DiskNumber, ULONG Number, PCSTR Label, ULONG FileSystem)
{
    PDEVICE_OBJECT vol = AtaFindVolume(DiskNumber, Number);
    if (!vol) return STATUS_NO_SUCH_DEVICE;
    PATA_EXTENSION vx = vol->DeviceExtension;
    IoMediaChanged(vol);                                   /* forget the old file system */
    NTSTATUS st = FileSystem == IO_FS_EXFAT ? ExFatFormatVolume(vol, vx->Sectors, vx->StartLba, Label)
                : FileSystem == IO_FS_NTFS ? NtfsFormatVolume(vol, vx->Sectors, vx->StartLba, Label)
                : FatFormatVolume(vol, vx->Sectors, (ULONG)vx->StartLba, Label);
    CcPurgeDevice(vol);
    IoMediaChanged(vol);
    /* the partition type for the file system, whatever it was: FAT32 (LBA), NTFS/exFAT, EFI system */
    UCHAR mbr[512];
    if (NT_SUCCESS(st) && Number <= 4 && NT_SUCCESS(AtaDoIo(vx->Disk, FALSE, 0, 512, mbr))) {
        PUCHAR e = mbr + 446 + (Number - 1) * 16;
        UCHAR want = FileSystem == IO_FS_EFI ? 0xEF : FileSystem == IO_FS_FAT32 ? (e[4] == 0x0B ? 0x0B : 0x0C) : 0x07;
        if (e[4] != want) { e[4] = want; AtaWriteMbr(vx->Disk, mbr); }
        vx->PartitionType = want;
    }
    IoDriveGeneration++;
    static PCSTR const names[] = { "FAT32", "exFAT", "NTFS", "FAT32, EFI system" };
    DbgPrint("atapi: disk %u partition %u formatted %s (%08x)\n", DiskNumber, Number, names[FileSystem & 3], st);
    return st;
}

NTSTATUS IoFormatPartition(ULONG DiskNumber, ULONG Number, PCSTR Label) { return IoFormatPartitionEx(DiskNumber, Number, Label, IO_FS_FAT32); }

NTSTATUS IoSetActivePartition(ULONG DiskNumber, ULONG Number)
{
    PDEVICE_OBJECT disk = AtaDiskByNumber(DiskNumber);
    if (!disk) return STATUS_NO_SUCH_DEVICE;
    UCHAR mbr[512];
    NTSTATUS st = AtaDoIo(disk, FALSE, 0, 512, mbr);
    if (!NT_SUCCESS(st)) return st;
    if (mbr[510] != 0x55 || mbr[511] != 0xAA) return STATUS_NOT_FOUND;
    for (ULONG p = 0; p < 4; p++) mbr[446 + p * 16] = (p + 1 == Number) ? 0x80 : 0x00;
    return AtaWriteMbr(disk, mbr);
}

/* ------------------------------------------------------------ device creation */
static VOID AtaCreateRemovable(ATA_CHANNEL *c, UCHAR Slave, USHORT *Id)
{
    if (AtaRemovableCount >= 4) return;
    WCHAR name[48];
    CHAR a[48];
    ULONG num = AtaRemovableCount;
    _snprintf(a, sizeof(a), "\\Device\\Removable%u", num);
    RtlAnsiToUnicode(name, ARRAYSIZE(name), a);
    PDEVICE_OBJECT dev;
    if (!NT_SUCCESS(IoCreateDevice(AtaDriver, sizeof(ATA_EXTENSION), name, FILE_DEVICE_DISK, FILE_REMOVABLE_MEDIA, FALSE, &dev)))
        return;
    PATA_EXTENSION x = dev->DeviceExtension;
    x->Kind = AtaRemovable;
    x->Channel = c;
    x->Slave = Slave;
    x->Number = num;
    x->SectorSize = 512;
    dev->SectorSize = 512;
    AtaModelString(Id, x->Model);
    AtaRemovables[AtaRemovableCount++] = dev;
    IoAllocateVpb(dev);
    _snprintf(dev->Description, sizeof(dev->Description), "%s", x->Model);
    DbgPrint("atapi: Removable%u: %s\n", num, x->Model);
}

static VOID AtaCreateDevice(ATA_CHANNEL *c, UCHAR Slave, int Kind, USHORT *Id)
{
    /* ATAPI devices say what they are in IDENTIFY PACKET word 0: 5 = CD/DVD, 0 = direct access (Zip) */
    if (Kind == 2 && ((Id[0] >> 8) & 0x1F) == 0x00) { AtaCreateRemovable(c, Slave, Id); return; }
    WCHAR name[48];
    CHAR a[48];
    BOOLEAN cd = Kind == 2;
    ULONG num = cd ? AtaCdRomCount : AtaDiskCount;
    if (num >= 4) return;
    if (cd) _snprintf(a, sizeof(a), "\\Device\\CdRom%u", num);
    else {
        _snprintf(a, sizeof(a), "\\Device\\Harddisk%u", num);
        RtlAnsiToUnicode(name, ARRAYSIZE(name), a);
        ObCreateDirectory(name, NULL);
        _snprintf(a, sizeof(a), "\\Device\\Harddisk%u\\Partition0", num);
    }
    RtlAnsiToUnicode(name, ARRAYSIZE(name), a);
    PDEVICE_OBJECT dev;
    if (!NT_SUCCESS(IoCreateDevice(AtaDriver, sizeof(ATA_EXTENSION), name,
                                   cd ? FILE_DEVICE_CD_ROM : FILE_DEVICE_DISK,
                                   cd ? (FILE_REMOVABLE_MEDIA | FILE_READ_ONLY_DEVICE) : 0, FALSE, &dev)))
        return;
    PATA_EXTENSION x = dev->DeviceExtension;
    x->Kind = cd ? AtaCdRom : AtaDisk;
    x->Channel = c;
    x->Slave = Slave;
    x->Number = num;
    x->SectorSize = cd ? 2048 : 512;
    dev->SectorSize = x->SectorSize;
    AtaModelString(Id, x->Model);
    if (cd) {
        AtaCdRoms[AtaCdRomCount++] = dev;
        IoAllocateVpb(dev);
        AtapiReadCapacity(x);
        _snprintf(dev->Description, sizeof(dev->Description), "%s", x->Model);
        DbgPrint("atapi: CdRom%u: %s (%u MB media)\n", num, x->Model, (ULONG)(x->Sectors / 512));
    } else {
        x->Lba48 = (Id[83] & (1 << 10)) != 0;
        x->Sectors = x->Lba48 ? (*(PULONGLONG)&Id[100]) : (*(PULONG)&Id[60]);
        AtaDisks[AtaDiskCount++] = dev;
        _snprintf(dev->Description, sizeof(dev->Description), "%s", x->Model);
        DbgPrint("atapi: Harddisk%u: %s, %u MB%s\n", num, x->Model, (ULONG)(x->Sectors / 2048),
                 x->Lba48 ? ", LBA48" : "");
    }
}

/* a SATA disk or DVD drive (ahci.c), or an NVMe drive (nvme.c): the same disk class as IDE's */
VOID AtaAhciFound(PVOID Port, BOOLEAN Atapi, USHORT *Id,
                  NTSTATUS (*Transfer)(PVOID, BOOLEAN, ULONGLONG, ULONG, PUCHAR),
                  NTSTATUS (*Packet)(PVOID, UCHAR *, PUCHAR, ULONG, PULONG, BOOLEAN))
{
    ATA_CHANNEL *c = ExAllocatePoolZero(NonPagedPool, sizeof(ATA_CHANNEL), 'hcaA');
    if (!c) return;
    ExInitializeFastMutex(&c->Lock);
    c->Port = Port;
    c->Transfer = Transfer;
    c->Packet = Packet;
    AtaCreateDevice(c, 0, Atapi ? 2 : 1, Id);
}

ULONG IoQueryStorageDevices(STORAGE_DEVICE_SUMMARY *Out, ULONG Max)
{
    ULONG n = 0;
    for (int pass = 0; pass < 2; pass++) {
        PDEVICE_OBJECT *list = pass ? AtaCdRoms : AtaDisks;
        ULONG count = pass ? AtaCdRomCount : AtaDiskCount;
        for (ULONG i = 0; i < count && n < Max; i++, n++) {
            PATA_EXTENSION x = list[i]->DeviceExtension;
            STORAGE_DEVICE_SUMMARY *s = &Out[n];
            memset(s, 0, sizeof(*s));
            strcpy(s->Model, x->Model);
            s->Type = pass ? FILE_DEVICE_CD_ROM : FILE_DEVICE_DISK;
            s->Number = x->Number;
            s->SizeBytes = x->Sectors * x->SectorSize;
            s->SectorSize = x->SectorSize;
            s->Channel = x->Channel == &AtaChannels[0] ? 0 : 1;
            s->Slave = x->Slave;
            s->Lba48 = x->Lba48;
            if (!pass) {
                UCHAR mbr[512];
                s->Initialized = NT_SUCCESS(CcReadDevice(list[i], 0, mbr, 512)) && mbr[510] == 0x55 && mbr[511] == 0xAA;
            }
            CHAR a[40];
            if (pass) _snprintf(a, sizeof(a), "\\Device\\CdRom%u", x->Number);
            else _snprintf(a, sizeof(a), "\\Device\\Harddisk%u\\Partition0", x->Number);
            RtlAnsiToUnicode(s->DeviceName, ARRAYSIZE(s->DeviceName), a);
        }
    }
    return n;
}

/* ------------------------------------------------------------ disk initialization */
/* a blank disk becomes one FAT32 partition from 4 MB to the end (room for the boot manager in front) */
NTSTATUS IoInitializeDisk(ULONG DiskNumber, PCSTR VolumeLabel)
{
    PDEVICE_OBJECT disk = AtaDiskByNumber(DiskNumber);
    if (!disk) return STATUS_NO_SUCH_DEVICE;
    PATA_EXTENSION dx = disk->DeviceExtension;
    UCHAR mbr[512];
    NTSTATUS st = AtaDoIo(disk, FALSE, 0, 512, mbr);
    if (!NT_SUCCESS(st)) return st;
    if (mbr[510] == 0x55 && mbr[511] == 0xAA) return STATUS_OBJECT_NAME_COLLISION;   /* already set up */
    if (dx->Sectors < 70000) return STATUS_DISK_FULL;                                  /* < ~34 MB */
    ULONG start = 8192, num;
    st = IoCreatePartition(DiskNumber, start, MIN(dx->Sectors, 0xFFFFFFFFull) - start, &num);
    if (!NT_SUCCESS(st)) return st;
    return IoFormatPartition(DiskNumber, num, VolumeLabel);
}

/* ------------------------------------------------------------ the crash record (Milestone 27)
   KeBugCheckEx saves 8 KB about the stop in the 16 sectors in front of disk 0's first partition,
   when the boot files Setup packed there (from sector 64, listed in APXLDR's boot table) leave
   them free. At the stop it is written with polled I/O and no locks: nothing else runs. */
static ULONGLONG AtaCrashLba;           /* 0 = no place for it */

static VOID AtaFindCrashArea(VOID)
{
    if (!AtaDiskCount) return;
    PDEVICE_OBJECT disk = AtaDisks[0];
    PATA_EXTENSION dx = disk->DeviceExtension;
    if (dx->SectorSize != 512) return;
    PUCHAR buf = ExAllocatePoolWithTag(NonPagedPool, 0x8000, 'rCaA');
    if (!buf) return;
    ULONGLONG first = ~0ull;
    if (NT_SUCCESS(AtaDoIo(disk, FALSE, 0, 512, buf)) && buf[510] == 0x55 && buf[511] == 0xAA)
        for (ULONG p = 0; p < 4; p++) {
            PUCHAR e = buf + 446 + p * 16;
            ULONG start = *(PULONG)(e + 8), count = *(PULONG)(e + 12);
            if (e[4] && count && start < first) first = start;
        }
    /* the boot files end where the boot table says (the loader itself is in sectors 1-63) */
    ULONG end = 63;
    if (first != ~0ull && NT_SUCCESS(AtaDoIo(disk, FALSE, 512, 0x7E00, buf)))
        for (ULONG i = 0; i + 24 <= 0x7E00; i++) {
            if (memcmp(buf + i, "APXBOOTTABLE", 12)) continue;
            ULONG n = MIN(*(PULONG)(buf + i + 12), 63u);
            for (ULONG k = 0; k < n && i + 24 + (k + 1) * 48 <= 0x7E00; k++) {
                PUCHAR e = buf + i + 24 + k * 48;
                ULONG lba = *(PULONG)e, size = *(PULONG)(e + 4);
                if (size) end = MAX(end, lba + (size + 511) / 512);
            }
            break;
        }
    ExFreePool(buf);
    if (first == ~0ull || first < (ULONGLONG)end + 16) return;
    AtaCrashLba = first - 16;
    DbgPrint("atapi: crash records go to disk 0 sectors %u-%u\n", (ULONG)AtaCrashLba, (ULONG)AtaCrashLba + 15);
}

NTSTATUS IoWriteCrashRecord(const CRASH_RECORD *Record)
{
    if (!AtaCrashLba || !AtaDiskCount) return STATUS_NOT_FOUND;
    PATA_EXTENSION x = AtaDisks[0]->DeviceExtension;
    return AtaPioTransfer(x, TRUE, AtaCrashLba, sizeof(*Record) / 512, (PUCHAR)Record);     /* polled, no lock */
}

NTSTATUS IoReadCrashRecord(CRASH_RECORD *Record)
{
    if (!AtaCrashLba || !AtaDiskCount) return STATUS_NOT_FOUND;
    NTSTATUS st = AtaDoIo(AtaDisks[0], FALSE, AtaCrashLba * 512, sizeof(*Record), (PUCHAR)Record);
    if (!NT_SUCCESS(st)) return st;
    if (memcmp(Record->Magic, "APXCRSH2", 8) || !Record->Version) return STATUS_NOT_FOUND;
    return STATUS_SUCCESS;
}

NTSTATUS IoClearCrashRecord(VOID)
{
    if (!AtaCrashLba || !AtaDiskCount) return STATUS_NOT_FOUND;
    UCHAR z[512];
    memset(z, 0, sizeof(z));
    return AtaDoIo(AtaDisks[0], TRUE, AtaCrashLba * 512, 512, z);
}

/* Started from a USB drive: the drive holds the disc image (a "hybrid" ISO that Rufus or dd wrote),
   or the disc's files on FAT32 (Rufus's ISO mode, Milestone 24), and the boot manager read it all
   into memory, so ApexOS can start without the drive. That copy becomes CdRom0, and everything
   works as from the disc (FAT32 files are mounted by the FAT driver). */
static VOID AtaCreateRamDisc(VOID)
{
    ULONG size = 0, sector = 2048, chars = FILE_REMOVABLE_MEDIA | FILE_READ_ONLY_DEVICE;
    BOOLEAN fat = FALSE;
    PUCHAR image = KeFindBootModule("\\APEX\\RAMCD.ISO", &size);
    if (!image || size < 34 * 2048 || memcmp(image + 16 * 2048 + 1, "CD001", 5)) {
        image = KeFindBootModule("\\APEX\\RAMFAT.IMG", &size);
        if (!image || size < 0x8000 || image[510] != 0x55 || image[511] != 0xAA) return;
        fat = TRUE;
        sector = 512;
        chars |= FILE_DISK_FS_MEDIA;
    }
    PDEVICE_OBJECT dev;
    if (!NT_SUCCESS(IoCreateDevice(AtaDriver, sizeof(ATA_EXTENSION), L"\\Device\\CdRom0", FILE_DEVICE_CD_ROM, chars, FALSE, &dev)))
        return;
    ExInitializeFastMutex(&AtaRamChannel.Lock);
    PATA_EXTENSION x = dev->DeviceExtension;
    x->Kind = AtaCdRom;
    x->Channel = &AtaRamChannel;
    x->Number = 0;
    x->SectorSize = sector;
    x->Sectors = size / sector;
    x->RamImage = image;
    dev->SectorSize = sector;
    strcpy(x->Model, "Apex99 USB drive (in memory)");
    AtaCdRoms[AtaCdRomCount++] = dev;
    IoAllocateVpb(dev);
    _snprintf(dev->Description, sizeof(dev->Description), "%s", x->Model);
    DbgPrint("atapi: CdRom0: the USB drive's %s, %u MB in memory\n", fat ? "FAT32 files (Rufus ISO mode)" : "disc image", size >> 20);
}

NTSTATUS AtapiDriverEntry(PDRIVER_OBJECT Drv, PUNICODE_STRING Reg)
{
    UNREFERENCED_PARAMETER(Reg);
    AtaDriver = Drv;
    for (int i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++) Drv->MajorFunction[i] = AtaDispatch;
    USHORT *id = ExAllocatePoolWithTag(NonPagedPool, 512, 'IatA');
    if (!id) return STATUS_INSUFFICIENT_RESOURCES;
    AtaCreateRamDisc();

    for (int ch = 0; ch < 2; ch++) {
        ATA_CHANNEL *c = &AtaChannels[ch];
        ExInitializeFastMutex(&c->Lock);
        if (READ_PORT_UCHAR(c->Base + ATA_REG_STATUS) == 0xFF) continue;
        WRITE_PORT_UCHAR(c->Ctrl, 0x02);                  /* nIEN: we poll */
        for (UCHAR slave = 0; slave < 2; slave++) {
            int kind = AtaIdentify(c, slave, id);
            if (kind) AtaCreateDevice(c, slave, kind, id);
        }
    }
    ExFreePool(id);
    AhciScan();                                            /* SATA (Milestone 23) */
    NvmeScan();                                            /* NVMe (Milestone 37) */

    for (ULONG i = 0; i < AtaDiskCount; i++)
        AtaScanPartitions(AtaDisks[i]);
    AtaFindCrashArea();
    /* CD drives get the letters after C: (C: stays reserved for the first hard disk) */
    for (ULONG i = 0; i < AtaCdRomCount; i++) {
        WCHAR name[32];
        CHAR a[32];
        _snprintf(a, sizeof(a), "\\Device\\CdRom%u", i);
        RtlAnsiToUnicode(name, ARRAYSIZE(name), a);
        IoAssignDriveLetter((WCHAR)('D' + i), name);
    }
    /* then Zip drives and the like */
    for (ULONG i = 0; i < AtaRemovableCount; i++) {
        WCHAR name[32], l = IoFreeDriveLetter((WCHAR)('D' + AtaCdRomCount));
        CHAR a[32];
        _snprintf(a, sizeof(a), "\\Device\\Removable%u", i);
        RtlAnsiToUnicode(name, ARRAYSIZE(name), a);
        if (l) IoAssignDriveLetter(l, name);
    }
    DbgPrint("atapi: %u hard disk(s), %u CD drive(s), %u removable drive(s)\n", AtaDiskCount, AtaCdRomCount, AtaRemovableCount);
    return (AtaDiskCount + AtaCdRomCount + AtaRemovableCount) ? STATUS_SUCCESS : STATUS_NO_SUCH_DEVICE;
}
