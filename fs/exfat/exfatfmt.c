/*
 * exfatfmt.c - the exFAT formatter (Milestone 38), what Windows' format does for exFAT
 *
 *   sectors 0-11      the boot region: the boot sector, eight extended boot sectors, the OEM
 *                     parameters, a reserved sector and the checksum sector
 *   sectors 12-23     its backup
 *   FatOffset         one FAT (1 MB in, or at sector 24 on a small volume)
 *   ClusterHeapOffset the clusters: the allocation bitmap, the up-case table (compressed, as
 *                     Windows writes it) and the root folder, each a FAT chain, from cluster 2
 *
 * Cluster sizes are Windows' defaults: 4 KB to 256 MB, 32 KB to 32 GB, 128 KB above.
 */
#include "../fsrtl.h"
#include "../upcase.h"

static ULONG BootChecksum(PUCHAR Region)
{
    ULONG sum = 0;
    for (ULONG i = 0; i < 11 * 512; i++) {
        if (i == 106 || i == 107 || i == 112) continue;
        sum = ((sum & 1) ? 0x80000000u : 0) + (sum >> 1) + Region[i];
    }
    return sum;
}

/* the up-case table, compressed: identity runs as FFFF, length */
static ULONG BuildUpcase(PUSHORT Out)
{
    PUSHORT t = ExAllocatePoolWithTag(NonPagedPool, 0x20000, 'uXEF');
    if (!t) return 0;
    for (ULONG c = 0; c < 0x10000; c++) t[c] = (USHORT)c;
    for (ULONG r = 0; r < ARRAYSIZE(UpcaseRuns); r++)
        for (ULONG k = 0; k < UpcaseRuns[r].Count; k++) {
            ULONG c = UpcaseRuns[r].First + k * UpcaseRuns[r].Step;
            t[c] = (USHORT)(c + UpcaseRuns[r].Delta);
        }
    ULONG n = 0;
    for (ULONG c = 0; c < 0x10000;) {
        ULONG run = 0;
        while (c + run < 0x10000 && t[c + run] == c + run) run++;
        if (run >= 3) {
            Out[n++] = 0xFFFF;
            Out[n++] = (USHORT)run;
            c += run;
        } else Out[n++] = t[c++];
    }
    ExFreePool(t);
    return n * 2;
}

NTSTATUS ExFatFormatVolume(PDEVICE_OBJECT Volume, ULONGLONG Sectors, ULONGLONG HiddenSectors, PCSTR Label)
{
    ULONGLONG mb = Sectors / 2048;
    ULONG spcShift = mb < 256 ? 3 : mb < 32768 ? 6 : 8;     /* 4 KB, 32 KB, 128 KB */
    ULONG spc = 1u << spcShift, cs = spc * 512;
    ULONG fatOffset = Sectors >= 4ull * 2048 * 64 ? 2048 : 24;
    ULONG fatLen = 0, heap = 0;
    ULONGLONG count = 0;
    for (int pass = 0; pass < 4; pass++) {           /* the FAT's size depends on the clusters it covers */
        heap = (ULONG)ALIGN_UP((ULONGLONG)fatOffset + fatLen, spc);
        if (heap >= Sectors) return STATUS_DISK_FULL;
        count = (Sectors - heap) / spc;
        if (count > 0xFFFFFFF5ull) count = 0xFFFFFFF5ull;
        fatLen = (ULONG)ALIGN_UP((count + 2) * 4, 512) / 512;
    }
    heap = (ULONG)ALIGN_UP((ULONGLONG)fatOffset + fatLen, spc);
    count = MIN(count, (Sectors - heap) / spc);
    if (count < 16) return STATUS_DISK_FULL;
    ULONG bitmapBytes = (ULONG)((count + 7) / 8);
    ULONG bitmapClusters = (bitmapBytes + cs - 1) / cs;
    PUSHORT up = ExAllocatePoolWithTag(NonPagedPool, 0x20000 + 64, 'uXEF');
    PUCHAR buf = ExAllocatePoolZero(NonPagedPool, 64 * 1024, 'fXEF');
    NTSTATUS st = STATUS_INSUFFICIENT_RESOURCES;
    if (!up || !buf) goto out;
    ULONG upBytes = BuildUpcase(up);
    if (!upBytes) goto out;
    ULONG upClusters = (upBytes + cs - 1) / cs;
    ULONG upFirst = 2 + bitmapClusters, rootFirst = upFirst + upClusters, used = rootFirst + 1 - 2;
    if (used >= count) { st = STATUS_DISK_FULL; goto out; }
    ULONG serial = (ULONG)KeQueryTickCount() * 2654435761u ^ 0x5EC0E7A1;

    /* the up-case table's checksum */
    ULONG upSum = 0;
    for (ULONG i = 0; i < upBytes; i++) upSum = ((upSum & 1) ? 0x80000000u : 0) + (upSum >> 1) + ((PUCHAR)up)[i];

    /* zero the boot regions and the FAT (64 KB at a time), then the bitmap, up-case and root clusters */
    memset(buf, 0, 64 * 1024);
    for (ULONGLONG s = 0; s < (ULONGLONG)fatOffset + fatLen; s += 128) {
        ULONG n = (ULONG)MIN(128ull, fatOffset + fatLen - s);
        st = IoReadWriteDevice(Volume, TRUE, s * 512, buf, n * 512);
        if (!NT_SUCCESS(st)) goto out;
    }
    ULONGLONG heapBytes = (ULONGLONG)heap * 512;
    for (ULONGLONG off = 0; off < (ULONGLONG)(used + 1) * cs; off += 64 * 1024) {
        ULONG n = (ULONG)MIN(64ull * 1024, (ULONGLONG)(used + 1) * cs - off);
        st = IoReadWriteDevice(Volume, TRUE, heapBytes + off, buf, n);
        if (!NT_SUCCESS(st)) goto out;
    }

    /* the boot region */
    PUCHAR br = buf;                                 /* 12 sectors */
    memset(br, 0, 12 * 512);
    br[0] = 0xEB; br[1] = 0x76; br[2] = 0x90;
    memcpy(br + 3, "EXFAT   ", 8);
    *(PULONGLONG)(br + 64) = HiddenSectors;
    *(PULONGLONG)(br + 72) = Sectors;
    *(PULONG)(br + 80) = fatOffset;
    *(PULONG)(br + 84) = fatLen;
    *(PULONG)(br + 88) = heap;
    *(PULONG)(br + 92) = (ULONG)count;
    *(PULONG)(br + 96) = rootFirst;
    *(PULONG)(br + 100) = serial;
    *(PUSHORT)(br + 104) = 0x0100;                   /* revision 1.00 */
    *(PUSHORT)(br + 106) = 0;
    br[108] = 9;
    br[109] = (UCHAR)spcShift;
    br[110] = 1;
    br[111] = 0x80;
    br[112] = (UCHAR)(used * 100 / count);
    /* boot code: say the volume isn't bootable, wait for a key, restart */
    static const UCHAR code[] = {
        0x0E, 0x1F, 0xBE, 0x96, 0x7C, 0xAC, 0x22, 0xC0, 0x74, 0x0B, 0x56, 0xB4, 0x0E, 0xBB, 0x07, 0x00,
        0xCD, 0x10, 0x5E, 0xEB, 0xF0, 0x32, 0xE4, 0xCD, 0x16, 0xCD, 0x19, 0xEB, 0xFE };
    memcpy(br + 120, code, sizeof(code));
    static const char msg[] = "\r\nThis ApexOS disk is not bootable. Press a key to restart.\r\n";
    memcpy(br + 0x96, msg, sizeof(msg));
    br[510] = 0x55; br[511] = 0xAA;
    for (ULONG s = 1; s <= 8; s++) { br[s * 512 + 510] = 0x55; br[s * 512 + 511] = 0xAA; }
    ULONG sum = BootChecksum(br);
    for (ULONG i = 0; i < 128; i++) ((PULONG)(br + 11 * 512))[i] = sum;
    st = IoReadWriteDevice(Volume, TRUE, 0, br, 12 * 512);
    if (NT_SUCCESS(st)) st = IoReadWriteDevice(Volume, TRUE, 12 * 512, br, 12 * 512);
    if (!NT_SUCCESS(st)) goto out;

    /* the FAT: the media entry, then the three chains */
    ULONG fatBytes = (used + 2) * 4;
    for (ULONG off = 0; off < fatBytes; off += 64 * 1024) {
        memset(buf, 0, 64 * 1024);
        PULONG f = (PULONG)buf;
        for (ULONG i = 0; i < 16384 && off / 4 + i < used + 2; i++) {
            ULONG c = off / 4 + i;
            if (c == 0) f[i] = 0xFFFFFFF8u;
            else if (c == 1) f[i] = 0xFFFFFFFFu;
            else if (c == upFirst - 1 || c == rootFirst - 1 || c == rootFirst) f[i] = 0xFFFFFFFFu;
            else f[i] = c + 1;
        }
        st = IoReadWriteDevice(Volume, TRUE, (ULONGLONG)fatOffset * 512 + off, buf, (ULONG)ALIGN_UP(MIN(64u * 1024, fatBytes - off), 512));
        if (!NT_SUCCESS(st)) goto out;
    }

    /* the allocation bitmap: the clusters used so far */
    for (ULONG off = 0; off < bitmapClusters * cs; off += 64 * 1024) {
        memset(buf, 0, 64 * 1024);
        for (ULONG b = off * 8; b < used && b < (off + 64 * 1024) * 8; b++) buf[b / 8 - off] |= (UCHAR)(1u << (b & 7));
        ULONG n = MIN(64u * 1024, bitmapClusters * cs - off);
        st = IoReadWriteDevice(Volume, TRUE, heapBytes + off, buf, n);
        if (!NT_SUCCESS(st)) goto out;
    }

    /* the up-case table */
    memset((PUCHAR)up + upBytes, 0, ALIGN_UP(upBytes, 512) - upBytes);
    st = IoReadWriteDevice(Volume, TRUE, heapBytes + (ULONGLONG)(upFirst - 2) * cs, up, ALIGN_UP(upBytes, 512));
    if (!NT_SUCCESS(st)) goto out;

    /* the root folder: the label, the bitmap and the up-case table */
    memset(buf, 0, cs);
    PUCHAR e = buf;
    if (Label && Label[0]) {
        e[0] = 0x83;
        ULONG n = 0;
        for (; n < 11 && Label[n]; n++) ((PUSHORT)(e + 2))[n] = (UCHAR)Label[n];
        e[1] = (UCHAR)n;
        e += 32;
    }
    e[0] = 0x81;
    *(PULONG)(e + 20) = 2;
    *(PULONGLONG)(e + 24) = bitmapBytes;
    e += 32;
    e[0] = 0x82;
    *(PULONG)(e + 4) = upSum;
    *(PULONG)(e + 20) = upFirst;
    *(PULONGLONG)(e + 24) = upBytes;
    st = IoReadWriteDevice(Volume, TRUE, heapBytes + (ULONGLONG)(rootFirst - 2) * cs, buf, cs);
    DbgPrint("ExFatFormat: %u MB, %u clusters of %u bytes, serial %04X-%04X\n", (ULONG)mb, (ULONG)count, cs, serial >> 16, serial & 0xFFFF);
out:
    if (up) ExFreePool(up);
    if (buf) ExFreePool(buf);
    return st;
}
