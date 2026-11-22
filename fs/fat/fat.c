/*
 * fat.c - FAT12, FAT16 and FAT32 file system driver (the counterpart of NT's fastfat.sys).
 * FAT12/16 keep the root directory in a fixed area; here that root is "cluster 0".
 *
 * Read/write, long file names (VFAT), nested folders, create, delete,
 * rename, truncate/extend. Every change is written through to the disk
 * immediately, so switching the VM off never loses committed data.
 */
#include "../fsrtl.h"

#define FAT_EOC         0x0FFFFFF8u
#define FAT_MASK        0x0FFFFFFFu
#define ATTR_LFN        0x0F
#define ATTR_VOLUME     0x08
#define ATTR_DIRECTORY  0x10

typedef struct _FAT_VCB {
    PDEVICE_OBJECT Real;
    ULONG SectorsPerCluster, ClusterSize;
    ULONG FatStart, FatSectors, NumFats;
    ULONG DataStart;
    ULONG RootCluster;
    ULONG TotalClusters;
    ULONG FreeClusters;             /* 0xFFFFFFFF = not counted yet */
    ULONG NextFree;
    ULONG FsInfoSector;
    ULONG FatBits;                  /* 12, 16 or 32 */
    ULONG RootSector, RootEntries;  /* FAT12/16: the fixed root directory */
    ULONG Serial;
    WCHAR Label[12];
    BOOLEAN FsInfoDirty;
    BOOLEAN WasDirty;               /* found not shut down properly at mount (Milestone 38) */
    BOOLEAN Marked;                 /* the dirty mark is on the disk */
    FAST_MUTEX Lock;
    UCHAR Sec[512];                 /* scratch sector */
    PUCHAR Cluster;                 /* scratch cluster */
} FAT_VCB, *PFAT_VCB;

typedef struct _FAT_FCB {
    BOOLEAN Directory, Root, Deleted;
    ULONG FirstCluster;
    ULONG Size;
    UCHAR Attr;
    ULONG ParentCluster;            /* first cluster of the containing directory */
    ULONG EntryIndex;               /* index of the 8.3 entry in the parent */
    ULONG LfnCount;                 /* long-name entries in front of it */
    USHORT CTime, CDate, WTime, WDate, ADate;
    ULONG HintIndex, HintCluster;   /* last chain position looked up */
} FAT_FCB, *PFAT_FCB;

typedef struct _FAT_CCB { ULONG DirIndex; } FAT_CCB, *PFAT_CCB;

typedef struct _FAT_DIRENT {
    ULONG Index;                    /* 8.3 entry index */
    ULONG LfnCount;
    UCHAR Raw[32];
    WCHAR Name[256];
    ULONG NameLen;
    UCHAR Short[11];
} FAT_DIRENT;

static PDRIVER_OBJECT FatDriver;
static NTSTATUS FatSetClean(struct _FAT_VCB *v, BOOLEAN Clean);
static BOOLEAN FatReadClean(struct _FAT_VCB *v);

/* ------------------------------------------------------------ time */
static VOID FatNow(PUSHORT Time, PUSHORT Date)
{
    LARGE_INTEGER t;
    TIME_FIELDS tf;
    KeQuerySystemTime(&t);
    RtlTimeToTimeFields(&t, &tf);
    if (tf.Year < 1980) tf.Year = 1980;
    *Date = (USHORT)(((tf.Year - 1980) << 9) | (tf.Month << 5) | tf.Day);
    *Time = (USHORT)((tf.Hour << 11) | (tf.Minute << 5) | (tf.Second / 2));
}

static LARGE_INTEGER FatToNtTime(USHORT Date, USHORT Time)
{
    LARGE_INTEGER t = { .QuadPart = 0 };
    if (!Date) return t;
    TIME_FIELDS tf = { (SHORT)(1980 + (Date >> 9)), (SHORT)((Date >> 5) & 15), (SHORT)(Date & 31),
                       (SHORT)(Time >> 11), (SHORT)((Time >> 5) & 63), (SHORT)((Time & 31) * 2), 0, 0 };
    if (!tf.Month) tf.Month = 1;
    if (!tf.Day) tf.Day = 1;
    RtlTimeFieldsToTime(&tf, &t);
    return t;
}

/* ------------------------------------------------------------ FAT table */
static inline ULONG FatClusterLba(PFAT_VCB v, ULONG Cl) { return v->DataStart + (Cl - 2) * v->SectorsPerCluster; }

static NTSTATUS FatRead(PFAT_VCB v, ULONG Lba, PVOID Buf, ULONG Sectors)
{
    return CcReadDevice(v->Real, (ULONGLONG)Lba * 512, Buf, Sectors * 512);
}

static NTSTATUS FatWrite(PFAT_VCB v, ULONG Lba, PVOID Buf, ULONG Sectors)
{
    return CcWriteDevice(v->Real, (ULONGLONG)Lba * 512, Buf, Sectors * 512);
}

/* FAT12 entries are 12 bits and may straddle two sectors */
static NTSTATUS Fat12Pair(PFAT_VCB v, ULONG Lba, PUCHAR Two)
{
    NTSTATUS st = FatRead(v, Lba, Two, 1);
    if (NT_SUCCESS(st)) st = FatRead(v, Lba + 1, Two + 512, 1);
    return st;
}

static NTSTATUS FatGetNext(PFAT_VCB v, ULONG Cl, PULONG Next)
{
    if (v->FatBits == 12) {
        ULONG off = Cl + Cl / 2;
        UCHAR two[1024];
        NTSTATUS st = Fat12Pair(v, v->FatStart + off / 512, two);
        if (!NT_SUCCESS(st)) return st;
        ULONG w = two[off % 512] | ((ULONG)two[off % 512 + 1] << 8);
        w = (Cl & 1) ? w >> 4 : w & 0xFFF;
        *Next = w >= 0xFF8 ? FAT_MASK : w == 0xFF7 ? 0x0FFFFFF7 : w;
        return STATUS_SUCCESS;
    }
    if (v->FatBits == 16) {
        ULONG off = Cl * 2;
        NTSTATUS st = FatRead(v, v->FatStart + off / 512, v->Sec, 1);
        if (!NT_SUCCESS(st)) return st;
        ULONG w = *(PUSHORT)(v->Sec + off % 512);
        *Next = w >= 0xFFF8 ? FAT_MASK : w == 0xFFF7 ? 0x0FFFFFF7 : w;
        return STATUS_SUCCESS;
    }
    ULONG off = Cl * 4;
    NTSTATUS st = FatRead(v, v->FatStart + off / 512, v->Sec, 1);
    if (!NT_SUCCESS(st)) return st;
    *Next = *(PULONG)(v->Sec + off % 512) & FAT_MASK;
    return STATUS_SUCCESS;
}

static NTSTATUS FatSetNext(PFAT_VCB v, ULONG Cl, ULONG Value)
{
    if (v->FatBits == 12) {
        ULONG off = Cl + Cl / 2, w = Value >= FAT_EOC ? 0xFFF : Value & 0xFFF;
        for (ULONG f = 0; f < v->NumFats; f++) {
            ULONG lba = v->FatStart + f * v->FatSectors + off / 512;
            UCHAR two[1024];
            NTSTATUS st = Fat12Pair(v, lba, two);
            if (!NT_SUCCESS(st)) return st;
            ULONG o = off % 512;
            if (Cl & 1) { two[o] = (UCHAR)((two[o] & 0x0F) | ((w & 0x0F) << 4)); two[o + 1] = (UCHAR)(w >> 4); }
            else { two[o] = (UCHAR)w; two[o + 1] = (UCHAR)((two[o + 1] & 0xF0) | (w >> 8)); }
            st = FatWrite(v, lba, two, 1);
            if (NT_SUCCESS(st) && o == 511) st = FatWrite(v, lba + 1, two + 512, 1);
            if (!NT_SUCCESS(st)) return st;
        }
        return STATUS_SUCCESS;
    }
    if (v->FatBits == 16) {
        ULONG off = Cl * 2;
        for (ULONG f = 0; f < v->NumFats; f++) {
            ULONG lba = v->FatStart + f * v->FatSectors + off / 512;
            NTSTATUS st = FatRead(v, lba, v->Sec, 1);
            if (!NT_SUCCESS(st)) return st;
            *(PUSHORT)(v->Sec + off % 512) = (USHORT)(Value >= FAT_EOC ? 0xFFFF : Value);
            st = FatWrite(v, lba, v->Sec, 1);
            if (!NT_SUCCESS(st)) return st;
        }
        return STATUS_SUCCESS;
    }
    ULONG off = Cl * 4;
    for (ULONG f = 0; f < v->NumFats; f++) {
        ULONG lba = v->FatStart + f * v->FatSectors + off / 512;
        NTSTATUS st = FatRead(v, lba, v->Sec, 1);
        if (!NT_SUCCESS(st)) return st;
        PULONG e = (PULONG)(v->Sec + off % 512);
        *e = (*e & ~FAT_MASK) | (Value & FAT_MASK);
        st = FatWrite(v, lba, v->Sec, 1);
        if (!NT_SUCCESS(st)) return st;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS FatCountFree(PFAT_VCB v)
{
    ULONG freeCount = 0;
    if (v->FatBits != 32) {
        for (ULONG cl = 2; cl < v->TotalClusters + 2; cl++) {
            ULONG next;
            NTSTATUS st = FatGetNext(v, cl, &next);
            if (!NT_SUCCESS(st)) return st;
            if (!next) freeCount++;
        }
        v->FreeClusters = freeCount;
        return STATUS_SUCCESS;
    }
    for (ULONG s = 0; s < v->FatSectors; s++) {
        NTSTATUS st = FatRead(v, v->FatStart + s, v->Sec, 1);
        if (!NT_SUCCESS(st)) return st;
        PULONG e = (PULONG)v->Sec;
        for (ULONG i = 0; i < 128; i++) {
            ULONG cl = s * 128 + i;
            if (cl >= 2 && cl < v->TotalClusters + 2 && !(e[i] & FAT_MASK)) freeCount++;
        }
    }
    v->FreeClusters = freeCount;
    return STATUS_SUCCESS;
}

static NTSTATUS FatWriteFsInfo(PFAT_VCB v)
{
    if (!v->FsInfoSector || !v->FsInfoDirty) return STATUS_SUCCESS;
    NTSTATUS st = FatRead(v, v->FsInfoSector, v->Sec, 1);
    if (!NT_SUCCESS(st)) return st;
    if (*(PULONG)v->Sec != 0x41615252) return STATUS_SUCCESS;
    *(PULONG)(v->Sec + 488) = v->FreeClusters;
    *(PULONG)(v->Sec + 492) = v->NextFree;
    v->FsInfoDirty = FALSE;
    return FatWrite(v, v->FsInfoSector, v->Sec, 1);
}

static NTSTATUS FatZeroCluster(PFAT_VCB v, ULONG Cl)
{
    memset(v->Cluster, 0, v->ClusterSize);
    return FatWrite(v, FatClusterLba(v, Cl), v->Cluster, v->SectorsPerCluster);
}

/* allocate one cluster, link it after Prev (0 = start of a new chain) */
static NTSTATUS FatAllocate(PFAT_VCB v, ULONG Prev, BOOLEAN Zero, PULONG Out)
{
    if (v->FreeClusters == 0xFFFFFFFF) FatCountFree(v);
    if (v->FreeClusters == 0) return STATUS_DISK_FULL;
    ULONG start = (v->NextFree >= 2 && v->NextFree < v->TotalClusters + 2) ? v->NextFree : 2;
    ULONG cl = start;
    for (ULONG n = 0; n < v->TotalClusters; n++) {
        ULONG next;
        NTSTATUS st = FatGetNext(v, cl, &next);
        if (!NT_SUCCESS(st)) return st;
        if (next == 0) {
            st = FatSetNext(v, cl, FAT_MASK);
            if (!NT_SUCCESS(st)) return st;
            if (Prev) {
                st = FatSetNext(v, Prev, cl);
                if (!NT_SUCCESS(st)) return st;
            }
            if (Zero) FatZeroCluster(v, cl);
            v->FreeClusters--;
            v->NextFree = cl + 1;
            v->FsInfoDirty = TRUE;
            *Out = cl;
            return STATUS_SUCCESS;
        }
        if (++cl >= v->TotalClusters + 2) cl = 2;
    }
    v->FreeClusters = 0;
    return STATUS_DISK_FULL;
}

static NTSTATUS FatFreeChain(PFAT_VCB v, ULONG Cl)
{
    ULONG guard = 0;
    while (Cl >= 2 && Cl < FAT_EOC && guard++ <= v->TotalClusters) {
        ULONG next;
        NTSTATUS st = FatGetNext(v, Cl, &next);
        if (!NT_SUCCESS(st)) return st;
        st = FatSetNext(v, Cl, 0);
        if (!NT_SUCCESS(st)) return st;
        if (v->FreeClusters != 0xFFFFFFFF) v->FreeClusters++;
        if (Cl < v->NextFree) v->NextFree = Cl;
        v->FsInfoDirty = TRUE;
        Cl = next;
    }
    return STATUS_SUCCESS;
}

/* cluster number at chain position Index; Extend allocates missing clusters */
static NTSTATUS FatWalk(PFAT_VCB v, PULONG First, ULONG Index, BOOLEAN Extend, BOOLEAN ZeroNew,
                        PULONG HintIndex, PULONG HintCluster, PULONG Out)
{
    if (*First < 2) {
        if (!Extend) return STATUS_END_OF_FILE;
        NTSTATUS st = FatAllocate(v, 0, ZeroNew, First);
        if (!NT_SUCCESS(st)) return st;
        if (HintIndex) { *HintIndex = 0; *HintCluster = *First; }
    }
    ULONG i = 0, cl = *First;
    if (HintIndex && *HintCluster >= 2 && *HintIndex <= Index) { i = *HintIndex; cl = *HintCluster; }
    while (i < Index) {
        ULONG next;
        NTSTATUS st = FatGetNext(v, cl, &next);
        if (!NT_SUCCESS(st)) return st;
        if (next >= FAT_EOC || next < 2) {
            if (!Extend) return STATUS_END_OF_FILE;
            st = FatAllocate(v, cl, ZeroNew, &next);
            if (!NT_SUCCESS(st)) return st;
        }
        cl = next;
        i++;
    }
    if (HintIndex) { *HintIndex = i; *HintCluster = cl; }
    *Out = cl;
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------ directory entries */
static NTSTATUS FatEntryLocation(PFAT_VCB v, ULONG DirCluster, ULONG Index, BOOLEAN Extend, PULONG Lba, PULONG Off)
{
    if (v->FatBits != 32 && DirCluster == 0) {              /* the fixed FAT12/16 root directory */
        if (Index >= v->RootEntries) return Extend ? STATUS_DISK_FULL : STATUS_END_OF_FILE;
        *Lba = v->RootSector + Index / 16;
        *Off = (Index % 16) * 32;
        return STATUS_SUCCESS;
    }
    ULONG perCluster = v->ClusterSize / 32;
    ULONG first = DirCluster, cl;
    NTSTATUS st = FatWalk(v, &first, Index / perCluster, Extend, TRUE, NULL, NULL, &cl);
    if (!NT_SUCCESS(st)) return st;
    ULONG byteInCluster = (Index % perCluster) * 32;
    *Lba = FatClusterLba(v, cl) + byteInCluster / 512;
    *Off = byteInCluster % 512;
    return STATUS_SUCCESS;
}

static NTSTATUS FatReadEntry(PFAT_VCB v, ULONG Dir, ULONG Index, PUCHAR Out)
{
    ULONG lba, off;
    NTSTATUS st = FatEntryLocation(v, Dir, Index, FALSE, &lba, &off);
    if (!NT_SUCCESS(st)) return st;
    st = FatRead(v, lba, v->Sec, 1);
    if (NT_SUCCESS(st)) memcpy(Out, v->Sec + off, 32);
    return st;
}

static NTSTATUS FatWriteEntry(PFAT_VCB v, ULONG Dir, ULONG Index, const UCHAR *In)
{
    ULONG lba, off;
    NTSTATUS st = FatEntryLocation(v, Dir, Index, TRUE, &lba, &off);
    if (!NT_SUCCESS(st)) return st;
    st = FatRead(v, lba, v->Sec, 1);
    if (!NT_SUCCESS(st)) return st;
    memcpy(v->Sec + off, In, 32);
    return FatWrite(v, lba, v->Sec, 1);
}

static UCHAR FatChecksum(const UCHAR *Short)
{
    UCHAR sum = 0;
    for (int i = 0; i < 11; i++) sum = (UCHAR)(((sum & 1) << 7) + (sum >> 1) + Short[i]);
    return sum;
}

static ULONG FatShortToName(const UCHAR *e, PWCHAR Out)
{
    ULONG n = 0;
    BOOLEAN lowBase = (e[12] & 0x08) != 0, lowExt = (e[12] & 0x10) != 0;
    for (int i = 0; i < 8 && e[i] != ' '; i++) {
        UCHAR c = (i == 0 && e[0] == 0x05) ? 0xE5 : e[i];
        Out[n++] = (lowBase && c >= 'A' && c <= 'Z') ? c + 32 : c;
    }
    if (e[8] != ' ') {
        Out[n++] = '.';
        for (int i = 8; i < 11 && e[i] != ' '; i++)
            Out[n++] = (lowExt && e[i] >= 'A' && e[i] <= 'Z') ? e[i] + 32 : e[i];
    }
    Out[n] = 0;
    return n;
}

/* next live entry at or after *Index; skips deleted, labels, "." and ".." */
static NTSTATUS FatNextDirEntry(PFAT_VCB v, ULONG Dir, PULONG Index, FAT_DIRENT *Out)
{
    WCHAR lfn[260];
    int lfnSeq = -1;
    UCHAR lfnSum = 0;
    ULONG lfnStart = 0;
    for (;; (*Index)++) {
        UCHAR e[32];
        NTSTATUS st = FatReadEntry(v, Dir, *Index, e);
        if (st == STATUS_END_OF_FILE) return STATUS_NO_MORE_FILES;
        if (!NT_SUCCESS(st)) return st;
        if (e[0] == 0x00) return STATUS_NO_MORE_FILES;
        if (e[0] == 0xE5) { lfnSeq = -1; continue; }
        if (e[11] == ATTR_LFN) {
            int ord = e[0] & 0x1F;
            if (e[0] & 0x40) {
                lfnSeq = ord;
                lfnSum = e[13];
                lfnStart = *Index;
                memset(lfn, 0, sizeof(lfn));
            } else if (lfnSeq < 0 || ord != lfnSeq - 1 || e[13] != lfnSum) {
                lfnSeq = -1;
                continue;
            } else {
                lfnSeq = ord;
            }
            if (ord < 1 || ord > 20) { lfnSeq = -1; continue; }
            static const UCHAR pos[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
            for (int k = 0; k < 13; k++)
                lfn[(ord - 1) * 13 + k] = (WCHAR)(e[pos[k]] | (e[pos[k] + 1] << 8));
            continue;
        }
        if (e[11] & ATTR_VOLUME) { lfnSeq = -1; continue; }
        if (e[0] == '.' && (e[1] == ' ' || (e[1] == '.' && e[2] == ' '))) { lfnSeq = -1; continue; }

        Out->Index = *Index;
        memcpy(Out->Raw, e, 32);
        memcpy(Out->Short, e, 11);
        if (lfnSeq == 1 && lfnSum == FatChecksum(e)) {
            ULONG n = 0;
            while (n < 255 && lfn[n] && lfn[n] != 0xFFFF) n++;
            memcpy(Out->Name, lfn, n * 2);
            Out->Name[n] = 0;
            Out->NameLen = n;
            Out->LfnCount = *Index - lfnStart;
        } else {
            Out->NameLen = FatShortToName(e, Out->Name);
            Out->LfnCount = 0;
        }
        (*Index)++;
        return STATUS_SUCCESS;
    }
}

static NTSTATUS FatLookup(PFAT_VCB v, ULONG Dir, PCWSTR Name, ULONG Len, FAT_DIRENT *Out)
{
    ULONG idx = 0;
    NTSTATUS st;
    while ((st = FatNextDirEntry(v, Dir, &idx, Out)) == STATUS_SUCCESS) {
        if (FsRtlNamesEqual(Out->Name, Out->NameLen, Name, Len)) return STATUS_SUCCESS;
        WCHAR sn[13];
        ULONG sl = FatShortToName(Out->Raw, sn);
        if (FsRtlNamesEqual(sn, sl, Name, Len)) return STATUS_SUCCESS;
    }
    return st == STATUS_NO_MORE_FILES ? STATUS_OBJECT_NAME_NOT_FOUND : st;
}

static BOOLEAN FatShortExists(PFAT_VCB v, ULONG Dir, const UCHAR *Short)
{
    ULONG idx = 0;
    FAT_DIRENT e;
    while (FatNextDirEntry(v, Dir, &idx, &e) == STATUS_SUCCESS)
        if (!memcmp(e.Short, Short, 11)) return TRUE;
    return FALSE;
}

static BOOLEAN FatValidShortChar(WCHAR c)
{
    if (c >= 'A' && c <= 'Z') return TRUE;
    if (c >= '0' && c <= '9') return TRUE;
    return c && c < 128 && strchr("!#$%&'()-@^_`{}~", (int)c) != NULL;
}

static BOOLEAN FatValidLongName(PCWSTR Name, ULONG Len)
{
    if (Len == 0 || Len > 255) return FALSE;
    for (ULONG i = 0; i < Len; i++)
        if (Name[i] < 32 || (Name[i] < 128 && strchr("\\/:*?\"<>|", (int)Name[i]))) return FALSE;
    if (Name[Len - 1] == '.' || Name[Len - 1] == ' ') return FALSE;
    return TRUE;
}

/* Build the 8.3 name. NeedLfn is FALSE when the name is a plain 8.3 name. */
static VOID FatMakeShortName(PFAT_VCB v, ULONG Dir, PCWSTR Name, ULONG Len, UCHAR Out[11],
                             PBOOLEAN NeedLfn, PUCHAR CaseFlags)
{
    memset(Out, ' ', 11);
    *CaseFlags = 0;
    LONG dot = -1;
    for (ULONG i = 0; i < Len; i++) if (Name[i] == '.') dot = (LONG)i;
    if (dot == 0) dot = -1;
    ULONG baseLen = dot >= 0 ? (ULONG)dot : Len;
    ULONG extLen = dot >= 0 ? Len - dot - 1 : 0;

    /* fits exactly? (all-upper or all-lower per part, valid characters) */
    BOOLEAN fits = baseLen >= 1 && baseLen <= 8 && extLen <= 3;
    int caseBase = 0, caseExt = 0;            /* 1 upper, 2 lower, 3 mixed */
    for (ULONG i = 0; fits && i < Len; i++) {
        if ((LONG)i == dot) continue;
        WCHAR c = Name[i];
        int *cs = (LONG)i < dot || dot < 0 ? &caseBase : &caseExt;
        if (c >= 'a' && c <= 'z') { *cs |= 2; c -= 32; }
        else if (c >= 'A' && c <= 'Z') *cs |= 1;
        if (!FatValidShortChar(c)) fits = FALSE;
    }
    if (fits && caseBase != 3 && caseExt != 3) {
        for (ULONG i = 0; i < baseLen; i++) Out[i] = (UCHAR)RtlUpcaseUnicodeChar(Name[i]);
        for (ULONG i = 0; i < extLen; i++) Out[8 + i] = (UCHAR)RtlUpcaseUnicodeChar(Name[dot + 1 + i]);
        if (Out[0] == 0xE5) Out[0] = 0x05;
        if (caseBase == 2) *CaseFlags |= 0x08;
        if (caseExt == 2) *CaseFlags |= 0x10;
        *NeedLfn = FALSE;
        return;
    }

    /* basis name + "~N" numeric tail */
    *NeedLfn = TRUE;
    UCHAR base[8], ext[3];
    ULONG bl = 0, el = 0;
    for (ULONG i = 0; i < baseLen && bl < 8; i++) {
        WCHAR c = RtlUpcaseUnicodeChar(Name[i]);
        if (c == ' ' || c == '.') continue;
        base[bl++] = FatValidShortChar(c) ? (UCHAR)c : '_';
    }
    for (ULONG i = 0; i < extLen && el < 3; i++) {
        WCHAR c = RtlUpcaseUnicodeChar(Name[dot + 1 + i]);
        if (c == ' ' || c == '.') continue;
        ext[el++] = FatValidShortChar(c) ? (UCHAR)c : '_';
    }
    if (bl == 0) base[bl++] = '_';
    for (ULONG n = 1; n < 1000000; n++) {
        CHAR tail[8];
        _snprintf(tail, sizeof(tail), "~%u", n);
        ULONG tl = (ULONG)strlen(tail);
        ULONG keep = MIN(bl, 8 - tl);
        memset(Out, ' ', 11);
        memcpy(Out, base, keep);
        memcpy(Out + keep, tail, tl);
        memcpy(Out + 8, ext, el);
        if (!FatShortExists(v, Dir, Out)) return;
    }
}

/* Find (or make) Count consecutive free entries in a directory. */
static NTSTATUS FatFindFreeRun(PFAT_VCB v, ULONG Dir, ULONG Count, PULONG Start)
{
    ULONG run = 0, runStart = 0;
    for (ULONG idx = 0; idx < 65536; idx++) {
        UCHAR e[32];
        NTSTATUS st = FatReadEntry(v, Dir, idx, e);
        if (st == STATUS_END_OF_FILE) {
            /* past the allocated clusters: new clusters are zeroed, so everything here is free */
            if (!run) runStart = idx;
            *Start = runStart;
            return STATUS_SUCCESS;
        }
        if (!NT_SUCCESS(st)) return st;
        if (e[0] == 0x00 || e[0] == 0xE5) {
            if (!run) runStart = idx;
            if (++run >= Count) { *Start = runStart; return STATUS_SUCCESS; }
            if (e[0] == 0x00) {               /* end marker: the rest is free too */
                *Start = runStart;
                return STATUS_SUCCESS;
            }
        } else {
            run = 0;
        }
    }
    return STATUS_DISK_FULL;
}

static NTSTATUS FatAddEntry(PFAT_VCB v, ULONG Dir, PCWSTR Name, ULONG Len, const UCHAR *Template, FAT_DIRENT *Out)
{
    UCHAR shortName[11], caseFlags;
    BOOLEAN needLfn;
    FatMakeShortName(v, Dir, Name, Len, shortName, &needLfn, &caseFlags);
    ULONG lfnEntries = needLfn ? (Len + 12) / 13 : 0;
    ULONG start = 0;
    NTSTATUS st = FatFindFreeRun(v, Dir, lfnEntries + 1, &start);
    if (!NT_SUCCESS(st)) return st;

    UCHAR sum = FatChecksum(shortName);
    for (ULONG k = 0; k < lfnEntries; k++) {
        ULONG ord = lfnEntries - k;
        UCHAR e[32];
        memset(e, 0, 32);
        e[0] = (UCHAR)(ord | (k == 0 ? 0x40 : 0));
        e[11] = ATTR_LFN;
        e[13] = sum;
        static const UCHAR pos[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
        for (int c = 0; c < 13; c++) {
            ULONG ci = (ord - 1) * 13 + c;
            USHORT ch = ci < Len ? Name[ci] : (ci == Len ? 0x0000 : 0xFFFF);
            e[pos[c]] = (UCHAR)ch;
            e[pos[c] + 1] = (UCHAR)(ch >> 8);
        }
        st = FatWriteEntry(v, Dir, start + k, e);
        if (!NT_SUCCESS(st)) return st;
    }
    UCHAR e[32];
    memcpy(e, Template, 32);
    memcpy(e, shortName, 11);
    e[12] = needLfn ? 0 : caseFlags;
    st = FatWriteEntry(v, Dir, start + lfnEntries, e);
    if (!NT_SUCCESS(st)) return st;
    if (Out) {
        Out->Index = start + lfnEntries;
        Out->LfnCount = lfnEntries;
        memcpy(Out->Raw, e, 32);
        memcpy(Out->Short, shortName, 11);
        memcpy(Out->Name, Name, Len * 2);
        Out->Name[Len] = 0;
        Out->NameLen = Len;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS FatRemoveEntry(PFAT_VCB v, ULONG Dir, ULONG Index, ULONG LfnCount)
{
    for (ULONG i = Index - LfnCount; i <= Index; i++) {
        UCHAR e[32];
        NTSTATUS st = FatReadEntry(v, Dir, i, e);
        if (!NT_SUCCESS(st)) return st;
        e[0] = 0xE5;
        st = FatWriteEntry(v, Dir, i, e);
        if (!NT_SUCCESS(st)) return st;
    }
    return STATUS_SUCCESS;
}

static ULONG FatEntryCluster(const UCHAR *e)
{
    return ((ULONG)*(PUSHORT)(e + 20) << 16) | *(PUSHORT)(e + 26);
}

static VOID FatSetEntryCluster(PUCHAR e, ULONG Cl)
{
    *(PUSHORT)(e + 20) = (USHORT)(Cl >> 16);
    *(PUSHORT)(e + 26) = (USHORT)Cl;
}

static NTSTATUS FatUpdateEntry(PFAT_VCB v, PFAT_FCB f)
{
    if (f->Root || f->Deleted) return STATUS_SUCCESS;
    UCHAR e[32];
    NTSTATUS st = FatReadEntry(v, f->ParentCluster, f->EntryIndex, e);
    if (!NT_SUCCESS(st)) return st;
    FatSetEntryCluster(e, f->FirstCluster);
    *(PULONG)(e + 28) = f->Directory ? 0 : f->Size;
    e[11] = f->Attr;
    *(PUSHORT)(e + 22) = f->WTime;
    *(PUSHORT)(e + 24) = f->WDate;
    *(PUSHORT)(e + 18) = f->ADate;
    return FatWriteEntry(v, f->ParentCluster, f->EntryIndex, e);
}

static BOOLEAN FatDirectoryEmpty(PFAT_VCB v, ULONG Dir)
{
    ULONG idx = 0;
    FAT_DIRENT e;
    return FatNextDirEntry(v, Dir, &idx, &e) != STATUS_SUCCESS;
}

static VOID FatFcbFromEntry(PFAT_FCB f, ULONG Parent, FAT_DIRENT *d)
{
    memset(f, 0, sizeof(*f));
    f->Attr = d->Raw[11];
    f->Directory = (f->Attr & ATTR_DIRECTORY) != 0;
    f->FirstCluster = FatEntryCluster(d->Raw);
    f->Size = *(PULONG)(d->Raw + 28);
    f->ParentCluster = Parent;
    f->EntryIndex = d->Index;
    f->LfnCount = d->LfnCount;
    f->CTime = *(PUSHORT)(d->Raw + 14);
    f->CDate = *(PUSHORT)(d->Raw + 16);
    f->ADate = *(PUSHORT)(d->Raw + 18);
    f->WTime = *(PUSHORT)(d->Raw + 22);
    f->WDate = *(PUSHORT)(d->Raw + 24);
}

/* ------------------------------------------------------------ create */
static NTSTATUS FatCreate(PFAT_VCB v, PIRP Irp, PIO_STACK_LOCATION sp)
{
    PFILE_OBJECT fo = sp->FileObject;
    ULONG disp = sp->Parameters.Create.Options >> 24;
    ULONG opts = sp->Parameters.Create.Options & 0xFFFFFF;
    BOOLEAN wantDir = (opts & FILE_DIRECTORY_FILE) != 0;

    FAT_FCB cur;
    memset(&cur, 0, sizeof(cur));
    cur.Directory = cur.Root = TRUE;
    cur.FirstCluster = v->RootCluster;
    cur.Attr = ATTR_DIRECTORY;

    PCWSTR path = fo->FileName.Buffer, comp;
    ULONG n;
    ULONG_PTR info = FILE_OPENED;
    while ((n = FsRtlNextComponent(&path, &comp)) != 0) {
        if (!cur.Directory) return STATUS_OBJECT_PATH_NOT_FOUND;
        BOOLEAN last = *path == 0 || (path[0] == '\\' && path[1] == 0);
        FAT_DIRENT d;
        NTSTATUS st = FatLookup(v, cur.FirstCluster, comp, n, &d);
        if (st == STATUS_OBJECT_NAME_NOT_FOUND) {
            if (!last) return STATUS_OBJECT_PATH_NOT_FOUND;
            if (disp == FILE_OPEN || disp == FILE_OVERWRITE) return STATUS_OBJECT_NAME_NOT_FOUND;
            if (!FatValidLongName(comp, n)) return STATUS_OBJECT_NAME_INVALID;
            /* create it */
            UCHAR t[32];
            memset(t, 0, 32);
            USHORT tm, dt;
            FatNow(&tm, &dt);
            *(PUSHORT)(t + 14) = tm; *(PUSHORT)(t + 16) = dt; *(PUSHORT)(t + 18) = dt;
            *(PUSHORT)(t + 22) = tm; *(PUSHORT)(t + 24) = dt;
            ULONG newCl = 0;
            if (wantDir) {
                t[11] = ATTR_DIRECTORY;
                st = FatAllocate(v, 0, TRUE, &newCl);
                if (!NT_SUCCESS(st)) return st;
                UCHAR dot[32];
                memcpy(dot, t, 32);
                memset(dot, ' ', 11);
                dot[0] = '.';
                FatSetEntryCluster(dot, newCl);
                FatWriteEntry(v, newCl, 0, dot);
                dot[1] = '.';
                FatSetEntryCluster(dot, cur.Root ? 0 : cur.FirstCluster);
                FatWriteEntry(v, newCl, 1, dot);
                FatSetEntryCluster(t, newCl);
            } else {
                t[11] = (UCHAR)(sp->Parameters.Create.FileAttributes & 0x27) | 0x20;
            }
            st = FatAddEntry(v, cur.FirstCluster, comp, n, t, &d);
            if (!NT_SUCCESS(st)) {
                if (newCl) FatFreeChain(v, newCl);
                return st;
            }
            FatWriteFsInfo(v);
            ULONG parent = cur.FirstCluster;
            FatFcbFromEntry(&cur, parent, &d);
            info = FILE_CREATED;
            break;
        }
        if (!NT_SUCCESS(st)) return st;
        ULONG parent = cur.FirstCluster;
        FatFcbFromEntry(&cur, parent, &d);
        if (last) {
            if (disp == FILE_CREATE) return STATUS_OBJECT_NAME_COLLISION;
            if (disp == FILE_OVERWRITE || disp == FILE_OVERWRITE_IF || disp == FILE_SUPERSEDE) {
                if (cur.Directory) return STATUS_FILE_IS_A_DIRECTORY;
                if (cur.Attr & FILE_ATTRIBUTE_READONLY) return STATUS_ACCESS_DENIED;
                FatFreeChain(v, cur.FirstCluster);
                cur.FirstCluster = 0;
                cur.Size = 0;
                FatNow(&cur.WTime, &cur.WDate);
                FatUpdateEntry(v, &cur);
                FatWriteFsInfo(v);
                info = FILE_OVERWRITTEN;
            }
        }
    }
    if (wantDir && !cur.Directory) return STATUS_NOT_A_DIRECTORY;
    if ((opts & FILE_NON_DIRECTORY_FILE) && cur.Directory) return STATUS_FILE_IS_A_DIRECTORY;

    PFAT_FCB fcb = ExAllocatePoolWithTag(NonPagedPool, sizeof(FAT_FCB), 'bcfF');
    PFAT_CCB ccb = ExAllocatePoolZero(NonPagedPool, sizeof(FAT_CCB), 'bccF');
    if (!fcb || !ccb) { if (fcb) ExFreePool(fcb); if (ccb) ExFreePool(ccb); return STATUS_INSUFFICIENT_RESOURCES; }
    *fcb = cur;
    fo->FsContext = fcb;
    fo->FsContext2 = ccb;
    Irp->IoStatus.Information = info;
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------ read / write */
static NTSTATUS FatReadFile(PFAT_VCB v, PIRP Irp, PIO_STACK_LOCATION sp, PULONG_PTR Info)
{
    PFAT_FCB f = sp->FileObject->FsContext;
    if (f->Directory) return STATUS_FILE_IS_A_DIRECTORY;
    ULONGLONG off = (ULONGLONG)sp->Parameters.Read.ByteOffset.QuadPart;
    ULONG len = sp->Parameters.Read.Length;
    if (off >= f->Size) return STATUS_END_OF_FILE;
    if (off + len > f->Size) len = (ULONG)(f->Size - off);
    PUCHAR out = Irp->SystemBuffer;
    ULONG done = 0;
    while (done < len) {
        ULONG pos = (ULONG)off + done;
        ULONG cl;
        NTSTATUS st = FatWalk(v, &f->FirstCluster, pos / v->ClusterSize, FALSE, FALSE, &f->HintIndex, &f->HintCluster, &cl);
        if (!NT_SUCCESS(st)) return st == STATUS_END_OF_FILE ? STATUS_FILE_CORRUPT_ERROR : st;
        ULONG inCl = pos % v->ClusterSize;
        ULONG n = MIN(v->ClusterSize - inCl, len - done);
        if (inCl == 0 && n == v->ClusterSize) {
            st = FatRead(v, FatClusterLba(v, cl), out + done, v->SectorsPerCluster);
        } else {
            ULONG firstSec = inCl / 512, lastSec = (inCl + n - 1) / 512;
            st = FatRead(v, FatClusterLba(v, cl) + firstSec, v->Cluster, lastSec - firstSec + 1);
            if (NT_SUCCESS(st)) memcpy(out + done, v->Cluster + inCl % 512, n);
        }
        if (!NT_SUCCESS(st)) return st;
        done += n;
    }
    *Info = done;
    return STATUS_SUCCESS;
}

static NTSTATUS FatWriteFile(PFAT_VCB v, PIRP Irp, PIO_STACK_LOCATION sp, PULONG_PTR Info)
{
    PFAT_FCB f = sp->FileObject->FsContext;
    if (f->Directory) return STATUS_FILE_IS_A_DIRECTORY;
    if (f->Deleted) return STATUS_INVALID_PARAMETER;
    ULONGLONG off = (ULONGLONG)sp->Parameters.Read.ByteOffset.QuadPart;
    ULONG len = sp->Parameters.Read.Length;
    if (off + len > 0xFFFFFFFFull) return STATUS_DISK_FULL;
    PUCHAR in = Irp->SystemBuffer;
    ULONG done = 0;
    NTSTATUS st = STATUS_SUCCESS;
    while (done < len) {
        ULONG pos = (ULONG)off + done;
        ULONG cl;
        BOOLEAN hadCluster = f->FirstCluster >= 2;
        st = FatWalk(v, &f->FirstCluster, pos / v->ClusterSize, TRUE, FALSE, &f->HintIndex, &f->HintCluster, &cl);
        if (!NT_SUCCESS(st)) break;
        if (!hadCluster) FatUpdateEntry(v, f);
        ULONG inCl = pos % v->ClusterSize;
        ULONG n = MIN(v->ClusterSize - inCl, len - done);
        if (inCl == 0 && n == v->ClusterSize) {
            st = FatWrite(v, FatClusterLba(v, cl), in + done, v->SectorsPerCluster);
        } else {
            ULONG firstSec = inCl / 512, lastSec = (inCl + n - 1) / 512;
            ULONG count = lastSec - firstSec + 1;
            ULONG lba = FatClusterLba(v, cl) + firstSec;
            st = FatRead(v, lba, v->Cluster, count);
            if (NT_SUCCESS(st)) {
                memcpy(v->Cluster + inCl % 512, in + done, n);
                st = FatWrite(v, lba, v->Cluster, count);
            }
        }
        if (!NT_SUCCESS(st)) break;
        done += n;
    }
    if (done) {
        if (off + done > f->Size) f->Size = (ULONG)(off + done);
        FatNow(&f->WTime, &f->WDate);
        f->ADate = f->WDate;
        f->Attr |= FILE_ATTRIBUTE_ARCHIVE;
        FatUpdateEntry(v, f);
        FatWriteFsInfo(v);
    }
    *Info = done;
    return done ? STATUS_SUCCESS : st;
}

/* ------------------------------------------------------------ directory query */
static NTSTATUS FatQueryDirectory(PFAT_VCB v, PIRP Irp, PIO_STACK_LOCATION sp, PULONG_PTR Info)
{
    PFAT_FCB f = sp->FileObject->FsContext;
    PFAT_CCB c = sp->FileObject->FsContext2;
    if (!f->Directory) return STATUS_NOT_A_DIRECTORY;
    if (sp->Parameters.QueryDirectory.RestartScan) c->DirIndex = 0;
    FSRTL_DIR_BUILDER b = { Irp->UserBuffer, sp->Parameters.QueryDirectory.Length, 0, NULL, 0 };
    for (;;) {
        ULONG save = c->DirIndex;
        FAT_DIRENT d;
        NTSTATUS st = FatNextDirEntry(v, f->FirstCluster, &c->DirIndex, &d);
        if (st == STATUS_NO_MORE_FILES) break;
        if (!NT_SUCCESS(st)) return st;
        UCHAR attr = d.Raw[11];
        ULONG size = *(PULONG)(d.Raw + 28);
        LARGE_INTEGER ct = FatToNtTime(*(PUSHORT)(d.Raw + 16), *(PUSHORT)(d.Raw + 14));
        LARGE_INTEGER wt = FatToNtTime(*(PUSHORT)(d.Raw + 24), *(PUSHORT)(d.Raw + 22));
        LARGE_INTEGER at = FatToNtTime(*(PUSHORT)(d.Raw + 18), 0);
        if (!FsRtlAddDirEntry(&b, d.Name, d.NameLen, attr & 0x37, (attr & ATTR_DIRECTORY) ? 0 : size,
                              ALIGN_UP((ULONGLONG)size, v->ClusterSize), ct, wt, at, d.Index)) {
            c->DirIndex = save;
            if (!b.Count) return STATUS_BUFFER_OVERFLOW;
            break;
        }
        if (sp->Parameters.QueryDirectory.ReturnSingleEntry) break;
    }
    *Info = b.Used;
    return b.Count ? STATUS_SUCCESS : STATUS_NO_MORE_FILES;
}

/* ------------------------------------------------------------ information */
static NTSTATUS FatQueryInfo(PFAT_VCB v, PIRP Irp, PIO_STACK_LOCATION sp, PULONG_PTR Info)
{
    PFAT_FCB f = sp->FileObject->FsContext;
    ULONG len = sp->Parameters.QueryFile.Length;
    switch (sp->Parameters.QueryFile.FileInformationClass) {
    case FileBasicInformation: {
        if (len < sizeof(FILE_BASIC_INFORMATION)) return STATUS_BUFFER_TOO_SMALL;
        FILE_BASIC_INFORMATION *b = Irp->UserBuffer;
        b->CreationTime = FatToNtTime(f->CDate, f->CTime);
        b->LastWriteTime = b->ChangeTime = FatToNtTime(f->WDate, f->WTime);
        b->LastAccessTime = FatToNtTime(f->ADate, 0);
        b->FileAttributes = f->Attr & 0x37;
        if (!b->FileAttributes) b->FileAttributes = FILE_ATTRIBUTE_NORMAL;
        *Info = sizeof(*b);
        return STATUS_SUCCESS;
    }
    case FileStandardInformation: {
        if (len < sizeof(FILE_STANDARD_INFORMATION)) return STATUS_BUFFER_TOO_SMALL;
        FILE_STANDARD_INFORMATION *s = Irp->UserBuffer;
        s->EndOfFile.QuadPart = f->Directory ? 0 : f->Size;
        s->AllocationSize.QuadPart = ALIGN_UP((ULONGLONG)f->Size, v->ClusterSize);
        s->NumberOfLinks = 1;
        s->DeletePending = f->Deleted;
        s->Directory = f->Directory;
        *Info = sizeof(*s);
        return STATUS_SUCCESS;
    }
    default:
        return STATUS_INVALID_PARAMETER;
    }
}

static NTSTATUS FatSetInfo(PFAT_VCB v, PIRP Irp, PIO_STACK_LOCATION sp)
{
    PFAT_FCB f = sp->FileObject->FsContext;
    if (f->Root) return STATUS_ACCESS_DENIED;
    if (f->Deleted) return STATUS_INVALID_PARAMETER;
    switch (sp->Parameters.SetFile.FileInformationClass) {
    case FileDispositionInformation: {
        FILE_DISPOSITION_INFORMATION *d = Irp->SystemBuffer;
        if (!d->DeleteFile) return STATUS_SUCCESS;
        if (f->Attr & FILE_ATTRIBUTE_READONLY) return STATUS_CANNOT_DELETE;
        if (f->Directory && !FatDirectoryEmpty(v, f->FirstCluster)) return STATUS_DIRECTORY_NOT_EMPTY;
        NTSTATUS st = FatRemoveEntry(v, f->ParentCluster, f->EntryIndex, f->LfnCount);
        if (!NT_SUCCESS(st)) return st;
        FatFreeChain(v, f->FirstCluster);
        FatWriteFsInfo(v);
        f->Deleted = TRUE;
        return STATUS_SUCCESS;
    }
    case FileRenameInformation: {
        FILE_RENAME_INFORMATION *r = Irp->SystemBuffer;
        PCWSTR name = r->FileName;
        ULONG total = r->FileNameLength / 2, len = total;
        for (ULONG i = 0; i < total; i++)                  /* the last path component is the new name */
            if (r->FileName[i] == '\\') { name = &r->FileName[i + 1]; len = total - i - 1; }
        if (!FatValidLongName(name, len)) return STATUS_OBJECT_NAME_INVALID;
        /* "\Dir\Sub\Name" (volume-relative) moves the entry into another directory of this volume */
        ULONG target = f->ParentCluster;
        if (name != r->FileName && r->FileName[0] == '\\') {
            WCHAR dir[260];
            ULONG dl = (ULONG)(name - r->FileName);
            if (dl >= ARRAYSIZE(dir)) return STATUS_OBJECT_NAME_INVALID;
            memcpy(dir, r->FileName, dl * 2);
            dir[dl] = 0;
            PCWSTR p = dir, comp;
            ULONG n;
            target = v->RootCluster;
            while ((n = FsRtlNextComponent(&p, &comp)) != 0) {
                FAT_DIRENT dd;
                NTSTATUS lst = FatLookup(v, target, comp, n, &dd);
                if (!NT_SUCCESS(lst)) return STATUS_OBJECT_PATH_NOT_FOUND;
                if (!(dd.Raw[11] & ATTR_DIRECTORY)) return STATUS_OBJECT_PATH_NOT_FOUND;
                target = FatEntryCluster(dd.Raw);
                if (f->Directory && target == f->FirstCluster) return STATUS_INVALID_PARAMETER;   /* into itself */
            }
        }
        FAT_DIRENT existing;
        NTSTATUS st = FatLookup(v, target, name, len, &existing);
        if (NT_SUCCESS(st) && (target != f->ParentCluster || existing.Index != f->EntryIndex))
            return STATUS_OBJECT_NAME_COLLISION;
        UCHAR old[32];
        st = FatReadEntry(v, f->ParentCluster, f->EntryIndex, old);
        if (!NT_SUCCESS(st)) return st;
        /* write the new entries first, then retire the old ones: a failure can't lose the file */
        FAT_DIRENT d;
        st = FatAddEntry(v, target, name, len, old, &d);
        if (!NT_SUCCESS(st)) return st;
        FatRemoveEntry(v, f->ParentCluster, f->EntryIndex, f->LfnCount);
        if (target != f->ParentCluster && f->Directory && f->FirstCluster) {
            UCHAR dotdot[32];                              /* a moved folder's ".." points at its new parent */
            if (NT_SUCCESS(FatReadEntry(v, f->FirstCluster, 1, dotdot))) {
                FatSetEntryCluster(dotdot, target == v->RootCluster ? 0 : target);
                FatWriteEntry(v, f->FirstCluster, 1, dotdot);
            }
        }
        f->ParentCluster = target;
        f->EntryIndex = d.Index;
        f->LfnCount = d.LfnCount;
        return STATUS_SUCCESS;
    }
    case FileEndOfFileInformation: {
        if (f->Directory) return STATUS_INVALID_PARAMETER;
        ULONG newSize = (ULONG)((FILE_END_OF_FILE_INFORMATION *)Irp->SystemBuffer)->EndOfFile.QuadPart;
        ULONG need = (newSize + v->ClusterSize - 1) / v->ClusterSize;
        if (need == 0) {
            FatFreeChain(v, f->FirstCluster);
            f->FirstCluster = 0;
        } else {
            ULONG cl;
            NTSTATUS st = FatWalk(v, &f->FirstCluster, need - 1, TRUE, TRUE, NULL, NULL, &cl);
            if (!NT_SUCCESS(st)) return st;
            ULONG next;
            if (NT_SUCCESS(FatGetNext(v, cl, &next)) && next >= 2 && next < FAT_EOC) {
                FatSetNext(v, cl, FAT_MASK);
                FatFreeChain(v, next);
            }
        }
        f->HintIndex = f->HintCluster = 0;
        f->Size = newSize;
        FatNow(&f->WTime, &f->WDate);
        FatWriteFsInfo(v);
        return FatUpdateEntry(v, f);
    }
    case FileBasicInformation: {
        FILE_BASIC_INFORMATION *b = Irp->SystemBuffer;
        if (b->FileAttributes) {
            f->Attr = (UCHAR)((f->Attr & ATTR_DIRECTORY) | (b->FileAttributes & 0x27));
            return FatUpdateEntry(v, f);
        }
        return STATUS_SUCCESS;
    }
    default:
        return STATUS_INVALID_PARAMETER;
    }
}

static NTSTATUS FatQueryVolume(PFAT_VCB v, PIRP Irp, PIO_STACK_LOCATION sp, PULONG_PTR Info)
{
    ULONG len = sp->Parameters.QueryVolume.Length;
    switch (sp->Parameters.QueryVolume.FsInformationClass) {
    case FileFsVolumeInformation: {
        if (len < sizeof(FILE_FS_VOLUME_INFORMATION)) return STATUS_BUFFER_TOO_SMALL;
        FILE_FS_VOLUME_INFORMATION *f = Irp->UserBuffer;
        memset(f, 0, sizeof(*f));
        f->VolumeSerialNumber = v->Serial;
        f->VolumeLabelLength = (ULONG)wcslen(v->Label) * 2;
        memcpy(f->VolumeLabel, v->Label, f->VolumeLabelLength);
        *Info = sizeof(*f);
        return STATUS_SUCCESS;
    }
    case FileFsSizeInformation: {
        if (len < sizeof(FILE_FS_SIZE_INFORMATION)) return STATUS_BUFFER_TOO_SMALL;
        if (v->FreeClusters == 0xFFFFFFFF) FatCountFree(v);
        FILE_FS_SIZE_INFORMATION *f = Irp->UserBuffer;
        f->TotalAllocationUnits.QuadPart = v->TotalClusters;
        f->AvailableAllocationUnits.QuadPart = v->FreeClusters;
        f->SectorsPerAllocationUnit = v->SectorsPerCluster;
        f->BytesPerSector = 512;
        *Info = sizeof(*f);
        return STATUS_SUCCESS;
    }
    case FileFsAttributeInformation: {
        if (len < sizeof(FILE_FS_ATTRIBUTE_INFORMATION)) return STATUS_BUFFER_TOO_SMALL;
        FILE_FS_ATTRIBUTE_INFORMATION *f = Irp->UserBuffer;
        memset(f, 0, sizeof(*f));
        f->FileSystemAttributes = FILE_CASE_PRESERVED_NAMES | FILE_UNICODE_ON_DISK;
        f->MaximumComponentNameLength = 255;
        f->FileSystemNameLength = v->FatBits == 32 ? 10 : 6;
        memcpy(f->FileSystemName, v->FatBits == 32 ? L"FAT32" : L"FAT", f->FileSystemNameLength);
        *Info = sizeof(*f);
        return STATUS_SUCCESS;
    }
    default:
        return STATUS_INVALID_PARAMETER;
    }
}

/* ------------------------------------------------------------ mount */
static NTSTATUS FatMount(PIO_STACK_LOCATION sp)
{
    PDEVICE_OBJECT real = sp->Parameters.MountVolume.DeviceObject;
    PVPB vpb = sp->Parameters.MountVolume.Vpb;
    UCHAR bs[512];
    NTSTATUS st = CcReadDevice(real, 0, bs, 512);
    if (!NT_SUCCESS(st)) return st;
    USHORT bps = *(PUSHORT)(bs + 11);
    UCHAR spc = bs[13];
    USHORT reserved = *(PUSHORT)(bs + 14);
    UCHAR nfats = bs[16];
    USHORT rootEnt = *(PUSHORT)(bs + 17);
    ULONG tot = *(PUSHORT)(bs + 19) ? *(PUSHORT)(bs + 19) : *(PULONG)(bs + 32);
    ULONG fat16 = *(PUSHORT)(bs + 22), fat32 = *(PULONG)(bs + 36);
    /* old DOS floppies may lack the 55 AA signature, so the BPB itself is the test */
    if (bps != 512 || !spc || (spc & (spc - 1)) || !reserved || !nfats || nfats > 2 || (!fat16 && !fat32) || !tot ||
        (bs[0] != 0xEB && bs[0] != 0xE9) || (bs[21] != 0xF0 && bs[21] < 0xF8))
        return STATUS_UNRECOGNIZED_VOLUME;
    ULONG fatSz = fat16 ? fat16 : fat32;
    ULONG rootSecs = (rootEnt * 32 + 511) / 512;
    ULONG dataStart = reserved + nfats * fatSz + rootSecs;
    if (dataStart >= tot) return STATUS_UNRECOGNIZED_VOLUME;
    ULONG clusters = (tot - dataStart) / spc;
    ULONG bits = clusters < 4085 ? 12 : clusters < 65525 ? 16 : 32;     /* the spec's rule */
    if (bits == 32 && (rootEnt || !fat32)) return STATUS_UNRECOGNIZED_VOLUME;
    if (bits != 32 && !rootEnt) return STATUS_UNRECOGNIZED_VOLUME;

    PDEVICE_OBJECT vol;
    st = IoCreateDevice(FatDriver, sizeof(FAT_VCB), NULL, FILE_DEVICE_DISK_FILE_SYSTEM, 0, FALSE, &vol);
    if (!NT_SUCCESS(st)) return st;
    PFAT_VCB v = vol->DeviceExtension;
    v->Real = real;
    v->SectorsPerCluster = spc;
    v->ClusterSize = spc * 512;
    v->FatStart = reserved;
    v->FatSectors = fatSz;
    v->NumFats = nfats;
    v->DataStart = dataStart;
    v->FatBits = bits;
    v->RootSector = reserved + nfats * fatSz;
    v->RootEntries = rootEnt;
    v->RootCluster = bits == 32 ? *(PULONG)(bs + 44) : 0;
    v->TotalClusters = clusters;
    v->FreeClusters = 0xFFFFFFFF;
    v->NextFree = 2;
    v->FsInfoSector = bits == 32 ? *(PUSHORT)(bs + 48) : 0;
    v->Serial = bits == 32 ? *(PULONG)(bs + 67) : *(PULONG)(bs + 39);
    v->Cluster = ExAllocatePoolWithTag(NonPagedPool, v->ClusterSize, 'lCaF');
    if (!v->Cluster) { IoDeleteDevice(vol); return STATUS_INSUFFICIENT_RESOURCES; }
    ExInitializeFastMutex(&v->Lock);

    /* label: root directory label entry, else the boot sector's */
    UCHAR lab[11];
    memcpy(lab, bits == 32 ? bs + 71 : bs + 43, 11);
    if (bits != 32 && bs[38] != 0x29) memcpy(lab, "NO NAME    ", 11);   /* no extended boot record */
    for (ULONG idx = 0; idx < 64; idx++) {
        UCHAR e[32];
        if (!NT_SUCCESS(FatReadEntry(v, v->RootCluster, idx, e)) || e[0] == 0) break;
        if (e[0] != 0xE5 && e[11] == ATTR_VOLUME) { memcpy(lab, e, 11); break; }
    }
    ULONG n = memcmp(lab, "NO NAME    ", 11) ? 11 : 0;
    while (n && lab[n - 1] == ' ') n--;
    for (ULONG i = 0; i < n; i++) v->Label[i] = lab[i];
    v->Label[n] = 0;

    if (v->FsInfoSector && v->FsInfoSector < reserved &&
        NT_SUCCESS(FatRead(v, v->FsInfoSector, v->Sec, 1)) &&
        *(PULONG)v->Sec == 0x41615252 && *(PULONG)(v->Sec + 484) == 0x61417272) {
        ULONG fc = *(PULONG)(v->Sec + 488), nf = *(PULONG)(v->Sec + 492);
        if (fc <= clusters) v->FreeClusters = fc;
        if (nf >= 2 && nf < clusters + 2) v->NextFree = nf;
    } else {
        v->FsInfoSector = 0;
    }

    /* not shut down properly last time? Then marked as in use until a proper shutdown (Milestone 38) */
    if (bits != 12) {
        v->WasDirty = !FatReadClean(v);
        if (!(real->Characteristics & FILE_READ_ONLY_DEVICE)) FatSetClean(v, FALSE);
        if (v->WasDirty) DbgPrint("Fat: %s wasn't shut down properly\n", real->Description);
    }
    strcpy(vol->Description, bits == 32 ? "FAT32 volume" : bits == 16 ? "FAT16 volume" : "FAT12 volume");
    vol->StackSize = 1;
    vpb->DeviceObject = vol;
    vpb->Flags |= VPB_MOUNTED;
    vpb->SerialNumber = v->Serial;
    memcpy(vpb->VolumeLabel, v->Label, sizeof(v->Label));
    DbgPrint("Fat: mounted %s as FAT%u, %u clusters of %u bytes, label \"%S\"\n", real->Description, bits, clusters,
             v->ClusterSize, v->Label);
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------ the clean-shutdown flag (Milestone 38)
   Like Windows: FAT16 keeps it in bit 15 of FAT entry 1, FAT32 in bit 27 (set = clean). It's
   cleared while the volume is in use and set again at a proper shutdown, so a volume found without
   it at the next start wasn't shut down properly. FAT12 has no such flag. */
static NTSTATUS FatSetClean(PFAT_VCB v, BOOLEAN Clean)
{
    if (v->FatBits == 12) return STATUS_SUCCESS;
    ULONG bit = v->FatBits == 32 ? 0x08000000u : 0x8000u;
    for (ULONG f = 0; f < v->NumFats; f++) {
        ULONG lba = v->FatStart + f * v->FatSectors;
        NTSTATUS st = FatRead(v, lba, v->Sec, 1);
        if (!NT_SUCCESS(st)) return st;
        if (v->FatBits == 32) { PULONG e = (PULONG)v->Sec + 1; *e = Clean ? *e | bit : *e & ~bit; }
        else { PUSHORT e = (PUSHORT)v->Sec + 1; *e = (USHORT)(Clean ? *e | bit : *e & ~bit); }
        st = FatWrite(v, lba, v->Sec, 1);
        if (!NT_SUCCESS(st)) return st;
    }
    v->Marked = !Clean;
    return STATUS_SUCCESS;
}

static BOOLEAN FatReadClean(PFAT_VCB v)
{
    if (v->FatBits == 12 || !NT_SUCCESS(FatRead(v, v->FatStart, v->Sec, 1))) return TRUE;
    return v->FatBits == 32 ? (((PULONG)v->Sec)[1] & 0x08000000u) != 0 : (((PUSHORT)v->Sec)[1] & 0x8000u) != 0;
}

/* ------------------------------------------------------------ CHKDSK (Milestone 38)
   Walks every folder from the root, following each file's chain of clusters:
     - an entry pointing at a cluster that isn't there (out of range, or free in the FAT): emptied;
     - a chain that runs into clusters another file already has (cross-linked): cut there;
     - a file whose size doesn't fit its chain: the size made to fit;
     - clusters in use that no file reaches (lost chains): freed;
     - the two copies of the FAT disagreeing: the first copied over the second.
   With Fix FALSE it only counts. */
typedef struct _FAT_CHECK {
    PFAT_VCB V;
    IO_CHECK_RESULT *R;
    PULONG Fat;                     /* the whole FAT, as 32-bit values */
    PUCHAR Seen;                    /* a bit per cluster: reached by some file or folder */
    ULONG Used, Visited;
    BOOLEAN Changed;
} FAT_CHECK;

static VOID CkSet(FAT_CHECK *c, ULONG Cl) { c->Seen[Cl >> 3] |= (UCHAR)(1u << (Cl & 7)); }
static BOOLEAN CkSeen(FAT_CHECK *c, ULONG Cl) { return (c->Seen[Cl >> 3] >> (Cl & 7)) & 1; }
static BOOLEAN CkValid(FAT_CHECK *c, ULONG Cl) { return Cl >= 2 && Cl < c->V->TotalClusters + 2; }

static VOID CkProgress(FAT_CHECK *c)
{
    if (c->R->Permille && c->Used) *c->R->Permille = MIN(950u, (ULONG)((ULONGLONG)c->Visited * 950 / c->Used));
}

static NTSTATUS CkFix(FAT_CHECK *c, ULONG Cl, ULONG Value)
{
    c->Fat[Cl] = Value;
    if (!c->R->Fix) return STATUS_SUCCESS;
    c->Changed = TRUE;
    return FatSetNext(c->V, Cl, Value);
}

/* one chain: how many clusters it has; cut where it goes wrong */
static ULONG CkChain(FAT_CHECK *c, ULONG First, PBOOLEAN Cross)
{
    ULONG n = 0, prev = 0;
    *Cross = FALSE;
    for (ULONG cl = First; CkValid(c, cl);) {
        if (CkSeen(c, cl)) {                                 /* someone else's: cross-linked */
            *Cross = TRUE;
            if (prev) CkFix(c, prev, FAT_MASK);
            break;
        }
        CkSet(c, cl);
        n++;
        c->Visited++;
        ULONG next = c->Fat[cl];
        if (next >= 0x0FFFFFF8u || next == 0x0FFFFFF7u) break;
        if (!CkValid(c, next) || c->Fat[next] == 0) {        /* runs into nothing: it ends here */
            CkFix(c, cl, FAT_MASK);
            break;
        }
        prev = cl;
        cl = next;
        if (n > c->V->TotalClusters) break;                  /* a loop */
    }
    return n;
}

static NTSTATUS CkWriteRaw(FAT_CHECK *c, ULONG Dir, ULONG Index, const UCHAR *E)
{
    if (!c->R->Fix) return STATUS_SUCCESS;
    c->Changed = TRUE;
    return FatWriteEntry(c->V, Dir, Index, E);
}

static NTSTATUS CkFolder(FAT_CHECK *c, ULONG Dir, ULONG Depth)
{
    if (Depth > 64) return STATUS_SUCCESS;
    c->R->Folders++;
    ULONG idx = 0;
    FAT_DIRENT *e = ExAllocatePoolWithTag(NonPagedPool, sizeof(FAT_DIRENT), 'kCaF');
    if (!e) return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS st;
    while (NT_SUCCESS(st = FatNextDirEntry(c->V, Dir, &idx, e))) {
        PUCHAR r = e->Raw;
        BOOLEAN dir = (r[11] & ATTR_DIRECTORY) != 0;
        ULONG first = *(PUSHORT)(r + 26) | (c->V->FatBits == 32 ? (ULONG)*(PUSHORT)(r + 20) << 16 : 0);
        ULONG size = *(PULONG)(r + 28);
        if (!dir) c->R->Files++;
        if (first && (!CkValid(c, first) || c->Fat[first] == 0)) {           /* points at nothing */
            c->R->BadEntries++;
            *(PUSHORT)(r + 26) = 0; *(PUSHORT)(r + 20) = 0;
            if (!dir) *(PULONG)(r + 28) = 0;
            CkWriteRaw(c, Dir, e->Index, r);
            continue;
        }
        if (!first) {
            if (!dir && size) { c->R->BadSizes++; *(PULONG)(r + 28) = 0; CkWriteRaw(c, Dir, e->Index, r); }
            continue;
        }
        BOOLEAN cross;
        ULONG n = CkChain(c, first, &cross);
        if (cross) c->R->CrossLinked++;
        if (!dir) {
            ULONGLONG have = (ULONGLONG)n * c->V->ClusterSize;
            if (size > have || (size && have - size >= c->V->ClusterSize) || (!size && n)) {
                c->R->BadSizes++;
                *(PULONG)(r + 28) = (ULONG)MIN(have, (ULONGLONG)0xFFFFFFFFu);
                if (!size) *(PULONG)(r + 28) = (ULONG)have;
                CkWriteRaw(c, Dir, e->Index, r);
            }
        } else if (!cross) {
            CkFolder(c, first, Depth + 1);
        }
        CkProgress(c);
    }
    ExFreePool(e);
    return st == STATUS_NO_MORE_FILES ? STATUS_SUCCESS : st;
}

static NTSTATUS FatCheck(PFAT_VCB v, IO_CHECK_RESULT *R)
{
    FAT_CHECK c;
    memset(&c, 0, sizeof(c));
    c.V = v;
    c.R = R;
    ULONG entries = v->TotalClusters + 2;
    c.Fat = ExAllocatePoolWithTag(NonPagedPool, entries * 4, 'kCaF');
    c.Seen = ExAllocatePoolZero(NonPagedPool, entries / 8 + 1, 'kCaF');
    PUCHAR fat = ExAllocatePoolWithTag(NonPagedPool, v->FatSectors * 512, 'kCaF');
    NTSTATUS st = STATUS_INSUFFICIENT_RESOURCES;
    if (!c.Fat || !c.Seen || !fat) goto out;

    /* the two copies */
    st = FatRead(v, v->FatStart, fat, v->FatSectors);
    if (!NT_SUCCESS(st)) goto out;
    if (v->NumFats > 1) {
        PUCHAR two = ExAllocatePoolWithTag(NonPagedPool, 512 * 64, 'kCaF');
        if (two) {
            for (ULONG s = 0; s < v->FatSectors; s += 64) {
                ULONG k = MIN(64u, v->FatSectors - s);
                if (!NT_SUCCESS(FatRead(v, v->FatStart + v->FatSectors + s, two, k))) break;
                ULONG from = s ? 0 : 8;                            /* entries 0 and 1 hold flags */
                if (memcmp(fat + s * 512 + from, two + from, k * 512 - from)) {
                    R->FatsDiffer = TRUE;
                    if (R->Fix) { FatWrite(v, v->FatStart + v->FatSectors + s, fat + s * 512, k); c.Changed = TRUE; }
                }
            }
            ExFreePool(two);
        }
    }
    for (ULONG i = 0; i < entries; i++) {
        ULONG e = v->FatBits == 32 ? ((PULONG)fat)[i] & FAT_MASK : v->FatBits == 16 ? ((PUSHORT)fat)[i] :
                  (i & 1) ? (*(PUSHORT)(fat + i + i / 2) >> 4) : (*(PUSHORT)(fat + i + i / 2) & 0xFFF);
        if (v->FatBits == 16 && e >= 0xFFF7) e |= 0x0FFF0000;
        if (v->FatBits == 12 && e >= 0xFF7) e |= 0x0FFFF000;
        c.Fat[i] = e;
        if (i >= 2 && e) c.Used++;
    }
    ExFreePool(fat);
    fat = NULL;

    /* every folder and file from the root */
    if (v->FatBits == 32) { BOOLEAN cross; CkChain(&c, v->RootCluster, &cross); }
    st = CkFolder(&c, v->RootCluster, 0);
    R->Folders--;                                              /* the root isn't counted, like CHKDSK */

    /* lost chains: in use, reached by nothing. A chain's first cluster is one nothing points at. */
    PUCHAR pointed = ExAllocatePoolZero(NonPagedPool, entries / 8 + 1, 'kCaF');
    if (pointed)
        for (ULONG j = 2; j < entries; j++)
            if (c.Fat[j] && !CkSeen(&c, j) && CkValid(&c, c.Fat[j])) pointed[c.Fat[j] >> 3] |= (UCHAR)(1u << (c.Fat[j] & 7));
    for (ULONG i = 2; i < entries; i++) {
        if (!c.Fat[i] || CkSeen(&c, i) || c.Fat[i] == 0x0FFFFFF7u) continue;
        if (!pointed || !((pointed[i >> 3] >> (i & 7)) & 1)) R->LostChains++;
        R->LostKb += v->ClusterSize / 1024;
        if (R->Fix) { FatSetNext(v, i, 0); c.Changed = TRUE; }
        c.Fat[i] = 0;
    }
    if (pointed) ExFreePool(pointed);
    ULONG freeCount = 0;
    for (ULONG i = 2; i < entries; i++) if (!c.Fat[i]) freeCount++;
    R->TotalKb = (ULONG)((ULONGLONG)v->TotalClusters * v->ClusterSize / 1024);
    R->FreeKb = (ULONG)((ULONGLONG)freeCount * v->ClusterSize / 1024);
    R->ClusterBytes = v->ClusterSize;
    R->Fixed = c.Changed;
    if (c.Changed) { v->FreeClusters = freeCount; v->FsInfoDirty = TRUE; FatWriteFsInfo(v); }
    if (R->Permille) *R->Permille = 1000;
    DbgPrint("Fat: check of %s: %u files, %u folders, %u bad entries, %u cross-links, %u sizes, %u lost chains%s\n",
             v->Real->Description, R->Files, R->Folders, R->BadEntries, R->CrossLinked, R->BadSizes, R->LostChains,
             c.Changed ? " (fixed)" : "");
out:
    if (fat) ExFreePool(fat);
    if (c.Fat) ExFreePool(c.Fat);
    if (c.Seen) ExFreePool(c.Seen);
    return st;
}

static NTSTATUS FatFsControl(PFAT_VCB v, PIRP Irp, PIO_STACK_LOCATION sp, PULONG_PTR Info)
{
    ULONG code = sp->Parameters.FileSystemControl.FsControlCode;
    switch (code) {
    case FSCTL_APEX_CHECK_VOLUME:
        if (sp->Parameters.FileSystemControl.InputBufferLength < sizeof(IO_CHECK_RESULT)) return STATUS_INVALID_PARAMETER;
        *Info = sizeof(IO_CHECK_RESULT);
        return FatCheck(v, (IO_CHECK_RESULT *)sp->Parameters.FileSystemControl.InputBuffer);
    case FSCTL_APEX_IS_DIRTY:
        if (sp->Parameters.FileSystemControl.OutputBufferLength < sizeof(BOOLEAN) || !Irp->SystemBuffer) return STATUS_INVALID_PARAMETER;
        *(PBOOLEAN)Irp->SystemBuffer = v->WasDirty;
        *Info = sizeof(BOOLEAN);
        return STATUS_SUCCESS;
    case FSCTL_APEX_MARK_CLEAN:
        FatWriteFsInfo(v);
        return v->Marked ? FatSetClean(v, TRUE) : STATUS_SUCCESS;
    default:
        return STATUS_INVALID_DEVICE_REQUEST;
    }
}

/* ------------------------------------------------------------ dispatch */
static NTSTATUS FatDispatch(PDEVICE_OBJECT Dev, PIRP Irp)
{
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    if (!Dev->DeviceExtension) {
        if (sp->MajorFunction == IRP_MJ_FILE_SYSTEM_CONTROL && sp->MinorFunction == IRP_MN_MOUNT_VOLUME)
            return FsRtlComplete(Irp, FatMount(sp), 0);
        return FsRtlComplete(Irp, STATUS_INVALID_DEVICE_REQUEST, 0);
    }
    PFAT_VCB v = Dev->DeviceExtension;
    ULONG_PTR info = 0;
    NTSTATUS st;
    ExAcquireFastMutex(&v->Lock);
    switch (sp->MajorFunction) {
    case IRP_MJ_CREATE:
        st = FatCreate(v, Irp, sp);
        info = Irp->IoStatus.Information;
        break;
    case IRP_MJ_CLEANUP:
        st = FatWriteFsInfo(v);
        break;
    case IRP_MJ_CLOSE:
        if (sp->FileObject->FsContext) ExFreePool(sp->FileObject->FsContext);
        if (sp->FileObject->FsContext2) ExFreePool(sp->FileObject->FsContext2);
        sp->FileObject->FsContext = sp->FileObject->FsContext2 = NULL;
        st = STATUS_SUCCESS;
        break;
    case IRP_MJ_READ: st = FatReadFile(v, Irp, sp, &info); break;
    case IRP_MJ_WRITE: st = FatWriteFile(v, Irp, sp, &info); break;
    case IRP_MJ_DIRECTORY_CONTROL: st = FatQueryDirectory(v, Irp, sp, &info); break;
    case IRP_MJ_QUERY_INFORMATION: st = FatQueryInfo(v, Irp, sp, &info); break;
    case IRP_MJ_SET_INFORMATION: st = FatSetInfo(v, Irp, sp); break;
    case IRP_MJ_QUERY_VOLUME_INFORMATION: st = FatQueryVolume(v, Irp, sp, &info); break;
    case IRP_MJ_FLUSH_BUFFERS: st = FatWriteFsInfo(v); break;
    case IRP_MJ_FILE_SYSTEM_CONTROL: st = FatFsControl(v, Irp, sp, &info); break;
    default: st = STATUS_INVALID_DEVICE_REQUEST; break;
    }
    ExReleaseFastMutex(&v->Lock);
    return FsRtlComplete(Irp, st, info);
}

NTSTATUS FatDriverEntry(PDRIVER_OBJECT Drv, PUNICODE_STRING Reg)
{
    UNREFERENCED_PARAMETER(Reg);
    FatDriver = Drv;
    PDEVICE_OBJECT ctl;
    NTSTATUS st = IoCreateDevice(Drv, 0, L"\\Device\\Fat", FILE_DEVICE_DISK_FILE_SYSTEM, 0, FALSE, &ctl);
    if (!NT_SUCCESS(st)) return st;
    strcpy(ctl->Description, "FAT file system");
    for (int i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++) Drv->MajorFunction[i] = FatDispatch;
    return IoRegisterFileSystem(ctl);
}
