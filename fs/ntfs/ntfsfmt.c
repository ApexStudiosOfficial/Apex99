/*
 * ntfsfmt.c - the NTFS formatter (Milestone 38): an NTFS 3.1 volume like Windows' format makes
 *
 *   clusters of 4 KB, MFT records of 1 KB, index blocks of 4 KB
 *   LCN 0      $Boot (the boot sector and 7.5 KB more; its copy is the volume's last sector)
 *   then       $MFT (sized for the volume: a few thousand records), $MFT's bitmap, $MFTMirr
 *              (records 0-3), $LogFile (all FF: an empty journal, which Windows sets up itself),
 *              $AttrDef, $Bitmap, $UpCase and the root folder's index block
 *   records    0 $MFT, 1 $MFTMirr, 2 $LogFile, 3 $Volume, 4 $AttrDef, 5 the root, 6 $Bitmap,
 *              7 $Boot, 8 $BadClus (its $Bad stream sparse, the size of the volume), 9 $Secure,
 *              10 $UpCase, 11 $Extend; 12-23 reserved; the rest free
 */
#include "../fsrtl.h"
#include "../upcase.h"

#define CS          4096u
#define REC         1024u
#define USA_COUNT   (REC / 512 + 1)
#define FIRST_ATTR  0x38u                   /* after the header and the update sequence array */
#define SYS_ATTR    0x06u                   /* hidden, system */

typedef struct {
    PUCHAR R;                               /* the record */
    ULONG Used;
    USHORT Instance;
} RECB;

static LONGLONG Now;

static VOID RecBegin(RECB *b, PUCHAR Buf, ULONG Number, USHORT Flags)
{
    memset(Buf, 0, REC);
    b->R = Buf;
    b->Used = FIRST_ATTR;
    b->Instance = 0;
    memcpy(Buf, "FILE", 4);
    *(PUSHORT)(Buf + 4) = 0x30;
    *(PUSHORT)(Buf + 6) = USA_COUNT;
    *(PUSHORT)(Buf + 16) = (USHORT)(Number ? Number : 1);         /* sequence number */
    *(PUSHORT)(Buf + 18) = Flags ? 1 : 0;                          /* links */
    *(PUSHORT)(Buf + 20) = FIRST_ATTR;
    *(PUSHORT)(Buf + 22) = Flags;
    *(PULONG)(Buf + 28) = REC;
    *(PULONG)(Buf + 44) = Number;
}

static VOID RecEnd(RECB *b)
{
    *(PULONG)(b->R + b->Used) = 0xFFFFFFFFu;
    *(PULONG)(b->R + 24) = b->Used + 8;
    *(PUSHORT)(b->R + 40) = b->Instance;
}

static VOID PutName(PUCHAR At, PCWSTR Name, ULONG Len) { for (ULONG i = 0; i < Len; i++) ((PUSHORT)At)[i] = Name[i]; }

static PUCHAR Resident(RECB *b, ULONG Type, PCWSTR Name, ULONG NameLen, const VOID *Value, ULONG Size, UCHAR Flags)
{
    ULONG nameOff = 0x18, valOff = ALIGN_UP(nameOff + NameLen * 2, 8);
    ULONG len = ALIGN_UP(valOff + Size, 8);
    PUCHAR a = b->R + b->Used;
    *(PULONG)(a + 0) = Type;
    *(PULONG)(a + 4) = len;
    a[9] = (UCHAR)NameLen;
    *(PUSHORT)(a + 10) = (USHORT)nameOff;
    *(PUSHORT)(a + 14) = b->Instance++;
    *(PULONG)(a + 16) = Size;
    *(PUSHORT)(a + 20) = (USHORT)valOff;
    a[22] = Flags;
    if (NameLen) PutName(a + nameOff, Name, NameLen);
    if (Size && Value) memcpy(a + valOff, Value, Size);
    b->Used += len;
    return a + valOff;
}

/* mapping pairs for one run (Lcn ~0: sparse) */
static ULONG Pairs(PUCHAR Out, ULONGLONG Lcn, ULONGLONG Clusters)
{
    if (!Clusters) { Out[0] = 0; return 1; }
    ULONG ln = 1, on = 0, n = 0;
    while (ln < 8 && (Clusters >> (ln * 8 - 1))) ln++;              /* lengths are signed too: room for the sign bit */
    if (Lcn != ~0ull) {
        on = 1;
        while (on < 8 && ((LONGLONG)Lcn >> (on * 8 - 1)) != 0) on++;     /* room for the sign bit */
    }
    Out[n++] = (UCHAR)(on << 4 | ln);
    for (ULONG i = 0; i < ln; i++) Out[n++] = (UCHAR)(Clusters >> (i * 8));
    for (ULONG i = 0; i < on; i++) Out[n++] = (UCHAR)(Lcn >> (i * 8));
    Out[n++] = 0;
    return n;
}

static VOID NonResident(RECB *b, ULONG Type, PCWSTR Name, ULONG NameLen, ULONGLONG Lcn, ULONGLONG Clusters, ULONGLONG Size)
{
    UCHAR mp[24];
    ULONG mpLen = Pairs(mp, Lcn, Clusters);
    ULONG nameOff = 0x40, mpOff = ALIGN_UP(nameOff + NameLen * 2, 8);
    ULONG len = ALIGN_UP(mpOff + mpLen, 8);
    PUCHAR a = b->R + b->Used;
    *(PULONG)(a + 0) = Type;
    *(PULONG)(a + 4) = len;
    a[8] = 1;
    a[9] = (UCHAR)NameLen;
    *(PUSHORT)(a + 10) = (USHORT)nameOff;
    if (Lcn == ~0ull) *(PUSHORT)(a + 12) = 0x8000;                /* sparse */
    *(PUSHORT)(a + 14) = b->Instance++;
    *(PULONGLONG)(a + 0x10) = 0;
    *(PLONGLONG)(a + 0x18) = (LONGLONG)Clusters - 1;
    *(PUSHORT)(a + 0x20) = (USHORT)mpOff;
    *(PULONGLONG)(a + 0x28) = Clusters * CS;
    *(PULONGLONG)(a + 0x30) = Size;
    *(PULONGLONG)(a + 0x38) = Size;
    if (NameLen) PutName(a + nameOff, Name, NameLen);
    memcpy(a + mpOff, mp, mpLen);
    b->Used += len;
}

static VOID StdInfo(RECB *b, ULONG Attr)
{
    UCHAR si[72];
    memset(si, 0, sizeof(si));
    for (int i = 0; i < 4; i++) *(PLONGLONG)(si + i * 8) = Now;
    *(PULONG)(si + 32) = Attr;
    Resident(b, 0x10, NULL, 0, si, sizeof(si), 0);
}

/* a FILE_NAME value (also the key of the file's entry in its folder) */
static ULONG FileName(PUCHAR Out, PCWSTR Name, ULONGLONG Alloc, ULONGLONG Size, ULONG Attr)
{
    ULONG n = (ULONG)wcslen(Name);
    memset(Out, 0, 66 + n * 2);
    *(PULONGLONG)(Out + 0) = 5ull | (5ull << 48);                 /* the root, sequence 5 */
    for (int i = 0; i < 4; i++) *(PLONGLONG)(Out + 8 + i * 8) = Now;
    *(PULONGLONG)(Out + 40) = Alloc;
    *(PULONGLONG)(Out + 48) = Size;
    *(PULONG)(Out + 56) = Attr;
    Out[64] = (UCHAR)n;
    Out[65] = 3;                                                  /* Win32 and DOS */
    PutName(Out + 66, Name, n);
    return 66 + n * 2;
}

static VOID IndexRoot(RECB *b, PCWSTR Name, ULONG NameLen, ULONG Type, ULONG Collation, BOOLEAN Large)
{
    UCHAR v[56];
    memset(v, 0, sizeof(v));
    *(PULONG)(v + 0) = Type;
    *(PULONG)(v + 4) = Collation;
    *(PULONG)(v + 8) = CS;
    v[12] = 1;                                                    /* clusters per index block */
    PUCHAR h = v + 16;
    ULONG endLen = Large ? 24 : 16;
    *(PULONG)(h + 0) = 16;
    *(PULONG)(h + 4) = 16 + endLen;
    *(PULONG)(h + 8) = 16 + endLen;
    h[12] = Large ? 1 : 0;
    PUCHAR e = h + 16;
    *(PUSHORT)(e + 8) = (USHORT)endLen;
    *(PUSHORT)(e + 12) = (USHORT)(2 | (Large ? 1 : 0));
    if (Large) *(PULONGLONG)(e + 16) = 0;                         /* the block at VCN 0 */
    Resident(b, 0x90, Name, NameLen, v, 32 + endLen, 0);
}

static VOID Fixup(PUCHAR Buf, ULONG Size)
{
    USHORT off = *(PUSHORT)(Buf + 4), count = *(PUSHORT)(Buf + 6);
    PUSHORT usa = (PUSHORT)(Buf + off);
    usa[0] = 1;
    for (ULONG i = 1; i < count && i * 512 <= Size; i++) {
        PUSHORT end = (PUSHORT)(Buf + i * 512 - 2);
        usa[i] = *end;
        *end = usa[0];
    }
}

static const WCHAR I30[] = L"$I30";

typedef struct { PCWSTR Name; ULONG Record; ULONGLONG Alloc, Size; ULONG Attr; } SYSFILE;

/* $AttrDef: the attribute types NTFS 3.1 has */
static ULONG AttrDef(PUCHAR Out)
{
    static const struct { PCWSTR Name; ULONG Type, Collation, Flags; ULONGLONG Min, Max; } defs[] = {
        { L"$STANDARD_INFORMATION", 0x10, 0, 0x40, 0x30, 0x48 },
        { L"$ATTRIBUTE_LIST", 0x20, 0, 0x80, 0, ~0ull },
        { L"$FILE_NAME", 0x30, 0, 0x42, 0x44, 0x242 },
        { L"$OBJECT_ID", 0x40, 0, 0x40, 0, 0x100 },
        { L"$SECURITY_DESCRIPTOR", 0x50, 0, 0x80, 0, ~0ull },
        { L"$VOLUME_NAME", 0x60, 0, 0x40, 2, 0x100 },
        { L"$VOLUME_INFORMATION", 0x70, 0, 0x40, 0xC, 0xC },
        { L"$DATA", 0x80, 0, 0x00, 0, ~0ull },
        { L"$INDEX_ROOT", 0x90, 0, 0x40, 0, ~0ull },
        { L"$INDEX_ALLOCATION", 0xA0, 0, 0x80, 0, ~0ull },
        { L"$BITMAP", 0xB0, 0, 0x80, 0, ~0ull },
        { L"$REPARSE_POINT", 0xC0, 0, 0x80, 0, 0x4000 },
        { L"$EA_INFORMATION", 0xD0, 0, 0x40, 8, 8 },
        { L"$EA", 0xE0, 0, 0x00, 0, 0x10000 },
        { L"$LOGGED_UTILITY_STREAM", 0x100, 0, 0x80, 0, 0x10000 },
    };
    memset(Out, 0, 0xA00);
    for (ULONG i = 0; i < ARRAYSIZE(defs); i++) {
        PUCHAR e = Out + i * 160;
        PutName(e, defs[i].Name, (ULONG)wcslen(defs[i].Name));
        *(PULONG)(e + 128) = defs[i].Type;
        *(PULONG)(e + 136) = defs[i].Collation;
        *(PULONG)(e + 140) = defs[i].Flags;
        *(PULONGLONG)(e + 144) = defs[i].Min;
        *(PULONGLONG)(e + 152) = defs[i].Max;
    }
    return 0xA00;
}

static NTSTATUS WriteAt(PDEVICE_OBJECT V, ULONGLONG Lcn, PVOID Buf, ULONG Bytes)
{
    return IoReadWriteDevice(V, TRUE, Lcn * CS, Buf, Bytes);
}

NTSTATUS NtfsFormatVolume(PDEVICE_OBJECT Volume, ULONGLONG Sectors, ULONGLONG HiddenSectors, PCSTR Label)
{
    if (Sectors < 16384) return STATUS_DISK_FULL;                  /* 8 MB */
    ULONGLONG total = (Sectors - 1) / 8;                           /* clusters; the last sector keeps the boot sector's copy */
    ULONGLONG volBytes = Sectors * 512;
    ULONG records = (ULONG)MAX(1024ull, MIN(65536ull, volBytes / (128 * REC)));     /* 1 MB of MFT per 128 MB, 1-64 MB */
    records = ALIGN_UP(records, CS / REC * 8);
    ULONG mftClusters = records * REC / CS;
    ULONG mftBmpBytes = ALIGN_UP(records / 8, 8), mftBmpClusters = (mftBmpBytes + CS - 1) / CS;
    ULONG logClusters = (volBytes >= (1ull << 30) ? (4u << 20) : (2u << 20)) / CS;
    ULONG bmpBytes = (ULONG)ALIGN_UP((total + 7) / 8, 8), bmpClusters = (bmpBytes + CS - 1) / CS;
    ULONGLONG lcnMft = 2, lcnMftBmp = lcnMft + mftClusters, lcnMirr = lcnMftBmp + mftBmpClusters, lcnLog = lcnMirr + 1;
    ULONGLONG lcnAttrDef = lcnLog + logClusters, lcnBmp = lcnAttrDef + 1, lcnUp = lcnBmp + bmpClusters;
    ULONGLONG lcnIdx = lcnUp + 0x20000 / CS, used = lcnIdx + 1;
    if (used + 16 >= total) return STATUS_DISK_FULL;

    LARGE_INTEGER t;
    KeQuerySystemTime(&t);
    Now = t.QuadPart;
    ULONGLONG serial = ((ULONGLONG)(ULONG)(KeQueryTickCount() * 2654435761u) << 32) | (ULONG)(Now ^ 0x4E544653);
    PUCHAR buf = ExAllocatePoolZero(NonPagedPool, 0x20000, 'fTNF');
    PUCHAR mft = ExAllocatePoolZero(NonPagedPool, 16 * REC, 'fTNF');
    NTSTATUS st = STATUS_INSUFFICIENT_RESOURCES;
    if (!buf || !mft) goto out;

    /* ---- $Boot */
    PUCHAR bs = buf;
    memset(bs, 0, 8192);
    bs[0] = 0xEB; bs[1] = 0x52; bs[2] = 0x90;
    memcpy(bs + 3, "NTFS    ", 8);
    *(PUSHORT)(bs + 11) = 512;
    bs[13] = 8;
    bs[21] = 0xF8;
    *(PUSHORT)(bs + 24) = 63;
    *(PUSHORT)(bs + 26) = 255;
    *(PULONG)(bs + 28) = (ULONG)HiddenSectors;
    bs[36] = 0x80; bs[38] = 0x80;
    *(PULONGLONG)(bs + 40) = Sectors - 1;
    *(PULONGLONG)(bs + 48) = lcnMft;
    *(PULONGLONG)(bs + 56) = lcnMirr;
    bs[64] = 0xF6;                                                /* 2^10-byte records */
    bs[68] = 1;                                                   /* one cluster per index block */
    *(PULONGLONG)(bs + 72) = serial;
    static const UCHAR code[] = {
        0x0E, 0x1F, 0xBE, 0x71, 0x7C, 0xAC, 0x22, 0xC0, 0x74, 0x0B, 0x56, 0xB4, 0x0E, 0xBB, 0x07, 0x00,
        0xCD, 0x10, 0x5E, 0xEB, 0xF0, 0x32, 0xE4, 0xCD, 0x16, 0xCD, 0x19, 0xEB, 0xFE };
    memcpy(bs + 0x54, code, sizeof(code));
    static const char msg[] = "\r\nThis ApexOS disk is not bootable. Press a key to restart.\r\n";
    memcpy(bs + 0x71, msg, sizeof(msg));
    bs[510] = 0x55; bs[511] = 0xAA;
    st = WriteAt(Volume, 0, bs, 8192);
    if (NT_SUCCESS(st)) st = IoReadWriteDevice(Volume, TRUE, (Sectors - 1) * 512, bs, 512);
    if (!NT_SUCCESS(st)) goto out;

    /* ---- $LogFile: all FF */
    memset(buf, 0xFF, 0x20000);
    for (ULONG c = 0; c < logClusters && NT_SUCCESS(st); c += 0x20000 / CS) st = WriteAt(Volume, lcnLog + c, buf, 0x20000);
    if (!NT_SUCCESS(st)) goto out;

    /* ---- $AttrDef */
    memset(buf, 0, CS);
    ULONG attrDefSize = AttrDef(buf);
    st = WriteAt(Volume, lcnAttrDef, buf, CS);
    if (!NT_SUCCESS(st)) goto out;

    /* ---- $Bitmap: the clusters in use (from 0 to used), the rest free */
    for (ULONG off = 0; off < bmpClusters * CS; off += 0x20000) {
        memset(buf, 0, 0x20000);
        for (ULONGLONG c = (ULONGLONG)off * 8; c < used && c < ((ULONGLONG)off + 0x20000) * 8; c++) buf[c / 8 - off] |= (UCHAR)(1u << (c & 7));
        st = WriteAt(Volume, lcnBmp + off / CS, buf, MIN(0x20000u, bmpClusters * CS - off));
        if (!NT_SUCCESS(st)) goto out;
    }

    /* ---- $UpCase */
    PUSHORT up = (PUSHORT)buf;
    for (ULONG c = 0; c < 0x10000; c++) up[c] = (USHORT)c;
    for (ULONG r = 0; r < ARRAYSIZE(UpcaseRuns); r++)
        for (ULONG k = 0; k < UpcaseRuns[r].Count; k++) {
            ULONG c = UpcaseRuns[r].First + k * UpcaseRuns[r].Step;
            up[c] = (USHORT)(c + UpcaseRuns[r].Delta);
        }
    st = WriteAt(Volume, lcnUp, buf, 0x20000);
    if (!NT_SUCCESS(st)) goto out;

    /* ---- the MFT's bitmap: records 0-11 */
    memset(buf, 0, mftBmpClusters * CS);
    buf[0] = 0xFF; buf[1] = 0x0F;
    st = WriteAt(Volume, lcnMftBmp, buf, mftBmpClusters * CS);
    if (!NT_SUCCESS(st)) goto out;

    /* ---- the root's index block: an entry for each system file and the root itself, in order */
    SYSFILE files[] = {
        { L"$AttrDef", 4, CS, attrDefSize, SYS_ATTR }, { L"$BadClus", 8, 0, 0, SYS_ATTR },
        { L"$Bitmap", 6, (ULONGLONG)bmpClusters * CS, bmpBytes, SYS_ATTR }, { L"$Boot", 7, 8192, 8192, SYS_ATTR },
        { L"$Extend", 11, 0, 0, SYS_ATTR | 0x10000000u }, { L"$LogFile", 2, (ULONGLONG)logClusters * CS, (ULONGLONG)logClusters * CS, SYS_ATTR },
        { L"$MFT", 0, (ULONGLONG)mftClusters * CS, (ULONGLONG)records * REC, SYS_ATTR }, { L"$MFTMirr", 1, CS, 4 * REC, SYS_ATTR },
        { L"$Secure", 9, 0, 0, SYS_ATTR | 0x20000000u }, { L"$UpCase", 10, 0x20000, 0x20000, SYS_ATTR },
        { L"$Volume", 3, 0, 0, SYS_ATTR }, { L".", 5, 0, 0, SYS_ATTR | 0x10000000u },
    };
    memset(buf, 0, CS);
    memcpy(buf, "INDX", 4);
    *(PUSHORT)(buf + 4) = 0x28;
    *(PUSHORT)(buf + 6) = CS / 512 + 1;
    PUCHAR ih = buf + 0x18;
    ULONG eoff = 0x40;                                            /* after the update sequence array */
    *(PULONG)(ih + 0) = eoff - 0x18;
    for (ULONG i = 0; i < ARRAYSIZE(files); i++) {
        PUCHAR e = buf + eoff;
        ULONG key = FileName(e + 16, files[i].Name, files[i].Alloc, files[i].Size, files[i].Attr);
        ULONG rec = files[i].Record;
        *(PULONGLONG)(e + 0) = rec | ((ULONGLONG)(rec ? rec : 1) << 48);
        *(PUSHORT)(e + 8) = (USHORT)ALIGN_UP(16 + key, 8);
        *(PUSHORT)(e + 10) = (USHORT)key;
        eoff += ALIGN_UP(16 + key, 8);
    }
    *(PUSHORT)(buf + eoff + 8) = 16;
    *(PUSHORT)(buf + eoff + 12) = 2;
    eoff += 16;
    *(PULONG)(ih + 4) = eoff - 0x18;
    *(PULONG)(ih + 8) = CS - 0x18;
    Fixup(buf, CS);
    st = WriteAt(Volume, lcnIdx, buf, CS);
    if (!NT_SUCCESS(st)) goto out;

    /* ---- records 0-15 */
    RECB b;
    UCHAR fn[160];
    ULONG n;
    #define NAMEFOR(i) n = FileName(fn, files[i].Name, files[i].Alloc, files[i].Size, files[i].Attr); Resident(&b, 0x30, NULL, 0, fn, n, 1)
    /* 0 $MFT */
    RecBegin(&b, mft + 0 * REC, 0, 1);
    StdInfo(&b, SYS_ATTR);
    NAMEFOR(6);
    NonResident(&b, 0x80, NULL, 0, lcnMft, mftClusters, (ULONGLONG)records * REC);
    NonResident(&b, 0xB0, NULL, 0, lcnMftBmp, mftBmpClusters, mftBmpBytes);
    RecEnd(&b);
    /* 1 $MFTMirr */
    RecBegin(&b, mft + 1 * REC, 1, 1);
    StdInfo(&b, SYS_ATTR);
    NAMEFOR(7);
    NonResident(&b, 0x80, NULL, 0, lcnMirr, 1, 4 * REC);
    RecEnd(&b);
    /* 2 $LogFile */
    RecBegin(&b, mft + 2 * REC, 2, 1);
    StdInfo(&b, SYS_ATTR);
    NAMEFOR(5);
    NonResident(&b, 0x80, NULL, 0, lcnLog, logClusters, (ULONGLONG)logClusters * CS);
    RecEnd(&b);
    /* 3 $Volume */
    RecBegin(&b, mft + 3 * REC, 3, 1);
    StdInfo(&b, SYS_ATTR);
    NAMEFOR(10);
    WCHAR lab[33];
    ULONG ln = 0;
    for (; Label && Label[ln] && ln < 32; ln++) lab[ln] = (UCHAR)Label[ln];
    Resident(&b, 0x60, NULL, 0, lab, ln * 2, 0);
    UCHAR vi[12] = { 0 };
    vi[8] = 3; vi[9] = 1;
    Resident(&b, 0x70, NULL, 0, vi, 12, 0);
    Resident(&b, 0x80, NULL, 0, NULL, 0, 0);
    RecEnd(&b);
    /* 4 $AttrDef */
    RecBegin(&b, mft + 4 * REC, 4, 1);
    StdInfo(&b, SYS_ATTR);
    NAMEFOR(0);
    NonResident(&b, 0x80, NULL, 0, lcnAttrDef, 1, attrDefSize);
    RecEnd(&b);
    /* 5 the root */
    RecBegin(&b, mft + 5 * REC, 5, 3);
    StdInfo(&b, SYS_ATTR);
    NAMEFOR(11);
    IndexRoot(&b, I30, 4, 0x30, 1, TRUE);
    NonResident(&b, 0xA0, I30, 4, lcnIdx, 1, CS);
    UCHAR ibm[8] = { 1 };
    Resident(&b, 0xB0, I30, 4, ibm, 8, 0);
    RecEnd(&b);
    /* 6 $Bitmap */
    RecBegin(&b, mft + 6 * REC, 6, 1);
    StdInfo(&b, SYS_ATTR);
    NAMEFOR(2);
    NonResident(&b, 0x80, NULL, 0, lcnBmp, bmpClusters, bmpBytes);
    RecEnd(&b);
    /* 7 $Boot */
    RecBegin(&b, mft + 7 * REC, 7, 1);
    StdInfo(&b, SYS_ATTR);
    NAMEFOR(3);
    NonResident(&b, 0x80, NULL, 0, 0, 2, 8192);
    RecEnd(&b);
    /* 8 $BadClus: $Bad, sparse, as long as the volume */
    RecBegin(&b, mft + 8 * REC, 8, 1);
    StdInfo(&b, SYS_ATTR);
    NAMEFOR(1);
    Resident(&b, 0x80, NULL, 0, NULL, 0, 0);
    NonResident(&b, 0x80, L"$Bad", 4, ~0ull, total, total * CS);
    RecEnd(&b);
    /* 9 $Secure: no security descriptors yet */
    RecBegin(&b, mft + 9 * REC, 9, 1 | 8);                         /* in use, a view index */
    StdInfo(&b, SYS_ATTR);
    NAMEFOR(8);
    Resident(&b, 0x80, L"$SDS", 4, NULL, 0, 0);
    IndexRoot(&b, L"$SDH", 4, 0, 0x12, FALSE);
    IndexRoot(&b, L"$SII", 4, 0, 0x10, FALSE);
    RecEnd(&b);
    /* 10 $UpCase */
    RecBegin(&b, mft + 10 * REC, 10, 1);
    StdInfo(&b, SYS_ATTR);
    NAMEFOR(9);
    NonResident(&b, 0x80, NULL, 0, lcnUp, 0x20000 / CS, 0x20000);
    RecEnd(&b);
    /* 11 $Extend: an empty folder */
    RecBegin(&b, mft + 11 * REC, 11, 3);
    StdInfo(&b, SYS_ATTR);
    NAMEFOR(4);
    IndexRoot(&b, I30, 4, 0x30, 1, FALSE);
    RecEnd(&b);
    #undef NAMEFOR
    /* 12-15: reserved, not in use */
    for (ULONG r = 12; r < 16; r++) { RecBegin(&b, mft + r * REC, r, 0); RecEnd(&b); }
    for (ULONG r = 0; r < 16; r++) Fixup(mft + r * REC, REC);
    st = WriteAt(Volume, lcnMft, mft, 16 * REC);
    if (NT_SUCCESS(st)) st = WriteAt(Volume, lcnMirr, mft, 4 * REC);
    if (!NT_SUCCESS(st)) goto out;

    /* ---- the rest of the MFT: empty records */
    for (ULONG r = 16; r < records && NT_SUCCESS(st);) {
        ULONG k = 0;
        for (; k < 0x20000 / REC && r + k < records; k++) {
            RecBegin(&b, buf + k * REC, r + k, 0);
            RecEnd(&b);
            Fixup(buf + k * REC, REC);
        }
        st = IoReadWriteDevice(Volume, TRUE, lcnMft * CS + (ULONGLONG)r * REC, buf, k * REC);
        r += k;
    }
    DbgPrint("NtfsFormat: %u MB, %u clusters of 4 KB, %u MFT records, serial %08X\n", (ULONG)(volBytes >> 20), (ULONG)total, records, (ULONG)serial);
out:
    if (buf) ExFreePool(buf);
    if (mft) ExFreePool(mft);
    return st;
}
