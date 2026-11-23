/*
 * exfat.c - the exFAT file system (Milestone 38), read and write
 *
 * What USB sticks over 32 GB and SD cards (SDXC) come formatted with, and what cameras write.
 *
 *   boot sector     "EXFAT   ", where the FAT and the cluster heap are, the root folder's cluster
 *   allocation      a bitmap file (one bit per cluster), kept in memory here; the FAT only links
 *                   the clusters of files that aren't in one piece ("NoFatChain": contiguous files
 *                   need no FAT entries at all)
 *   folders         sets of 32-byte entries: a File entry (attributes, times), a Stream Extension
 *                   (sizes, first cluster, the name's hash), then File Name entries of 15 UTF-16
 *                   characters each; the set has a checksum
 *   up-case table   how names compare without regard to case, the volume's own
 *
 * Files are kept in one piece when they can be (a new file takes free clusters in a row; growing
 * takes the next cluster when it's free) and get a FAT chain when they can't. Every change is
 * written through. The volume is marked dirty while mounted and clean at shutdown, like Windows.
 */
#include "../fsrtl.h"

#define EX_EOC          0xFFFFFFFFu
#define EX_BAD          0xFFFFFFF7u
#define T_END           0x00
#define T_BITMAP        0x81
#define T_UPCASE        0x82
#define T_LABEL         0x83
#define T_FILE          0x85
#define T_STREAM        0xC0
#define T_NAME          0xC1
#define INUSE           0x80
#define SF_ALLOC        0x01
#define SF_NOFAT        0x02
#define A_DIRECTORY     0x10
#define A_ARCHIVE       0x20
#define FLAG_DIRTY      0x0002

typedef struct _EX_STREAM {
    ULONG First;                    /* 0: nothing allocated */
    BOOLEAN NoFat;
    ULONGLONG Size;                 /* bytes; the root folder: whatever its chain holds */
    BOOLEAN Root;
    ULONG HintIndex, HintCluster;   /* a FAT chain: the last position looked up */
} EX_STREAM;

typedef struct _EX_VCB {
    PDEVICE_OBJECT Real;
    ULONG SectorSize, ClusterSize, ClusterShift;
    ULONGLONG FatOffset, HeapOffset;            /* bytes */
    ULONG ClusterCount, RootCluster, Serial;
    USHORT Flags;
    ULONG FreeClusters, NextFree;
    PUCHAR Bitmap;                              /* in memory */
    ULONG BitmapBytes;
    PULONG BitmapClusters;                      /* where each cluster of the bitmap file is */
    ULONG BitmapClusterCount;
    PWCHAR Up;                                  /* the up-case table, all 65536 */
    WCHAR Label[12];
    ULONG LabelIndex;                           /* the label entry in the root (or ~0) */
    BOOLEAN WasDirty, Marked, ReadOnly;
    FAST_MUTEX Lock;
} EX_VCB, *PEX_VCB;

typedef struct _EX_FCB {
    BOOLEAN Directory, Root, Deleted;
    EX_STREAM Data;
    ULONGLONG Valid;                            /* ValidDataLength: past it, zeros */
    USHORT Attr;
    ULONG Created, Modified, Accessed;          /* DOS-style timestamps */
    UCHAR Created10, Modified10;
    EX_STREAM Parent;                           /* the folder the entry set is in */
    ULONG ParentDirFirst;                       /* (identifies the parent for its own updates) */
    ULONG EntryIndex, Secondary;                /* the set: the File entry's index, how many follow */
    /* the parent folder's own entry, to update its size when it grows */
    ULONG PpIndex;
    EX_STREAM Pp;
    BOOLEAN ParentIsRoot;
} EX_FCB, *PEX_FCB;

typedef struct _EX_CCB { ULONG DirIndex; } EX_CCB, *PEX_CCB;

typedef struct _EX_DIRENT {
    ULONG Index, Secondary;
    UCHAR Set[19 * 32];
    WCHAR Name[256];
    ULONG NameLen;
} EX_DIRENT;

static PDRIVER_OBJECT ExDriver;
static NTSTATUS SetVolumeDirty(PEX_VCB v, BOOLEAN Dirty);
static NTSTATUS StreamTruncate(struct _EX_VCB *v, EX_STREAM *s, ULONG Have, ULONG Count);

/* ------------------------------------------------------------ time */
static VOID ExNow(PULONG Stamp, PUCHAR Ten)
{
    LARGE_INTEGER t;
    TIME_FIELDS tf;
    KeQuerySystemTime(&t);
    RtlTimeToTimeFields(&t, &tf);
    if (tf.Year < 1980) tf.Year = 1980;
    *Stamp = ((ULONG)(tf.Year - 1980) << 25) | ((ULONG)tf.Month << 21) | ((ULONG)tf.Day << 16) |
             ((ULONG)tf.Hour << 11) | ((ULONG)tf.Minute << 5) | (tf.Second / 2);
    if (Ten) *Ten = (UCHAR)((tf.Second & 1) * 100 + tf.Milliseconds / 10);
}

static LARGE_INTEGER ExToNtTime(ULONG Stamp, UCHAR Ten)
{
    LARGE_INTEGER t = { .QuadPart = 0 };
    if (!Stamp) return t;
    TIME_FIELDS tf = { (SHORT)(1980 + (Stamp >> 25)), (SHORT)((Stamp >> 21) & 15), (SHORT)((Stamp >> 16) & 31),
                       (SHORT)((Stamp >> 11) & 31), (SHORT)((Stamp >> 5) & 63), (SHORT)((Stamp & 31) * 2), 0, 0 };
    if (!tf.Month || tf.Month > 12) tf.Month = 1;
    if (!tf.Day) tf.Day = 1;
    if (Ten < 200) { tf.Second += Ten / 100; tf.Milliseconds = (SHORT)((Ten % 100) * 10); }
    RtlTimeFieldsToTime(&tf, &t);
    return t;
}

/* ------------------------------------------------------------ names */
static WCHAR Upcase(PEX_VCB v, WCHAR c) { return v->Up ? v->Up[c] : RtlUpcaseUnicodeChar(c); }

static BOOLEAN ValidName(PCWSTR Name, ULONG Len)
{
    if (!Len || Len > 255) return FALSE;
    for (ULONG i = 0; i < Len; i++) {
        WCHAR c = Name[i];
        if (c < 0x20 || wcschr(L"\\/:*?\"<>|", c)) return FALSE;
    }
    if (Name[Len - 1] == ' ' || (Len == 1 && Name[0] == '.') || (Len == 2 && Name[0] == '.' && Name[1] == '.')) return FALSE;
    return TRUE;
}

static USHORT NameHash(PEX_VCB v, PCWSTR Name, ULONG Len)
{
    USHORT h = 0;
    for (ULONG i = 0; i < Len; i++) {
        WCHAR c = Upcase(v, Name[i]);
        h = (USHORT)(((h & 1) ? 0x8000 : 0) + (h >> 1) + (c & 0xFF));
        h = (USHORT)(((h & 1) ? 0x8000 : 0) + (h >> 1) + (c >> 8));
    }
    return h;
}

static USHORT SetChecksum(const UCHAR *Set, ULONG Entries)
{
    USHORT c = 0;
    for (ULONG i = 0; i < Entries * 32; i++) {
        if (i == 2 || i == 3) continue;
        c = (USHORT)(((c & 1) ? 0x8000 : 0) + (c >> 1) + Set[i]);
    }
    return c;
}

static BOOLEAN NamesEqual(PEX_VCB v, PCWSTR A, ULONG La, PCWSTR B, ULONG Lb)
{
    if (La != Lb) return FALSE;
    for (ULONG i = 0; i < La; i++) if (Upcase(v, A[i]) != Upcase(v, B[i])) return FALSE;
    return TRUE;
}

/* the name entries of a set */
static VOID FillName(PUCHAR Set, PCWSTR Name, ULONG Len)
{
    ULONG names = (Len + 14) / 15;
    for (ULONG k = 0; k < names; k++) {
        PUCHAR e = Set + (2 + k) * 32;
        memset(e, 0, 32);
        e[0] = T_NAME;
        for (ULONG c = 0; c < 15 && k * 15 + c < Len; c++) ((PWCHAR)(e + 2))[c] = Name[k * 15 + c];
    }
}

/* ------------------------------------------------------------ the FAT and the bitmap */
static inline ULONGLONG ClusterOffset(PEX_VCB v, ULONG Cl) { return v->HeapOffset + ((ULONGLONG)(Cl - 2) << v->ClusterShift); }
static inline BOOLEAN ValidCluster(PEX_VCB v, ULONG Cl) { return Cl >= 2 && Cl < v->ClusterCount + 2; }

static NTSTATUS FatGet(PEX_VCB v, ULONG Cl, PULONG Next)
{
    return FsRtlReadBytes(v->Real, v->FatOffset + (ULONGLONG)Cl * 4, Next, 4);
}

static NTSTATUS FatSet(PEX_VCB v, ULONG Cl, ULONG Next)
{
    return FsRtlWriteBytes(v->Real, v->FatOffset + (ULONGLONG)Cl * 4, &Next, 4);
}

static BOOLEAN BitGet(PEX_VCB v, ULONG Cl) { ULONG i = Cl - 2; return (v->Bitmap[i >> 3] >> (i & 7)) & 1; }

/* one cluster's bit, written through (the sector of the bitmap file holding it) */
static NTSTATUS BitSet(PEX_VCB v, ULONG Cl, BOOLEAN Used)
{
    ULONG i = Cl - 2;
    UCHAR m = (UCHAR)(1u << (i & 7));
    BOOLEAN was = (v->Bitmap[i >> 3] & m) != 0;
    if (was == Used) return STATUS_SUCCESS;
    if (Used) { v->Bitmap[i >> 3] |= m; v->FreeClusters--; }
    else { v->Bitmap[i >> 3] &= ~m; v->FreeClusters++; }
    ULONG byte = i >> 3, sector = byte / v->SectorSize * v->SectorSize;
    ULONG cl = sector >> v->ClusterShift, in = sector & (v->ClusterSize - 1);
    if (cl >= v->BitmapClusterCount) return STATUS_FILE_CORRUPT_ERROR;
    ULONG n = MIN(v->SectorSize, v->BitmapBytes - sector);
    UCHAR buf[4096];
    memset(buf, 0, sizeof(buf));
    memcpy(buf, v->Bitmap + sector, n);
    return FsRtlWriteBytes(v->Real, ClusterOffset(v, v->BitmapClusters[cl]) + in, buf, v->SectorSize);
}

/* a free cluster from Hint on; Run: how many free ones follow it (up to Want) */
static NTSTATUS FindFree(PEX_VCB v, ULONG Hint, ULONG Want, PULONG Out, PULONG Run)
{
    if (!v->FreeClusters) return STATUS_DISK_FULL;
    if (!ValidCluster(v, Hint)) Hint = 2;
    ULONG best = 0, bestRun = 0;
    for (ULONG pass = 0; pass < 2; pass++) {
        ULONG from = pass ? 2 : Hint, to = pass ? Hint : v->ClusterCount + 2;
        for (ULONG c = from; c < to; c++) {
            if ((c - 2) % 8 == 0 && c + 8 <= to && v->Bitmap[(c - 2) >> 3] == 0xFF) { c += 7; continue; }
            if (BitGet(v, c)) continue;
            ULONG r = 1;
            while (r < Want && c + r < v->ClusterCount + 2 && !BitGet(v, c + r)) r++;
            if (r > bestRun) { best = c; bestRun = r; }
            if (r >= Want) { *Out = best; *Run = bestRun; return STATUS_SUCCESS; }
            c += r;
        }
    }
    if (!bestRun) return STATUS_DISK_FULL;
    *Out = best;
    *Run = bestRun;
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------ streams (files and folders) */
static ULONG ClustersOf(PEX_VCB v, ULONGLONG Bytes) { return (ULONG)((Bytes + v->ClusterSize - 1) >> v->ClusterShift); }

/* the cluster holding cluster Index of a stream */
static NTSTATUS StreamCluster(PEX_VCB v, EX_STREAM *s, ULONG Index, PULONG Out)
{
    if (!ValidCluster(v, s->First)) return STATUS_END_OF_FILE;
    if (s->NoFat) {
        if (!s->Root && Index >= ClustersOf(v, s->Size)) return STATUS_END_OF_FILE;
        if (s->First + Index >= v->ClusterCount + 2) return STATUS_FILE_CORRUPT_ERROR;
        *Out = s->First + Index;
        return STATUS_SUCCESS;
    }
    ULONG at = 0, cl = s->First;
    if (s->HintCluster && s->HintIndex <= Index) { at = s->HintIndex; cl = s->HintCluster; }
    for (ULONG guard = 0; at < Index; at++) {
        ULONG next;
        NTSTATUS st = FatGet(v, cl, &next);
        if (!NT_SUCCESS(st)) return st;
        if (next >= EX_BAD) return STATUS_END_OF_FILE;
        if (!ValidCluster(v, next) || ++guard > v->ClusterCount) return STATUS_FILE_CORRUPT_ERROR;
        cl = next;
    }
    s->HintIndex = Index;
    s->HintCluster = cl;
    *Out = cl;
    return STATUS_SUCCESS;
}

/* the stream's clusters: Count of them, from what it has (Have) */
static NTSTATUS StreamGrow(PEX_VCB v, EX_STREAM *s, ULONG Have, ULONG Count, BOOLEAN Zero)
{
    if (Count <= Have) return STATUS_SUCCESS;
    if (Count - Have > v->FreeClusters) return STATUS_DISK_FULL;
    ULONG had = Have, last = 0;
    if (Have) {
        NTSTATUS st = StreamCluster(v, s, Have - 1, &last);
        if (!NT_SUCCESS(st)) return st;
    }
    PUCHAR zero = NULL;
    if (Zero) {
        zero = ExAllocatePoolZero(NonPagedPool, MIN(v->ClusterSize, 0x10000u), 'zXE');
        if (!zero) return STATUS_INSUFFICIENT_RESOURCES;
    }
    NTSTATUS st = STATUS_SUCCESS;
    while (Have < Count) {
        ULONG cl, run;
        BOOLEAN next = Have && last + 1 < v->ClusterCount + 2 && !BitGet(v, last + 1);
        if (next) { cl = last + 1; run = 1; }
        else {
            st = FindFree(v, Have ? last + 1 : v->NextFree, Count - Have, &cl, &run);
            if (!NT_SUCCESS(st)) break;
        }
        if (!Have) { s->First = cl; s->NoFat = TRUE; s->HintIndex = s->HintCluster = 0; }
        else if (cl != last + 1 && s->NoFat) {
            /* not in one piece any more: the FAT gets the chain so far */
            for (ULONG k = 0; k < Have; k++) {
                st = FatSet(v, s->First + k, k + 1 < Have ? s->First + k + 1 : EX_EOC);
                if (!NT_SUCCESS(st)) break;
            }
            if (!NT_SUCCESS(st)) break;
            s->NoFat = FALSE;
        }
        st = BitSet(v, cl, TRUE);
        if (!NT_SUCCESS(st)) break;
        if (!s->NoFat) {
            if (Have) FatSet(v, last, cl);
            FatSet(v, cl, EX_EOC);
        }
        if (Zero)
            for (ULONG o = 0; o < v->ClusterSize && NT_SUCCESS(st); o += MIN(v->ClusterSize, 0x10000u))
                st = FsRtlWriteBytes(v->Real, ClusterOffset(v, cl) + o, zero, MIN(v->ClusterSize, 0x10000u));
        if (!NT_SUCCESS(st)) break;
        last = cl;
        Have++;
        v->NextFree = cl + 1;
    }
    if (zero) ExFreePool(zero);
    if (!NT_SUCCESS(st) && Have > had) StreamTruncate(v, s, Have, had);   /* what was taken goes back */
    return st;
}

/* keep the first Count clusters, free the rest */
static NTSTATUS StreamTruncate(PEX_VCB v, EX_STREAM *s, ULONG Have, ULONG Count)
{
    if (Count >= Have || !ValidCluster(v, s->First)) return STATUS_SUCCESS;
    if (s->NoFat) {
        for (ULONG k = Count; k < Have; k++) BitSet(v, s->First + k, FALSE);
    } else {
        ULONG cl = s->First;
        if (Count) {
            NTSTATUS st = StreamCluster(v, s, Count - 1, &cl);
            if (!NT_SUCCESS(st)) return st;
            ULONG next;
            if (!NT_SUCCESS(FatGet(v, cl, &next))) return STATUS_FILE_CORRUPT_ERROR;
            FatSet(v, cl, EX_EOC);
            cl = next;
        }
        for (ULONG guard = 0; ValidCluster(v, cl) && guard < Have; guard++) {
            ULONG next = EX_EOC;
            FatGet(v, cl, &next);
            BitSet(v, cl, FALSE);
            FatSet(v, cl, 0);
            cl = next;
        }
    }
    if (!Count) { s->First = 0; s->NoFat = FALSE; }
    s->HintIndex = s->HintCluster = 0;
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------ folder entries */
static NTSTATUS EntryIo(PEX_VCB v, EX_STREAM *Dir, ULONG Index, PUCHAR E, BOOLEAN Write)
{
    ULONGLONG off = (ULONGLONG)Index * 32;
    if (!Dir->Root && off >= Dir->Size) return STATUS_END_OF_FILE;
    ULONG cl;
    NTSTATUS st = StreamCluster(v, Dir, (ULONG)(off >> v->ClusterShift), &cl);
    if (!NT_SUCCESS(st)) return st;
    ULONGLONG at = ClusterOffset(v, cl) + (off & (v->ClusterSize - 1));
    return Write ? FsRtlWriteBytes(v->Real, at, E, 32) : FsRtlReadBytes(v->Real, at, E, 32);
}

static NTSTATUS WriteSet(PEX_VCB v, EX_STREAM *Dir, ULONG Index, PUCHAR Set, ULONG Entries)
{
    for (ULONG k = 0; k < Entries; k++) {
        NTSTATUS st = EntryIo(v, Dir, Index + k, Set + k * 32, TRUE);
        if (!NT_SUCCESS(st)) return st;
    }
    return STATUS_SUCCESS;
}

/* the next file or folder in a folder from *Index (an entry set) */
static NTSTATUS NextSet(PEX_VCB v, EX_STREAM *Dir, PULONG Index, EX_DIRENT *Out)
{
    UCHAR e[32];
    for (ULONG guard = 0; guard < 0x200000; guard++) {
        NTSTATUS st = EntryIo(v, Dir, *Index, e, FALSE);
        if (st == STATUS_END_OF_FILE) return STATUS_NO_MORE_FILES;
        if (!NT_SUCCESS(st)) return st;
        if (e[0] == T_END) return STATUS_NO_MORE_FILES;
        if (e[0] != T_FILE) { (*Index)++; continue; }
        ULONG sec = e[1];
        if (sec < 2 || sec > 18) { (*Index)++; continue; }
        memcpy(Out->Set, e, 32);
        BOOLEAN ok = TRUE;
        for (ULONG k = 1; k <= sec && ok; k++) {
            st = EntryIo(v, Dir, *Index + k, Out->Set + k * 32, FALSE);
            if (!NT_SUCCESS(st)) ok = FALSE;
        }
        PUCHAR s = Out->Set + 32;
        if (!ok || s[0] != T_STREAM) { (*Index)++; continue; }
        ULONG len = s[3];
        Out->Index = *Index;
        Out->Secondary = sec;
        Out->NameLen = 0;
        for (ULONG k = 2; k <= sec && Out->NameLen < len; k++) {
            PUCHAR n = Out->Set + k * 32;
            if (n[0] != T_NAME) break;
            for (ULONG c = 0; c < 15 && Out->NameLen < len; c++) Out->Name[Out->NameLen++] = ((PWCHAR)(n + 2))[c];
        }
        Out->Name[Out->NameLen] = 0;
        *Index += 1 + sec;
        if (Out->NameLen) return STATUS_SUCCESS;
    }
    return STATUS_FILE_CORRUPT_ERROR;
}

static NTSTATUS Lookup(PEX_VCB v, EX_STREAM *Dir, PCWSTR Name, ULONG Len, EX_DIRENT *Out)
{
    USHORT hash = NameHash(v, Name, Len);
    ULONG index = 0;
    NTSTATUS st;
    while ((st = NextSet(v, Dir, &index, Out)) == STATUS_SUCCESS)
        if (*(PUSHORT)(Out->Set + 32 + 4) == hash && NamesEqual(v, Out->Name, Out->NameLen, Name, Len)) return STATUS_SUCCESS;
    return st == STATUS_NO_MORE_FILES ? STATUS_OBJECT_NAME_NOT_FOUND : st;
}

static VOID SetFromFcb(PUCHAR Set, PEX_FCB f)
{
    *(PUSHORT)(Set + 4) = f->Attr;
    *(PULONG)(Set + 8) = f->Created;
    *(PULONG)(Set + 12) = f->Modified;
    *(PULONG)(Set + 16) = f->Accessed;
    Set[20] = f->Created10;
    Set[21] = f->Modified10;
    PUCHAR s = Set + 32;
    s[1] = (UCHAR)(SF_ALLOC | (f->Data.NoFat && f->Data.First ? SF_NOFAT : 0));
    *(PULONGLONG)(s + 8) = f->Valid;
    *(PULONG)(s + 20) = f->Data.First;
    *(PULONGLONG)(s + 24) = f->Data.Size;
}

static VOID FcbFromSet(PEX_FCB f, EX_DIRENT *d)
{
    PUCHAR e = d->Set, s = d->Set + 32;
    f->Attr = *(PUSHORT)(e + 4);
    f->Directory = (f->Attr & A_DIRECTORY) != 0;
    f->Created = *(PULONG)(e + 8);
    f->Modified = *(PULONG)(e + 12);
    f->Accessed = *(PULONG)(e + 16);
    f->Created10 = e[20];
    f->Modified10 = e[21];
    f->Data.First = *(PULONG)(s + 20);
    f->Data.NoFat = (s[1] & SF_NOFAT) != 0;
    f->Data.Size = *(PULONGLONG)(s + 24);
    f->Data.Root = FALSE;
    f->Data.HintIndex = f->Data.HintCluster = 0;
    f->Valid = MIN(*(PULONGLONG)(s + 8), f->Data.Size);
    f->EntryIndex = d->Index;
    f->Secondary = d->Secondary;
}

static NTSTATUS ReadSet(PEX_VCB v, EX_STREAM *Dir, ULONG Index, PUCHAR Set, PULONG Entries)
{
    NTSTATUS st = EntryIo(v, Dir, Index, Set, FALSE);
    if (!NT_SUCCESS(st)) return st;
    ULONG n = 1 + Set[1];
    if (Set[0] != T_FILE || n < 3 || n > 19) return STATUS_FILE_CORRUPT_ERROR;
    for (ULONG k = 1; k < n; k++) {
        st = EntryIo(v, Dir, Index + k, Set + k * 32, FALSE);
        if (!NT_SUCCESS(st)) return st;
    }
    if (Set[32] != T_STREAM) return STATUS_FILE_CORRUPT_ERROR;
    *Entries = n;
    return STATUS_SUCCESS;
}

/* the entry set of an open file, rewritten from what the FCB says now */
static NTSTATUS UpdateEntry(PEX_VCB v, PEX_FCB f)
{
    if (f->Root || f->Deleted) return STATUS_SUCCESS;
    UCHAR set[19 * 32];
    ULONG n;
    NTSTATUS st = ReadSet(v, &f->Parent, f->EntryIndex, set, &n);
    if (!NT_SUCCESS(st)) return st;
    SetFromFcb(set, f);
    *(PUSHORT)(set + 2) = SetChecksum(set, n);
    return WriteSet(v, &f->Parent, f->EntryIndex, set, n);
}

/* a folder grew: only the sizes and clusters of its Stream entry change */
static NTSTATUS UpdateStream(PEX_VCB v, EX_STREAM *Parent, ULONG Index, EX_STREAM *Data)
{
    UCHAR set[19 * 32];
    ULONG n;
    NTSTATUS st = ReadSet(v, Parent, Index, set, &n);
    if (!NT_SUCCESS(st)) return st;
    PUCHAR s = set + 32;
    s[1] = (UCHAR)(SF_ALLOC | (Data->NoFat && Data->First ? SF_NOFAT : 0));
    *(PULONGLONG)(s + 8) = Data->Size;
    *(PULONG)(s + 20) = Data->First;
    *(PULONGLONG)(s + 24) = Data->Size;
    *(PUSHORT)(set + 2) = SetChecksum(set, n);
    return WriteSet(v, Parent, Index, set, n);
}

static NTSTATUS RemoveSet(PEX_VCB v, EX_STREAM *Dir, ULONG Index, ULONG Entries)
{
    for (ULONG k = 0; k < Entries; k++) {
        UCHAR e[32];
        NTSTATUS st = EntryIo(v, Dir, Index + k, e, FALSE);
        if (!NT_SUCCESS(st)) return st;
        e[0] &= ~INUSE;
        st = EntryIo(v, Dir, Index + k, e, TRUE);
        if (!NT_SUCCESS(st)) return st;
    }
    return STATUS_SUCCESS;
}

/* Count unused entries in a row, the folder growing by a cluster when it has none; a subfolder's
   own entry (in its parent, DirFcb) gets the new size */
static NTSTATUS FindFreeEntries(PEX_VCB v, EX_STREAM *Dir, PEX_FCB DirFcb, ULONG Count, PULONG Out)
{
    ULONG run = 0, start = 0, index = 0;
    UCHAR e[32];
    for (;; index++) {
        NTSTATUS st = EntryIo(v, Dir, index, e, FALSE);
        if (st == STATUS_END_OF_FILE) break;
        if (!NT_SUCCESS(st)) return st;
        if (e[0] & INUSE) { run = 0; continue; }
        if (!run) start = index;
        if (++run == Count) { *Out = start; return STATUS_SUCCESS; }
        if (index > 0x200000) return STATUS_DISK_FULL;
    }
    /* grow */
    ULONG have = Dir->Root ? index * 32 / v->ClusterSize : ClustersOf(v, Dir->Size);
    ULONG need = have + MAX(1u, (Count * 32 + v->ClusterSize - 1) / v->ClusterSize);
    NTSTATUS st = StreamGrow(v, Dir, have, need, TRUE);
    if (!NT_SUCCESS(st)) return st;
    if (!Dir->Root) {
        Dir->Size = (ULONGLONG)need << v->ClusterShift;
        if (DirFcb) {
            DirFcb->Data = *Dir;
            DirFcb->Valid = Dir->Size;
            st = UpdateStream(v, &DirFcb->Parent, DirFcb->EntryIndex, Dir);
            if (!NT_SUCCESS(st)) return st;
        }
    }
    *Out = run ? start : index;
    return STATUS_SUCCESS;
}

/* a new entry set (File, Stream, names) in Dir, from the FCB's fields */
static NTSTATUS AddSet(PEX_VCB v, EX_STREAM *Dir, PEX_FCB DirFcb, PCWSTR Name, ULONG Len, PEX_FCB f)
{
    ULONG names = (Len + 14) / 15, n = 2 + names;
    UCHAR set[19 * 32];
    memset(set, 0, sizeof(set));
    set[0] = T_FILE;
    set[1] = (UCHAR)(n - 1);
    set[32] = T_STREAM;
    set[32 + 3] = (UCHAR)Len;
    *(PUSHORT)(set + 32 + 4) = NameHash(v, Name, Len);
    FillName(set, Name, Len);
    SetFromFcb(set, f);
    *(PUSHORT)(set + 2) = SetChecksum(set, n);
    ULONG at;
    NTSTATUS st = FindFreeEntries(v, Dir, DirFcb, n, &at);
    if (!NT_SUCCESS(st)) return st;
    st = WriteSet(v, Dir, at, set, n);
    if (!NT_SUCCESS(st)) return st;
    f->EntryIndex = at;
    f->Secondary = n - 1;
    f->Parent = *Dir;
    return STATUS_SUCCESS;
}

static BOOLEAN FolderEmpty(PEX_VCB v, EX_STREAM *Dir)
{
    EX_DIRENT *d = ExAllocatePoolWithTag(NonPagedPool, sizeof(EX_DIRENT), 'dXE');
    if (!d) return FALSE;
    ULONG index = 0;
    BOOLEAN empty = NextSet(v, Dir, &index, d) == STATUS_NO_MORE_FILES;
    ExFreePool(d);
    return empty;
}

/* ------------------------------------------------------------ paths */
static VOID RootFcb(PEX_VCB v, PEX_FCB f)
{
    memset(f, 0, sizeof(*f));
    f->Directory = f->Root = TRUE;
    f->Attr = A_DIRECTORY;
    f->Data.First = v->RootCluster;
    f->Data.Root = TRUE;
}

/* the folder at a volume path ("\A\B"), as an FCB */
static NTSTATUS OpenDirPath(PEX_VCB v, PCWSTR Path, ULONG Chars, PEX_FCB Out, EX_DIRENT *d)
{
    RootFcb(v, Out);
    WCHAR buf[260];
    if (Chars >= ARRAYSIZE(buf)) return STATUS_OBJECT_NAME_INVALID;
    memcpy(buf, Path, Chars * 2);
    buf[Chars] = 0;
    PCWSTR p = buf, comp;
    ULONG n;
    while ((n = FsRtlNextComponent(&p, &comp)) != 0) {
        NTSTATUS st = Lookup(v, &Out->Data, comp, n, d);
        if (!NT_SUCCESS(st)) return STATUS_OBJECT_PATH_NOT_FOUND;
        EX_FCB child;
        memset(&child, 0, sizeof(child));
        FcbFromSet(&child, d);
        if (!child.Directory) return STATUS_OBJECT_PATH_NOT_FOUND;
        child.Parent = Out->Data;
        child.ParentIsRoot = Out->Root;
        child.Pp = Out->Parent;
        child.PpIndex = Out->EntryIndex;
        *Out = child;
    }
    return STATUS_SUCCESS;
}

/* a folder's FCB rebuilt from what a child knows of it, so its entry can be updated when it grows */
static VOID ParentFcb(PEX_FCB Child, PEX_FCB Out)
{
    memset(Out, 0, sizeof(*Out));
    Out->Directory = TRUE;
    Out->Data = Child->Parent;
    Out->Parent = Child->Pp;
    Out->EntryIndex = Child->PpIndex;
    Out->Root = Child->ParentIsRoot;
}

/* ------------------------------------------------------------ mount */
static NTSTATUS LoadBitmapAndUpcase(PEX_VCB v)
{
    EX_STREAM root = { v->RootCluster, FALSE, 0, TRUE, 0, 0 };
    UCHAR e[32];
    ULONG bmFirst = 0, upFirst = 0;
    ULONGLONG bmLen = 0, upLen = 0;
    v->LabelIndex = ~0u;
    for (ULONG i = 0; i < 4096; i++) {
        NTSTATUS st = EntryIo(v, &root, i, e, FALSE);
        if (!NT_SUCCESS(st) || e[0] == T_END) break;
        if (e[0] == T_BITMAP && !(e[1] & 1)) { bmFirst = *(PULONG)(e + 20); bmLen = *(PULONGLONG)(e + 24); }
        else if (e[0] == T_UPCASE) { upFirst = *(PULONG)(e + 20); upLen = *(PULONGLONG)(e + 24); }
        else if (e[0] == T_LABEL) {
            ULONG n = MIN(e[1], 11);
            memcpy(v->Label, e + 2, n * 2);
            v->Label[n] = 0;
            v->LabelIndex = i;
        } else if (e[0] == (T_LABEL & 0x7F) && v->LabelIndex == ~0u) v->LabelIndex = i;
    }
    if (!ValidCluster(v, bmFirst) || bmLen < (v->ClusterCount + 7) / 8 || bmLen > 64 * 1024 * 1024) return STATUS_FILE_CORRUPT_ERROR;
    v->BitmapBytes = (v->ClusterCount + 7) / 8;
    ULONG alloc = (ULONG)ALIGN_UP(bmLen, v->ClusterSize);
    v->Bitmap = ExAllocatePoolZero(NonPagedPool, alloc, 'bXE');
    v->BitmapClusterCount = ClustersOf(v, bmLen);
    v->BitmapClusters = ExAllocatePoolWithTag(NonPagedPool, v->BitmapClusterCount * 4, 'cXE');
    if (!v->Bitmap || !v->BitmapClusters) return STATUS_INSUFFICIENT_RESOURCES;
    /* the bitmap file's clusters: it has a FAT chain (it can be contiguous with one too) */
    EX_STREAM bm = { bmFirst, FALSE, bmLen, FALSE, 0, 0 };
    for (ULONG k = 0; k < v->BitmapClusterCount; k++) {
        NTSTATUS st = StreamCluster(v, &bm, k, &v->BitmapClusters[k]);
        if (!NT_SUCCESS(st)) {
            /* some formatters leave contiguous system files out of the FAT */
            if (k == 1) { bm.NoFat = TRUE; for (k = 0; k < v->BitmapClusterCount; k++) v->BitmapClusters[k] = bmFirst + k; break; }
            return st;
        }
    }
    for (ULONG k = 0; k < v->BitmapClusterCount; k++) {
        NTSTATUS st = CcReadDevice(v->Real, ClusterOffset(v, v->BitmapClusters[k]), v->Bitmap + ((ULONGLONG)k << v->ClusterShift), v->ClusterSize);
        if (!NT_SUCCESS(st)) return st;
    }
    ULONG used = 0;
    for (ULONG c = 0; c < v->ClusterCount; c++) used += (v->Bitmap[c >> 3] >> (c & 7)) & 1;
    v->FreeClusters = v->ClusterCount - used;
    v->NextFree = 2;

    /* the up-case table: runs of identity are compressed as FFFF, count */
    v->Up = ExAllocatePoolWithTag(NonPagedPool, 65536 * 2, 'uXE');
    if (!v->Up) return STATUS_INSUFFICIENT_RESOURCES;
    for (ULONG c = 0; c < 65536; c++) v->Up[c] = (WCHAR)c;
    if (ValidCluster(v, upFirst) && upLen >= 2 && upLen <= 0x20000) {
        PWCHAR t = ExAllocatePoolWithTag(NonPagedPool, (ULONG)ALIGN_UP(upLen, v->ClusterSize), 'tXE');
        if (!t) return STATUS_INSUFFICIENT_RESOURCES;
        EX_STREAM up = { upFirst, FALSE, upLen, FALSE, 0, 0 };
        ULONG cls = ClustersOf(v, upLen);
        NTSTATUS st = STATUS_SUCCESS;
        for (ULONG k = 0; k < cls && NT_SUCCESS(st); k++) {
            ULONG cl;
            st = StreamCluster(v, &up, k, &cl);
            if (!NT_SUCCESS(st) && k) { up.NoFat = TRUE; st = StreamCluster(v, &up, k, &cl); }
            if (NT_SUCCESS(st)) st = CcReadDevice(v->Real, ClusterOffset(v, cl), (PUCHAR)t + ((ULONGLONG)k << v->ClusterShift), v->ClusterSize);
        }
        if (NT_SUCCESS(st)) {
            ULONG chars = (ULONG)(upLen / 2), out = 0;
            for (ULONG i = 0; i < chars && out < 65536; i++) {
                if (t[i] == 0xFFFF && i + 1 < chars) { out += t[++i]; continue; }
                v->Up[out++] = t[i];
            }
        }
        ExFreePool(t);
        if (!NT_SUCCESS(st)) return st;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS SetVolumeDirty(PEX_VCB v, BOOLEAN Dirty)
{
    if (v->ReadOnly) return STATUS_SUCCESS;
    UCHAR flags[2];
    NTSTATUS st = FsRtlReadBytes(v->Real, 106, flags, 2);
    if (!NT_SUCCESS(st)) return st;
    USHORT f = *(PUSHORT)flags;
    f = Dirty ? (f | FLAG_DIRTY) : (f & ~FLAG_DIRTY);
    *(PUSHORT)flags = f;
    st = FsRtlWriteBytes(v->Real, 106, flags, 2);         /* VolumeFlags isn't covered by the boot checksum */
    if (NT_SUCCESS(st)) v->Marked = Dirty;
    return st;
}

static NTSTATUS ExMount(PIO_STACK_LOCATION sp)
{
    PDEVICE_OBJECT real = sp->Parameters.MountVolume.DeviceObject;
    PVPB vpb = sp->Parameters.MountVolume.Vpb;
    UCHAR *bs = ExAllocatePoolWithTag(NonPagedPool, 4096, 'sXE');
    if (!bs) return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS st = FsRtlReadBytes(real, 0, bs, 512);
    if (!NT_SUCCESS(st) || memcmp(bs + 3, "EXFAT   ", 8) || bs[510] != 0x55 || bs[511] != 0xAA) {
        ExFreePool(bs);
        return NT_SUCCESS(st) ? STATUS_UNRECOGNIZED_VOLUME : st;
    }
    UCHAR bps = bs[108], spc = bs[109];
    ULONG fatOff = *(PULONG)(bs + 80), heapOff = *(PULONG)(bs + 88), count = *(PULONG)(bs + 92), root = *(PULONG)(bs + 96);
    if (bps < 9 || bps > 12 || bps + spc > 25 || !count || root < 2 || root >= count + 2 || !fatOff || !heapOff) {
        ExFreePool(bs);
        return STATUS_UNRECOGNIZED_VOLUME;
    }
    PDEVICE_OBJECT vol;
    st = IoCreateDevice(ExDriver, sizeof(EX_VCB), NULL, FILE_DEVICE_DISK_FILE_SYSTEM, 0, FALSE, &vol);
    if (!NT_SUCCESS(st)) { ExFreePool(bs); return st; }
    PEX_VCB v = vol->DeviceExtension;
    memset(v, 0, sizeof(*v));
    v->Real = real;
    v->SectorSize = 1u << bps;
    v->ClusterShift = bps + spc;
    v->ClusterSize = 1u << v->ClusterShift;
    v->FatOffset = (ULONGLONG)fatOff << bps;
    v->HeapOffset = (ULONGLONG)heapOff << bps;
    v->ClusterCount = count;
    v->RootCluster = root;
    v->Serial = *(PULONG)(bs + 100);
    v->Flags = *(PUSHORT)(bs + 106);
    v->WasDirty = (v->Flags & FLAG_DIRTY) != 0;
    if (bs[104 + 1] > 1) v->ReadOnly = TRUE;                   /* a revision after 1.x */
    ExFreePool(bs);
    ExInitializeFastMutex(&v->Lock);
    st = LoadBitmapAndUpcase(v);
    if (!NT_SUCCESS(st)) {
        DbgPrint("exFAT: %s: can't read the volume's allocation bitmap or up-case table (%x)\n", real->Description, st);
        if (v->Bitmap) ExFreePool(v->Bitmap);
        if (v->BitmapClusters) ExFreePool(v->BitmapClusters);
        if (v->Up) ExFreePool(v->Up);
        IoDeleteDevice(vol);
        return STATUS_UNRECOGNIZED_VOLUME;
    }
    if (!v->ReadOnly && !v->WasDirty) SetVolumeDirty(v, TRUE);
    else if (!v->ReadOnly) v->Marked = TRUE;                    /* already marked: it's cleared at shutdown all the same */
    strcpy(vol->Description, "exFAT volume");
    vpb->DeviceObject = vol;
    vpb->Flags |= VPB_MOUNTED;
    memcpy(vpb->VolumeLabel, v->Label, sizeof(v->Label));
    DbgPrint("exFAT: mounted %s, %u clusters of %u bytes, %u free, label \"%S\"%s%s\n", real->Description, count, v->ClusterSize,
             v->FreeClusters, v->Label, v->WasDirty ? " (it wasn't removed safely last time)" : "", v->ReadOnly ? ", read-only" : "");
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------ create */
static NTSTATUS ExCreate(PEX_VCB v, PIRP Irp, PIO_STACK_LOCATION sp)
{
    PFILE_OBJECT fo = sp->FileObject;
    ULONG disp = sp->Parameters.Create.Options >> 24, opts = sp->Parameters.Create.Options & 0xFFFFFF;
    BOOLEAN wantDir = (opts & FILE_DIRECTORY_FILE) != 0;
    EX_FCB cur;
    RootFcb(v, &cur);
    EX_DIRENT *d = ExAllocatePoolWithTag(NonPagedPool, sizeof(EX_DIRENT), 'dXE');
    if (!d) return STATUS_INSUFFICIENT_RESOURCES;
    PCWSTR path = fo->FileName.Buffer, comp;
    ULONG n;
    ULONG_PTR info = FILE_OPENED;
    NTSTATUS st = STATUS_SUCCESS;
    while ((n = FsRtlNextComponent(&path, &comp)) != 0) {
        if (!cur.Directory) { st = STATUS_OBJECT_PATH_NOT_FOUND; goto out; }
        BOOLEAN last = *path == 0 || (path[0] == '\\' && path[1] == 0);
        st = Lookup(v, &cur.Data, comp, n, d);
        if (st == STATUS_OBJECT_NAME_NOT_FOUND) {
            if (!last) { st = STATUS_OBJECT_PATH_NOT_FOUND; goto out; }
            if (disp == FILE_OPEN || disp == FILE_OVERWRITE) goto out;
            if (v->ReadOnly) { st = STATUS_MEDIA_WRITE_PROTECTED; goto out; }
            if (!ValidName(comp, n)) { st = STATUS_OBJECT_NAME_INVALID; goto out; }
            EX_FCB f;
            memset(&f, 0, sizeof(f));
            ExNow(&f.Created, &f.Created10);
            f.Modified = f.Accessed = f.Created;
            f.Modified10 = f.Created10;
            if (wantDir) {
                f.Directory = TRUE;
                f.Attr = A_DIRECTORY;
                st = StreamGrow(v, &f.Data, 0, 1, TRUE);
                if (!NT_SUCCESS(st)) goto out;
                f.Data.Size = f.Valid = v->ClusterSize;
            } else f.Attr = (USHORT)((sp->Parameters.Create.FileAttributes & 0x27) | A_ARCHIVE);
            st = AddSet(v, &cur.Data, cur.Root ? NULL : &cur, comp, n, &f);
            if (!NT_SUCCESS(st)) { if (f.Data.First) StreamTruncate(v, &f.Data, 1, 0); goto out; }
            f.ParentIsRoot = cur.Root;
            f.Pp = cur.Parent;
            f.PpIndex = cur.EntryIndex;
            cur = f;
            info = FILE_CREATED;
            break;
        }
        if (!NT_SUCCESS(st)) goto out;
        EX_FCB child;
        memset(&child, 0, sizeof(child));
        FcbFromSet(&child, d);
        child.Parent = cur.Data;
        child.ParentIsRoot = cur.Root;
        child.Pp = cur.Parent;
        child.PpIndex = cur.EntryIndex;
        cur = child;
        if (last) {
            if (disp == FILE_CREATE) { st = STATUS_OBJECT_NAME_COLLISION; goto out; }
            if (disp == FILE_OVERWRITE || disp == FILE_OVERWRITE_IF || disp == FILE_SUPERSEDE) {
                if (cur.Directory) { st = STATUS_FILE_IS_A_DIRECTORY; goto out; }
                if (v->ReadOnly) { st = STATUS_MEDIA_WRITE_PROTECTED; goto out; }
                if (cur.Attr & FILE_ATTRIBUTE_READONLY) { st = STATUS_ACCESS_DENIED; goto out; }
                StreamTruncate(v, &cur.Data, ClustersOf(v, cur.Data.Size), 0);
                cur.Data.Size = cur.Valid = 0;
                ExNow(&cur.Modified, &cur.Modified10);
                UpdateEntry(v, &cur);
                info = FILE_OVERWRITTEN;
            }
        }
    }
    st = STATUS_SUCCESS;
    if (wantDir && !cur.Directory) { st = STATUS_NOT_A_DIRECTORY; goto out; }
    if ((opts & FILE_NON_DIRECTORY_FILE) && cur.Directory) { st = STATUS_FILE_IS_A_DIRECTORY; goto out; }
    PEX_FCB fcb = ExAllocatePoolWithTag(NonPagedPool, sizeof(EX_FCB), 'fXE');
    PEX_CCB ccb = ExAllocatePoolZero(NonPagedPool, sizeof(EX_CCB), 'cXE');
    if (!fcb || !ccb) { if (fcb) ExFreePool(fcb); if (ccb) ExFreePool(ccb); st = STATUS_INSUFFICIENT_RESOURCES; goto out; }
    *fcb = cur;
    fo->FsContext = fcb;
    fo->FsContext2 = ccb;
    Irp->IoStatus.Information = info;
out:
    ExFreePool(d);
    return st;
}

/* ------------------------------------------------------------ read / write */
static NTSTATUS StreamRead(PEX_VCB v, PEX_FCB f, ULONGLONG Off, PUCHAR Out, ULONG Len)
{
    ULONG done = 0;
    while (done < Len) {
        ULONGLONG pos = Off + done;
        ULONG in = (ULONG)(pos & (v->ClusterSize - 1));
        ULONG n = (ULONG)MIN((ULONGLONG)(v->ClusterSize - in), (ULONGLONG)(Len - done));
        if (pos >= f->Valid) { memset(Out + done, 0, Len - done); break; }
        if (pos + n > f->Valid) n = (ULONG)(f->Valid - pos);
        ULONG cl;
        NTSTATUS st = StreamCluster(v, &f->Data, (ULONG)(pos >> v->ClusterShift), &cl);
        if (!NT_SUCCESS(st)) return st == STATUS_END_OF_FILE ? STATUS_FILE_CORRUPT_ERROR : st;
        /* contiguous clusters in one read */
        while (f->Data.NoFat && in == 0 && n == v->ClusterSize && done + n + v->ClusterSize <= Len && n < 0x40000 &&
               pos + n + v->ClusterSize <= f->Valid)
            n += v->ClusterSize;
        st = FsRtlReadBytes(v->Real, ClusterOffset(v, cl) + in, Out + done, n);
        if (!NT_SUCCESS(st)) return st;
        done += n;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS StreamWrite(PEX_VCB v, PEX_FCB f, ULONGLONG Off, PUCHAR In, ULONG Len)
{
    ULONG done = 0;
    while (done < Len) {
        ULONGLONG pos = Off + done;
        ULONG in = (ULONG)(pos & (v->ClusterSize - 1));
        ULONG n = (ULONG)MIN((ULONGLONG)(v->ClusterSize - in), (ULONGLONG)(Len - done));
        ULONG cl;
        NTSTATUS st = StreamCluster(v, &f->Data, (ULONG)(pos >> v->ClusterShift), &cl);
        if (!NT_SUCCESS(st)) return st;
        while (f->Data.NoFat && in == 0 && n == v->ClusterSize && done + n + v->ClusterSize <= Len && n < 0x40000) n += v->ClusterSize;
        st = FsRtlWriteBytes(v->Real, ClusterOffset(v, cl) + in, In + done, n);
        if (!NT_SUCCESS(st)) return st;
        done += n;
    }
    return STATUS_SUCCESS;
}

/* the file's size: clusters added or freed; growing leaves the new part past ValidDataLength */
static NTSTATUS SetSize(PEX_VCB v, PEX_FCB f, ULONGLONG Size)
{
    ULONG have = ClustersOf(v, f->Data.Size), need = ClustersOf(v, Size);
    if (Size > 0xFFFFFFFFull * v->ClusterSize) return STATUS_DISK_FULL;
    NTSTATUS st = need > have ? StreamGrow(v, &f->Data, have, need, FALSE) : StreamTruncate(v, &f->Data, have, need);
    if (!NT_SUCCESS(st)) return st;
    f->Data.Size = Size;
    if (f->Valid > Size) f->Valid = Size;
    return STATUS_SUCCESS;
}

static NTSTATUS ExRead(PEX_VCB v, PIRP Irp, PIO_STACK_LOCATION sp, PULONG_PTR Info)
{
    PEX_FCB f = sp->FileObject->FsContext;
    if (f->Directory) return STATUS_FILE_IS_A_DIRECTORY;
    ULONGLONG off = (ULONGLONG)sp->Parameters.Read.ByteOffset.QuadPart;
    ULONG len = sp->Parameters.Read.Length;
    if (off >= f->Data.Size) return STATUS_END_OF_FILE;
    if (off + len > f->Data.Size) len = (ULONG)(f->Data.Size - off);
    NTSTATUS st = StreamRead(v, f, off, Irp->SystemBuffer, len);
    if (NT_SUCCESS(st)) *Info = len;
    return st;
}

static NTSTATUS ExWrite(PEX_VCB v, PIRP Irp, PIO_STACK_LOCATION sp, PULONG_PTR Info)
{
    PEX_FCB f = sp->FileObject->FsContext;
    if (f->Directory) return STATUS_FILE_IS_A_DIRECTORY;
    if (f->Deleted) return STATUS_INVALID_PARAMETER;
    if (v->ReadOnly) return STATUS_MEDIA_WRITE_PROTECTED;
    ULONGLONG off = (ULONGLONG)sp->Parameters.Write.ByteOffset.QuadPart;
    ULONG len = sp->Parameters.Write.Length;
    if (!len) return STATUS_SUCCESS;
    NTSTATUS st;
    if (off + len > f->Data.Size) {
        st = SetSize(v, f, off + len);
        if (!NT_SUCCESS(st)) return st;
    }
    /* what lies between the valid data and the write becomes zeros on the disk */
    if (off > f->Valid) {
        PUCHAR zero = ExAllocatePoolZero(NonPagedPool, 0x10000, 'zXE');
        if (!zero) return STATUS_INSUFFICIENT_RESOURCES;
        for (ULONGLONG z = f->Valid; z < off;) {
            ULONG n = (ULONG)MIN(off - z, 0x10000ull);
            st = StreamWrite(v, f, z, zero, n);
            if (!NT_SUCCESS(st)) { ExFreePool(zero); return st; }
            z += n;
        }
        ExFreePool(zero);
    }
    st = StreamWrite(v, f, off, Irp->SystemBuffer, len);
    if (!NT_SUCCESS(st)) return st;
    if (off + len > f->Valid) f->Valid = off + len;
    ExNow(&f->Modified, &f->Modified10);
    f->Accessed = f->Modified;
    f->Attr |= A_ARCHIVE;
    UpdateEntry(v, f);
    *Info = len;
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------ folders and information */
static ULONG Attributes(USHORT Attr) { ULONG a = Attr & 0x37; return a ? a : FILE_ATTRIBUTE_NORMAL; }

static NTSTATUS ExQueryDirectory(PEX_VCB v, PIRP Irp, PIO_STACK_LOCATION sp, PULONG_PTR Info)
{
    PEX_FCB f = sp->FileObject->FsContext;
    PEX_CCB c = sp->FileObject->FsContext2;
    if (!f->Directory) return STATUS_NOT_A_DIRECTORY;
    if (sp->Parameters.QueryDirectory.RestartScan) c->DirIndex = 0;
    FSRTL_DIR_BUILDER b = { Irp->UserBuffer, sp->Parameters.QueryDirectory.Length, 0, NULL, 0 };
    EX_DIRENT *d = ExAllocatePoolWithTag(NonPagedPool, sizeof(EX_DIRENT), 'dXE');
    if (!d) return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS result = STATUS_SUCCESS;
    for (;;) {
        ULONG save = c->DirIndex;
        NTSTATUS st = NextSet(v, &f->Data, &c->DirIndex, d);
        if (st == STATUS_NO_MORE_FILES) break;
        if (!NT_SUCCESS(st)) { result = st; break; }
        EX_FCB e;
        memset(&e, 0, sizeof(e));
        FcbFromSet(&e, d);
        if (!FsRtlAddDirEntry(&b, d->Name, d->NameLen, Attributes(e.Attr), e.Directory ? 0 : e.Data.Size,
                              ALIGN_UP(e.Data.Size, v->ClusterSize), ExToNtTime(e.Created, e.Created10),
                              ExToNtTime(e.Modified, e.Modified10), ExToNtTime(e.Accessed, 0), save)) {
            c->DirIndex = save;
            if (!b.Count) result = STATUS_BUFFER_OVERFLOW;
            break;
        }
        if (sp->Parameters.QueryDirectory.ReturnSingleEntry) break;
    }
    ExFreePool(d);
    if (!NT_SUCCESS(result)) return result;
    *Info = b.Used;
    return b.Count ? STATUS_SUCCESS : STATUS_NO_MORE_FILES;
}

static NTSTATUS ExQueryInfo(PEX_VCB v, PIRP Irp, PIO_STACK_LOCATION sp, PULONG_PTR Info)
{
    PEX_FCB f = sp->FileObject->FsContext;
    ULONG len = sp->Parameters.QueryFile.Length;
    switch (sp->Parameters.QueryFile.FileInformationClass) {
    case FileBasicInformation: {
        if (len < sizeof(FILE_BASIC_INFORMATION)) return STATUS_BUFFER_TOO_SMALL;
        FILE_BASIC_INFORMATION *b = Irp->UserBuffer;
        b->CreationTime = ExToNtTime(f->Created, f->Created10);
        b->LastWriteTime = b->ChangeTime = ExToNtTime(f->Modified, f->Modified10);
        b->LastAccessTime = ExToNtTime(f->Accessed, 0);
        b->FileAttributes = Attributes(f->Attr);
        *Info = sizeof(*b);
        return STATUS_SUCCESS;
    }
    case FileStandardInformation: {
        if (len < sizeof(FILE_STANDARD_INFORMATION)) return STATUS_BUFFER_TOO_SMALL;
        FILE_STANDARD_INFORMATION *s = Irp->UserBuffer;
        s->EndOfFile.QuadPart = f->Directory ? 0 : (LONGLONG)f->Data.Size;
        s->AllocationSize.QuadPart = (LONGLONG)ALIGN_UP(f->Data.Size, v->ClusterSize);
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

static NTSTATUS ExSetInfo(PEX_VCB v, PIRP Irp, PIO_STACK_LOCATION sp)
{
    PEX_FCB f = sp->FileObject->FsContext;
    if (f->Root) return STATUS_ACCESS_DENIED;
    if (f->Deleted) return STATUS_INVALID_PARAMETER;
    if (v->ReadOnly) return STATUS_MEDIA_WRITE_PROTECTED;
    switch (sp->Parameters.SetFile.FileInformationClass) {
    case FileDispositionInformation: {
        FILE_DISPOSITION_INFORMATION *d = Irp->SystemBuffer;
        if (!d->DeleteFile) return STATUS_SUCCESS;
        if (f->Attr & FILE_ATTRIBUTE_READONLY) return STATUS_CANNOT_DELETE;
        if (f->Directory && !FolderEmpty(v, &f->Data)) return STATUS_DIRECTORY_NOT_EMPTY;
        NTSTATUS st = RemoveSet(v, &f->Parent, f->EntryIndex, 1 + f->Secondary);
        if (!NT_SUCCESS(st)) return st;
        StreamTruncate(v, &f->Data, ClustersOf(v, f->Data.Size), 0);
        f->Deleted = TRUE;
        return STATUS_SUCCESS;
    }
    case FileRenameInformation: {
        FILE_RENAME_INFORMATION *r = Irp->SystemBuffer;
        PCWSTR name = r->FileName;
        ULONG total = r->FileNameLength / 2, len = total;
        for (ULONG i = 0; i < total; i++)
            if (r->FileName[i] == '\\') { name = &r->FileName[i + 1]; len = total - i - 1; }
        if (!ValidName(name, len)) return STATUS_OBJECT_NAME_INVALID;
        EX_DIRENT *d = ExAllocatePoolWithTag(NonPagedPool, sizeof(EX_DIRENT), 'dXE');
        if (!d) return STATUS_INSUFFICIENT_RESOURCES;
        EX_FCB target;
        NTSTATUS st;
        if (name != r->FileName && r->FileName[0] == '\\') {
            st = OpenDirPath(v, r->FileName, (ULONG)(name - r->FileName), &target, d);
            if (!NT_SUCCESS(st)) { ExFreePool(d); return st; }
            if (f->Directory && target.Data.First == f->Data.First) { ExFreePool(d); return STATUS_INVALID_PARAMETER; }
        } else ParentFcb(f, &target);
        BOOLEAN same = target.Data.First == f->Parent.First;
        st = Lookup(v, &target.Data, name, len, d);
        if (NT_SUCCESS(st) && !(same && d->Index == f->EntryIndex)) { ExFreePool(d); return STATUS_OBJECT_NAME_COLLISION; }
        ExFreePool(d);
        /* the new set first, then the old one goes: a failure can't lose the file */
        EX_STREAM oldParent = f->Parent;
        ULONG oldIndex = f->EntryIndex, oldCount = 1 + f->Secondary;
        if (same) target.Data = f->Parent;
        st = AddSet(v, &target.Data, target.Root ? NULL : &target, name, len, f);
        if (!NT_SUCCESS(st)) { f->Parent = oldParent; f->EntryIndex = oldIndex; f->Secondary = oldCount - 1; return st; }
        if (same) oldParent = f->Parent;                     /* the folder may have grown */
        RemoveSet(v, &oldParent, oldIndex, oldCount);
        f->ParentIsRoot = target.Root;
        f->Pp = target.Parent;
        f->PpIndex = target.EntryIndex;
        return STATUS_SUCCESS;
    }
    case FileEndOfFileInformation: {
        if (f->Directory) return STATUS_INVALID_PARAMETER;
        ULONGLONG size = (ULONGLONG)((FILE_END_OF_FILE_INFORMATION *)Irp->SystemBuffer)->EndOfFile.QuadPart;
        NTSTATUS st = SetSize(v, f, size);
        if (!NT_SUCCESS(st)) return st;
        ExNow(&f->Modified, &f->Modified10);
        return UpdateEntry(v, f);
    }
    case FileBasicInformation: {
        FILE_BASIC_INFORMATION *b = Irp->SystemBuffer;
        if (b->FileAttributes) {
            f->Attr = (USHORT)((f->Attr & A_DIRECTORY) | (b->FileAttributes & 0x27));
            return UpdateEntry(v, f);
        }
        return STATUS_SUCCESS;
    }
    default:
        return STATUS_INVALID_PARAMETER;
    }
}

static NTSTATUS ExQueryVolume(PEX_VCB v, PIRP Irp, PIO_STACK_LOCATION sp, PULONG_PTR Info)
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
        FILE_FS_SIZE_INFORMATION *f = Irp->UserBuffer;
        f->TotalAllocationUnits.QuadPart = v->ClusterCount;
        f->AvailableAllocationUnits.QuadPart = v->FreeClusters;
        f->BytesPerSector = v->SectorSize;
        f->SectorsPerAllocationUnit = v->ClusterSize / v->SectorSize;
        *Info = sizeof(*f);
        return STATUS_SUCCESS;
    }
    case FileFsAttributeInformation: {
        if (len < sizeof(FILE_FS_ATTRIBUTE_INFORMATION)) return STATUS_BUFFER_TOO_SMALL;
        FILE_FS_ATTRIBUTE_INFORMATION *f = Irp->UserBuffer;
        memset(f, 0, sizeof(*f));
        f->FileSystemAttributes = FILE_CASE_PRESERVED_NAMES | FILE_UNICODE_ON_DISK | (v->ReadOnly ? FILE_READ_ONLY_VOLUME : 0);
        f->MaximumComponentNameLength = 255;
        f->FileSystemNameLength = 10;
        memcpy(f->FileSystemName, L"exFAT", 10);
        *Info = sizeof(*f);
        return STATUS_SUCCESS;
    }
    default:
        return STATUS_INVALID_PARAMETER;
    }
}

static NTSTATUS ExFsControl(PEX_VCB v, PIRP Irp, PIO_STACK_LOCATION sp, PULONG_PTR Info)
{
    switch (sp->Parameters.FileSystemControl.FsControlCode) {
    case FSCTL_APEX_IS_DIRTY:
        if (sp->Parameters.FileSystemControl.OutputBufferLength < sizeof(BOOLEAN) || !Irp->SystemBuffer) return STATUS_INVALID_PARAMETER;
        *(PBOOLEAN)Irp->SystemBuffer = v->WasDirty;
        *Info = sizeof(BOOLEAN);
        return STATUS_SUCCESS;
    case FSCTL_APEX_MARK_CLEAN:
        return v->Marked ? SetVolumeDirty(v, FALSE) : STATUS_SUCCESS;
    default:
        return STATUS_INVALID_DEVICE_REQUEST;
    }
}

static NTSTATUS ExDispatch(PDEVICE_OBJECT Dev, PIRP Irp)
{
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    if (!Dev->DeviceExtension) {
        if (sp->MajorFunction == IRP_MJ_FILE_SYSTEM_CONTROL && sp->MinorFunction == IRP_MN_MOUNT_VOLUME)
            return FsRtlComplete(Irp, ExMount(sp), 0);
        return FsRtlComplete(Irp, STATUS_INVALID_DEVICE_REQUEST, 0);
    }
    PEX_VCB v = Dev->DeviceExtension;
    ULONG_PTR info = 0;
    NTSTATUS st;
    ExAcquireFastMutex(&v->Lock);
    switch (sp->MajorFunction) {
    case IRP_MJ_CREATE: st = ExCreate(v, Irp, sp); info = Irp->IoStatus.Information; break;
    case IRP_MJ_CLEANUP: case IRP_MJ_FLUSH_BUFFERS: st = STATUS_SUCCESS; break;
    case IRP_MJ_CLOSE:
        if (sp->FileObject->FsContext) ExFreePool(sp->FileObject->FsContext);
        if (sp->FileObject->FsContext2) ExFreePool(sp->FileObject->FsContext2);
        sp->FileObject->FsContext = sp->FileObject->FsContext2 = NULL;
        st = STATUS_SUCCESS;
        break;
    case IRP_MJ_READ: st = ExRead(v, Irp, sp, &info); break;
    case IRP_MJ_WRITE: st = ExWrite(v, Irp, sp, &info); break;
    case IRP_MJ_DIRECTORY_CONTROL: st = ExQueryDirectory(v, Irp, sp, &info); break;
    case IRP_MJ_QUERY_INFORMATION: st = ExQueryInfo(v, Irp, sp, &info); break;
    case IRP_MJ_SET_INFORMATION: st = ExSetInfo(v, Irp, sp); break;
    case IRP_MJ_QUERY_VOLUME_INFORMATION: st = ExQueryVolume(v, Irp, sp, &info); break;
    case IRP_MJ_FILE_SYSTEM_CONTROL: st = ExFsControl(v, Irp, sp, &info); break;
    default: st = STATUS_INVALID_DEVICE_REQUEST; break;
    }
    ExReleaseFastMutex(&v->Lock);
    return FsRtlComplete(Irp, st, info);
}

NTSTATUS ExfatDriverEntry(PDRIVER_OBJECT Drv, PUNICODE_STRING Reg)
{
    UNREFERENCED_PARAMETER(Reg);
    ExDriver = Drv;
    PDEVICE_OBJECT ctl;
    NTSTATUS st = IoCreateDevice(Drv, 0, L"\\Device\\Exfat", FILE_DEVICE_DISK_FILE_SYSTEM, 0, FALSE, &ctl);
    if (!NT_SUCCESS(st)) return st;
    strcpy(ctl->Description, "exFAT file system");
    for (int i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++) Drv->MajorFunction[i] = ExDispatch;
    return IoRegisterFileSystem(ctl);
}
