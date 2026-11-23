/*
 * ntfs.c - the NTFS file system (Milestone 38): Windows' own drives and external disks formatted
 * on Windows, read and (when it's safe) written.
 *
 *   $MFT        one record (1 KB, 4 KB on some drives) per file: attributes, either in the record
 *               (resident) or in clusters elsewhere, listed as runs. A file with too many
 *               attributes has an attribute list pointing at extension records.
 *   folders     a B+tree of FILE_NAME keys: the root in the folder's record (INDEX_ROOT), the
 *               rest in 4 KB INDX blocks (INDEX_ALLOCATION) with a bitmap of the blocks in use
 *   $Bitmap     a bit per cluster; $MFT's own bitmap says which records are in use
 *   $UpCase     how names compare without regard to case
 *   $LogFile    Windows' journal. ApexOS doesn't replay or write journal records: it writes only to
 *               a volume Windows left clean, and resets the journal first (as Linux's ntfs-3g
 *               does) so Windows doesn't replay something stale over ApexOS's changes.
 *
 * Writing covers what Explorer and programs do: new files and folders, writing, growing and
 * shrinking (resident data goes non-resident when it no longer fits in the record), renaming and
 * moving, deleting, attributes. Compressed and encrypted files can't be read here; files whose
 * attributes don't fit in one record can be read but not changed. A folder index grows by
 * splitting its blocks (and moving the root down into a block) and shrinks by taking out blocks
 * that lost their last name.
 *
 * The volume is written only when Windows shut down cleanly: not hibernated or with Fast Startup
 * (hiberfil.sys in use), no changes left in its journal, not marked dirty. Otherwise it's
 * read-only and says why in the debug log.
 */
#include "../fsrtl.h"

#define AT_STANDARD     0x10
#define AT_LIST         0x20
#define AT_FILE_NAME    0x30
#define AT_VOLUME_NAME  0x60
#define AT_VOLUME_INFO  0x70
#define AT_DATA         0x80
#define AT_INDEX_ROOT   0x90
#define AT_INDEX_ALLOC  0xA0
#define AT_BITMAP       0xB0
#define AT_END          0xFFFFFFFFu

#define REC_IN_USE      0x0001
#define REC_DIRECTORY   0x0002
#define IE_SUBNODE      0x0001
#define IE_LAST         0x0002
#define AF_COMPRESSED   0x00FF
#define AF_ENCRYPTED    0x4000
#define AF_SPARSE       0x8000
#define DUP_DIRECTORY   0x10000000u
#ifndef FILE_ATTRIBUTE_COMPRESSED
#define FILE_ATTRIBUTE_SPARSE_FILE  0x200
#define FILE_ATTRIBUTE_COMPRESSED   0x800
#endif

#define NS_POSIX        0
#define NS_WIN32        1
#define NS_DOS          2
#define NS_BOTH         3

#define MFT_ROOT        5
#define MFT_FIRST_USER  24
#define REF_RECORD(r)   ((ULONG)((r) & 0xFFFFFFFFFFFFull))
#define REF(rec, seq)   ((ULONGLONG)(rec) | ((ULONGLONG)(seq) << 48))
#define MAX_DEPTH       8

static const WCHAR I30[] = { '$', 'I', '3', '0' };

typedef struct { LONGLONG Vcn, Lcn; ULONGLONG Len; } RUN;          /* Lcn -1: sparse */
typedef struct { RUN *R; ULONG Count, Max; } RUNS;

typedef struct _NT_VCB {
    PDEVICE_OBJECT Real;
    ULONG SectorSize, ClusterSize, ClusterShift, RecordSize, IndexBlockSize;
    ULONGLONG TotalClusters, MftLcn, MirrLcn;
    ULONG MirrorRecords;
    RUNS Mft;                               /* $MFT's data */
    ULONGLONG MftSize;                      /* bytes */
    RUNS MftBitmap;                         /* $MFT's bitmap (non-resident), or MftBitmapValue */
    PUCHAR MftBitmapValue;
    ULONG MftBitmapBytes;
    RUNS Bitmap;                            /* $Bitmap */
    ULONGLONG FreeClusters, NextFree;       /* FreeClusters ~0: not counted yet */
    PWCHAR Up;
    ULONG Serial;
    LARGE_INTEGER Created;
    UCHAR Major, Minor;
    WCHAR Label[33];
    BOOLEAN Writable, Begun, Marked, WasDirty;
    CHAR WhyNot[96];
    FAST_MUTEX Lock;
    PUCHAR Tmp;                             /* a record, for fixups */
    PUCHAR Page;                            /* 4 KB of $Bitmap */
    ULONGLONG PageNo;
    BOOLEAN PageValid;
} NT_VCB, *PNT_VCB;

typedef struct _NT_FCB {
    ULONG Record;
    USHORT Seq;
    BOOLEAN Directory, Root, Deleted;
    ULONGLONG ParentRef;
    WCHAR Name[256];
    ULONG NameLen;
    UCHAR Namespace;
    ULONG Attr;
    LONGLONG Times[4];                      /* created, modified, record changed, accessed */
    ULONGLONG Size, Alloc;
} NT_FCB, *PNT_FCB;

typedef struct _NT_CCB { ULONG Skip; } NT_CCB, *PNT_CCB;

/* the data of an attribute */
typedef struct {
    BOOLEAN Resident;
    PUCHAR Value;                           /* resident: a copy */
    ULONG ValueLength;
    RUNS Runs;
    ULONGLONG Size, Init, Alloc;
    USHORT Flags;
    BOOLEAN InBase;                         /* the whole attribute is in the base record */
} NT_DATA;

/* a folder index, being looked at or changed */
typedef struct {
    ULONG Record;
    PUCHAR Rec;                             /* the folder's record */
    ULONG BlockSize, VcnUnit;
    BOOLEAN HasAlloc;
    RUNS Alloc;
    ULONGLONG AllocSize;
    PUCHAR Bits;                            /* the block bitmap */
    ULONG BitsLength;
    PUCHAR Level[MAX_DEPTH];                /* block buffers, one per level */
} NT_IDX;

/* where a search ended: the node at each level and the entry there */
typedef struct {
    ULONG Depth;
    struct { BOOLEAN Root; LONGLONG Vcn; ULONG Entry; } At[MAX_DEPTH];   /* Entry: offset from the node's header */
    BOOLEAN Found;
} NT_PATH;

static PDRIVER_OBJECT NtDriver;
static NTSTATUS ReadRecord(PNT_VCB v, ULONG N, PUCHAR Buf);
static NTSTATUS WriteRecord(PNT_VCB v, ULONG N, PUCHAR Buf);

static PVOID Alloc(ULONG n) { return ExAllocatePoolZero(NonPagedPool, n ? n : 1, 'sftN'); }

/* ------------------------------------------------------------ runs */
static VOID RunsFree(RUNS *r) { if (r->R) ExFreePool(r->R); r->R = NULL; r->Count = r->Max = 0; }

static BOOLEAN RunsAdd(RUNS *r, LONGLONG Vcn, LONGLONG Lcn, ULONGLONG Len)
{
    if (!Len) return TRUE;
    if (r->Count) {
        RUN *l = &r->R[r->Count - 1];
        if (l->Vcn + (LONGLONG)l->Len == Vcn && ((l->Lcn < 0 && Lcn < 0) || (l->Lcn >= 0 && Lcn >= 0 && l->Lcn + (LONGLONG)l->Len == Lcn))) {
            l->Len += Len;
            return TRUE;
        }
    }
    if (r->Count == r->Max) {
        ULONG m = r->Max ? r->Max * 2 : 8;
        RUN *n = Alloc(m * sizeof(RUN));
        if (!n) return FALSE;
        if (r->R) { memcpy(n, r->R, r->Count * sizeof(RUN)); ExFreePool(r->R); }
        r->R = n;
        r->Max = m;
    }
    r->R[r->Count++] = (RUN){ Vcn, Lcn, Len };
    return TRUE;
}

/* the mapping pairs of a non-resident attribute, added to Runs */
static NTSTATUS RunsDecode(PUCHAR Attr, RUNS *Runs)
{
    ULONG alen = *(PULONG)(Attr + 4);
    PUCHAR p = Attr + *(PUSHORT)(Attr + 32), end = Attr + alen;
    LONGLONG vcn = *(PLONGLONG)(Attr + 16), lcn = 0;
    while (p < end && *p) {
        UCHAR lb = *p & 15, ob = *p >> 4;
        p++;
        if (!lb || lb > 8 || ob > 8 || p + lb + ob > end) return STATUS_FILE_CORRUPT_ERROR;
        ULONGLONG len = 0;
        for (UCHAR i = 0; i < lb; i++) len |= (ULONGLONG)p[i] << (i * 8);
        p += lb;
        LONGLONG run = -1;
        if (ob) {
            LONGLONG d = (CHAR)p[ob - 1];
            for (LONG i = ob - 2; i >= 0; i--) d = (d << 8) | p[i];
            lcn += d;
            run = lcn;
            p += ob;
        }
        if (!RunsAdd(Runs, vcn, run, len)) return STATUS_INSUFFICIENT_RESOURCES;
        vcn += (LONGLONG)len;
    }
    return STATUS_SUCCESS;
}

static ULONG SignedBytes(LONGLONG x)
{
    ULONG n = 1;
    while (n < 8 && !((x >= -(1LL << (n * 8 - 1))) && (x < (1LL << (n * 8 - 1))))) n++;
    return n;
}

/* mapping pairs for Runs into Out (Max bytes); 0: doesn't fit */
static ULONG RunsEncode(RUNS *r, PUCHAR Out, ULONG Max)
{
    ULONG o = 0;
    LONGLONG prev = 0;
    for (ULONG i = 0; i < r->Count; i++) {
        ULONG lb = SignedBytes((LONGLONG)r->R[i].Len), ob = 0;
        LONGLONG d = 0;
        if (r->R[i].Lcn >= 0) { d = r->R[i].Lcn - prev; ob = SignedBytes(d); prev = r->R[i].Lcn; }
        if (o + 1 + lb + ob + 1 > Max) return 0;
        Out[o++] = (UCHAR)(lb | (ob << 4));
        for (ULONG k = 0; k < lb; k++) Out[o++] = (UCHAR)(r->R[i].Len >> (k * 8));
        for (ULONG k = 0; k < ob; k++) Out[o++] = (UCHAR)((ULONGLONG)d >> (k * 8));
    }
    Out[o++] = 0;
    return o;
}

static BOOLEAN RunsLcn(RUNS *r, LONGLONG Vcn, PLONGLONG Lcn, PULONGLONG Avail)
{
    for (ULONG i = 0; i < r->Count; i++)
        if (Vcn >= r->R[i].Vcn && Vcn < r->R[i].Vcn + (LONGLONG)r->R[i].Len) {
            *Lcn = r->R[i].Lcn < 0 ? -1 : r->R[i].Lcn + (Vcn - r->R[i].Vcn);
            *Avail = r->R[i].Len - (ULONGLONG)(Vcn - r->R[i].Vcn);
            return TRUE;
        }
    return FALSE;
}

static ULONGLONG RunsLength(RUNS *r) { return r->Count ? (ULONGLONG)(r->R[r->Count - 1].Vcn + (LONGLONG)r->R[r->Count - 1].Len) : 0; }

/* keep the first Vcns clusters */
static VOID RunsCut(RUNS *r, ULONGLONG Vcns)
{
    while (r->Count) {
        RUN *l = &r->R[r->Count - 1];
        if ((ULONGLONG)l->Vcn >= Vcns) { r->Count--; continue; }
        if ((ULONGLONG)l->Vcn + l->Len > Vcns) l->Len = Vcns - (ULONGLONG)l->Vcn;
        break;
    }
}

/* bytes of a non-resident stream */
static NTSTATUS StreamIo(PNT_VCB v, RUNS *r, ULONGLONG Off, PUCHAR Buf, ULONG Len, BOOLEAN Write)
{
    while (Len) {
        LONGLONG lcn;
        ULONGLONG avail;
        LONGLONG vcn = (LONGLONG)(Off >> v->ClusterShift);
        ULONG in = (ULONG)(Off & (v->ClusterSize - 1));
        if (!RunsLcn(r, vcn, &lcn, &avail)) return STATUS_FILE_CORRUPT_ERROR;
        ULONGLONG bytes = (avail << v->ClusterShift) - in;
        ULONG n = (ULONG)MIN(bytes, (ULONGLONG)Len);
        NTSTATUS st;
        if (lcn < 0) {
            if (Write) return STATUS_NOT_SUPPORTED;
            memset(Buf, 0, n);
            st = STATUS_SUCCESS;
        } else st = FsRtlDeviceBytes(v->Real, Write, ((ULONGLONG)lcn << v->ClusterShift) + in, Buf, n);
        if (!NT_SUCCESS(st)) return st;
        Off += n; Buf += n; Len -= n;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS StreamRead(PNT_VCB v, RUNS *r, ULONGLONG Off, PVOID Buf, ULONG Len) { return StreamIo(v, r, Off, Buf, Len, FALSE); }
static NTSTATUS StreamWrite(PNT_VCB v, RUNS *r, ULONGLONG Off, PVOID Buf, ULONG Len) { return StreamIo(v, r, Off, Buf, Len, TRUE); }

/* ------------------------------------------------------------ records */
static BOOLEAN Unfixup(PUCHAR b, ULONG Size)
{
    USHORT off = *(PUSHORT)(b + 4), count = *(PUSHORT)(b + 6);
    if (off + count * 2u > Size || count != Size / 512 + 1) return FALSE;
    PUSHORT usa = (PUSHORT)(b + off);
    for (ULONG i = 1; i < count; i++) {
        PUSHORT end = (PUSHORT)(b + i * 512 - 2);
        if (*end != usa[0]) return FALSE;
        *end = usa[i];
    }
    return TRUE;
}

static VOID Fixup(PUCHAR b, ULONG Size)
{
    USHORT off = *(PUSHORT)(b + 4), count = *(PUSHORT)(b + 6);
    PUSHORT usa = (PUSHORT)(b + off);
    USHORT usn = (USHORT)(usa[0] + 1);
    if (!usn || usn == 0xFFFF) usn = 1;
    usa[0] = usn;
    for (ULONG i = 1; i < count && i * 512 <= Size; i++) {
        PUSHORT end = (PUSHORT)(b + i * 512 - 2);
        usa[i] = *end;
        *end = usn;
    }
}

static NTSTATUS ReadRecord(PNT_VCB v, ULONG N, PUCHAR Buf)
{
    ULONGLONG off = (ULONGLONG)N * v->RecordSize;
    if (off + v->RecordSize > v->MftSize) return STATUS_FILE_CORRUPT_ERROR;
    NTSTATUS st = StreamRead(v, &v->Mft, off, Buf, v->RecordSize);
    if (!NT_SUCCESS(st)) return st;
    if (memcmp(Buf, "FILE", 4) || !Unfixup(Buf, v->RecordSize)) return STATUS_FILE_CORRUPT_ERROR;
    if (*(PUSHORT)(Buf + 20) >= v->RecordSize || *(PULONG)(Buf + 24) > v->RecordSize) return STATUS_FILE_CORRUPT_ERROR;
    return STATUS_SUCCESS;
}

static NTSTATUS WriteRecord(PNT_VCB v, ULONG N, PUCHAR Buf)
{
    if (*(PUSHORT)(Buf + 4) >= 0x30) *(PULONG)(Buf + 44) = N;
    memcpy(v->Tmp, Buf, v->RecordSize);
    Fixup(v->Tmp, v->RecordSize);
    *(PUSHORT)(Buf + *(PUSHORT)(Buf + 4)) = *(PUSHORT)(v->Tmp + *(PUSHORT)(v->Tmp + 4));   /* the next fixup goes on from this one */
    NTSTATUS st = StreamWrite(v, &v->Mft, (ULONGLONG)N * v->RecordSize, v->Tmp, v->RecordSize);
    if (NT_SUCCESS(st) && N < v->MirrorRecords)
        FsRtlWriteBytes(v->Real, (v->MirrLcn << v->ClusterShift) + (ULONGLONG)N * v->RecordSize, v->Tmp, v->RecordSize);
    return st;
}

/* ------------------------------------------------------------ attributes in a record */
static PUCHAR FirstAttr(PUCHAR Rec) { return Rec + *(PUSHORT)(Rec + 20); }
static PUCHAR NextAttr(PNT_VCB v, PUCHAR Rec, PUCHAR A)
{
    ULONG len = *(PULONG)(A + 4);
    if (*(PULONG)A == AT_END || len < 16 || (ULONG)(A - Rec) + len > v->RecordSize) return NULL;
    A += len;
    if ((ULONG)(A - Rec) + 8 > v->RecordSize || *(PULONG)A == AT_END) return NULL;
    return A;
}
static PCWSTR AttrName(PUCHAR A) { return (PCWSTR)(A + *(PUSHORT)(A + 10)); }
static BOOLEAN AttrIs(PUCHAR A, ULONG Type, PCWSTR Name, ULONG NameLen)
{
    return *(PULONG)A == Type && A[9] == NameLen && (!NameLen || !memcmp(AttrName(A), Name, NameLen * 2));
}
static PUCHAR ResidentValue(PUCHAR A) { return A + *(PUSHORT)(A + 20); }

/* an attribute in this record (not through the attribute list) */
static PUCHAR FindIn(PNT_VCB v, PUCHAR Rec, ULONG Type, PCWSTR Name, ULONG NameLen)
{
    for (PUCHAR a = FirstAttr(Rec); a; a = NextAttr(v, Rec, a))
        if (AttrIs(a, Type, Name, NameLen)) return a;
    return NULL;
}

/* the attribute list of a base record, or NULL (*Length bytes, pool) */
static PUCHAR LoadList(PNT_VCB v, PUCHAR Rec, PULONG Length)
{
    PUCHAR a = FindIn(v, Rec, AT_LIST, NULL, 0);
    if (!a) return NULL;
    if (!a[8]) {
        ULONG n = *(PULONG)(a + 16);
        PUCHAR l = Alloc(n);
        if (l) { memcpy(l, ResidentValue(a), n); *Length = n; }
        return l;
    }
    RUNS r = { 0 };
    ULONGLONG size = *(PULONGLONG)(a + 48);
    PUCHAR l = NULL;
    if (size <= 0x100000 && NT_SUCCESS(RunsDecode(a, &r)) && (l = Alloc((ULONG)size)) != NULL) {
        if (!NT_SUCCESS(StreamRead(v, &r, 0, l, (ULONG)size))) { ExFreePool(l); l = NULL; }
        else *Length = (ULONG)size;
    }
    RunsFree(&r);
    return l;
}

/* each instance (extent) of an attribute, wherever it is: Visit gets it in a record buffer */
typedef BOOLEAN (*ATTR_VISIT)(PNT_VCB v, PUCHAR Attr, PVOID Context);
static NTSTATUS ListVisit(PNT_VCB v, ULONG Base, PUCHAR Rec, ULONG Type, PCWSTR Name, ULONG NameLen, ATTR_VISIT Visit, PVOID Ctx, PBOOLEAN InBase)
{
    ULONG len = 0;
    PUCHAR list = LoadList(v, Rec, &len);
    if (InBase) *InBase = list == NULL;
    if (!list) {
        for (PUCHAR a = FirstAttr(Rec); a; a = NextAttr(v, Rec, a))
            if (AttrIs(a, Type, Name, NameLen) && !Visit(v, a, Ctx)) break;
        return STATUS_SUCCESS;
    }
    PUCHAR ext = Alloc(v->RecordSize);
    NTSTATUS st = ext ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
    for (ULONG o = 0; NT_SUCCESS(st) && o + 26 <= len;) {
        PUCHAR e = list + o;
        USHORT elen = *(PUSHORT)(e + 4);
        if (elen < 26) break;
        if (*(PULONG)e == Type && e[6] == NameLen && (!NameLen || !memcmp(e + e[7], Name, NameLen * 2))) {
            ULONG rec = REF_RECORD(*(PULONGLONG)(e + 16));
            PUCHAR in = Rec;
            if (rec != Base) { st = ReadRecord(v, rec, ext); in = ext; }
            if (NT_SUCCESS(st)) {
                USHORT id = *(PUSHORT)(e + 24);
                PUCHAR a;
                for (a = FirstAttr(in); a; a = NextAttr(v, in, a))
                    if (AttrIs(a, Type, Name, NameLen) && *(PUSHORT)(a + 14) == id) break;
                if (a && !Visit(v, a, Ctx)) break;
            }
        }
        o += elen;
    }
    if (ext) ExFreePool(ext);
    ExFreePool(list);
    return st;
}

static BOOLEAN LoadDataVisit(PNT_VCB v, PUCHAR a, PVOID Ctx)
{
    UNREFERENCED_PARAMETER(v);
    NT_DATA *d = Ctx;
    if (!a[8]) {
        d->Resident = TRUE;
        d->ValueLength = *(PULONG)(a + 16);
        d->Value = Alloc(d->ValueLength);
        if (d->Value) memcpy(d->Value, ResidentValue(a), d->ValueLength);
        d->Size = d->Init = d->Alloc = d->ValueLength;
        return FALSE;
    }
    if (*(PLONGLONG)(a + 16) == 0) {
        d->Alloc = *(PULONGLONG)(a + 40);
        d->Size = *(PULONGLONG)(a + 48);
        d->Init = *(PULONGLONG)(a + 56);
        d->Flags = *(PUSHORT)(a + 12);
    }
    RunsDecode(a, &d->Runs);
    return TRUE;
}

static NTSTATUS LoadData(PNT_VCB v, ULONG Base, PUCHAR Rec, ULONG Type, PCWSTR Name, ULONG NameLen, NT_DATA *d)
{
    memset(d, 0, sizeof(*d));
    d->Size = ~0ull;
    NTSTATUS st = ListVisit(v, Base, Rec, Type, Name, NameLen, LoadDataVisit, d, &d->InBase);
    if (!NT_SUCCESS(st)) return st;
    if (d->Size == ~0ull) { RunsFree(&d->Runs); return STATUS_OBJECT_NAME_NOT_FOUND; }
    if (d->Resident && !d->Value) return STATUS_INSUFFICIENT_RESOURCES;
    return STATUS_SUCCESS;
}

static VOID FreeData(NT_DATA *d) { if (d->Value) ExFreePool(d->Value); RunsFree(&d->Runs); d->Value = NULL; }

static NTSTATUS DataRead(PNT_VCB v, NT_DATA *d, ULONGLONG Off, PUCHAR Out, ULONG Len)
{
    if (d->Resident) {
        memset(Out, 0, Len);
        if (Off < d->ValueLength) memcpy(Out, d->Value + Off, (ULONG)MIN((ULONGLONG)Len, d->ValueLength - Off));
        return STATUS_SUCCESS;
    }
    if (Off >= d->Init) { memset(Out, 0, Len); return STATUS_SUCCESS; }
    ULONG valid = (ULONG)MIN((ULONGLONG)Len, d->Init - Off);
    if (valid < Len) memset(Out + valid, 0, Len - valid);
    return StreamRead(v, &d->Runs, Off, Out, valid);
}

/* make room in a record: attribute A becomes NewLength bytes (the rest of the record moves) */
static BOOLEAN Resize(PNT_VCB v, PUCHAR Rec, PUCHAR A, ULONG NewLength)
{
    ULONG used = *(PULONG)(Rec + 24), old = *(PULONG)(A + 4);
    NewLength = ALIGN_UP(NewLength, 8);
    if (used - old + NewLength > v->RecordSize) return FALSE;
    ULONG at = (ULONG)(A - Rec);
    memmove(A + NewLength, A + old, used - at - old);
    if (NewLength > old) memset(A + old, 0, NewLength - old);
    *(PULONG)(A + 4) = NewLength;
    *(PULONG)(Rec + 24) = used - old + NewLength;
    return TRUE;
}

static VOID RemoveAttr(PUCHAR Rec, PUCHAR A)
{
    ULONG used = *(PULONG)(Rec + 24), len = *(PULONG)(A + 4), at = (ULONG)(A - Rec);
    memmove(A, A + len, used - at - len);
    *(PULONG)(Rec + 24) = used - len;
}

/* where an attribute of this type and name goes (sorted by type, then name) */
static PUCHAR InsertPoint(PNT_VCB v, PUCHAR Rec, ULONG Type, PCWSTR Name, ULONG NameLen)
{
    PUCHAR a = FirstAttr(Rec);
    for (; *(PULONG)a != AT_END; ) {
        ULONG t = *(PULONG)a;
        if (t > Type) break;
        if (t == Type) {
            ULONG n = a[9];
            int c = 0;
            for (ULONG i = 0; i < MIN(n, NameLen) && !c; i++) c = (int)AttrName(a)[i] - (int)Name[i];
            if (c > 0 || (!c && n > NameLen)) break;
        }
        PUCHAR next = a + *(PULONG)(a + 4);
        if ((ULONG)(next - Rec) + 8 > v->RecordSize) break;
        a = next;
    }
    return a;
}

/* a new attribute of Length bytes (header filled in by the caller), or NULL when the record is full */
static PUCHAR InsertAttr(PNT_VCB v, PUCHAR Rec, ULONG Type, PCWSTR Name, ULONG NameLen, ULONG Length)
{
    Length = ALIGN_UP(Length, 8);
    ULONG used = *(PULONG)(Rec + 24);
    if (used + Length > v->RecordSize) return NULL;
    PUCHAR a = InsertPoint(v, Rec, Type, Name, NameLen);
    ULONG at = (ULONG)(a - Rec);
    memmove(a + Length, a, used - at);
    memset(a, 0, Length);
    *(PULONG)a = Type;
    *(PULONG)(a + 4) = Length;
    a[9] = (UCHAR)NameLen;
    USHORT id = *(PUSHORT)(Rec + 40);
    *(PUSHORT)(a + 14) = id;
    *(PUSHORT)(Rec + 40) = (USHORT)(id + 1);
    *(PULONG)(Rec + 24) = used + Length;
    return a;
}

static PUCHAR AddResident(PNT_VCB v, PUCHAR Rec, ULONG Type, PCWSTR Name, ULONG NameLen, const VOID *Value, ULONG ValueLength)
{
    ULONG valueOff = ALIGN_UP(24 + NameLen * 2, 8);
    PUCHAR a = InsertAttr(v, Rec, Type, Name, NameLen, valueOff + ValueLength);
    if (!a) return NULL;
    *(PUSHORT)(a + 10) = 24;
    if (NameLen) memcpy(a + 24, Name, NameLen * 2);
    *(PULONG)(a + 16) = ValueLength;
    *(PUSHORT)(a + 20) = (USHORT)valueOff;
    if (Type == AT_FILE_NAME) a[22] = 1;                      /* indexed */
    if (Value) memcpy(a + valueOff, Value, ValueLength);
    return a;
}

/* a non-resident attribute with these runs and sizes, replacing Old (if any) */
static NTSTATUS PutNonResident(PNT_VCB v, PUCHAR Rec, PUCHAR Old, ULONG Type, PCWSTR Name, ULONG NameLen, RUNS *Runs,
                               ULONGLONG Size, ULONGLONG Init, USHORT Flags)
{
    UCHAR pairs[512];
    ULONG plen = RunsEncode(Runs, pairs, sizeof(pairs));
    if (!plen) return STATUS_DISK_FULL;
    ULONG runsOff = ALIGN_UP(64 + NameLen * 2, 8), len = ALIGN_UP(runsOff + plen, 8);
    USHORT id = 0;
    BOOLEAN keepId = FALSE;
    if (Old) {
        id = *(PUSHORT)(Old + 14);
        keepId = TRUE;
        if (!Resize(v, Rec, Old, len)) return STATUS_DISK_FULL;
    } else {
        Old = InsertAttr(v, Rec, Type, Name, NameLen, len);
        if (!Old) return STATUS_DISK_FULL;
    }
    PUCHAR a = Old;
    if (keepId) { memset(a + 8, 0, len - 8); *(PUSHORT)(a + 14) = id; }
    a[8] = 1;
    a[9] = (UCHAR)NameLen;
    *(PUSHORT)(a + 10) = 64;
    *(PUSHORT)(a + 12) = Flags & AF_SPARSE;
    if (NameLen) memcpy(a + 64, Name, NameLen * 2);
    ULONGLONG clusters = RunsLength(Runs);
    *(PLONGLONG)(a + 16) = 0;
    *(PLONGLONG)(a + 24) = (LONGLONG)clusters - 1;
    *(PUSHORT)(a + 32) = (USHORT)runsOff;
    *(PULONGLONG)(a + 40) = clusters << v->ClusterShift;
    *(PULONGLONG)(a + 48) = Size;
    *(PULONGLONG)(a + 56) = Init;
    memcpy(a + runsOff, pairs, plen);
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------ clusters ($Bitmap) */
static NTSTATUS BitmapPage(PNT_VCB v, ULONGLONG Page)
{
    if (v->PageValid && v->PageNo == Page) return STATUS_SUCCESS;
    ULONGLONG bytes = (v->TotalClusters + 7) / 8, off = Page * 4096;
    if (off >= bytes) return STATUS_DISK_FULL;
    memset(v->Page, 0xFF, 4096);
    NTSTATUS st = StreamRead(v, &v->Bitmap, off, v->Page, (ULONG)MIN(bytes - off, 4096ull));
    v->PageValid = NT_SUCCESS(st);
    v->PageNo = Page;
    return st;
}

static BOOLEAN ClusterUsed(PNT_VCB v, ULONGLONG Lcn)
{
    if (Lcn >= v->TotalClusters || !NT_SUCCESS(BitmapPage(v, Lcn >> 15))) return TRUE;
    ULONG i = (ULONG)(Lcn & 0x7FFF);
    return (v->Page[i >> 3] >> (i & 7)) & 1;
}

static NTSTATUS SetBits(PNT_VCB v, ULONGLONG Lcn, ULONGLONG Count, BOOLEAN Used)
{
    while (Count) {
        NTSTATUS st = BitmapPage(v, Lcn >> 15);
        if (!NT_SUCCESS(st)) return st;
        ULONG first = (ULONG)(Lcn & 0x7FFF), lo = first >> 3, hi = lo;
        while (Count && (Lcn >> 15) == v->PageNo) {
            ULONG i = (ULONG)(Lcn & 0x7FFF);
            UCHAR m = (UCHAR)(1u << (i & 7));
            BOOLEAN was = (v->Page[i >> 3] & m) != 0;
            if (was != Used) {
                if (Used) v->Page[i >> 3] |= m; else v->Page[i >> 3] &= ~m;
                if (v->FreeClusters != ~0ull) v->FreeClusters += Used ? -1 : 1;
            }
            hi = i >> 3;
            Lcn++;
            Count--;
        }
        st = StreamWrite(v, &v->Bitmap, v->PageNo * 4096 + lo, v->Page + lo, hi - lo + 1);
        if (!NT_SUCCESS(st)) return st;
    }
    return STATUS_SUCCESS;
}

/* free clusters: a run from Hint on (up to Want) */
static NTSTATUS AllocClusters(PNT_VCB v, ULONGLONG Hint, ULONGLONG Want, PLONGLONG Lcn, PULONGLONG Got)
{
    if (Hint >= v->TotalClusters) Hint = v->NextFree;
    for (ULONG pass = 0; pass < 2; pass++) {
        ULONGLONG from = pass ? 0 : Hint, to = pass ? Hint : v->TotalClusters;
        for (ULONGLONG c = from; c < to; c++) {
            if (!(c & 7) && c + 8 <= to && NT_SUCCESS(BitmapPage(v, c >> 15)) && v->Page[(c & 0x7FFF) >> 3] == 0xFF) { c += 7; continue; }
            if (ClusterUsed(v, c)) continue;
            ULONGLONG r = 1;
            while (r < Want && c + r < v->TotalClusters && !ClusterUsed(v, c + r)) r++;
            NTSTATUS st = SetBits(v, c, r, TRUE);
            if (!NT_SUCCESS(st)) return st;
            *Lcn = (LONGLONG)c;
            *Got = r;
            v->NextFree = c + r;
            return STATUS_SUCCESS;
        }
    }
    return STATUS_DISK_FULL;
}

static VOID FreeClusters(PNT_VCB v, RUNS *r, ULONGLONG FromVcn)
{
    for (ULONG i = 0; i < r->Count; i++) {
        RUN *x = &r->R[i];
        if (x->Lcn < 0) continue;
        ULONGLONG end = (ULONGLONG)x->Vcn + x->Len;
        if (end <= FromVcn) continue;
        ULONGLONG skip = FromVcn > (ULONGLONG)x->Vcn ? FromVcn - (ULONGLONG)x->Vcn : 0;
        SetBits(v, (ULONGLONG)x->Lcn + skip, x->Len - skip, FALSE);
    }
}

/* Runs gets Count more clusters, as few pieces as can be */
static NTSTATUS Grow(PNT_VCB v, RUNS *Runs, ULONGLONG Count)
{
    ULONGLONG have = RunsLength(Runs), hint = v->NextFree;
    if (Runs->Count && Runs->R[Runs->Count - 1].Lcn >= 0) hint = (ULONGLONG)Runs->R[Runs->Count - 1].Lcn + Runs->R[Runs->Count - 1].Len;
    ULONGLONG added = 0;
    while (added < Count) {
        LONGLONG lcn;
        ULONGLONG got;
        NTSTATUS st = AllocClusters(v, hint, Count - added, &lcn, &got);
        if (!NT_SUCCESS(st) || !RunsAdd(Runs, (LONGLONG)(have + added), lcn, got)) {
            FreeClusters(v, Runs, have);
            RunsCut(Runs, have);
            return NT_SUCCESS(st) ? STATUS_INSUFFICIENT_RESOURCES : st;
        }
        added += got;
        hint = (ULONGLONG)lcn + got;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS ZeroClusters(PNT_VCB v, RUNS *r, ULONGLONG FromVcn, ULONGLONG Count)
{
    PUCHAR z = Alloc(v->ClusterSize);
    if (!z) return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS st = STATUS_SUCCESS;
    for (ULONGLONG k = 0; k < Count && NT_SUCCESS(st); k++) st = StreamWrite(v, r, (FromVcn + k) << v->ClusterShift, z, v->ClusterSize);
    ExFreePool(z);
    return st;
}

/* ------------------------------------------------------------ the journal, the dirty flag */
static NTSTATUS SetVolumeDirty(PNT_VCB v, BOOLEAN Dirty)
{
    PUCHAR rec = Alloc(v->RecordSize);
    if (!rec) return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS st = ReadRecord(v, 3, rec);
    PUCHAR a = NT_SUCCESS(st) ? FindIn(v, rec, AT_VOLUME_INFO, NULL, 0) : NULL;
    if (a && !a[8] && *(PULONG)(a + 16) >= 12) {
        PUSHORT flags = (PUSHORT)(ResidentValue(a) + 10);
        *flags = Dirty ? (*flags | 1) : (*flags & ~1);
        st = WriteRecord(v, 3, rec);
        if (NT_SUCCESS(st)) v->Marked = Dirty;
    } else if (NT_SUCCESS(st)) st = STATUS_FILE_CORRUPT_ERROR;
    ExFreePool(rec);
    return st;
}

/* before the first change: the journal emptied (all FF, which Windows takes as a fresh, empty
   journal and sets up again), the volume marked dirty until shutdown */
static NTSTATUS Begin(PNT_VCB v)
{
    if (!v->Writable) return STATUS_MEDIA_WRITE_PROTECTED;
    if (v->Begun) return STATUS_SUCCESS;
    PUCHAR rec = Alloc(v->RecordSize);
    PUCHAR ff = Alloc(0x10000);
    NTSTATUS st = rec && ff ? ReadRecord(v, 2, rec) : STATUS_INSUFFICIENT_RESOURCES;
    NT_DATA d;
    if (NT_SUCCESS(st)) st = LoadData(v, 2, rec, AT_DATA, NULL, 0, &d);
    if (NT_SUCCESS(st)) {
        memset(ff, 0xFF, 0x10000);
        for (ULONGLONG o = 0; o < d.Size && NT_SUCCESS(st); o += 0x10000)
            st = d.Resident ? STATUS_FILE_CORRUPT_ERROR : StreamWrite(v, &d.Runs, o, ff, (ULONG)MIN(d.Size - o, 0x10000ull));
        FreeData(&d);
    }
    if (rec) ExFreePool(rec);
    if (ff) ExFreePool(ff);
    if (!NT_SUCCESS(st)) {
        DbgPrint("ntfs: %s stays read-only: %s\n", v->Real->Description, "its journal couldn't be written");
        v->Writable = FALSE;
        strcpy(v->WhyNot, "its journal couldn't be written");
        return STATUS_MEDIA_WRITE_PROTECTED;
    }
    v->Begun = TRUE;
    SetVolumeDirty(v, TRUE);
    return STATUS_SUCCESS;
}

static VOID End(PNT_VCB v) { UNREFERENCED_PARAMETER(v); }      /* every change is written through */

/* ------------------------------------------------------------ names */
static WCHAR Up(PNT_VCB v, WCHAR c) { return v->Up ? v->Up[c] : RtlUpcaseUnicodeChar(c); }

/* NTFS's file name order: upper-cased, then shorter first */
static int NameCompare(PNT_VCB v, PCWSTR A, ULONG La, PCWSTR B, ULONG Lb)
{
    ULONG n = MIN(La, Lb);
    for (ULONG i = 0; i < n; i++) {
        WCHAR a = Up(v, A[i]), b = Up(v, B[i]);
        if (a != b) return a < b ? -1 : 1;
    }
    return La == Lb ? 0 : La < Lb ? -1 : 1;
}

static BOOLEAN ValidName(PCWSTR Name, ULONG Len)
{
    if (!Len || Len > 255) return FALSE;
    for (ULONG i = 0; i < Len; i++) if (Name[i] < 0x20 || wcschr(L"\\/:*?\"<>|", Name[i])) return FALSE;
    return !(Len == 1 && Name[0] == '.') && !(Len == 2 && Name[0] == '.' && Name[1] == '.');
}

/* a name that is its own DOS name (upper case 8.3): stored once, as "Win32 and DOS" */
static BOOLEAN Is83(PCWSTR Name, ULONG Len)
{
    ULONG base = 0, ext = 0;
    BOOLEAN dot = FALSE;
    for (ULONG i = 0; i < Len; i++) {
        WCHAR c = Name[i];
        if (c == '.') { if (dot || !base) return FALSE; dot = TRUE; continue; }
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || (c < 128 && strchr("!#$%&'()-@^_`{}~", (char)c)))) return FALSE;
        if (dot) { if (++ext > 3) return FALSE; } else if (++base > 8) return FALSE;
    }
    return base && (!dot || ext);
}

/* a FILE_NAME value; returns its length */
static ULONG BuildFileName(PUCHAR Out, ULONGLONG Parent, PNT_FCB f, PCWSTR Name, ULONG Len, UCHAR Ns)
{
    memset(Out, 0, 66);
    *(PULONGLONG)Out = Parent;
    memcpy(Out + 8, f->Times, 32);
    *(PULONGLONG)(Out + 40) = f->Alloc;
    *(PULONGLONG)(Out + 48) = f->Size;
    *(PULONG)(Out + 56) = (f->Attr & ~FILE_ATTRIBUTE_DIRECTORY) | (f->Directory ? DUP_DIRECTORY : 0);
    Out[64] = (UCHAR)Len;
    Out[65] = Ns;
    memcpy(Out + 66, Name, Len * 2);
    return 66 + Len * 2;
}

/* ------------------------------------------------------------ indexes */
static VOID IdxClose(NT_IDX *x)
{
    if (x->Rec) ExFreePool(x->Rec);
    if (x->Bits) ExFreePool(x->Bits);
    RunsFree(&x->Alloc);
    for (int i = 0; i < MAX_DEPTH; i++) if (x->Level[i]) ExFreePool(x->Level[i]);
    memset(x, 0, sizeof(*x));
}

static PUCHAR RootAttr(PNT_VCB v, NT_IDX *x) { return FindIn(v, x->Rec, AT_INDEX_ROOT, I30, 4); }
static PUCHAR RootHeader(PNT_VCB v, NT_IDX *x) { PUCHAR a = RootAttr(v, x); return a ? ResidentValue(a) + 16 : NULL; }

static NTSTATUS IdxOpen(PNT_VCB v, ULONG Record, NT_IDX *x)
{
    memset(x, 0, sizeof(*x));
    x->Record = Record;
    x->Rec = Alloc(v->RecordSize);
    if (!x->Rec) return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS st = ReadRecord(v, Record, x->Rec);
    if (!NT_SUCCESS(st)) { IdxClose(x); return st; }
    PUCHAR root = RootAttr(v, x);
    if (!root || root[8]) { IdxClose(x); return STATUS_NOT_A_DIRECTORY; }
    PUCHAR val = ResidentValue(root);
    x->BlockSize = *(PULONG)(val + 8);
    if (x->BlockSize < 512 || x->BlockSize > 65536) x->BlockSize = v->IndexBlockSize;
    x->VcnUnit = x->BlockSize >= v->ClusterSize ? v->ClusterSize : 512;
    NT_DATA d;
    if (NT_SUCCESS(LoadData(v, Record, x->Rec, AT_INDEX_ALLOC, I30, 4, &d))) {
        x->HasAlloc = !d.Resident;
        x->Alloc = d.Runs;
        x->AllocSize = d.Size;
        d.Runs.R = NULL;
        FreeData(&d);
        NT_DATA b;
        if (NT_SUCCESS(LoadData(v, Record, x->Rec, AT_BITMAP, I30, 4, &b))) {
            x->BitsLength = (ULONG)MIN(b.Size, 0x10000ull);
            x->Bits = Alloc(x->BitsLength + 8);
            if (x->Bits) DataRead(v, &b, 0, x->Bits, x->BitsLength);
            FreeData(&b);
        }
    }
    for (int i = 0; i < MAX_DEPTH; i++) {
        x->Level[i] = Alloc(x->BlockSize);
        if (!x->Level[i]) { IdxClose(x); return STATUS_INSUFFICIENT_RESOURCES; }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS LoadBlock(PNT_VCB v, NT_IDX *x, LONGLONG Vcn, PUCHAR Buf)
{
    if (!x->HasAlloc) return STATUS_FILE_CORRUPT_ERROR;
    ULONGLONG off = (ULONGLONG)Vcn * x->VcnUnit;
    if (off + x->BlockSize > x->AllocSize) return STATUS_FILE_CORRUPT_ERROR;
    NTSTATUS st = StreamRead(v, &x->Alloc, off, Buf, x->BlockSize);
    if (!NT_SUCCESS(st)) return st;
    if (memcmp(Buf, "INDX", 4) || !Unfixup(Buf, x->BlockSize)) return STATUS_FILE_CORRUPT_ERROR;
    return STATUS_SUCCESS;
}

static NTSTATUS IdxWrite(PNT_VCB v, NT_IDX *x, LONGLONG Vcn, PUCHAR Buf)
{
    PUCHAR t = Alloc(x->BlockSize);
    if (!t) return STATUS_INSUFFICIENT_RESOURCES;
    memcpy(t, Buf, x->BlockSize);
    Fixup(t, x->BlockSize);
    *(PUSHORT)(Buf + *(PUSHORT)(Buf + 4)) = *(PUSHORT)(t + *(PUSHORT)(t + 4));
    NTSTATUS st = StreamWrite(v, &x->Alloc, (ULONGLONG)Vcn * x->VcnUnit, t, x->BlockSize);
    ExFreePool(t);
    return st;
}

static PUCHAR BlockHeader(PUCHAR Block) { return Block + 24; }
static PUCHAR Entries(PUCHAR Hdr) { return Hdr + *(PULONG)Hdr; }
static ULONG EntryLength(PUCHAR e) { return *(PUSHORT)(e + 8); }
static LONGLONG SubVcn(PUCHAR e) { return *(PLONGLONG)(e + EntryLength(e) - 8); }
static PCWSTR KeyName(PUCHAR e) { return (PCWSTR)(e + 16 + 66); }
static ULONG KeyLen(PUCHAR e) { return e[16 + 64]; }

/* the node at path level L: its header */
static PUCHAR NodeHeader(PNT_VCB v, NT_IDX *x, NT_PATH *p, ULONG L)
{
    return p->At[L].Root ? RootHeader(v, x) : BlockHeader(x->Level[L]);
}

/* find Name: the path down to it (Found) or to where it would go (a leaf position) */
static NTSTATUS IdxSearchNs(PNT_VCB v, NT_IDX *x, PCWSTR Name, ULONG Len, NT_PATH *p, BOOLEAN Dos)
{
    memset(p, 0, sizeof(*p));
    p->At[0].Root = TRUE;
    for (ULONG L = 0; L < MAX_DEPTH; L++) {
        p->Depth = L + 1;
        PUCHAR hdr = NodeHeader(v, x, p, L);
        if (!hdr) return STATUS_FILE_CORRUPT_ERROR;
        PUCHAR e = Entries(hdr), end = hdr + *(PULONG)(hdr + 4);
        for (ULONG guard = 0; ; guard++) {
            if (e + 16 > end || EntryLength(e) < 16 || guard > 4096) return STATUS_FILE_CORRUPT_ERROR;
            p->At[L].Entry = (ULONG)(e - hdr);
            USHORT flags = *(PUSHORT)(e + 12);
            if (!(flags & IE_LAST)) {
                int c = NameCompare(v, Name, Len, KeyName(e), KeyLen(e));
                BOOLEAN dosKey = e[16 + 65] == NS_DOS;
                if (!c && dosKey == Dos) { p->Found = TRUE; return STATUS_SUCCESS; }
                if (c >= 0) { e += EntryLength(e); continue; }
            }
            if (!(flags & IE_SUBNODE)) return STATUS_SUCCESS;      /* not here: it would go before e */
            if (L + 1 >= MAX_DEPTH) return STATUS_FILE_CORRUPT_ERROR;
            NTSTATUS st = LoadBlock(v, x, SubVcn(e), x->Level[L + 1]);
            if (!NT_SUCCESS(st)) return st;
            p->At[L + 1].Root = FALSE;
            p->At[L + 1].Vcn = SubVcn(e);
            break;
        }
    }
    return STATUS_FILE_CORRUPT_ERROR;
}

static NTSTATUS IdxSearch(PNT_VCB v, NT_IDX *x, PCWSTR Name, ULONG Len, NT_PATH *p) { return IdxSearchNs(v, x, Name, Len, p, FALSE); }

/* every entry in order: Visit(entry); stops when it returns FALSE */
typedef BOOLEAN (*IDX_VISIT)(PUCHAR Entry, PVOID Ctx);
static NTSTATUS WalkNode(PNT_VCB v, NT_IDX *x, PUCHAR Hdr, ULONG Level, IDX_VISIT Visit, PVOID Ctx, PBOOLEAN Stop)
{
    PUCHAR e = Entries(Hdr), end = Hdr + *(PULONG)(Hdr + 4);
    for (ULONG guard = 0; !*Stop; guard++) {
        if (e + 16 > end || EntryLength(e) < 16 || guard > 4096) return STATUS_FILE_CORRUPT_ERROR;
        USHORT flags = *(PUSHORT)(e + 12);
        if (flags & IE_SUBNODE) {
            if (Level + 1 >= MAX_DEPTH) return STATUS_FILE_CORRUPT_ERROR;
            NTSTATUS st = LoadBlock(v, x, SubVcn(e), x->Level[Level + 1]);
            if (!NT_SUCCESS(st)) return st;
            st = WalkNode(v, x, BlockHeader(x->Level[Level + 1]), Level + 1, Visit, Ctx, Stop);
            if (!NT_SUCCESS(st)) return st;
            if (*Stop) break;
        }
        if (flags & IE_LAST) break;
        if (!Visit(e, Ctx)) { *Stop = TRUE; break; }
        e += EntryLength(e);
    }
    return STATUS_SUCCESS;
}

/* write the node at path level L back (the root: its record) */
static NTSTATUS PutNode(PNT_VCB v, NT_IDX *x, NT_PATH *p, ULONG L)
{
    return p->At[L].Root ? WriteRecord(v, x->Record, x->Rec) : IdxWrite(v, x, p->At[L].Vcn, x->Level[L]);
}

/* the root's value grows or shrinks by Delta bytes; FALSE: the record is full */
static BOOLEAN RootResize(PNT_VCB v, NT_IDX *x, LONG Delta)
{
    PUCHAR a = RootAttr(v, x);
    ULONG vlen = *(PULONG)(a + 16), voff = *(PUSHORT)(a + 20);
    if (!Resize(v, x->Rec, a, voff + vlen + Delta)) return FALSE;
    a = RootAttr(v, x);
    *(PULONG)(a + 16) = vlen + Delta;
    PUCHAR hdr = ResidentValue(a) + 16;
    *(PULONG)(hdr + 4) += Delta;
    *(PULONG)(hdr + 8) = *(PULONG)(hdr + 4);
    return TRUE;
}

/* insert entry E before the entry at path level L (the caller says the node has room) */
static VOID NodeInsert(PUCHAR Hdr, ULONG At, PUCHAR E)
{
    ULONG len = EntryLength(E), total = *(PULONG)(Hdr + 4);
    memmove(Hdr + At + len, Hdr + At, total - At);
    memcpy(Hdr + At, E, len);
    *(PULONG)(Hdr + 4) = total + len;
}

static VOID NodeRemove(PUCHAR Hdr, ULONG At)
{
    ULONG len = EntryLength(Hdr + At), total = *(PULONG)(Hdr + 4);
    memmove(Hdr + At, Hdr + At + len, total - At - len);
    *(PULONG)(Hdr + 4) = total - len;
}

/* replace (or just remove, or just insert) the root entry at At: the record space follows */
static BOOLEAN RootEdit(PNT_VCB v, NT_IDX *x, ULONG At, BOOLEAN Remove, PUCHAR Insert)
{
    PUCHAR hdr = RootHeader(v, x);
    LONG d = (Insert ? (LONG)EntryLength(Insert) : 0) - (Remove ? (LONG)EntryLength(hdr + At) : 0);
    if (d > 0) {
        if (!RootResize(v, x, d)) return FALSE;
        hdr = RootHeader(v, x);
        *(PULONG)(hdr + 4) -= d;
    }
    if (Remove) NodeRemove(hdr, At);
    if (Insert) NodeInsert(hdr, At, Insert);
    if (d < 0) {
        *(PULONG)(hdr + 4) -= d;
        RootResize(v, x, d);
    }
    return TRUE;
}

/* ---- index blocks */
static VOID BuildBlock(NT_IDX *x, PUCHAR Buf, LONGLONG Vcn, BOOLEAN Inner)
{
    memset(Buf, 0, x->BlockSize);
    memcpy(Buf, "INDX", 4);
    USHORT count = (USHORT)(x->BlockSize / 512 + 1);
    *(PUSHORT)(Buf + 4) = 0x28;
    *(PUSHORT)(Buf + 6) = count;
    *(PUSHORT)(Buf + 0x28) = 1;
    *(PLONGLONG)(Buf + 16) = Vcn;
    PUCHAR hdr = BlockHeader(Buf);
    ULONG first = ALIGN_UP(0x28 + count * 2u, 8) - 24;
    *(PULONG)hdr = first;
    *(PULONG)(hdr + 4) = first;
    *(PULONG)(hdr + 8) = x->BlockSize - 24;
    *(PULONG)(hdr + 12) = Inner ? 1 : 0;
}

/* append an entry at the end of a node being built (before its end entry is added) */
static VOID AppendEntry(PUCHAR Hdr, PUCHAR e)
{
    memcpy(Hdr + *(PULONG)(Hdr + 4), e, EntryLength(e));
    *(PULONG)(Hdr + 4) += EntryLength(e);
}

static VOID AppendEnd(PUCHAR Hdr, BOOLEAN Sub, LONGLONG Vcn)
{
    UCHAR e[24];
    memset(e, 0, 24);
    *(PUSHORT)(e + 8) = Sub ? 24 : 16;
    *(PUSHORT)(e + 12) = IE_LAST | (Sub ? IE_SUBNODE : 0);
    if (Sub) *(PLONGLONG)(e + 16) = Vcn;
    AppendEntry(Hdr, e);
}

static NTSTATUS WriteBits(PNT_VCB v, NT_IDX *x);

/* the block bitmap and INDEX_ALLOCATION get a new block: its VCN */
static NTSTATUS NewBlock(PNT_VCB v, NT_IDX *x, PLONGLONG Vcn)
{
    ULONG blocks = (ULONG)(x->AllocSize / x->BlockSize);
    for (ULONG b = 0; x->Bits && b < blocks && b < x->BitsLength * 8; b++)
        if (!((x->Bits[b >> 3] >> (b & 7)) & 1)) { x->Bits[b >> 3] |= (UCHAR)(1u << (b & 7)); *Vcn = (LONGLONG)b * x->BlockSize / x->VcnUnit; goto bits; }
    {
        /* one more block's clusters at the end of the allocation */
        ULONG clusters = MAX(1u, x->BlockSize / v->ClusterSize);
        if (x->AllocSize % x->BlockSize) return STATUS_FILE_CORRUPT_ERROR;
        ULONGLONG have = RunsLength(&x->Alloc);
        if ((have << v->ClusterShift) < x->AllocSize + x->BlockSize) {
            NTSTATUS st = Grow(v, &x->Alloc, clusters);
            if (!NT_SUCCESS(st)) return st;
        }
        ULONG b = blocks;
        x->AllocSize += x->BlockSize;
        PUCHAR old = FindIn(v, x->Rec, AT_INDEX_ALLOC, I30, 4);
        NTSTATUS st = PutNonResident(v, x->Rec, old, AT_INDEX_ALLOC, I30, 4, &x->Alloc, x->AllocSize, x->AllocSize, 0);
        if (!NT_SUCCESS(st)) {
            x->AllocSize -= x->BlockSize;
            FreeClusters(v, &x->Alloc, have);
            RunsCut(&x->Alloc, have);
            return st;
        }
        x->HasAlloc = TRUE;
        if (b / 8 + 1 > x->BitsLength) {
            ULONG n = ALIGN_UP(b / 8 + 1, 8);
            PUCHAR bits = Alloc(n + 8);
            if (!bits) return STATUS_INSUFFICIENT_RESOURCES;
            if (x->Bits) { memcpy(bits, x->Bits, x->BitsLength); ExFreePool(x->Bits); }
            x->Bits = bits;
            x->BitsLength = n;
        }
        x->Bits[b >> 3] |= (UCHAR)(1u << (b & 7));
        *Vcn = (LONGLONG)b * x->BlockSize / x->VcnUnit;
    }
bits:;
    return WriteBits(v, x);
}

/* the block bitmap, written back (resident: into the record buffer, which the caller writes) */
static NTSTATUS WriteBits(PNT_VCB v, NT_IDX *x)
{
    PUCHAR a = FindIn(v, x->Rec, AT_BITMAP, I30, 4);
    ULONG len = ALIGN_UP(MAX(x->BitsLength, 8u), 8);
    if (a && a[8]) {
        NT_DATA d;
        NTSTATUS st = LoadData(v, x->Record, x->Rec, AT_BITMAP, I30, 4, &d);
        if (NT_SUCCESS(st) && x->BitsLength <= d.Alloc) {
            st = StreamWrite(v, &d.Runs, 0, x->Bits, x->BitsLength);
            if (NT_SUCCESS(st) && x->BitsLength > d.Size) { *(PULONGLONG)(a + 48) = x->BitsLength; *(PULONGLONG)(a + 56) = x->BitsLength; }
        } else if (NT_SUCCESS(st)) st = STATUS_DISK_FULL;
        FreeData(&d);
        return st;
    }
    if (!a) a = AddResident(v, x->Rec, AT_BITMAP, I30, 4, NULL, len);
    else if (*(PULONG)(a + 16) < x->BitsLength) {
        ULONG voff = *(PUSHORT)(a + 20);
        if (!Resize(v, x->Rec, a, voff + len)) return STATUS_DISK_FULL;
        a = FindIn(v, x->Rec, AT_BITMAP, I30, 4);
        *(PULONG)(a + 16) = len;
    }
    if (!a) return STATUS_DISK_FULL;
    memcpy(ResidentValue(a), x->Bits, MIN(x->BitsLength, *(PULONG)(a + 16)));
    return STATUS_SUCCESS;
}

static VOID IdxFree(NT_IDX *x, LONGLONG Vcn)
{
    ULONG b = (ULONG)((ULONGLONG)Vcn * x->VcnUnit / x->BlockSize);
    if (x->Bits && b < x->BitsLength * 8) x->Bits[b >> 3] &= ~(UCHAR)(1u << (b & 7));
}

/* the root's entries move down into a new block; the root keeps an end entry pointing at it */
static NTSTATUS RootDown(PNT_VCB v, NT_IDX *x)
{
    PUCHAR hdr = RootHeader(v, x);
    ULONG used = *(PULONG)(hdr + 4) - *(PULONG)hdr;
    PUCHAR saved = Alloc(used);
    if (!saved) return STATUS_INSUFFICIENT_RESOURCES;
    memcpy(saved, Entries(hdr), used);
    BOOLEAN inner = (*(PULONG)(hdr + 12) & 1) != 0;
    /* shrink the root to an end entry (with a subnode), then find a block */
    LONG delta = 24 - (LONG)used;
    if (!RootResize(v, x, delta)) { ExFreePool(saved); return STATUS_DISK_FULL; }
    hdr = RootHeader(v, x);
    PUCHAR end = Entries(hdr);
    memset(end, 0, 24);
    *(PUSHORT)(end + 8) = 24;
    *(PUSHORT)(end + 12) = IE_LAST | IE_SUBNODE;
    *(PULONG)(hdr + 12) = 1;
    LONGLONG vcn;
    NTSTATUS st = NewBlock(v, x, &vcn);
    if (!NT_SUCCESS(st)) { ExFreePool(saved); return st; }
    hdr = RootHeader(v, x);
    *(PLONGLONG)(Entries(hdr) + 16) = vcn;
    PUCHAR blk = Alloc(x->BlockSize);
    if (!blk) { ExFreePool(saved); return STATUS_INSUFFICIENT_RESOURCES; }
    BuildBlock(x, blk, vcn, inner);
    PUCHAR bh = BlockHeader(blk);
    memcpy(bh + *(PULONG)(bh + 4), saved, used);
    *(PULONG)(bh + 4) += used;
    ExFreePool(saved);
    st = IdxWrite(v, x, vcn, blk);
    ExFreePool(blk);
    if (NT_SUCCESS(st)) st = WriteRecord(v, x->Record, x->Rec);
    return st;
}

static NTSTATUS IndexAdd(PNT_VCB v, NT_IDX *x, PUCHAR Key, ULONG KeyLength, ULONGLONG Ref);

/* E goes in at path level L (before its entry); a full leaf block splits */
static NTSTATUS InsertAt(PNT_VCB v, NT_IDX *x, NT_PATH *p, ULONG L, PUCHAR E)
{
    ULONG len = EntryLength(E);
    if (p->At[L].Root) {
        PUCHAR hdr = RootHeader(v, x);
        ULONG at = p->At[L].Entry, rel = at - *(PULONG)hdr;
        /* the root stays in the record while that leaves room for the allocation's runs to grow */
        if (*(PULONG)(x->Rec + 24) + ALIGN_UP(len, 8) + 128 <= v->RecordSize && RootEdit(v, x, at, FALSE, E))
            return WriteRecord(v, x->Record, x->Rec);
        /* the record is full: the root goes down a level and E goes in there */
        NTSTATUS st = RootDown(v, x);
        if (!NT_SUCCESS(st)) return st;
        hdr = RootHeader(v, x);
        LONGLONG vcn = *(PLONGLONG)(Entries(hdr) + 16);
        st = LoadBlock(v, x, vcn, x->Level[MAX_DEPTH - 1]);
        if (!NT_SUCCESS(st)) return st;
        PUCHAR bh = BlockHeader(x->Level[MAX_DEPTH - 1]);
        if (*(PULONG)(bh + 4) + len > *(PULONG)(bh + 8)) return STATUS_DISK_FULL;
        NodeInsert(bh, *(PULONG)bh + rel, E);
        return IdxWrite(v, x, vcn, x->Level[MAX_DEPTH - 1]);
    }
    PUCHAR blk = x->Level[L], hdr = BlockHeader(blk);
    if (*(PULONG)(hdr + 4) + len <= *(PULONG)(hdr + 8)) {
        NodeInsert(hdr, p->At[L].Entry, E);
        return IdxWrite(v, x, p->At[L].Vcn, blk);
    }
    /* split the block: everything with E in order; the left half to a new block, the middle one up.
       An inner block's end entry keeps pointing where it did (in the right half); the left half's
       end entry gets the middle entry's subtree */
    BOOLEAN inner = (*(PULONG)(hdr + 12) & 1) != 0;
    ULONG total = *(PULONG)(hdr + 4) - *(PULONG)hdr + len;
    PUCHAR all = Alloc(total);
    if (!all) return STATUS_INSUFFICIENT_RESOURCES;
    ULONG o = 0, count = 0;
    LONGLONG endVcn = 0;
    BOOLEAN placed = FALSE;
    for (PUCHAR e = Entries(hdr); ; e += EntryLength(e)) {
        if ((ULONG)(e - hdr) == p->At[L].Entry && !placed) { memcpy(all + o, E, len); o += len; count++; placed = TRUE; }
        if (*(PUSHORT)(e + 12) & IE_LAST) { if (inner) endVcn = SubVcn(e); break; }
        memcpy(all + o, e, EntryLength(e)); o += EntryLength(e); count++;
    }
    if (count < 3) { ExFreePool(all); return STATUS_DISK_FULL; }
    ULONG half = o / 2, mid = 0, mo = 0;
    for (ULONG k = 0, at = 0; at < o; k++) {
        if (at + EntryLength(all + at) > half || k + 2 == count) { mid = k; mo = at; break; }
        at += EntryLength(all + at);
    }
    if (!mid) { mid = 1; mo = EntryLength(all); }
    LONGLONG left;
    NTSTATUS st = NewBlock(v, x, &left);
    if (!NT_SUCCESS(st)) { ExFreePool(all); return st; }
    PUCHAR lb = Alloc(x->BlockSize);
    if (!lb) { ExFreePool(all); return STATUS_INSUFFICIENT_RESOURCES; }
    BuildBlock(x, lb, left, inner);
    PUCHAR lh = BlockHeader(lb);
    for (ULONG at = 0; at < mo; at += EntryLength(all + at)) AppendEntry(lh, all + at);
    AppendEnd(lh, inner, inner ? SubVcn(all + mo) : 0);
    /* this block keeps the right half */
    LONGLONG right = p->At[L].Vcn;
    BuildBlock(x, blk, right, inner);
    PUCHAR rh = BlockHeader(blk);
    ULONG after = mo + EntryLength(all + mo);
    for (ULONG at = after; at < o; at += EntryLength(all + at)) AppendEntry(rh, all + at);
    AppendEnd(rh, inner, endVcn);
    /* the middle entry, with the left block under it */
    ULONG ml = EntryLength(all + mo), keyEnd = inner ? ml - 8 : ml;
    UCHAR up[600];
    memcpy(up, all + mo, keyEnd);
    *(PUSHORT)(up + 8) = (USHORT)(keyEnd + 8);
    *(PUSHORT)(up + 12) |= IE_SUBNODE;
    *(PLONGLONG)(up + keyEnd) = left;
    ExFreePool(all);
    st = IdxWrite(v, x, left, lb);
    ExFreePool(lb);
    if (NT_SUCCESS(st)) st = IdxWrite(v, x, right, blk);
    if (!NT_SUCCESS(st)) return st;
    /* the parent: up goes before the entry that pointed here (which keeps pointing at the right half);
       the record changed with NewBlock: it's written too */
    if (!p->At[L - 1].Root) {
        st = WriteRecord(v, x->Record, x->Rec);
        if (!NT_SUCCESS(st)) return st;
    }
    return InsertAt(v, x, p, L - 1, up);
}

static NTSTATUS IndexAdd(PNT_VCB v, NT_IDX *x, PUCHAR Key, ULONG KeyLength, ULONGLONG Ref)
{
    NT_PATH p;
    NTSTATUS st = IdxSearch(v, x, (PCWSTR)(Key + 66), Key[64], &p);
    if (!NT_SUCCESS(st)) return st;
    if (p.Found) return STATUS_OBJECT_NAME_COLLISION;
    UCHAR e[600];
    ULONG len = ALIGN_UP(16 + KeyLength, 8);
    memset(e, 0, len);
    *(PULONGLONG)e = Ref;
    *(PUSHORT)(e + 8) = (USHORT)len;
    *(PUSHORT)(e + 10) = (USHORT)KeyLength;
    memcpy(e + 16, Key, KeyLength);
    /* a new key always goes into a leaf: IdxSearch ends at one */
    st = InsertAt(v, x, &p, p.Depth - 1, e);
    if (NT_SUCCESS(st) && !p.At[p.Depth - 1].Root) st = WriteRecord(v, x->Record, x->Rec);   /* new blocks: the bitmap */
    return st;
}

/* a block lost its last key: it goes, and the parent's entry that pointed at it is taken out and its
   key put back into the tree (where it lands now); an inner block left with nothing goes the same way */
static NTSTATUS FixEmptyLeaf(PNT_VCB v, NT_IDX *x, NT_PATH *p, ULONG Lb)
{
    for (;;) {
        IdxFree(x, p->At[Lb].Vcn);
        ULONG Lp = Lb - 1;
        PUCHAR ph = NodeHeader(v, x, p, Lp), X = ph + p->At[Lp].Entry;
        UCHAR key[600];
        ULONG keyLen = 0;
        ULONGLONG ref = 0;
        if (!(*(PUSHORT)(X + 12) & IE_LAST)) {
            keyLen = *(PUSHORT)(X + 10);
            ref = *(PULONGLONG)X;
            memcpy(key, X + 16, keyLen);
            if (p->At[Lp].Root) RootEdit(v, x, p->At[Lp].Entry, TRUE, NULL);
            else NodeRemove(ph, p->At[Lp].Entry);
        } else {
            PUCHAR W = NULL;
            for (PUCHAR q = Entries(ph); q != X; q += EntryLength(q)) W = q;
            if (W) {
                keyLen = *(PUSHORT)(W + 10);
                ref = *(PULONGLONG)W;
                memcpy(key, W + 16, keyLen);
                *(PLONGLONG)(X + EntryLength(X) - 8) = SubVcn(W);
                if (p->At[Lp].Root) RootEdit(v, x, (ULONG)(W - ph), TRUE, NULL);
                else NodeRemove(ph, (ULONG)(W - ph));
            } else if (p->At[Lp].Root) {
                /* the whole index is empty: the root is a small one again */
                UCHAR end[16];
                memset(end, 0, 16);
                *(PUSHORT)(end + 8) = 16;
                *(PUSHORT)(end + 12) = IE_LAST;
                RootEdit(v, x, p->At[Lp].Entry, TRUE, end);
                *(PULONG)(RootHeader(v, x) + 12) = 0;
            } else { Lb = Lp; continue; }                    /* that block is empty now too */
        }
        NTSTATUS st = p->At[Lp].Root ? STATUS_SUCCESS : IdxWrite(v, x, p->At[Lp].Vcn, x->Level[Lp]);
        if (NT_SUCCESS(st)) st = WriteBits(v, x);
        if (NT_SUCCESS(st)) st = WriteRecord(v, x->Record, x->Rec);
        if (NT_SUCCESS(st) && keyLen) st = IndexAdd(v, x, key, keyLen, ref);
        return st;
    }
}

/* take the key out of a node; a key with a subtree under it is replaced by the largest key of that subtree */
static NTSTATUS IndexRemoveNs(PNT_VCB v, NT_IDX *x, PCWSTR Name, ULONG Len, ULONGLONG Ref, BOOLEAN Dos, BOOLEAN Retry)
{
    NT_PATH p;
    NTSTATUS st = IdxSearchNs(v, x, Name, Len, &p, Dos);
    if (!NT_SUCCESS(st)) return st;
    if (!p.Found) return STATUS_OBJECT_NAME_NOT_FOUND;
    ULONG L = p.Depth - 1;
    PUCHAR hdr = NodeHeader(v, x, &p, L), e = hdr + p.At[L].Entry;
    if (REF_RECORD(*(PULONGLONG)e) != REF_RECORD(Ref)) return STATUS_OBJECT_NAME_NOT_FOUND;
    if (!(*(PUSHORT)(e + 12) & IE_SUBNODE)) {
        if (p.At[L].Root) {
            RootEdit(v, x, p.At[L].Entry, TRUE, NULL);
            return WriteRecord(v, x->Record, x->Rec);
        }
        NodeRemove(hdr, p.At[L].Entry);
        if (*(PUSHORT)(Entries(hdr) + 12) & IE_LAST) return FixEmptyLeaf(v, x, &p, L);
        return IdxWrite(v, x, p.At[L].Vcn, x->Level[L]);
    }
    /* the predecessor: down the subtree, rightmost each time */
    LONGLONG vcn = SubVcn(e);
    ULONG D = L + 1;
    PUCHAR leaf = NULL;
    for (; D < MAX_DEPTH; D++) {
        st = LoadBlock(v, x, vcn, x->Level[D]);
        if (!NT_SUCCESS(st)) return st;
        p.At[D].Root = FALSE;
        p.At[D].Vcn = vcn;
        PUCHAR h = BlockHeader(x->Level[D]), last = Entries(h);
        while (!(*(PUSHORT)(last + 12) & IE_LAST)) last += EntryLength(last);
        p.At[D].Entry = (ULONG)(last - h);
        if (*(PUSHORT)(last + 12) & IE_SUBNODE) { vcn = SubVcn(last); continue; }
        leaf = h;
        break;
    }
    PUCHAR prev = NULL;
    if (leaf) for (PUCHAR q = Entries(leaf); !(*(PUSHORT)(q + 12) & IE_LAST); q += EntryLength(q)) prev = q;
    LONG grow = prev ? (LONG)(EntryLength(prev) + 8) - (LONG)EntryLength(e) : 0;
    BOOLEAN fits = prev && (p.At[L].Root ? *(PULONG)(x->Rec + 24) + (ULONG)MAX(grow, 0) + 8 <= v->RecordSize
                                         : *(PULONG)(hdr + 4) + (ULONG)MAX(grow, 0) <= *(PULONG)(hdr + 8));
    if (!fits && prev && p.At[L].Root && !Retry) {
        /* no room in the record for the longer key: the root goes down into a block first */
        st = RootDown(v, x);
        return NT_SUCCESS(st) ? IndexRemoveNs(v, x, Name, Len, Ref, Dos, TRUE) : st;
    }
    if (!fits) {
        DbgPrint("ntfs: this folder's index can't be changed that way by ApexOS (%08x); nothing was written\n", STATUS_NOT_SUPPORTED);
        return STATUS_NOT_SUPPORTED;
    }
    /* the replacement: the predecessor's key, this entry's subnode */
    UCHAR rep[600];
    ULONG pl = EntryLength(prev);
    memcpy(rep, prev, pl);
    *(PUSHORT)(rep + 8) = (USHORT)(pl + 8);
    *(PUSHORT)(rep + 12) |= IE_SUBNODE;
    *(PLONGLONG)(rep + pl) = SubVcn(e);
    /* out of the leaf first */
    NodeRemove(leaf, (ULONG)(prev - leaf));
    BOOLEAN empty = (*(PUSHORT)(Entries(leaf) + 12) & IE_LAST) != 0;
    st = empty ? STATUS_SUCCESS : IdxWrite(v, x, vcn, x->Level[D]);
    if (!NT_SUCCESS(st)) return st;
    ULONG at = p.At[L].Entry;
    if (p.At[L].Root) {
        if (!RootEdit(v, x, at, TRUE, rep)) return STATUS_DISK_FULL;
        st = WriteRecord(v, x->Record, x->Rec);
    } else {
        NodeRemove(hdr, at);
        NodeInsert(hdr, at, rep);
        st = IdxWrite(v, x, p.At[L].Vcn, x->Level[L]);
    }
    if (NT_SUCCESS(st) && empty) st = FixEmptyLeaf(v, x, &p, D);
    return st;
}

static NTSTATUS IndexRemove(PNT_VCB v, NT_IDX *x, PCWSTR Name, ULONG Len, ULONGLONG Ref) { return IndexRemoveNs(v, x, Name, Len, Ref, FALSE, FALSE); }

/* the copy of a file's details in its folder's index (sizes, times, attributes) */
static NTSTATUS IndexUpdate(PNT_VCB v, ULONG Dir, PNT_FCB f)
{
    NT_IDX x;
    NTSTATUS st = IdxOpen(v, Dir, &x);
    if (!NT_SUCCESS(st)) return st;
    NT_PATH p;
    st = IdxSearch(v, &x, f->Name, f->NameLen, &p);
    if (NT_SUCCESS(st) && p.Found) {
        ULONG L = p.Depth - 1;
        PUCHAR e = NodeHeader(v, &x, &p, L) + p.At[L].Entry, k = e + 16;
        if (REF_RECORD(*(PULONGLONG)e) == f->Record) {
            memcpy(k + 8, f->Times, 32);
            *(PULONGLONG)(k + 40) = f->Alloc;
            *(PULONGLONG)(k + 48) = f->Size;
            *(PULONG)(k + 56) = (f->Attr & ~FILE_ATTRIBUTE_DIRECTORY) | (f->Directory ? DUP_DIRECTORY : 0);
            st = PutNode(v, &x, &p, L);
        }
    }
    IdxClose(&x);
    return st;
}

/* ------------------------------------------------------------ MFT records */
static NTSTATUS MftBitmapIo(PNT_VCB v, ULONG Byte, PUCHAR B, BOOLEAN Write)
{
    if (Byte >= v->MftBitmapBytes) return STATUS_DISK_FULL;
    if (v->MftBitmapValue) {
        if (Write) {
            v->MftBitmapValue[Byte] = *B;
            PUCHAR rec = Alloc(v->RecordSize);
            NTSTATUS st = rec ? ReadRecord(v, 0, rec) : STATUS_INSUFFICIENT_RESOURCES;
            PUCHAR a = NT_SUCCESS(st) ? FindIn(v, rec, AT_BITMAP, NULL, 0) : NULL;
            if (a && !a[8] && Byte < *(PULONG)(a + 16)) { ResidentValue(a)[Byte] = *B; st = WriteRecord(v, 0, rec); }
            if (rec) ExFreePool(rec);
            return st;
        }
        *B = v->MftBitmapValue[Byte];
        return STATUS_SUCCESS;
    }
    return StreamIo(v, &v->MftBitmap, Byte, B, 1, Write);
}

static NTSTATUS FreeRecordBit(PNT_VCB v, ULONG N)
{
    UCHAR b;
    NTSTATUS st = MftBitmapIo(v, N >> 3, &b, FALSE);
    if (!NT_SUCCESS(st)) return st;
    b &= ~(UCHAR)(1u << (N & 7));
    return MftBitmapIo(v, N >> 3, &b, TRUE);
}

/* the MFT grows by a few clusters (records not in use yet, formatted) */
static NTSTATUS MftGrow(PNT_VCB v)
{
    PUCHAR rec = Alloc(v->RecordSize);
    if (!rec) return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS st = ReadRecord(v, 0, rec);
    PUCHAR a = NT_SUCCESS(st) ? FindIn(v, rec, AT_DATA, NULL, 0) : NULL;
    if (!a || !a[8] || FindIn(v, rec, AT_LIST, NULL, 0)) { ExFreePool(rec); return NT_SUCCESS(st) ? STATUS_NOT_SUPPORTED : st; }
    ULONG records = 64;
    ULONG clusters = MAX(1u, records * v->RecordSize / v->ClusterSize);
    ULONGLONG oldClusters = RunsLength(&v->Mft), oldSize = v->MftSize;
    st = Grow(v, &v->Mft, clusters);
    if (!NT_SUCCESS(st)) { ExFreePool(rec); return st; }
    ULONGLONG newSize = (oldClusters + clusters) << v->ClusterShift;
    /* format the new records */
    PUCHAR r = Alloc(v->RecordSize);
    for (ULONGLONG off = oldSize; r && off < newSize && NT_SUCCESS(st); off += v->RecordSize) {
        memset(r, 0, v->RecordSize);
        memcpy(r, "FILE", 4);
        *(PUSHORT)(r + 4) = 0x30;
        *(PUSHORT)(r + 6) = (USHORT)(v->RecordSize / 512 + 1);
        *(PUSHORT)(r + 16) = 1;
        *(PUSHORT)(r + 20) = (USHORT)ALIGN_UP(0x30 + 2 * (v->RecordSize / 512 + 1), 8);
        *(PULONG)(r + *(PUSHORT)(r + 20)) = AT_END;
        *(PULONG)(r + 24) = *(PUSHORT)(r + 20) + 8;
        *(PULONG)(r + 28) = v->RecordSize;
        *(PULONG)(r + 44) = (ULONG)(off / v->RecordSize);
        Fixup(r, v->RecordSize);
        st = StreamWrite(v, &v->Mft, off, r, v->RecordSize);
    }
    if (r) ExFreePool(r);
    if (NT_SUCCESS(st)) st = PutNonResident(v, rec, a, AT_DATA, NULL, 0, &v->Mft, newSize, newSize, 0);
    /* the bitmap must cover the new records */
    ULONG needBytes = (ULONG)ALIGN_UP((newSize / v->RecordSize + 7) / 8, 8);
    if (NT_SUCCESS(st) && needBytes > v->MftBitmapBytes) {
        PUCHAR b = FindIn(v, rec, AT_BITMAP, NULL, 0);
        if (b && b[8]) {
            ULONGLONG alloc = *(PULONGLONG)(b + 40);
            if (needBytes > alloc) {
                ULONGLONG had = RunsLength(&v->MftBitmap);
                st = Grow(v, &v->MftBitmap, 1);
                if (NT_SUCCESS(st)) st = ZeroClusters(v, &v->MftBitmap, had, 1);
                if (NT_SUCCESS(st)) st = PutNonResident(v, rec, b, AT_BITMAP, NULL, 0, &v->MftBitmap, needBytes, needBytes, 0);
            } else { *(PULONGLONG)(b + 48) = needBytes; *(PULONGLONG)(b + 56) = needBytes; }
        } else st = STATUS_NOT_SUPPORTED;
        if (NT_SUCCESS(st)) v->MftBitmapBytes = needBytes;
    }
    if (NT_SUCCESS(st)) st = WriteRecord(v, 0, rec);
    if (NT_SUCCESS(st)) {
        v->MftSize = newSize;
        DbgPrint("ntfs: the MFT grew to %u records\n", (ULONG)(newSize / v->RecordSize));
    } else {
        DbgPrint("ntfs: the MFT couldn't grow (status %08x)\n", st);
        FreeClusters(v, &v->Mft, oldClusters);
        RunsCut(&v->Mft, oldClusters);
    }
    ExFreePool(rec);
    return st;
}

/* a free record, marked in use in the bitmap, its buffer set up empty (with its sequence number) */
static NTSTATUS NewRecordOnce(PNT_VCB v, BOOLEAN Directory, PULONG Out, PUCHAR Rec)
{
    ULONG records = (ULONG)(v->MftSize / v->RecordSize);
    for (ULONG byte = MFT_FIRST_USER / 8; byte < (records + 7) / 8; byte++) {
        UCHAR b;
        NTSTATUS st = MftBitmapIo(v, byte, &b, FALSE);
        if (!NT_SUCCESS(st)) return st;
        if (b == 0xFF) continue;
        for (ULONG bit = 0; bit < 8; bit++) {
            ULONG n = byte * 8 + bit;
            if ((b >> bit) & 1 || n >= records || n < MFT_FIRST_USER) continue;
            USHORT seq = 1;
            if (NT_SUCCESS(StreamRead(v, &v->Mft, (ULONGLONG)n * v->RecordSize, Rec, v->RecordSize)) && !memcmp(Rec, "FILE", 4)) {
                if (*(PUSHORT)(Rec + 22) & REC_IN_USE) continue;       /* the bitmap was wrong: leave it */
                seq = *(PUSHORT)(Rec + 16);
                if (!seq) seq = 1;
            }
            b |= (UCHAR)(1u << bit);
            st = MftBitmapIo(v, byte, &b, TRUE);
            if (!NT_SUCCESS(st)) return st;
            memset(Rec, 0, v->RecordSize);
            memcpy(Rec, "FILE", 4);
            USHORT usa = (USHORT)(v->RecordSize / 512 + 1);
            *(PUSHORT)(Rec + 4) = 0x30;
            *(PUSHORT)(Rec + 6) = usa;
            *(PUSHORT)(Rec + 0x30) = 1;
            *(PUSHORT)(Rec + 16) = seq;
            *(PUSHORT)(Rec + 18) = 1;
            ULONG first = ALIGN_UP(0x30 + 2 * usa, 8);
            *(PUSHORT)(Rec + 20) = (USHORT)first;
            *(PUSHORT)(Rec + 22) = REC_IN_USE | (Directory ? REC_DIRECTORY : 0);
            *(PULONG)(Rec + first) = AT_END;
            *(PULONG)(Rec + 24) = first + 8;
            *(PULONG)(Rec + 28) = v->RecordSize;
            *(PUSHORT)(Rec + 40) = 0;
            *Out = n;
            return STATUS_SUCCESS;
        }
    }
    return STATUS_DISK_FULL;
}

static NTSTATUS NewRecord(PNT_VCB v, BOOLEAN Directory, PULONG Out, PUCHAR Rec)
{
    NTSTATUS st = NewRecordOnce(v, Directory, Out, Rec);
    if (st != STATUS_DISK_FULL) return st;
    st = MftGrow(v);
    return NT_SUCCESS(st) ? NewRecordOnce(v, Directory, Out, Rec) : st;
}

/* ------------------------------------------------------------ files */
static VOID FcbTimesFromSi(PNT_FCB f, PUCHAR Rec, PNT_VCB v)
{
    PUCHAR si = FindIn(v, Rec, AT_STANDARD, NULL, 0);
    if (si && !si[8] && *(PULONG)(si + 16) >= 36) {
        PUCHAR val = ResidentValue(si);
        memcpy(f->Times, val, 32);
        f->Attr = *(PULONG)(val + 32) & 0x37A7;
    }
}

static NTSTATUS LoadFcb(PNT_VCB v, ULONG Record, PNT_FCB f, PUCHAR Rec)
{
    NTSTATUS st = ReadRecord(v, Record, Rec);
    if (!NT_SUCCESS(st)) return st;
    if (!(*(PUSHORT)(Rec + 22) & REC_IN_USE) || *(PULONGLONG)(Rec + 32)) return STATUS_FILE_CORRUPT_ERROR;
    f->Record = Record;
    f->Seq = *(PUSHORT)(Rec + 16);
    f->Directory = (*(PUSHORT)(Rec + 22) & REC_DIRECTORY) != 0;
    FcbTimesFromSi(f, Rec, v);
    f->Size = f->Alloc = 0;
    if (!f->Directory) {
        NT_DATA d;
        if (NT_SUCCESS(LoadData(v, Record, Rec, AT_DATA, NULL, 0, &d))) {
            f->Size = d.Size;
            f->Alloc = d.Resident ? ALIGN_UP(d.Size, 8) : d.Alloc;
            if (d.Flags & AF_COMPRESSED) f->Attr |= FILE_ATTRIBUTE_COMPRESSED;
            if (d.Flags & AF_SPARSE) f->Attr |= FILE_ATTRIBUTE_SPARSE_FILE;
            FreeData(&d);
        }
    }
    return STATUS_SUCCESS;
}

/* the standard information in the record, from the FCB */
static VOID PutSi(PNT_VCB v, PUCHAR Rec, PNT_FCB f)
{
    PUCHAR si = FindIn(v, Rec, AT_STANDARD, NULL, 0);
    if (!si || si[8] || *(PULONG)(si + 16) < 36) return;
    PUCHAR val = ResidentValue(si);
    memcpy(val, f->Times, 32);
    *(PULONG)(val + 32) = (*(PULONG)(val + 32) & ~0x37A7u) | (f->Attr & 0x27);
}

static VOID Touch(PNT_FCB f, BOOLEAN Modified)
{
    LARGE_INTEGER t;
    KeQuerySystemTime(&t);
    if (Modified) f->Times[1] = t.QuadPart;
    f->Times[2] = f->Times[3] = t.QuadPart;
}

/* the record can be changed here: no attribute list (the whole file in one record) */
static BOOLEAN CanChange(PNT_VCB v, PUCHAR Rec) { return !FindIn(v, Rec, AT_LIST, NULL, 0); }

/* the unnamed data gets Size bytes: resident while it fits, clusters otherwise */
static NTSTATUS SetSize(PNT_VCB v, PNT_FCB f, PUCHAR Rec, ULONGLONG Size)
{
    PUCHAR a = FindIn(v, Rec, AT_DATA, NULL, 0);
    if (!a) return STATUS_FILE_CORRUPT_ERROR;
    USHORT flags = *(PUSHORT)(a + 12);
    if ((flags & (AF_COMPRESSED | AF_ENCRYPTED)) || (a[8] && *(PLONGLONG)(a + 16))) return STATUS_ACCESS_DENIED;
    if (!a[8]) {
        ULONG len = *(PULONG)(a + 16), voff = *(PUSHORT)(a + 20);
        if (Size <= v->RecordSize && Resize(v, Rec, a, voff + (ULONG)Size)) {
            a = FindIn(v, Rec, AT_DATA, NULL, 0);
            if (Size > len) memset(ResidentValue(a) + len, 0, (ULONG)Size - len);
            *(PULONG)(a + 16) = (ULONG)Size;
            f->Size = Size;
            f->Alloc = ALIGN_UP(Size, 8);
            return STATUS_SUCCESS;
        }
        /* MakeNonResident: the value goes out to clusters */
        RUNS r = { 0 };
        ULONGLONG clusters = (Size + v->ClusterSize - 1) >> v->ClusterShift;
        NTSTATUS st = Grow(v, &r, clusters);
        if (!NT_SUCCESS(st)) return st;
        PUCHAR copy = Alloc(ALIGN_UP(len, v->ClusterSize) + v->ClusterSize);
        if (!copy) { FreeClusters(v, &r, 0); RunsFree(&r); return STATUS_INSUFFICIENT_RESOURCES; }
        memcpy(copy, ResidentValue(a), len);
        st = len ? StreamWrite(v, &r, 0, copy, (ULONG)ALIGN_UP(len, v->ClusterSize)) : STATUS_SUCCESS;
        ExFreePool(copy);
        if (NT_SUCCESS(st)) st = PutNonResident(v, Rec, a, AT_DATA, NULL, 0, &r, Size, len, 0);
        if (!NT_SUCCESS(st)) { FreeClusters(v, &r, 0); RunsFree(&r); return st; }
        RunsFree(&r);
        f->Size = Size;
        f->Alloc = clusters << v->ClusterShift;
        return STATUS_SUCCESS;
    }
    RUNS r = { 0 };
    NTSTATUS st = RunsDecode(a, &r);
    if (!NT_SUCCESS(st)) { RunsFree(&r); return st; }
    ULONGLONG have = RunsLength(&r), need = (Size + v->ClusterSize - 1) >> v->ClusterShift;
    ULONGLONG init = MIN(*(PULONGLONG)(a + 56), Size);
    if (need > have) {
        st = Grow(v, &r, need - have);
        if (NT_SUCCESS(st)) {
            st = PutNonResident(v, Rec, a, AT_DATA, NULL, 0, &r, Size, init, flags);
            if (!NT_SUCCESS(st)) FreeClusters(v, &r, have);       /* too many pieces for the record */
        }
    } else {
        RUNS keep = { 0 };
        for (ULONG i = 0; i < r.Count && NT_SUCCESS(st); i++)
            if (!RunsAdd(&keep, r.R[i].Vcn, r.R[i].Lcn, r.R[i].Len)) st = STATUS_INSUFFICIENT_RESOURCES;
        RunsCut(&keep, need);
        if (NT_SUCCESS(st)) st = PutNonResident(v, Rec, a, AT_DATA, NULL, 0, &keep, Size, init, flags);
        if (NT_SUCCESS(st)) FreeClusters(v, &r, need);
        RunsFree(&keep);
    }
    if (NT_SUCCESS(st)) { f->Size = Size; f->Alloc = need << v->ClusterShift; }
    RunsFree(&r);
    return st;
}

static NTSTATUS NtWriteData(PNT_VCB v, PNT_FCB f, ULONGLONG Off, PUCHAR In, ULONG Len)
{
    PUCHAR rec = Alloc(v->RecordSize);
    if (!rec) return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS st = ReadRecord(v, f->Record, rec);
    if (NT_SUCCESS(st) && !CanChange(v, rec)) st = STATUS_ACCESS_DENIED;
    PUCHAR a = NT_SUCCESS(st) ? FindIn(v, rec, AT_DATA, NULL, 0) : NULL;
    if (NT_SUCCESS(st) && !a) st = STATUS_FILE_CORRUPT_ERROR;
    if (NT_SUCCESS(st) && Off + Len > (a[8] ? *(PULONGLONG)(a + 48) : *(PULONG)(a + 16))) st = SetSize(v, f, rec, Off + Len);
    if (NT_SUCCESS(st)) {
        a = FindIn(v, rec, AT_DATA, NULL, 0);
        if (!a[8]) memcpy(ResidentValue(a) + Off, In, Len);
        else {
            RUNS r = { 0 };
            st = RunsDecode(a, &r);
            ULONGLONG init = *(PULONGLONG)(a + 56);
            /* zeros from the initialized end to where this starts */
            if (NT_SUCCESS(st) && Off > init) {
                PUCHAR z = Alloc(0x10000);
                if (!z) st = STATUS_INSUFFICIENT_RESOURCES;
                for (ULONGLONG o = init; z && o < Off && NT_SUCCESS(st);) {
                    ULONG n = (ULONG)MIN(Off - o, 0x10000ull);
                    st = StreamWrite(v, &r, o, z, n);
                    o += n;
                }
                if (z) ExFreePool(z);
            }
            if (NT_SUCCESS(st)) st = StreamWrite(v, &r, Off, In, Len);
            if (NT_SUCCESS(st) && Off + Len > init) *(PULONGLONG)(a + 56) = Off + Len;
            RunsFree(&r);
        }
    }
    if (NT_SUCCESS(st)) {
        Touch(f, TRUE);
        f->Attr |= FILE_ATTRIBUTE_ARCHIVE;
        PutSi(v, rec, f);
        st = WriteRecord(v, f->Record, rec);
    }
    ExFreePool(rec);
    return st;
}

/* ------------------------------------------------------------ mount */
static NTSTATUS Lookup(PNT_VCB v, ULONG Dir, PCWSTR Name, ULONG Len, PULONGLONG Ref, PUCHAR Key)
{
    NT_IDX x;
    NTSTATUS st = IdxOpen(v, Dir, &x);
    if (!NT_SUCCESS(st)) return st;
    NT_PATH p;
    st = IdxSearch(v, &x, Name, Len, &p);
    if (NT_SUCCESS(st)) {
        if (!p.Found) st = STATUS_OBJECT_NAME_NOT_FOUND;
        else {
            PUCHAR e = NodeHeader(v, &x, &p, p.Depth - 1) + p.At[p.Depth - 1].Entry;
            *Ref = *(PULONGLONG)e;
            if (Key) memcpy(Key, e + 16, MIN((ULONG)*(PUSHORT)(e + 10), 66u + 510));
        }
    }
    IdxClose(&x);
    return st;
}

/* writing is allowed only to a volume Windows left in a known, clean state */
static BOOLEAN CanWrite(PNT_VCB v, USHORT VolFlags, PCSTR *Why)
{
    if (v->Real->Characteristics & FILE_READ_ONLY_DEVICE) { *Why = "the drive is write-protected"; return FALSE; }
    if (v->Major != 3) { *Why = "it isn't NTFS 3.x (Windows 2000 and later)"; return FALSE; }
    /* dirty: Windows didn't shut down cleanly and needs to check the disk - unless the journal is still
       the empty one ApexOS left (Milestone 38: ApexOS's own NTFS system drive after a crash or power cut;
       Windows hasn't been there since) */
    BOOLEAN dirty = (VolFlags & 1) != 0, reset = FALSE;
    /* hiberfil.sys in use: Windows (or Fast Startup) will resume over whatever changed */
    ULONGLONG ref;
    if (NT_SUCCESS(Lookup(v, MFT_ROOT, L"hiberfil.sys", 12, &ref, NULL))) {
        PUCHAR rec = Alloc(v->RecordSize);
        NT_DATA d;
        if (rec && NT_SUCCESS(ReadRecord(v, REF_RECORD(ref), rec)) && NT_SUCCESS(LoadData(v, REF_RECORD(ref), rec, AT_DATA, NULL, 0, &d))) {
            UCHAR sig[4] = { 0 };
            if (d.Size >= 4) DataRead(v, &d, 0, sig, 4);
            FreeData(&d);
            if (!memcmp(sig, "hibr", 4) || !memcmp(sig, "HIBR", 4) || !memcmp(sig, "wake", 4) || !memcmp(sig, "WAKE", 4)) {
                ExFreePool(rec);
                *Why = "Windows is hibernated (or uses Fast Startup): shut Windows down fully first";
                return FALSE;
            }
        }
        if (rec) ExFreePool(rec);
    }
    /* $LogFile's restart area: clean, or nothing for it to replay */
    PUCHAR rec = Alloc(v->RecordSize), page = Alloc(4096);
    BOOLEAN ok = FALSE;
    *Why = "its journal ($LogFile) isn't in a known state";
    NT_DATA d;
    if (rec && page && NT_SUCCESS(ReadRecord(v, 2, rec)) && NT_SUCCESS(LoadData(v, 2, rec, AT_DATA, NULL, 0, &d))) {
        if (!d.Resident && d.Size >= 8192 && NT_SUCCESS(DataRead(v, &d, 0, page, 4096))) {
            if (!memcmp(page, "RSTR", 4)) {
                ULONG pageSize = *(PULONG)(page + 0x10);
                if (pageSize >= 512 && pageSize <= 4096 && Unfixup(page, pageSize)) {
                    USHORT ra = *(PUSHORT)(page + 0x18);
                    if (ra + 16u <= pageSize) {
                        PUCHAR r = page + ra;
                        USHORT inUse = *(PUSHORT)(r + 12), flags = *(PUSHORT)(r + 14);
                        if ((flags & 2) || inUse == 0xFFFF) ok = TRUE;
                        else *Why = "Windows left changes in its journal (open the drive in Windows once and shut down)";
                    }
                }
            } else {
                ULONG k = 0;
                while (k < 4096 && page[k] == 0xFF) k++;
                if (k == 4096) ok = reset = TRUE;              /* already reset (ntfs-3g, or ApexOS) */
            }
        }
        FreeData(&d);
    }
    if (rec) ExFreePool(rec);
    if (page) ExFreePool(page);
    if (ok && dirty && !reset) { *Why = "Windows didn't shut down cleanly (it needs to check the disk)"; return FALSE; }
    if (ok && dirty) DbgPrint("ntfs: %s wasn't closed cleanly by ApexOS last time; it stays writable\n", v->Real->Description);
    return ok;
}

static NTSTATUS NtMount(PIO_STACK_LOCATION sp)
{
    PDEVICE_OBJECT real = sp->Parameters.MountVolume.DeviceObject;
    PVPB vpb = sp->Parameters.MountVolume.Vpb;
    UCHAR bs[512];
    NTSTATUS st = FsRtlReadBytes(real, 0, bs, 512);
    if (!NT_SUCCESS(st) || memcmp(bs + 3, "NTFS    ", 8)) return NT_SUCCESS(st) ? STATUS_UNRECOGNIZED_VOLUME : st;
    ULONG bps = *(PUSHORT)(bs + 11), spc = bs[13];
    if (spc > 0x80) spc = 1u << (256 - spc);
    LONG cpr = (CHAR)bs[64], cpi = (CHAR)bs[68];
    if (bps < 512 || bps > 4096 || (bps & (bps - 1)) || !spc || (spc & (spc - 1))) return STATUS_UNRECOGNIZED_VOLUME;
    ULONG cs = bps * spc;
    ULONG recSize = cpr > 0 ? (ULONG)cpr * cs : 1u << -cpr;
    ULONG idxSize = cpi > 0 ? (ULONG)cpi * cs : 1u << -cpi;
    if (recSize < 512 || recSize > 4096 || cs > 0x200000 || idxSize < 512 || idxSize > 65536) return STATUS_UNRECOGNIZED_VOLUME;
    PDEVICE_OBJECT vol;
    st = IoCreateDevice(NtDriver, sizeof(NT_VCB), NULL, FILE_DEVICE_DISK_FILE_SYSTEM, 0, FALSE, &vol);
    if (!NT_SUCCESS(st)) return st;
    PNT_VCB v = vol->DeviceExtension;
    memset(v, 0, sizeof(*v));
    v->Real = real;
    v->SectorSize = bps;
    v->ClusterSize = cs;
    while ((1u << v->ClusterShift) < cs) v->ClusterShift++;
    v->RecordSize = recSize;
    v->IndexBlockSize = idxSize;
    v->TotalClusters = *(PULONGLONG)(bs + 40) / spc;
    v->MftLcn = *(PULONGLONG)(bs + 48);
    v->MirrLcn = *(PULONGLONG)(bs + 56);
    v->Serial = *(PULONG)(bs + 72);
    v->FreeClusters = ~0ull;
    v->MirrorRecords = cs <= 4 * recSize ? 4 : cs / recSize;      /* $MFTMirr: a cluster, at least 4 records */
    ExInitializeFastMutex(&v->Lock);
    v->Tmp = Alloc(recSize);
    v->Page = Alloc(4096);
    PUCHAR rec = Alloc(recSize);
    PCSTR why = NULL;
    st = v->Tmp && v->Page && rec ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
    /* $MFT: its first record is where the boot sector says; its data says where the rest is */
    if (NT_SUCCESS(st)) st = FsRtlReadBytes(real, v->MftLcn << v->ClusterShift, rec, recSize);
    if (NT_SUCCESS(st) && (memcmp(rec, "FILE", 4) || !Unfixup(rec, recSize))) st = STATUS_FILE_CORRUPT_ERROR;
    if (NT_SUCCESS(st)) {
        RunsAdd(&v->Mft, 0, (LONGLONG)v->MftLcn, MAX(1u, recSize * 16 / cs));
        v->MftSize = 16ull * recSize;
        NT_DATA d;
        st = LoadData(v, 0, rec, AT_DATA, NULL, 0, &d);
        if (NT_SUCCESS(st) && d.Resident) { FreeData(&d); st = STATUS_FILE_CORRUPT_ERROR; }
        if (NT_SUCCESS(st)) { RunsFree(&v->Mft); v->Mft = d.Runs; v->MftSize = d.Size; d.Runs.R = NULL; FreeData(&d); }
    }
    if (NT_SUCCESS(st)) {
        NT_DATA d;
        st = LoadData(v, 0, rec, AT_BITMAP, NULL, 0, &d);
        if (NT_SUCCESS(st)) {
            v->MftBitmapBytes = (ULONG)MIN(d.Size, 0x10000000ull);
            if (d.Resident) { v->MftBitmapValue = d.Value; d.Value = NULL; }
            else { v->MftBitmap = d.Runs; d.Runs.R = NULL; }
            FreeData(&d);
        }
    }
    /* $Bitmap, $UpCase, $Volume */
    if (NT_SUCCESS(st)) st = ReadRecord(v, 6, rec);
    if (NT_SUCCESS(st)) {
        NT_DATA d;
        st = LoadData(v, 6, rec, AT_DATA, NULL, 0, &d);
        if (NT_SUCCESS(st)) { if (d.Resident) st = STATUS_FILE_CORRUPT_ERROR; else { v->Bitmap = d.Runs; d.Runs.R = NULL; } FreeData(&d); }
    }
    if (NT_SUCCESS(st) && NT_SUCCESS(ReadRecord(v, 10, rec))) {
        NT_DATA d;
        if (NT_SUCCESS(LoadData(v, 10, rec, AT_DATA, NULL, 0, &d))) {
            if (d.Size >= 0x20000 && (v->Up = Alloc(0x20000)) != NULL && !NT_SUCCESS(DataRead(v, &d, 0, (PUCHAR)v->Up, 0x20000))) {
                ExFreePool(v->Up);
                v->Up = NULL;
            }
            FreeData(&d);
        }
    }
    USHORT volFlags = 0;
    if (NT_SUCCESS(st)) st = ReadRecord(v, 3, rec);
    if (NT_SUCCESS(st)) {
        PUCHAR a = FindIn(v, rec, AT_VOLUME_NAME, NULL, 0);
        if (a && !a[8]) {
            ULONG n = MIN(*(PULONG)(a + 16) / 2, 32u);
            memcpy(v->Label, ResidentValue(a), n * 2);
            v->Label[n] = 0;
        }
        a = FindIn(v, rec, AT_VOLUME_INFO, NULL, 0);
        if (a && !a[8] && *(PULONG)(a + 16) >= 12) {
            PUCHAR i = ResidentValue(a);
            v->Major = i[8];
            v->Minor = i[9];
            volFlags = *(PUSHORT)(i + 10);
        }
        st = ReadRecord(v, MFT_ROOT, rec);
        if (NT_SUCCESS(st)) {
            PUCHAR si = FindIn(v, rec, AT_STANDARD, NULL, 0);
            if (si && !si[8]) v->Created.QuadPart = *(PLONGLONG)ResidentValue(si);
            if (!FindIn(v, rec, AT_INDEX_ROOT, I30, 4)) st = STATUS_FILE_CORRUPT_ERROR;
        }
    }
    if (rec) ExFreePool(rec);
    if (!NT_SUCCESS(st)) {
        DbgPrint("ntfs: %s: can't read this NTFS volume (%08x)\n", real->Description, st);
        RunsFree(&v->Mft); RunsFree(&v->MftBitmap); RunsFree(&v->Bitmap);
        if (v->MftBitmapValue) ExFreePool(v->MftBitmapValue);
        if (v->Up) ExFreePool(v->Up);
        if (v->Tmp) ExFreePool(v->Tmp);
        if (v->Page) ExFreePool(v->Page);
        IoDeleteDevice(vol);
        return STATUS_UNRECOGNIZED_VOLUME;
    }
    v->WasDirty = (volFlags & 1) != 0;
    v->Writable = CanWrite(v, volFlags, &why);
    if (!v->Writable && why) strncpy(v->WhyNot, why, sizeof(v->WhyNot) - 1);
    strcpy(vol->Description, "NTFS volume");
    vpb->DeviceObject = vol;
    vpb->Flags |= VPB_MOUNTED;
    memcpy(vpb->VolumeLabel, v->Label, MIN(sizeof(v->Label), sizeof(vpb->VolumeLabel)));
    DbgPrint("ntfs: mounted %s: NTFS %u.%u, %llu clusters of %u bytes, %u-byte records, label \"%S\"\n", real->Description, v->Major, v->Minor,
             v->TotalClusters, cs, recSize, v->Label);
    DbgPrint("ntfs: ");
    if (v->Writable) DbgPrint("%s can be written\n", real->Description);
    else DbgPrint("%s stays read-only: %s\n", real->Description, why);
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------ create */
static NTSTATUS Publish(PNT_VCB v, PNT_FCB Parent, PCWSTR Name, ULONG Len, BOOLEAN Directory, ULONG Attributes, PNT_FCB Out);

static VOID RootFcb(PNT_VCB v, PNT_FCB f, PUCHAR Rec)
{
    memset(f, 0, sizeof(*f));
    LoadFcb(v, MFT_ROOT, f, Rec);
    f->Record = MFT_ROOT;
    f->Directory = f->Root = TRUE;
    f->ParentRef = REF(MFT_ROOT, f->Seq);
}

/* a name of a directory entry: what the FCB remembers to find it in its folder again */
static VOID FcbName(PNT_FCB f, PUCHAR Key)
{
    f->NameLen = Key[64];
    memcpy(f->Name, Key + 66, f->NameLen * 2);
    f->Name[f->NameLen] = 0;
    f->Namespace = Key[65];
    f->ParentRef = *(PULONGLONG)Key;
}

static NTSTATUS NtCreate(PNT_VCB v, PIRP Irp, PIO_STACK_LOCATION sp)
{
    PFILE_OBJECT fo = sp->FileObject;
    ULONG disp = sp->Parameters.Create.Options >> 24, opts = sp->Parameters.Create.Options & 0xFFFFFF;
    BOOLEAN wantDir = (opts & FILE_DIRECTORY_FILE) != 0;
    PUCHAR rec = Alloc(v->RecordSize), key = Alloc(600);
    PNT_FCB cur = Alloc(sizeof(NT_FCB));
    if (!rec || !key || !cur) { if (rec) ExFreePool(rec); if (key) ExFreePool(key); if (cur) ExFreePool(cur); return STATUS_INSUFFICIENT_RESOURCES; }
    RootFcb(v, cur, rec);
    PCWSTR path = fo->FileName.Buffer, comp;
    ULONG n;
    ULONG_PTR info = FILE_OPENED;
    NTSTATUS st = STATUS_SUCCESS;
    while ((n = FsRtlNextComponent(&path, &comp)) != 0) {
        if (!cur->Directory) { st = STATUS_OBJECT_PATH_NOT_FOUND; goto out; }
        BOOLEAN last = *path == 0 || (path[0] == '\\' && path[1] == 0);
        ULONGLONG ref;
        st = Lookup(v, cur->Record, comp, n, &ref, key);
        if (st == STATUS_OBJECT_NAME_NOT_FOUND) {
            if (!last) { st = STATUS_OBJECT_PATH_NOT_FOUND; goto out; }
            if (disp == FILE_OPEN || disp == FILE_OVERWRITE) goto out;
            if (!ValidName(comp, n)) { st = STATUS_OBJECT_NAME_INVALID; goto out; }
            st = Begin(v);
            if (!NT_SUCCESS(st)) goto out;
            NT_FCB parent = *cur;
            st = Publish(v, &parent, comp, n, wantDir, sp->Parameters.Create.FileAttributes, cur);
            if (!NT_SUCCESS(st)) goto out;
            info = FILE_CREATED;
            break;
        }
        if (!NT_SUCCESS(st)) goto out;
        if (REF_RECORD(ref) < 16 && REF_RECORD(ref) != MFT_ROOT) { st = STATUS_ACCESS_DENIED; goto out; }   /* $MFT and the others */
        NT_FCB next;
        memset(&next, 0, sizeof(next));
        st = LoadFcb(v, REF_RECORD(ref), &next, rec);
        if (!NT_SUCCESS(st)) goto out;
        FcbName(&next, key);
        *cur = next;
        if (last && disp != FILE_OPEN && disp != FILE_OPEN_IF) {
            if (disp == FILE_CREATE) { st = STATUS_OBJECT_NAME_COLLISION; goto out; }
            if (cur->Directory) { st = STATUS_FILE_IS_A_DIRECTORY; goto out; }
            if (cur->Attr & FILE_ATTRIBUTE_READONLY) { st = STATUS_ACCESS_DENIED; goto out; }
            st = Begin(v);
            if (!NT_SUCCESS(st)) goto out;
            if (!CanChange(v, rec)) { st = STATUS_ACCESS_DENIED; goto out; }
            st = SetSize(v, cur, rec, 0);
            if (NT_SUCCESS(st)) { Touch(cur, TRUE); PutSi(v, rec, cur); st = WriteRecord(v, cur->Record, rec); }
            if (NT_SUCCESS(st)) IndexUpdate(v, REF_RECORD(cur->ParentRef), cur);
            if (!NT_SUCCESS(st)) goto out;
            info = FILE_OVERWRITTEN;
        }
    }
    st = STATUS_SUCCESS;
    if (wantDir && !cur->Directory) { st = STATUS_NOT_A_DIRECTORY; goto out; }
    if ((opts & FILE_NON_DIRECTORY_FILE) && cur->Directory) { st = STATUS_FILE_IS_A_DIRECTORY; goto out; }
    PNT_CCB ccb = Alloc(sizeof(NT_CCB));
    if (!ccb) { st = STATUS_INSUFFICIENT_RESOURCES; goto out; }
    fo->FsContext = cur;
    fo->FsContext2 = ccb;
    cur = NULL;
    Irp->IoStatus.Information = info;
out:
    if (cur) ExFreePool(cur);
    ExFreePool(rec);
    ExFreePool(key);
    return st;
}

/* a new file or folder: its record, then its name in the parent's index */
static NTSTATUS Publish(PNT_VCB v, PNT_FCB Parent, PCWSTR Name, ULONG Len, BOOLEAN Directory, ULONG Attributes, PNT_FCB Out)
{
    PUCHAR rec = Alloc(v->RecordSize), prec = Alloc(v->RecordSize), fn = Alloc(600);
    NTSTATUS st = rec && prec && fn ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
    ULONG n = 0, security = 0;
    if (NT_SUCCESS(st)) st = ReadRecord(v, Parent->Record, prec);
    if (NT_SUCCESS(st)) {
        PUCHAR si = FindIn(v, prec, AT_STANDARD, NULL, 0);
        if (si && !si[8] && *(PULONG)(si + 16) >= 72) security = *(PULONG)(ResidentValue(si) + 0x34);
        st = NewRecord(v, Directory, &n, rec);
    }
    if (!NT_SUCCESS(st)) goto out;
    memset(Out, 0, sizeof(*Out));
    Out->Record = n;
    Out->Seq = *(PUSHORT)(rec + 16);
    Out->Directory = Directory;
    Out->Attr = Directory ? 0 : ((Attributes & 0x27) | FILE_ATTRIBUTE_ARCHIVE);
    Touch(Out, TRUE);
    Out->Times[0] = Out->Times[1];
    Out->ParentRef = REF(Parent->Record, Parent->Seq);
    Out->NameLen = Len;
    memcpy(Out->Name, Name, Len * 2);
    Out->Namespace = Is83(Name, Len) ? NS_BOTH : NS_WIN32;
    UCHAR si[72];
    memset(si, 0, sizeof(si));
    memcpy(si, Out->Times, 32);
    *(PULONG)(si + 32) = Out->Attr;
    *(PULONG)(si + 0x34) = security;
    ULONG fl = BuildFileName(fn, Out->ParentRef, Out, Name, Len, Out->Namespace);
    BOOLEAN ok = AddResident(v, rec, AT_STANDARD, NULL, 0, si, v->Major >= 3 ? 72 : 48) &&
                 AddResident(v, rec, AT_FILE_NAME, NULL, 0, fn, fl);
    if (ok && Directory) {
        UCHAR root[48];
        memset(root, 0, sizeof(root));
        *(PULONG)root = AT_FILE_NAME;
        *(PULONG)(root + 4) = 1;                               /* by file name */
        *(PULONG)(root + 8) = v->IndexBlockSize;
        root[12] = (UCHAR)(v->IndexBlockSize >= v->ClusterSize ? v->IndexBlockSize / v->ClusterSize : v->IndexBlockSize / 512);
        *(PULONG)(root + 16) = 16;
        *(PULONG)(root + 20) = 32;
        *(PULONG)(root + 24) = 32;
        *(PUSHORT)(root + 32 + 8) = 16;
        *(PUSHORT)(root + 32 + 12) = IE_LAST;
        ok = AddResident(v, rec, AT_INDEX_ROOT, I30, 4, root, 48) != NULL;
    } else if (ok) ok = AddResident(v, rec, AT_DATA, NULL, 0, NULL, 0) != NULL;
    if (!ok) { st = STATUS_DISK_FULL; FreeRecordBit(v, n); goto out; }
    st = WriteRecord(v, n, rec);
    if (NT_SUCCESS(st)) {
        NT_IDX x;
        st = IdxOpen(v, Parent->Record, &x);
        if (NT_SUCCESS(st)) {
            if (!CanChange(v, x.Rec)) st = STATUS_ACCESS_DENIED;
            else st = IndexAdd(v, &x, fn, fl, REF(n, Out->Seq));
            IdxClose(&x);
        }
    }
    if (!NT_SUCCESS(st)) {
        /* the record goes again: nothing points at it */
        *(PUSHORT)(rec + 22) = 0;
        *(PUSHORT)(rec + 16) = (USHORT)(Out->Seq + 1 ? Out->Seq + 1 : 1);
        WriteRecord(v, n, rec);
        FreeRecordBit(v, n);
    }
out:
    if (rec) ExFreePool(rec);
    if (prec) ExFreePool(prec);
    if (fn) ExFreePool(fn);
    End(v);
    return st;
}

/* ------------------------------------------------------------ delete, rename */
/* the other names of a file (hard links, its DOS name) */
static ULONG OtherLinks(PNT_VCB v, PUCHAR Rec, PNT_FCB f, PUCHAR DosKey)
{
    ULONG others = 0;
    for (PUCHAR a = FirstAttr(Rec); a; a = NextAttr(v, Rec, a)) {
        if (*(PULONG)a != AT_FILE_NAME || a[8]) continue;
        PUCHAR k = ResidentValue(a);
        if (k[65] == NS_DOS) { if (DosKey) memcpy(DosKey, k, 66 + k[64] * 2); continue; }
        if (*(PULONGLONG)k == f->ParentRef && NameCompare(v, (PCWSTR)(k + 66), k[64], f->Name, f->NameLen) == 0) continue;
        others++;
    }
    return others;
}

/* take a FILE_NAME out of the record: the one in this folder with this name (or the DOS one) */
static VOID RemoveName(PNT_VCB v, PUCHAR Rec, ULONGLONG Parent, PCWSTR Name, ULONG Len, BOOLEAN Dos)
{
    for (PUCHAR a = FirstAttr(Rec); a; a = NextAttr(v, Rec, a)) {
        if (*(PULONG)a != AT_FILE_NAME || a[8]) continue;
        PUCHAR k = ResidentValue(a);
        if (REF_RECORD(*(PULONGLONG)k) != REF_RECORD(Parent)) continue;
        if (Dos ? k[65] == NS_DOS : (k[65] != NS_DOS && !NameCompare(v, (PCWSTR)(k + 66), k[64], Name, Len))) { RemoveAttr(Rec, a); return; }
    }
}

static NTSTATUS DeleteEntry(PNT_VCB v, PNT_FCB f)
{
    PUCHAR rec = Alloc(v->RecordSize), dos = Alloc(600);
    NTSTATUS st = rec && dos ? ReadRecord(v, f->Record, rec) : STATUS_INSUFFICIENT_RESOURCES;
    if (NT_SUCCESS(st) && !CanChange(v, rec)) st = STATUS_ACCESS_DENIED;
    if (!NT_SUCCESS(st)) goto out;
    if (f->Directory) {
        NT_IDX x;
        st = IdxOpen(v, f->Record, &x);
        if (NT_SUCCESS(st)) {
            PUCHAR hdr = RootHeader(v, &x);
            BOOLEAN empty = hdr && (*(PUSHORT)(Entries(hdr) + 12) & IE_LAST);
            if (empty && (*(PUSHORT)(Entries(hdr) + 12) & IE_SUBNODE)) {
                /* blocks, possibly empty ones */
                LONGLONG vcn = SubVcn(Entries(hdr));
                for (ULONG d = 1; d < MAX_DEPTH && empty; d++) {
                    if (!NT_SUCCESS(LoadBlock(v, &x, vcn, x.Level[d]))) { empty = FALSE; break; }
                    PUCHAR e = Entries(BlockHeader(x.Level[d]));
                    if (!(*(PUSHORT)(e + 12) & IE_LAST)) empty = FALSE;
                    else if (*(PUSHORT)(e + 12) & IE_SUBNODE) vcn = SubVcn(e);
                    else break;
                }
            }
            if (!empty) st = STATUS_DIRECTORY_NOT_EMPTY;
            IdxClose(&x);
        }
        if (!NT_SUCCESS(st)) goto out;
    }
    dos[64] = 0;
    BOOLEAN hasDos = FALSE;
    ULONG others = OtherLinks(v, rec, f, dos);
    hasDos = dos[64] != 0 && f->Namespace == NS_WIN32;
    /* out of the folder's index first */
    NT_IDX x;
    st = IdxOpen(v, REF_RECORD(f->ParentRef), &x);
    if (NT_SUCCESS(st)) {
        if (!CanChange(v, x.Rec)) st = STATUS_ACCESS_DENIED;
        else st = IndexRemove(v, &x, f->Name, f->NameLen, REF(f->Record, f->Seq));
        if (NT_SUCCESS(st) && hasDos && !others) IndexRemoveNs(v, &x, (PCWSTR)(dos + 66), dos[64], REF(f->Record, f->Seq), TRUE, FALSE);
        IdxClose(&x);
    }
    if (!NT_SUCCESS(st)) goto out;
    if (others) {
        /* a hard link goes; the file stays under its other names */
        RemoveName(v, rec, f->ParentRef, f->Name, f->NameLen, FALSE);
        (*(PUSHORT)(rec + 18))--;
        st = WriteRecord(v, f->Record, rec);
        goto out;
    }
    /* the clusters of its attributes, then the record */
    for (PUCHAR a = FirstAttr(rec); a; a = NextAttr(v, rec, a)) {
        if (!a[8]) continue;
        RUNS r = { 0 };
        if (NT_SUCCESS(RunsDecode(a, &r))) FreeClusters(v, &r, 0);
        RunsFree(&r);
    }
    *(PUSHORT)(rec + 22) &= ~(REC_IN_USE);
    USHORT seq = (USHORT)(*(PUSHORT)(rec + 16) + 1);
    *(PUSHORT)(rec + 16) = seq ? seq : 1;
    st = WriteRecord(v, f->Record, rec);
    if (NT_SUCCESS(st)) FreeRecordBit(v, f->Record);
out:
    if (rec) ExFreePool(rec);
    if (dos) ExFreePool(dos);
    End(v);
    return st;
}

static NTSTATUS RenameFile(PNT_VCB v, PNT_FCB f, PNT_FCB Target, PCWSTR Name, ULONG Len)
{
    PUCHAR rec = Alloc(v->RecordSize), fn = Alloc(600), dos = Alloc(600);
    NTSTATUS st = rec && fn && dos ? ReadRecord(v, f->Record, rec) : STATUS_INSUFFICIENT_RESOURCES;
    if (NT_SUCCESS(st) && !CanChange(v, rec)) st = STATUS_ACCESS_DENIED;
    if (!NT_SUCCESS(st)) goto out;
    ULONGLONG newParent = REF(Target->Record, Target->Seq);
    UCHAR ns = Is83(Name, Len) ? NS_BOTH : NS_WIN32;
    ULONG fl = BuildFileName(fn, newParent, f, Name, Len, ns);
    /* the new name into the target's index first: a failure leaves the file where it was */
    NT_IDX x;
    st = IdxOpen(v, Target->Record, &x);
    if (NT_SUCCESS(st)) {
        st = CanChange(v, x.Rec) ? IndexAdd(v, &x, fn, fl, REF(f->Record, f->Seq)) : STATUS_ACCESS_DENIED;
        IdxClose(&x);
    }
    if (!NT_SUCCESS(st)) goto out;
    dos[64] = 0;
    OtherLinks(v, rec, f, dos);
    BOOLEAN hadDos = dos[64] && f->Namespace == NS_WIN32;
    st = IdxOpen(v, REF_RECORD(f->ParentRef), &x);
    if (NT_SUCCESS(st)) {
        st = IndexRemove(v, &x, f->Name, f->NameLen, REF(f->Record, f->Seq));
        if (NT_SUCCESS(st) && hadDos) IndexRemoveNs(v, &x, (PCWSTR)(dos + 66), dos[64], REF(f->Record, f->Seq), TRUE, FALSE);
        IdxClose(&x);
    }
    if (!NT_SUCCESS(st)) {
        /* the old name couldn't go: take the new one out again */
        if (NT_SUCCESS(IdxOpen(v, Target->Record, &x))) { IndexRemove(v, &x, Name, Len, REF(f->Record, f->Seq)); IdxClose(&x); }
        goto out;
    }
    RemoveName(v, rec, f->ParentRef, f->Name, f->NameLen, FALSE);
    if (hadDos) RemoveName(v, rec, f->ParentRef, NULL, 0, TRUE);
    if (!AddResident(v, rec, AT_FILE_NAME, NULL, 0, fn, fl)) st = STATUS_DISK_FULL;
    Touch(f, FALSE);
    PutSi(v, rec, f);
    if (NT_SUCCESS(st)) st = WriteRecord(v, f->Record, rec);
    if (NT_SUCCESS(st)) {
        f->ParentRef = newParent;
        f->NameLen = Len;
        memcpy(f->Name, Name, Len * 2);
        f->Name[Len] = 0;
        f->Namespace = ns;
    }
out:
    if (rec) ExFreePool(rec);
    if (fn) ExFreePool(fn);
    if (dos) ExFreePool(dos);
    End(v);
    return st;
}

/* ------------------------------------------------------------ requests */
static NTSTATUS NtRead(PNT_VCB v, PIRP Irp, PIO_STACK_LOCATION sp, PULONG_PTR Info)
{
    PNT_FCB f = sp->FileObject->FsContext;
    if (f->Directory) return STATUS_FILE_IS_A_DIRECTORY;
    PUCHAR rec = Alloc(v->RecordSize);
    if (!rec) return STATUS_INSUFFICIENT_RESOURCES;
    NT_DATA d;
    NTSTATUS st = ReadRecord(v, f->Record, rec);
    if (NT_SUCCESS(st)) st = LoadData(v, f->Record, rec, AT_DATA, NULL, 0, &d);
    ExFreePool(rec);
    if (!NT_SUCCESS(st)) return st;
    ULONGLONG off = (ULONGLONG)sp->Parameters.Read.ByteOffset.QuadPart;
    ULONG len = sp->Parameters.Read.Length;
    if (d.Flags & (AF_COMPRESSED | AF_ENCRYPTED)) st = STATUS_ACCESS_DENIED;          /* compressed or encrypted on Windows */
    else if (off >= d.Size) st = STATUS_END_OF_FILE;
    else {
        if (off + len > d.Size) len = (ULONG)(d.Size - off);
        st = DataRead(v, &d, off, Irp->SystemBuffer, len);
        if (NT_SUCCESS(st)) *Info = len;
    }
    FreeData(&d);
    return st;
}

static NTSTATUS NtWrite(PNT_VCB v, PIRP Irp, PIO_STACK_LOCATION sp, PULONG_PTR Info)
{
    PNT_FCB f = sp->FileObject->FsContext;
    if (f->Directory) return STATUS_FILE_IS_A_DIRECTORY;
    if (f->Deleted) return STATUS_INVALID_PARAMETER;
    NTSTATUS st = Begin(v);
    if (!NT_SUCCESS(st)) return st;
    ULONG len = sp->Parameters.Write.Length;
    if (!len) return STATUS_SUCCESS;
    ULONGLONG oldSize = f->Size;
    st = NtWriteData(v, f, (ULONGLONG)sp->Parameters.Write.ByteOffset.QuadPart, Irp->SystemBuffer, len);
    if (NT_SUCCESS(st)) {
        *Info = len;
        if (f->Size != oldSize) IndexUpdate(v, REF_RECORD(f->ParentRef), f);
    }
    End(v);
    return st;
}

typedef struct { FSRTL_DIR_BUILDER *B; ULONG Skip, Seen; BOOLEAN Single, Full; PNT_VCB V; } DIR_WALK;

static BOOLEAN DirVisit(PUCHAR e, PVOID Ctx)
{
    DIR_WALK *w = Ctx;
    PUCHAR k = e + 16;
    if (*(PUSHORT)(e + 10) < 66 || k[65] == NS_DOS) return TRUE;
    ULONG rec = REF_RECORD(*(PULONGLONG)e);
    if (rec < 16) return TRUE;                                 /* $MFT, $Bitmap, the root's "." */
    if (w->Seen++ < w->Skip) return TRUE;
    ULONG flags = *(PULONG)(k + 56);
    ULONG attr = (flags & 0x37A7) | ((flags & DUP_DIRECTORY) ? FILE_ATTRIBUTE_DIRECTORY : 0);
    LARGE_INTEGER ct, wt, at;
    ct.QuadPart = *(PLONGLONG)(k + 8);
    wt.QuadPart = *(PLONGLONG)(k + 16);
    at.QuadPart = *(PLONGLONG)(k + 32);
    BOOLEAN dir = (flags & DUP_DIRECTORY) != 0;
    if (!FsRtlAddDirEntry(w->B, (PCWSTR)(k + 66), k[64], attr, dir ? 0 : *(PULONGLONG)(k + 48), dir ? 0 : *(PULONGLONG)(k + 40), ct, wt, at, rec)) {
        w->Seen--;
        w->Full = TRUE;
        return FALSE;
    }
    return !w->Single;
}

static NTSTATUS NtQueryDirectory(PNT_VCB v, PIRP Irp, PIO_STACK_LOCATION sp, PULONG_PTR Info)
{
    PNT_FCB f = sp->FileObject->FsContext;
    PNT_CCB c = sp->FileObject->FsContext2;
    if (!f->Directory) return STATUS_NOT_A_DIRECTORY;
    if (sp->Parameters.QueryDirectory.RestartScan) c->Skip = 0;
    FSRTL_DIR_BUILDER b = { Irp->UserBuffer, sp->Parameters.QueryDirectory.Length, 0, NULL, 0 };
    NT_IDX x;
    NTSTATUS st = IdxOpen(v, f->Record, &x);
    if (!NT_SUCCESS(st)) return st;
    DIR_WALK w = { &b, c->Skip, 0, sp->Parameters.QueryDirectory.ReturnSingleEntry, FALSE, v };
    BOOLEAN stop = FALSE;
    PUCHAR hdr = RootHeader(v, &x);
    st = hdr ? WalkNode(v, &x, hdr, 0, DirVisit, &w, &stop) : STATUS_FILE_CORRUPT_ERROR;
    IdxClose(&x);
    if (!NT_SUCCESS(st)) return st;
    c->Skip = MAX(c->Skip, w.Seen);
    if (w.Full && !b.Count) return STATUS_BUFFER_OVERFLOW;
    *Info = b.Used;
    return b.Count ? STATUS_SUCCESS : STATUS_NO_MORE_FILES;
}

static NTSTATUS NtQueryInfo(PNT_VCB v, PIRP Irp, PIO_STACK_LOCATION sp, PULONG_PTR Info)
{
    PNT_FCB f = sp->FileObject->FsContext;
    ULONG len = sp->Parameters.QueryFile.Length;
    UNREFERENCED_PARAMETER(v);
    switch (sp->Parameters.QueryFile.FileInformationClass) {
    case FileBasicInformation: {
        if (len < sizeof(FILE_BASIC_INFORMATION)) return STATUS_BUFFER_TOO_SMALL;
        FILE_BASIC_INFORMATION *b = Irp->UserBuffer;
        b->CreationTime.QuadPart = f->Times[0];
        b->LastWriteTime.QuadPart = f->Times[1];
        b->ChangeTime.QuadPart = f->Times[2];
        b->LastAccessTime.QuadPart = f->Times[3];
        b->FileAttributes = (f->Attr & 0x37A7) | (f->Directory ? FILE_ATTRIBUTE_DIRECTORY : 0);
        if (!b->FileAttributes) b->FileAttributes = FILE_ATTRIBUTE_NORMAL;
        *Info = sizeof(*b);
        return STATUS_SUCCESS;
    }
    case FileStandardInformation: {
        if (len < sizeof(FILE_STANDARD_INFORMATION)) return STATUS_BUFFER_TOO_SMALL;
        FILE_STANDARD_INFORMATION *s = Irp->UserBuffer;
        s->EndOfFile.QuadPart = f->Directory ? 0 : (LONGLONG)f->Size;
        s->AllocationSize.QuadPart = (LONGLONG)f->Alloc;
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

static NTSTATUS NtSetInfo(PNT_VCB v, PIRP Irp, PIO_STACK_LOCATION sp)
{
    PNT_FCB f = sp->FileObject->FsContext;
    if (f->Root) return STATUS_ACCESS_DENIED;
    if (f->Deleted) return STATUS_INVALID_PARAMETER;
    NTSTATUS st = Begin(v);
    if (!NT_SUCCESS(st)) return st;
    switch (sp->Parameters.SetFile.FileInformationClass) {
    case FileDispositionInformation: {
        FILE_DISPOSITION_INFORMATION *d = Irp->SystemBuffer;
        if (!d->DeleteFile) return STATUS_SUCCESS;
        if (f->Attr & FILE_ATTRIBUTE_READONLY) return STATUS_CANNOT_DELETE;
        st = DeleteEntry(v, f);
        if (NT_SUCCESS(st)) f->Deleted = TRUE;
        return st;
    }
    case FileRenameInformation: {
        FILE_RENAME_INFORMATION *r = Irp->SystemBuffer;
        PCWSTR name = r->FileName;
        ULONG total = r->FileNameLength / 2, len = total;
        for (ULONG i = 0; i < total; i++)
            if (r->FileName[i] == '\\') { name = &r->FileName[i + 1]; len = total - i - 1; }
        if (!ValidName(name, len)) return STATUS_OBJECT_NAME_INVALID;
        NT_FCB target;
        PUCHAR rec = Alloc(v->RecordSize);
        if (!rec) return STATUS_INSUFFICIENT_RESOURCES;
        memset(&target, 0, sizeof(target));
        st = LoadFcb(v, REF_RECORD(f->ParentRef), &target, rec);
        if (NT_SUCCESS(st) && name != r->FileName && r->FileName[0] == '\\') {
            /* "\Dir\Sub\Name": into another folder of this volume */
            RootFcb(v, &target, rec);
            WCHAR dir[260];
            ULONG dl = (ULONG)(name - r->FileName);
            if (dl >= ARRAYSIZE(dir)) st = STATUS_OBJECT_NAME_INVALID;
            else {
                memcpy(dir, r->FileName, dl * 2);
                dir[dl] = 0;
                PCWSTR p = dir, comp;
                ULONG n;
                while (NT_SUCCESS(st) && (n = FsRtlNextComponent(&p, &comp)) != 0) {
                    ULONGLONG ref;
                    st = Lookup(v, target.Record, comp, n, &ref, NULL);
                    if (NT_SUCCESS(st)) st = LoadFcb(v, REF_RECORD(ref), &target, rec);
                    if (NT_SUCCESS(st) && !target.Directory) st = STATUS_OBJECT_PATH_NOT_FOUND;
                    if (NT_SUCCESS(st) && f->Directory && target.Record == f->Record) st = STATUS_INVALID_PARAMETER;
                    if (!NT_SUCCESS(st) && st != STATUS_INVALID_PARAMETER) st = STATUS_OBJECT_PATH_NOT_FOUND;
                }
            }
        }
        ExFreePool(rec);
        if (!NT_SUCCESS(st)) return st;
        ULONGLONG existing;
        if (NT_SUCCESS(Lookup(v, target.Record, name, len, &existing, NULL))) {
            if (REF_RECORD(existing) != f->Record) return STATUS_OBJECT_NAME_COLLISION;
            if (target.Record == REF_RECORD(f->ParentRef) && len == f->NameLen && !memcmp(name, f->Name, len * 2)) return STATUS_SUCCESS;
            if (target.Record == REF_RECORD(f->ParentRef)) {
                /* only the case changes: out and in again under the new spelling */
                return RenameFile(v, f, &target, name, len) == STATUS_OBJECT_NAME_COLLISION ? STATUS_NOT_SUPPORTED : STATUS_SUCCESS;
            }
        }
        return RenameFile(v, f, &target, name, len);
    }
    case FileEndOfFileInformation: {
        if (f->Directory) return STATUS_INVALID_PARAMETER;
        ULONGLONG size = (ULONGLONG)((FILE_END_OF_FILE_INFORMATION *)Irp->SystemBuffer)->EndOfFile.QuadPart;
        PUCHAR rec = Alloc(v->RecordSize);
        if (!rec) return STATUS_INSUFFICIENT_RESOURCES;
        st = ReadRecord(v, f->Record, rec);
        if (NT_SUCCESS(st) && !CanChange(v, rec)) st = STATUS_ACCESS_DENIED;
        if (NT_SUCCESS(st)) st = SetSize(v, f, rec, size);
        if (NT_SUCCESS(st)) { Touch(f, TRUE); PutSi(v, rec, f); st = WriteRecord(v, f->Record, rec); }
        ExFreePool(rec);
        if (NT_SUCCESS(st)) IndexUpdate(v, REF_RECORD(f->ParentRef), f);
        End(v);
        return st;
    }
    case FileBasicInformation: {
        FILE_BASIC_INFORMATION *b = Irp->SystemBuffer;
        PUCHAR rec = Alloc(v->RecordSize);
        if (!rec) return STATUS_INSUFFICIENT_RESOURCES;
        st = ReadRecord(v, f->Record, rec);
        if (NT_SUCCESS(st)) {
            if (b->FileAttributes) f->Attr = (f->Attr & ~0x27u) | (b->FileAttributes & 0x27);
            if (b->CreationTime.QuadPart > 0) f->Times[0] = b->CreationTime.QuadPart;
            if (b->LastWriteTime.QuadPart > 0) f->Times[1] = b->LastWriteTime.QuadPart;
            if (b->LastAccessTime.QuadPart > 0) f->Times[3] = b->LastAccessTime.QuadPart;
            PutSi(v, rec, f);
            st = WriteRecord(v, f->Record, rec);
        }
        ExFreePool(rec);
        if (NT_SUCCESS(st)) IndexUpdate(v, REF_RECORD(f->ParentRef), f);
        End(v);
        return st;
    }
    default:
        return STATUS_INVALID_PARAMETER;
    }
}

static NTSTATUS NtQueryVolume(PNT_VCB v, PIRP Irp, PIO_STACK_LOCATION sp, PULONG_PTR Info)
{
    ULONG len = sp->Parameters.QueryVolume.Length;
    switch (sp->Parameters.QueryVolume.FsInformationClass) {
    case FileFsVolumeInformation: {
        if (len < sizeof(FILE_FS_VOLUME_INFORMATION)) return STATUS_BUFFER_TOO_SMALL;
        FILE_FS_VOLUME_INFORMATION *f = Irp->UserBuffer;
        memset(f, 0, sizeof(*f));
        f->VolumeCreationTime = v->Created;
        f->VolumeSerialNumber = v->Serial;
        f->VolumeLabelLength = (ULONG)MIN(wcslen(v->Label) * 2, sizeof(f->VolumeLabel));
        memcpy(f->VolumeLabel, v->Label, f->VolumeLabelLength);
        *Info = sizeof(*f);
        return STATUS_SUCCESS;
    }
    case FileFsSizeInformation: {
        if (len < sizeof(FILE_FS_SIZE_INFORMATION)) return STATUS_BUFFER_TOO_SMALL;
        if (v->FreeClusters == ~0ull) {
            /* counted once, the first time anybody asks */
            ULONGLONG used = 0, bytes = (v->TotalClusters + 7) / 8;
            PUCHAR buf = Alloc(0x10000);
            NTSTATUS st = buf ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
            for (ULONGLONG o = 0; o < bytes && NT_SUCCESS(st); o += 0x10000) {
                ULONG n = (ULONG)MIN(bytes - o, 0x10000ull);
                st = StreamRead(v, &v->Bitmap, o, buf, n);
                for (ULONG i = 0; NT_SUCCESS(st) && i < n; i++) {
                    UCHAR b = buf[i];
                    if (o + i == bytes - 1 && (v->TotalClusters & 7)) b &= (UCHAR)((1u << (v->TotalClusters & 7)) - 1);
                    while (b) { used += b & 1; b >>= 1; }
                }
            }
            if (buf) ExFreePool(buf);
            if (NT_SUCCESS(st)) v->FreeClusters = v->TotalClusters - used;
        }
        FILE_FS_SIZE_INFORMATION *f = Irp->UserBuffer;
        f->TotalAllocationUnits.QuadPart = (LONGLONG)v->TotalClusters;
        f->AvailableAllocationUnits.QuadPart = v->FreeClusters == ~0ull ? 0 : (LONGLONG)v->FreeClusters;
        f->BytesPerSector = v->SectorSize;
        f->SectorsPerAllocationUnit = v->ClusterSize / v->SectorSize;
        *Info = sizeof(*f);
        return STATUS_SUCCESS;
    }
    case FileFsAttributeInformation: {
        if (len < sizeof(FILE_FS_ATTRIBUTE_INFORMATION)) return STATUS_BUFFER_TOO_SMALL;
        FILE_FS_ATTRIBUTE_INFORMATION *f = Irp->UserBuffer;
        memset(f, 0, sizeof(*f));
        f->FileSystemAttributes = FILE_CASE_PRESERVED_NAMES | FILE_UNICODE_ON_DISK | (v->Writable ? 0 : FILE_READ_ONLY_VOLUME);
        f->MaximumComponentNameLength = 255;
        f->FileSystemNameLength = 8;
        memcpy(f->FileSystemName, L"NTFS", 8);
        *Info = sizeof(*f);
        return STATUS_SUCCESS;
    }
    default:
        return STATUS_INVALID_PARAMETER;
    }
}

static NTSTATUS NtFsControl(PNT_VCB v, PIRP Irp, PIO_STACK_LOCATION sp, PULONG_PTR Info)
{
    switch (sp->Parameters.FileSystemControl.FsControlCode) {
    case FSCTL_APEX_IS_DIRTY:
        if (sp->Parameters.FileSystemControl.OutputBufferLength < sizeof(BOOLEAN) || !Irp->SystemBuffer) return STATUS_INVALID_PARAMETER;
        *(PBOOLEAN)Irp->SystemBuffer = FALSE;                  /* Windows checks NTFS itself */
        *Info = sizeof(BOOLEAN);
        return STATUS_SUCCESS;
    case FSCTL_APEX_MARK_CLEAN:
        return v->Marked ? SetVolumeDirty(v, FALSE) : STATUS_SUCCESS;
    default:
        return STATUS_INVALID_DEVICE_REQUEST;
    }
}

static NTSTATUS NtDispatch(PDEVICE_OBJECT Dev, PIRP Irp)
{
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    if (!Dev->DeviceExtension) {
        if (sp->MajorFunction == IRP_MJ_FILE_SYSTEM_CONTROL && sp->MinorFunction == IRP_MN_MOUNT_VOLUME)
            return FsRtlComplete(Irp, NtMount(sp), 0);
        return FsRtlComplete(Irp, STATUS_INVALID_DEVICE_REQUEST, 0);
    }
    PNT_VCB v = Dev->DeviceExtension;
    ULONG_PTR info = 0;
    NTSTATUS st;
    ExAcquireFastMutex(&v->Lock);
    switch (sp->MajorFunction) {
    case IRP_MJ_CREATE: st = NtCreate(v, Irp, sp); info = Irp->IoStatus.Information; break;
    case IRP_MJ_CLEANUP: case IRP_MJ_FLUSH_BUFFERS: st = STATUS_SUCCESS; break;
    case IRP_MJ_CLOSE:
        if (sp->FileObject->FsContext) ExFreePool(sp->FileObject->FsContext);
        if (sp->FileObject->FsContext2) ExFreePool(sp->FileObject->FsContext2);
        sp->FileObject->FsContext = sp->FileObject->FsContext2 = NULL;
        st = STATUS_SUCCESS;
        break;
    case IRP_MJ_READ: st = NtRead(v, Irp, sp, &info); break;
    case IRP_MJ_WRITE: st = NtWrite(v, Irp, sp, &info); break;
    case IRP_MJ_DIRECTORY_CONTROL: st = NtQueryDirectory(v, Irp, sp, &info); break;
    case IRP_MJ_QUERY_INFORMATION: st = NtQueryInfo(v, Irp, sp, &info); break;
    case IRP_MJ_SET_INFORMATION: st = NtSetInfo(v, Irp, sp); break;
    case IRP_MJ_QUERY_VOLUME_INFORMATION: st = NtQueryVolume(v, Irp, sp, &info); break;
    case IRP_MJ_FILE_SYSTEM_CONTROL: st = NtFsControl(v, Irp, sp, &info); break;
    default: st = STATUS_INVALID_DEVICE_REQUEST; break;
    }
    ExReleaseFastMutex(&v->Lock);
    return FsRtlComplete(Irp, st, info);
}

NTSTATUS NtfsDriverEntry(PDRIVER_OBJECT Drv, PUNICODE_STRING Reg)
{
    UNREFERENCED_PARAMETER(Reg);
    NtDriver = Drv;
    PDEVICE_OBJECT ctl;
    NTSTATUS st = IoCreateDevice(Drv, 0, L"\\Device\\Ntfs", FILE_DEVICE_DISK_FILE_SYSTEM, 0, FALSE, &ctl);
    if (!NT_SUCCESS(st)) return st;
    strcpy(ctl->Description, "NTFS file system");
    for (int i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++) Drv->MajorFunction[i] = NtDispatch;
    return IoRegisterFileSystem(ctl);
}
