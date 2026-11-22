/*
 * fatfmt.c - FAT32 formatter (what format.com / fmifs.dll do on NT)
 */
#include "../fsrtl.h"

NTSTATUS FatFormatVolume(PDEVICE_OBJECT Volume, ULONGLONG Sectors, ULONG HiddenSectors, PCSTR Label)
{
    if (Sectors > 0xFFFFFFFFull) Sectors = 0xFFFFFFFFull;
    ULONG tot = (ULONG)Sectors;
    ULONG mb = tot / 2048;
    ULONG spc = mb < 260 ? 1 : mb < 8192 ? 8 : mb < 16384 ? 16 : mb < 32768 ? 32 : 64;
    ULONG reserved = 32, nfats = 2;
    /* FAT size: the formula from Microsoft's FAT32 specification */
    ULONG tmp1 = tot - reserved;
    ULONG tmp2 = (256 * spc + nfats) / 2;
    ULONG fatSz = (tmp1 + tmp2 - 1) / tmp2;
    ULONG dataStart = reserved + nfats * fatSz;
    ULONG clusters = (tot - dataStart) / spc;
    if (clusters < 65525) return STATUS_DISK_FULL;          /* too small for FAT32 */

    PUCHAR buf = ExAllocatePoolZero(NonPagedPool, 64 * 1024, 'tmfF');
    if (!buf) return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS st;
    ULONG serial = (ULONG)KeQueryTickCount() * 2654435761u ^ 0xA9E05001;

    /* zero the reserved area and both FATs (64 KB at a time) */
    for (ULONG lba = 0; lba < dataStart; lba += 128) {
        ULONG n = MIN(128u, dataStart - lba);
        st = IoReadWriteDevice(Volume, TRUE, (ULONGLONG)lba * 512, buf, n * 512);
        if (!NT_SUCCESS(st)) goto out;
    }
    /* zero the root directory cluster */
    st = IoReadWriteDevice(Volume, TRUE, (ULONGLONG)dataStart * 512, buf, spc * 512);
    if (!NT_SUCCESS(st)) goto out;

    /* boot sector */
    PUCHAR bs = buf;
    memset(bs, 0, 512);
    bs[0] = 0xEB; bs[1] = 0x58; bs[2] = 0x90;
    memcpy(bs + 3, "APEXOS  ", 8);
    *(PUSHORT)(bs + 11) = 512;
    bs[13] = (UCHAR)spc;
    *(PUSHORT)(bs + 14) = (USHORT)reserved;
    bs[16] = (UCHAR)nfats;
    bs[21] = 0xF8;                                      /* fixed disk */
    *(PUSHORT)(bs + 24) = 63;
    *(PUSHORT)(bs + 26) = 255;
    *(PULONG)(bs + 28) = HiddenSectors;
    *(PULONG)(bs + 32) = tot;
    *(PULONG)(bs + 36) = fatSz;
    *(PULONG)(bs + 44) = 2;                             /* root cluster */
    *(PUSHORT)(bs + 48) = 1;                            /* FSInfo */
    *(PUSHORT)(bs + 50) = 6;                            /* backup boot sector */
    bs[64] = 0x80;
    bs[66] = 0x29;
    *(PULONG)(bs + 67) = serial;
    UCHAR lab[11];
    memcpy(lab, "NO NAME    ", 11);                 /* what Windows writes for an unlabeled volume */
    if (Label && Label[0]) {
        memset(lab, ' ', 11);
        for (int i = 0; i < 11 && Label[i]; i++)
            lab[i] = (Label[i] >= 'a' && Label[i] <= 'z') ? Label[i] - 32 : Label[i];
    }
    memcpy(bs + 71, lab, 11);
    memcpy(bs + 82, "FAT32   ", 8);
    /* boot code: print a message and wait (this volume isn't bootable yet) */
    static const UCHAR code[] = {
        0x0E, 0x1F, 0xBE, 0x77, 0x7C, 0xAC, 0x22, 0xC0, 0x74, 0x0B, 0x56, 0xB4, 0x0E, 0xBB, 0x07, 0x00,
        0xCD, 0x10, 0x5E, 0xEB, 0xF0, 0x32, 0xE4, 0xCD, 0x16, 0xCD, 0x19, 0xEB, 0xFE };
    memcpy(bs + 90, code, sizeof(code));
    static const char msg[] = "\r\nThis ApexOS data disk is not bootable. Press a key to restart.\r\n";
    memcpy(bs + 0x77, msg, sizeof(msg));
    bs[510] = 0x55; bs[511] = 0xAA;
    st = IoReadWriteDevice(Volume, TRUE, 0, bs, 512);
    if (NT_SUCCESS(st)) st = IoReadWriteDevice(Volume, TRUE, 6 * 512, bs, 512);
    if (!NT_SUCCESS(st)) goto out;

    /* FSInfo */
    memset(buf, 0, 512);
    *(PULONG)(buf + 0) = 0x41615252;
    *(PULONG)(buf + 484) = 0x61417272;
    *(PULONG)(buf + 488) = clusters - 1;                /* root uses one cluster */
    *(PULONG)(buf + 492) = 3;
    *(PULONG)(buf + 508) = 0xAA550000;
    st = IoReadWriteDevice(Volume, TRUE, 1 * 512, buf, 512);
    if (NT_SUCCESS(st)) st = IoReadWriteDevice(Volume, TRUE, 7 * 512, buf, 512);
    if (!NT_SUCCESS(st)) goto out;

    /* first FAT sector of each copy: media, reserved, root directory end-of-chain */
    memset(buf, 0, 512);
    *(PULONG)(buf + 0) = 0x0FFFFFF8;
    *(PULONG)(buf + 4) = 0x0FFFFFFF;
    *(PULONG)(buf + 8) = 0x0FFFFFFF;
    for (ULONG f = 0; f < nfats; f++) {
        st = IoReadWriteDevice(Volume, TRUE, (ULONGLONG)(reserved + f * fatSz) * 512, buf, 512);
        if (!NT_SUCCESS(st)) goto out;
    }

    /* volume label entry in the root directory (only for labeled volumes) */
    if (Label && Label[0]) {
        memset(buf, 0, 512);
        memcpy(buf, lab, 11);
        buf[11] = 0x08;
        st = IoReadWriteDevice(Volume, TRUE, (ULONGLONG)dataStart * 512, buf, 512);
    }
    DbgPrint("FatFormat: %u MB, %u clusters of %u bytes, serial %04X-%04X\n", mb, clusters, spc * 512,
             serial >> 16, serial & 0xFFFF);
out:
    ExFreePool(buf);
    return st;
}
