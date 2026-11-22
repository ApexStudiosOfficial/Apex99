/*
 * cdfs.c - CD-ROM file system (ISO 9660 with Joliet long names), read-only.
 * The equivalent of NT's cdfs.sys. Mounts on \Device\CdRom<n>.
 */
#include "../fsrtl.h"

typedef struct _CDFS_VCB {
    PDEVICE_OBJECT Real;
    ULONG RootLba, RootSize;
    ULONG VolumeSectors;
    BOOLEAN Joliet;
    LARGE_INTEGER Created;
    WCHAR Label[33];
    FAST_MUTEX Lock;
    UCHAR Sector[2048];
} CDFS_VCB, *PCDFS_VCB;

typedef struct _CDFS_FCB {
    ULONG Lba;
    ULONG Size;
    BOOLEAN Directory;
    LARGE_INTEGER Time;
} CDFS_FCB, *PCDFS_FCB;

typedef struct _CDFS_CCB { ULONG DirOffset; } CDFS_CCB, *PCDFS_CCB;

typedef struct _CDFS_DIRENT {
    ULONG Lba, Size;
    BOOLEAN Directory;
    LARGE_INTEGER Time;
    WCHAR Name[128];
    ULONG NameLen;
} CDFS_DIRENT;

static PDRIVER_OBJECT CdfsDriver;

static VOID CdfsDecodeTime(const UCHAR *d, PLARGE_INTEGER t)
{
    TIME_FIELDS tf = { (SHORT)(1900 + d[0]), d[1], d[2], d[3], d[4], d[5], 0, 0 };
    if (!RtlTimeFieldsToTime(&tf, t)) t->QuadPart = 0;
    else t->QuadPart -= (LONGLONG)(signed char)d[6] * 15 * 60 * 10000000LL;   /* GMT offset */
}

static NTSTATUS CdfsReadSector(PCDFS_VCB v, ULONG Lba)
{
    return CcReadDevice(v->Real, (ULONGLONG)Lba * 2048, v->Sector, 2048);
}

/* Read the directory record at *Offset (bytes into the directory). Skips the
 * zero padding at sector ends and the "." / ".." entries. */
static NTSTATUS CdfsNextEntry(PCDFS_VCB v, ULONG DirLba, ULONG DirSize, PULONG Offset, CDFS_DIRENT *Out)
{
    while (*Offset < DirSize) {
        ULONG off = *Offset;
        NTSTATUS st = CdfsReadSector(v, DirLba + off / 2048);
        if (!NT_SUCCESS(st)) return st;
        PUCHAR r = v->Sector + (off % 2048);
        UCHAR len = r[0];
        if (len == 0 || (off % 2048) + len > 2048) {          /* padding: next sector */
            *Offset = ALIGN_UP(off + 1, 2048);
            continue;
        }
        *Offset = off + len;
        UCHAR nl = r[32];
        if (nl == 1 && (r[33] == 0 || r[33] == 1)) continue;   /* . and .. */
        Out->Lba = *(PULONG)(r + 2);
        Out->Size = *(PULONG)(r + 10);
        Out->Directory = (r[25] & 2) != 0;
        CdfsDecodeTime(r + 18, &Out->Time);
        ULONG n = 0;
        if (v->Joliet) {
            for (ULONG i = 0; i + 1 < nl && n < ARRAYSIZE(Out->Name) - 1; i += 2)
                Out->Name[n++] = (WCHAR)((r[33 + i] << 8) | r[34 + i]);
        } else {
            for (ULONG i = 0; i < nl && n < ARRAYSIZE(Out->Name) - 1; i++)
                Out->Name[n++] = r[33 + i];
        }
        /* strip ";1" version and a trailing dot */
        for (ULONG i = 0; i < n; i++) if (Out->Name[i] == ';') { n = i; break; }
        if (n && Out->Name[n - 1] == '.') n--;
        Out->Name[n] = 0;
        Out->NameLen = n;
        return STATUS_SUCCESS;
    }
    return STATUS_NO_MORE_FILES;
}

/* ------------------------------------------------------------ mount */
static NTSTATUS CdfsMount(PIO_STACK_LOCATION sp)
{
    PDEVICE_OBJECT real = sp->Parameters.MountVolume.DeviceObject;
    PVPB vpb = sp->Parameters.MountVolume.Vpb;
    UCHAR *buf = ExAllocatePoolWithTag(NonPagedPool, 2048, 'sfdC');
    if (!buf) return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS st = STATUS_UNRECOGNIZED_VOLUME;
    ULONG rootLba = 0, rootSize = 0, volSectors = 0;
    BOOLEAN joliet = FALSE;
    WCHAR label[33] = { 0 };
    LARGE_INTEGER created = { .QuadPart = 0 };

    for (ULONG lba = 16; lba < 32; lba++) {
        NTSTATUS r = CcReadDevice(real, (ULONGLONG)lba * 2048, buf, 2048);
        if (!NT_SUCCESS(r)) { st = r == STATUS_NO_MEDIA_IN_DEVICE ? r : STATUS_UNRECOGNIZED_VOLUME; break; }
        if (memcmp(buf + 1, "CD001", 5)) break;
        if (buf[0] == 255) break;
        BOOLEAN isJoliet = buf[0] == 2 && buf[88] == '%' && buf[89] == '/' &&
                           (buf[90] == '@' || buf[90] == 'C' || buf[90] == 'E');
        if (buf[0] == 1 || isJoliet) {
            if (buf[0] == 1 && joliet) continue;
            rootLba = *(PULONG)(buf + 156 + 2);
            rootSize = *(PULONG)(buf + 156 + 10);
            volSectors = *(PULONG)(buf + 80);
            joliet = isJoliet;
            ULONG n = 0;
            if (isJoliet) for (int i = 0; i < 32 && n < 32; i += 2) label[n++] = (WCHAR)((buf[40 + i] << 8) | buf[41 + i]);
            else for (int i = 0; i < 32; i++) label[n++] = buf[40 + i];
            while (n && (label[n - 1] == ' ' || label[n - 1] == 0)) n--;
            label[n] = 0;
            UCHAR d[7];
            /* PVD creation date is "YYYYMMDDHHMMSScc" + offset */
            d[0] = (UCHAR)(((buf[813] - '0') * 1000 + (buf[814] - '0') * 100 + (buf[815] - '0') * 10 + (buf[816] - '0')) - 1900);
            d[1] = (UCHAR)((buf[817] - '0') * 10 + buf[818] - '0');
            d[2] = (UCHAR)((buf[819] - '0') * 10 + buf[820] - '0');
            d[3] = (UCHAR)((buf[821] - '0') * 10 + buf[822] - '0');
            d[4] = (UCHAR)((buf[823] - '0') * 10 + buf[824] - '0');
            d[5] = (UCHAR)((buf[825] - '0') * 10 + buf[826] - '0');
            d[6] = buf[829];
            CdfsDecodeTime(d, &created);
            st = STATUS_SUCCESS;
        }
    }
    ExFreePool(buf);
    if (!NT_SUCCESS(st)) return st;

    PDEVICE_OBJECT vol;
    st = IoCreateDevice(CdfsDriver, sizeof(CDFS_VCB), NULL, FILE_DEVICE_CD_ROM_FILE_SYSTEM, 0, FALSE, &vol);
    if (!NT_SUCCESS(st)) return st;
    PCDFS_VCB v = vol->DeviceExtension;
    v->Real = real;
    v->RootLba = rootLba;
    v->RootSize = rootSize;
    v->VolumeSectors = volSectors;
    v->Joliet = joliet;
    v->Created = created;
    memcpy(v->Label, label, sizeof(label));
    ExInitializeFastMutex(&v->Lock);
    strcpy(vol->Description, "CDFS volume");
    vpb->DeviceObject = vol;
    vpb->Flags |= VPB_MOUNTED;
    memcpy(vpb->VolumeLabel, label, sizeof(label));
    DbgPrint("Cdfs: mounted %s, label \"%S\"%s\n", real->Description, label, joliet ? " (Joliet)" : "");
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------ create */
static NTSTATUS CdfsCreate(PCDFS_VCB v, PIRP Irp, PIO_STACK_LOCATION sp)
{
    PFILE_OBJECT fo = sp->FileObject;
    ULONG disp = sp->Parameters.Create.Options >> 24;
    ULONG opts = sp->Parameters.Create.Options & 0xFFFFFF;
    if (disp != FILE_OPEN && disp != FILE_OPEN_IF) return STATUS_MEDIA_WRITE_PROTECTED;

    CDFS_FCB cur = { v->RootLba, v->RootSize, TRUE, v->Created };
    PCWSTR path = fo->FileName.Buffer, comp;
    ULONG n;
    while ((n = FsRtlNextComponent(&path, &comp)) != 0) {
        if (!cur.Directory) return STATUS_OBJECT_PATH_NOT_FOUND;
        ULONG off = 0;
        CDFS_DIRENT e;
        NTSTATUS st;
        BOOLEAN found = FALSE;
        while ((st = CdfsNextEntry(v, cur.Lba, cur.Size, &off, &e)) == STATUS_SUCCESS) {
            if (FsRtlNamesEqual(e.Name, e.NameLen, comp, n)) { found = TRUE; break; }
        }
        if (!found) {
            if (st != STATUS_NO_MORE_FILES) return st;
            return *path ? STATUS_OBJECT_PATH_NOT_FOUND : STATUS_OBJECT_NAME_NOT_FOUND;
        }
        cur.Lba = e.Lba;
        cur.Size = e.Size;
        cur.Directory = e.Directory;
        cur.Time = e.Time;
    }
    if ((opts & FILE_DIRECTORY_FILE) && !cur.Directory) return STATUS_NOT_A_DIRECTORY;
    if ((opts & FILE_NON_DIRECTORY_FILE) && cur.Directory) return STATUS_FILE_IS_A_DIRECTORY;
    PCDFS_FCB fcb = ExAllocatePoolWithTag(NonPagedPool, sizeof(CDFS_FCB), 'bcfC');
    PCDFS_CCB ccb = ExAllocatePoolZero(NonPagedPool, sizeof(CDFS_CCB), 'bccC');
    if (!fcb || !ccb) { if (fcb) ExFreePool(fcb); if (ccb) ExFreePool(ccb); return STATUS_INSUFFICIENT_RESOURCES; }
    *fcb = cur;
    fo->FsContext = fcb;
    fo->FsContext2 = ccb;
    Irp->IoStatus.Information = FILE_OPENED;
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------ read */
static NTSTATUS CdfsRead(PCDFS_VCB v, PIRP Irp, PIO_STACK_LOCATION sp, PULONG_PTR Info)
{
    PCDFS_FCB fcb = sp->FileObject->FsContext;
    if (fcb->Directory) return STATUS_FILE_IS_A_DIRECTORY;
    ULONGLONG off = (ULONGLONG)sp->Parameters.Read.ByteOffset.QuadPart;
    ULONG len = sp->Parameters.Read.Length;
    if (off >= fcb->Size) return STATUS_END_OF_FILE;
    if (off + len > fcb->Size) len = (ULONG)(fcb->Size - off);
    PUCHAR out = Irp->SystemBuffer;
    ULONG done = 0;
    while (done < len) {
        ULONGLONG pos = off + done;
        ULONG lba = fcb->Lba + (ULONG)(pos / 2048), inSec = (ULONG)(pos % 2048);
        if (inSec == 0 && len - done >= 2048) {                 /* whole sectors straight in */
            ULONG secs = MIN((len - done) / 2048, 32u);
            NTSTATUS st = CcReadDevice(v->Real, (ULONGLONG)lba * 2048, out + done, secs * 2048);
            if (!NT_SUCCESS(st)) return st;
            done += secs * 2048;
            continue;
        }
        NTSTATUS st = CdfsReadSector(v, lba);
        if (!NT_SUCCESS(st)) return st;
        ULONG n = MIN(2048 - inSec, len - done);
        memcpy(out + done, v->Sector + inSec, n);
        done += n;
    }
    *Info = done;
    return STATUS_SUCCESS;
}

static NTSTATUS CdfsQueryDirectory(PCDFS_VCB v, PIRP Irp, PIO_STACK_LOCATION sp, PULONG_PTR Info)
{
    PCDFS_FCB fcb = sp->FileObject->FsContext;
    PCDFS_CCB ccb = sp->FileObject->FsContext2;
    if (!fcb->Directory) return STATUS_NOT_A_DIRECTORY;
    if (sp->Parameters.QueryDirectory.RestartScan) ccb->DirOffset = 0;
    FSRTL_DIR_BUILDER b = { Irp->UserBuffer, sp->Parameters.QueryDirectory.Length, 0, NULL, 0 };
    for (;;) {
        ULONG save = ccb->DirOffset;
        CDFS_DIRENT e;
        NTSTATUS st = CdfsNextEntry(v, fcb->Lba, fcb->Size, &ccb->DirOffset, &e);
        if (st == STATUS_NO_MORE_FILES) break;
        if (!NT_SUCCESS(st)) return st;
        if (!FsRtlAddDirEntry(&b, e.Name, e.NameLen,
                              FILE_ATTRIBUTE_READONLY | (e.Directory ? FILE_ATTRIBUTE_DIRECTORY : 0),
                              e.Directory ? 0 : e.Size, ALIGN_UP(e.Size, 2048), e.Time, e.Time, e.Time, save)) {
            ccb->DirOffset = save;
            if (!b.Count) return STATUS_BUFFER_OVERFLOW;
            break;
        }
        if (sp->Parameters.QueryDirectory.ReturnSingleEntry) break;
    }
    *Info = b.Used;
    return b.Count ? STATUS_SUCCESS : STATUS_NO_MORE_FILES;
}

static NTSTATUS CdfsQueryInfo(PCDFS_VCB v, PIRP Irp, PIO_STACK_LOCATION sp, PULONG_PTR Info)
{
    UNREFERENCED_PARAMETER(v);
    PCDFS_FCB fcb = sp->FileObject->FsContext;
    ULONG len = sp->Parameters.QueryFile.Length;
    switch (sp->Parameters.QueryFile.FileInformationClass) {
    case FileBasicInformation: {
        if (len < sizeof(FILE_BASIC_INFORMATION)) return STATUS_BUFFER_TOO_SMALL;
        FILE_BASIC_INFORMATION *b = Irp->UserBuffer;
        b->CreationTime = b->LastAccessTime = b->LastWriteTime = b->ChangeTime = fcb->Time;
        b->FileAttributes = FILE_ATTRIBUTE_READONLY | (fcb->Directory ? FILE_ATTRIBUTE_DIRECTORY : 0);
        *Info = sizeof(*b);
        return STATUS_SUCCESS;
    }
    case FileStandardInformation: {
        if (len < sizeof(FILE_STANDARD_INFORMATION)) return STATUS_BUFFER_TOO_SMALL;
        FILE_STANDARD_INFORMATION *s = Irp->UserBuffer;
        s->EndOfFile.QuadPart = fcb->Directory ? 0 : fcb->Size;
        s->AllocationSize.QuadPart = ALIGN_UP(fcb->Size, 2048);
        s->NumberOfLinks = 1;
        s->DeletePending = FALSE;
        s->Directory = fcb->Directory;
        *Info = sizeof(*s);
        return STATUS_SUCCESS;
    }
    default:
        return STATUS_INVALID_PARAMETER;
    }
}

static NTSTATUS CdfsQueryVolume(PCDFS_VCB v, PIRP Irp, PIO_STACK_LOCATION sp, PULONG_PTR Info)
{
    ULONG len = sp->Parameters.QueryVolume.Length;
    switch (sp->Parameters.QueryVolume.FsInformationClass) {
    case FileFsVolumeInformation: {
        if (len < sizeof(FILE_FS_VOLUME_INFORMATION)) return STATUS_BUFFER_TOO_SMALL;
        FILE_FS_VOLUME_INFORMATION *f = Irp->UserBuffer;
        memset(f, 0, sizeof(*f));
        f->VolumeCreationTime = v->Created;
        f->VolumeSerialNumber = v->RootLba * 2654435761u ^ v->VolumeSectors;
        f->VolumeLabelLength = (ULONG)wcslen(v->Label) * 2;
        memcpy(f->VolumeLabel, v->Label, f->VolumeLabelLength);
        *Info = sizeof(*f);
        return STATUS_SUCCESS;
    }
    case FileFsSizeInformation: {
        if (len < sizeof(FILE_FS_SIZE_INFORMATION)) return STATUS_BUFFER_TOO_SMALL;
        FILE_FS_SIZE_INFORMATION *f = Irp->UserBuffer;
        f->TotalAllocationUnits.QuadPart = v->VolumeSectors;
        f->AvailableAllocationUnits.QuadPart = 0;
        f->SectorsPerAllocationUnit = 1;
        f->BytesPerSector = 2048;
        *Info = sizeof(*f);
        return STATUS_SUCCESS;
    }
    case FileFsAttributeInformation: {
        if (len < sizeof(FILE_FS_ATTRIBUTE_INFORMATION)) return STATUS_BUFFER_TOO_SMALL;
        FILE_FS_ATTRIBUTE_INFORMATION *f = Irp->UserBuffer;
        memset(f, 0, sizeof(*f));
        f->FileSystemAttributes = FILE_READ_ONLY_VOLUME | (v->Joliet ? FILE_UNICODE_ON_DISK : 0);
        f->MaximumComponentNameLength = v->Joliet ? 64 : 30;
        f->FileSystemNameLength = 8;
        memcpy(f->FileSystemName, L"CDFS", 8);
        *Info = sizeof(*f);
        return STATUS_SUCCESS;
    }
    default:
        return STATUS_INVALID_PARAMETER;
    }
}

/* ------------------------------------------------------------ dispatch */
static NTSTATUS CdfsDispatch(PDEVICE_OBJECT Dev, PIRP Irp)
{
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    if (Dev->DeviceType == FILE_DEVICE_CD_ROM_FILE_SYSTEM && !Dev->DeviceExtension) {
        /* the file system control device: only mount requests */
        if (sp->MajorFunction == IRP_MJ_FILE_SYSTEM_CONTROL && sp->MinorFunction == IRP_MN_MOUNT_VOLUME)
            return FsRtlComplete(Irp, CdfsMount(sp), 0);
        return FsRtlComplete(Irp, STATUS_INVALID_DEVICE_REQUEST, 0);
    }
    PCDFS_VCB v = Dev->DeviceExtension;
    ULONG_PTR info = 0;
    NTSTATUS st;
    ExAcquireFastMutex(&v->Lock);
    switch (sp->MajorFunction) {
    case IRP_MJ_CREATE:
        st = CdfsCreate(v, Irp, sp);
        info = Irp->IoStatus.Information;
        break;
    case IRP_MJ_CLEANUP:
        st = STATUS_SUCCESS;
        break;
    case IRP_MJ_CLOSE:
        if (sp->FileObject->FsContext) ExFreePool(sp->FileObject->FsContext);
        if (sp->FileObject->FsContext2) ExFreePool(sp->FileObject->FsContext2);
        sp->FileObject->FsContext = sp->FileObject->FsContext2 = NULL;
        st = STATUS_SUCCESS;
        break;
    case IRP_MJ_READ: st = CdfsRead(v, Irp, sp, &info); break;
    case IRP_MJ_WRITE: st = STATUS_MEDIA_WRITE_PROTECTED; break;
    case IRP_MJ_DIRECTORY_CONTROL: st = CdfsQueryDirectory(v, Irp, sp, &info); break;
    case IRP_MJ_QUERY_INFORMATION: st = CdfsQueryInfo(v, Irp, sp, &info); break;
    case IRP_MJ_SET_INFORMATION: st = STATUS_MEDIA_WRITE_PROTECTED; break;
    case IRP_MJ_QUERY_VOLUME_INFORMATION: st = CdfsQueryVolume(v, Irp, sp, &info); break;
    case IRP_MJ_FLUSH_BUFFERS: st = STATUS_SUCCESS; break;
    default: st = STATUS_INVALID_DEVICE_REQUEST; break;
    }
    ExReleaseFastMutex(&v->Lock);
    return FsRtlComplete(Irp, st, info);
}

NTSTATUS CdfsDriverEntry(PDRIVER_OBJECT Drv, PUNICODE_STRING Reg)
{
    UNREFERENCED_PARAMETER(Reg);
    CdfsDriver = Drv;
    PDEVICE_OBJECT ctl;
    NTSTATUS st = IoCreateDevice(Drv, 0, L"\\Device\\Cdfs", FILE_DEVICE_CD_ROM_FILE_SYSTEM, 0, FALSE, &ctl);
    if (!NT_SUCCESS(st)) return st;
    strcpy(ctl->Description, "CD-ROM file system");
    for (int i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++) Drv->MajorFunction[i] = CdfsDispatch;
    return IoRegisterFileSystem(ctl);
}
