/*
 * vboxsf.c - VirtualBox shared folders as drive letters (part of Apex Guest Additions).
 *
 * Each folder shared with the VM (Devices > Shared Folders in VirtualBox) becomes a
 * drive: the file system below turns the I/O manager's requests into calls to the
 * host's VBoxSharedFolders service over HGCM (drivers/input/vboxguest.c). Paths go
 * as UTF-16 with '\' between components, relative to the share.
 */
#include "../../fs/fsrtl.h"
#include "ga.h"

#define SHFL_FN_QUERY_MAPPINGS  1
#define SHFL_FN_QUERY_MAP_NAME  2
#define SHFL_FN_CREATE          3
#define SHFL_FN_CLOSE           4
#define SHFL_FN_READ            5
#define SHFL_FN_WRITE           6
#define SHFL_FN_LIST            8
#define SHFL_FN_INFORMATION     9
#define SHFL_FN_REMOVE          11
#define SHFL_FN_MAP_FOLDER_OLD  12
#define SHFL_FN_RENAME          14
#define SHFL_FN_FLUSH           15
#define SHFL_FN_MAP_FOLDER      17

#define SHFL_CF_LOOKUP          0x00000001
#define SHFL_CF_DIRECTORY       0x00000004
#define SHFL_CF_ACT_OPEN_IF_EXISTS      0x00000000
#define SHFL_CF_ACT_FAIL_IF_EXISTS      0x00000010
#define SHFL_CF_ACT_REPLACE_IF_EXISTS   0x00000020
#define SHFL_CF_ACT_OVERWRITE_IF_EXISTS 0x00000030
#define SHFL_CF_ACT_CREATE_IF_NEW       0x00000000
#define SHFL_CF_ACT_FAIL_IF_NEW         0x00000100
#define SHFL_CF_ACCESS_READ             0x00001000
#define SHFL_CF_ACCESS_WRITE            0x00002000
#define SHFL_CF_ACCESS_ATTR_READ        0x00010000

enum { SHFL_NO_RESULT, SHFL_PATH_NOT_FOUND, SHFL_FILE_NOT_FOUND, SHFL_FILE_EXISTS, SHFL_FILE_CREATED, SHFL_FILE_REPLACED };
#define SHFL_HANDLE_NIL         (~0ULL)
#define SHFL_INFO_GET           0x0
#define SHFL_INFO_SET           0x1
#define SHFL_INFO_SIZE          0x4
#define SHFL_INFO_FILE          0x8
#define SHFL_INFO_VOLUME        0x10
#define SHFL_REMOVE_FILE        0x1
#define SHFL_REMOVE_DIR         0x2
#define SHFL_RENAME_FILE        0x1
#define SHFL_RENAME_DIR         0x2
#define SHFL_RENAME_REPLACE     0x4

#define RTFS_TYPE_MASK          0xF000
#define RTFS_TYPE_DIRECTORY     0x4000
#define RTFS_DOS_SHIFT          16

/* IPRT status codes the host answers with */
#define VERR_FILE_NOT_FOUND     (-102)
#define VERR_PATH_NOT_FOUND     (-103)
#define VERR_ALREADY_EXISTS     (-105)
#define VERR_NO_MORE_FILES      (-201)
#define VERR_ACCESS_DENIED      (-38)
#define VERR_DIR_NOT_EMPTY      (-208)
#define VERR_WRITE_PROTECT      (-39)
#define VERR_DISK_FULL          (-152)
#define VERR_SHARING_VIOLATION  (-28)

#pragma pack(push, 1)
typedef struct {
    LONGLONG Size, Allocated;
    LONGLONG Access, Modified, Change, Birth;      /* nanoseconds since 1970 */
    ULONG Mode;
    ULONG Additional;
    UCHAR Union[36];
} SHFL_OBJINFO;                                     /* 92 bytes */
typedef struct {
    ULONGLONG Handle;
    ULONG Result;
    ULONG CreateFlags;
    SHFL_OBJINFO Info;
} SHFL_CREATEPARMS;
typedef struct {
    LONGLONG Total, Available;
    ULONG BytesPerUnit, BytesPerSector, Serial;
    ULONG MaxComponent;
    UCHAR Remote, CaseSensitive, ReadOnly, Unicode, Compressed, FileCompression;
} SHFL_VOLINFO;
typedef struct { ULONG Status, Root; } SHFL_MAPPING;
#pragma pack(pop)
#define DIRINFO_NAME_OFFSET     (92 + 2 + 28)

typedef struct _SF_VCB {
    ULONG Root;
    WCHAR Name[64];
    WCHAR Letter;
    FAST_MUTEX Lock;
} SF_VCB, *PSF_VCB;

typedef struct _SF_FCB {
    ULONGLONG Handle;
    BOOLEAN Directory;
    SHFL_OBJINFO Info;
    WCHAR Path[260];
    /* the directory listing: a batch from the host, walked an entry at a time */
    PUCHAR List;
    ULONG ListUsed, ListPos, ListLeft, Index;
    BOOLEAN ListDone;
} SF_FCB, *PSF_FCB;

static PDRIVER_OBJECT SfDriver;
static ULONG SfClient;
static ULONG SfCount;
GA_SHARE GaShares[GA_MAX_SHARES];

/* ------------------------------------------------------------ helpers */
/* a SHFLSTRING (UTF-16) in the pool: u16Size, u16Length, the characters, a NUL */
static PUCHAR SfString(PCWSTR s, ULONG Chars, PULONG Bytes)
{
    ULONG size = (Chars + 1) * 2;
    PUCHAR b = ExAllocatePoolZero(NonPagedPool, 4 + size, 'fSbV');
    if (!b) return NULL;
    *(PUSHORT)b = (USHORT)size;
    *(PUSHORT)(b + 2) = (USHORT)(Chars * 2);
    memcpy(b + 4, s, Chars * 2);
    *Bytes = 4 + size;
    return b;
}

static NTSTATUS SfStatus(LONG rc)
{
    switch (rc) {
    case VERR_FILE_NOT_FOUND: return STATUS_OBJECT_NAME_NOT_FOUND;
    case VERR_PATH_NOT_FOUND: return STATUS_OBJECT_PATH_NOT_FOUND;
    case VERR_ALREADY_EXISTS: return STATUS_OBJECT_NAME_COLLISION;
    case VERR_ACCESS_DENIED: return STATUS_ACCESS_DENIED;
    case VERR_DIR_NOT_EMPTY: return STATUS_DIRECTORY_NOT_EMPTY;
    case VERR_WRITE_PROTECT: return STATUS_MEDIA_WRITE_PROTECTED;
    case VERR_DISK_FULL: return STATUS_DISK_FULL;
    case VERR_SHARING_VIOLATION: return STATUS_ACCESS_DENIED;
    default: return rc < 0 ? STATUS_UNSUCCESSFUL : STATUS_SUCCESS;
    }
}

/* 64-bit division without the compiler's helper (programs don't link libgcc) */
static ULONGLONG UDiv64(ULONGLONG X, ULONG D)
{
    ULONGLONG q = 0, r = 0;
    if (!D) return 0;
    for (int i = 63; i >= 0; i--) {
        r = (r << 1) | ((X >> i) & 1);
        if (r >= D) { r -= D; q |= 1ULL << i; }
    }
    return q;
}

static LARGE_INTEGER SfTime(LONGLONG Ns)
{
    LARGE_INTEGER t;
    t.QuadPart = (Ns < 0 ? -(LONGLONG)UDiv64((ULONGLONG)-Ns, 100) : (LONGLONG)UDiv64((ULONGLONG)Ns, 100)) + 116444736000000000LL;
    return t;
}

static ULONG SfAttributes(const SHFL_OBJINFO *i)
{
    ULONG a = (i->Mode >> RTFS_DOS_SHIFT) & 0x37;
    if ((i->Mode & RTFS_TYPE_MASK) == RTFS_TYPE_DIRECTORY) a |= FILE_ATTRIBUTE_DIRECTORY;
    else a &= ~FILE_ATTRIBUTE_DIRECTORY;
    return a ? a : FILE_ATTRIBUTE_NORMAL;
}

static BOOLEAN SfIsDir(const SHFL_OBJINFO *i) { return (i->Mode & RTFS_TYPE_MASK) == RTFS_TYPE_DIRECTORY; }

/* the share-relative path: "\" for the root, "\a\b" otherwise */
static VOID SfMakePath(PCWSTR In, ULONG InChars, PWCHAR Out, ULONG Max)
{
    ULONG n = 0;
    if (!InChars || In[0] != '\\') Out[n++] = '\\';
    for (ULONG i = 0; i < InChars && n < Max - 1; i++) Out[n++] = In[i] == '/' ? '\\' : In[i];
    while (n > 1 && Out[n - 1] == '\\') n--;
    Out[n] = 0;
}

static LONG SfCreateCall(PSF_VCB v, PCWSTR Path, SHFL_CREATEPARMS *p)
{
    ULONG sb;
    PUCHAR s = SfString(Path, (ULONG)wcslen(Path), &sb);
    if (!s) return -8;
    VBOX_HGCM_ARG a[3] = { VBOX_U32(v->Root), VBOX_BUF(s, sb, 1), VBOX_BUF(p, sizeof(*p), 3) };
    LONG rc = VBoxHgcmCall(SfClient, SHFL_FN_CREATE, a, 3, 30000);
    ExFreePool(s);
    return rc;
}

static VOID SfCloseHandle(PSF_VCB v, PSF_FCB f)
{
    if (f->Handle == SHFL_HANDLE_NIL) return;
    VBOX_HGCM_ARG a[2] = { VBOX_U32(v->Root), VBOX_U64(f->Handle) };
    VBoxHgcmCall(SfClient, SHFL_FN_CLOSE, a, 2, 30000);
    f->Handle = SHFL_HANDLE_NIL;
}

/* ------------------------------------------------------------ create */
static NTSTATUS SfCreate(PSF_VCB v, PIRP Irp, PIO_STACK_LOCATION sp)
{
    PFILE_OBJECT fo = sp->FileObject;
    ULONG disp = sp->Parameters.Create.Options >> 24;
    ULONG opts = sp->Parameters.Create.Options & 0xFFFFFF;
    PSF_FCB f = ExAllocatePoolZero(NonPagedPool, sizeof(SF_FCB), 'fSbV');
    SHFL_CREATEPARMS *p = ExAllocatePoolZero(NonPagedPool, sizeof(SHFL_CREATEPARMS), 'fSbV');
    if (!f || !p) { if (f) ExFreePool(f); if (p) ExFreePool(p); return STATUS_INSUFFICIENT_RESOURCES; }
    f->Handle = SHFL_HANDLE_NIL;
    SfMakePath(fo->FileName.Buffer ? fo->FileName.Buffer : L"", fo->FileName.Buffer ? (ULONG)wcslen(fo->FileName.Buffer) : 0,
               f->Path, ARRAYSIZE(f->Path));

    /* what's there now */
    p->Handle = SHFL_HANDLE_NIL;
    p->CreateFlags = SHFL_CF_LOOKUP;
    LONG rc = SfCreateCall(v, f->Path, p);
    NTSTATUS st = SfStatus(rc);
    if (!NT_SUCCESS(st)) goto out;
    BOOLEAN exists = p->Result == SHFL_FILE_EXISTS;
    if (p->Result == SHFL_PATH_NOT_FOUND) { st = STATUS_OBJECT_PATH_NOT_FOUND; goto out; }
    BOOLEAN dir = exists ? SfIsDir(&p->Info) : (opts & FILE_DIRECTORY_FILE) != 0;
    if (exists && disp == FILE_CREATE) { st = STATUS_OBJECT_NAME_COLLISION; goto out; }
    if (!exists && (disp == FILE_OPEN || disp == FILE_OVERWRITE)) { st = STATUS_OBJECT_NAME_NOT_FOUND; goto out; }
    if (exists && dir && (opts & FILE_NON_DIRECTORY_FILE)) { st = STATUS_FILE_IS_A_DIRECTORY; goto out; }
    if (exists && !dir && (opts & FILE_DIRECTORY_FILE)) { st = STATUS_NOT_A_DIRECTORY; goto out; }

    ULONG act;
    switch (disp) {
    case FILE_CREATE: act = SHFL_CF_ACT_FAIL_IF_EXISTS | SHFL_CF_ACT_CREATE_IF_NEW; break;
    case FILE_OPEN_IF: act = SHFL_CF_ACT_OPEN_IF_EXISTS | SHFL_CF_ACT_CREATE_IF_NEW; break;
    case FILE_OVERWRITE: act = SHFL_CF_ACT_OVERWRITE_IF_EXISTS | SHFL_CF_ACT_FAIL_IF_NEW; break;
    case FILE_OVERWRITE_IF: act = SHFL_CF_ACT_OVERWRITE_IF_EXISTS | SHFL_CF_ACT_CREATE_IF_NEW; break;
    case FILE_SUPERSEDE: act = SHFL_CF_ACT_REPLACE_IF_EXISTS | SHFL_CF_ACT_CREATE_IF_NEW; break;
    default: act = SHFL_CF_ACT_OPEN_IF_EXISTS | SHFL_CF_ACT_FAIL_IF_NEW; break;
    }
    if (dir) act &= ~(SHFL_CF_ACT_OVERWRITE_IF_EXISTS);   /* folders can't be truncated */
    /* read and write if the share allows it, else read only */
    for (int tryRw = 1; tryRw >= 0; tryRw--) {
        memset(p, 0, sizeof(*p));
        p->Handle = SHFL_HANDLE_NIL;
        p->CreateFlags = act | (dir ? SHFL_CF_DIRECTORY : 0) | SHFL_CF_ACCESS_READ | SHFL_CF_ACCESS_ATTR_READ |
                         (tryRw && !dir ? SHFL_CF_ACCESS_WRITE : 0);
        rc = SfCreateCall(v, f->Path, p);
        if (rc != VERR_ACCESS_DENIED && rc != VERR_WRITE_PROTECT) break;
        if (!exists) break;
    }
    st = SfStatus(rc);
    if (!NT_SUCCESS(st)) goto out;
    if (p->Handle == SHFL_HANDLE_NIL) {
        st = p->Result == SHFL_PATH_NOT_FOUND ? STATUS_OBJECT_PATH_NOT_FOUND
           : p->Result == SHFL_FILE_EXISTS ? STATUS_OBJECT_NAME_COLLISION : STATUS_OBJECT_NAME_NOT_FOUND;
        goto out;
    }
    f->Handle = p->Handle;
    f->Info = p->Info;
    f->Directory = SfIsDir(&p->Info) || dir;
    fo->FsContext = f;
    Irp->IoStatus.Information = p->Result == SHFL_FILE_CREATED ? FILE_CREATED
                              : p->Result == SHFL_FILE_REPLACED ? FILE_OVERWRITTEN : FILE_OPENED;
    ExFreePool(p);
    return STATUS_SUCCESS;
out:
    ExFreePool(p);
    ExFreePool(f);
    return st;
}

/* ------------------------------------------------------------ read and write */
#define SF_CHUNK 0x10000

static NTSTATUS SfRead(PSF_VCB v, PIRP Irp, PIO_STACK_LOCATION sp, PULONG_PTR Info)
{
    PSF_FCB f = sp->FileObject->FsContext;
    if (f->Directory) return STATUS_FILE_IS_A_DIRECTORY;
    ULONGLONG off = (ULONGLONG)sp->Parameters.Read.ByteOffset.QuadPart;
    ULONG len = sp->Parameters.Read.Length, done = 0;
    PUCHAR out = Irp->SystemBuffer;
    while (done < len) {
        ULONG n = MIN(len - done, (ULONG)SF_CHUNK);
        VBOX_HGCM_ARG a[5] = { VBOX_U32(v->Root), VBOX_U64(f->Handle), VBOX_U64(off + done), VBOX_U32(n), VBOX_BUF(out + done, n, 2) };
        LONG rc = VBoxHgcmCall(SfClient, SHFL_FN_READ, a, 5, 60000);
        if (rc < 0) { if (!done) return SfStatus(rc); break; }
        ULONG got = (ULONG)a[3].Value;
        done += got;
        if (got < n) break;
    }
    *Info = done;
    return done || !len ? STATUS_SUCCESS : STATUS_END_OF_FILE;
}

static NTSTATUS SfWrite(PSF_VCB v, PIRP Irp, PIO_STACK_LOCATION sp, PULONG_PTR Info)
{
    PSF_FCB f = sp->FileObject->FsContext;
    if (f->Directory) return STATUS_FILE_IS_A_DIRECTORY;
    ULONGLONG off = (ULONGLONG)sp->Parameters.Write.ByteOffset.QuadPart;
    ULONG len = sp->Parameters.Write.Length, done = 0;
    PUCHAR in = Irp->SystemBuffer;
    while (done < len) {
        ULONG n = MIN(len - done, (ULONG)SF_CHUNK);
        VBOX_HGCM_ARG a[5] = { VBOX_U32(v->Root), VBOX_U64(f->Handle), VBOX_U64(off + done), VBOX_U32(n), VBOX_BUF(in + done, n, 1) };
        LONG rc = VBoxHgcmCall(SfClient, SHFL_FN_WRITE, a, 5, 60000);
        if (rc < 0) { if (!done) return SfStatus(rc); break; }
        ULONG put = (ULONG)a[3].Value;
        done += put;
        if (!put) break;
    }
    if (off + done > (ULONGLONG)f->Info.Size) f->Info.Size = (LONGLONG)(off + done);
    *Info = done;
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------ folders */
static NTSTATUS SfFetch(PSF_VCB v, PSF_FCB f, BOOLEAN Restart)
{
    if (!f->List) f->List = ExAllocatePoolWithTag(NonPagedPool, SF_CHUNK, 'fSbV');
    if (!f->List) return STATUS_INSUFFICIENT_RESOURCES;
    ULONG sb;
    PUCHAR filter = SfString(L"*", 1, &sb);
    if (!filter) return STATUS_INSUFFICIENT_RESOURCES;
    VBOX_HGCM_ARG a[8] = { VBOX_U32(v->Root), VBOX_U64(f->Handle), VBOX_U32(Restart ? 2 : 0), VBOX_U32(SF_CHUNK),
                           VBOX_BUF(filter, sb, 1), VBOX_BUF(f->List, SF_CHUNK, 2), VBOX_U32(0), VBOX_U32(0) };
    LONG rc = VBoxHgcmCall(SfClient, SHFL_FN_LIST, a, 8, 60000);
    ExFreePool(filter);
    f->ListPos = 0;
    f->ListUsed = 0;
    f->ListLeft = 0;
    if (rc == VERR_NO_MORE_FILES) { f->ListDone = TRUE; return STATUS_SUCCESS; }
    if (rc < 0) return SfStatus(rc);
    f->ListUsed = (ULONG)a[3].Value;
    f->ListLeft = (ULONG)a[7].Value;
    if (!f->ListLeft) f->ListDone = TRUE;
    return STATUS_SUCCESS;
}

static NTSTATUS SfQueryDirectory(PSF_VCB v, PIRP Irp, PIO_STACK_LOCATION sp, PULONG_PTR Info)
{
    PSF_FCB f = sp->FileObject->FsContext;
    if (!f->Directory) return STATUS_NOT_A_DIRECTORY;
    if (sp->Parameters.QueryDirectory.RestartScan || !f->List) {
        f->ListDone = FALSE;
        f->Index = 0;
        NTSTATUS st = SfFetch(v, f, TRUE);
        if (!NT_SUCCESS(st)) return st;
    }
    FSRTL_DIR_BUILDER b = { Irp->UserBuffer, sp->Parameters.QueryDirectory.Length, 0, NULL, 0 };
    for (;;) {
        if (!f->ListLeft) {
            if (f->ListDone) break;
            NTSTATUS st = SfFetch(v, f, FALSE);
            if (!NT_SUCCESS(st)) return st;
            if (!f->ListLeft) break;
        }
        PUCHAR e = f->List + f->ListPos;
        if (f->ListPos + DIRINFO_NAME_OFFSET + 4 > f->ListUsed) { f->ListLeft = 0; continue; }
        SHFL_OBJINFO *oi = (SHFL_OBJINFO *)e;
        USHORT nameSize = *(PUSHORT)(e + DIRINFO_NAME_OFFSET), nameLen = *(PUSHORT)(e + DIRINFO_NAME_OFFSET + 2);
        PCWSTR name = (PCWSTR)(e + DIRINFO_NAME_OFFSET + 4);
        ULONG chars = nameLen / 2;
        ULONG entry = DIRINFO_NAME_OFFSET + 4 + nameSize;
        BOOLEAN dot = (chars == 1 && name[0] == '.') || (chars == 2 && name[0] == '.' && name[1] == '.');
        if (!dot && !FsRtlAddDirEntry(&b, name, chars, SfAttributes(oi), SfIsDir(oi) ? 0 : (ULONGLONG)oi->Size,
                                      (ULONGLONG)oi->Allocated, SfTime(oi->Birth), SfTime(oi->Modified), SfTime(oi->Access), f->Index)) {
            if (!b.Count) return STATUS_BUFFER_OVERFLOW;
            break;
        }
        f->ListPos += entry;
        f->ListLeft--;
        f->Index++;
        if (!dot && sp->Parameters.QueryDirectory.ReturnSingleEntry) break;
    }
    *Info = b.Used;
    return b.Count ? STATUS_SUCCESS : STATUS_NO_MORE_FILES;
}

/* ------------------------------------------------------------ information */
static VOID SfRefresh(PSF_VCB v, PSF_FCB f)
{
    if (f->Handle == SHFL_HANDLE_NIL) return;
    SHFL_OBJINFO *i = ExAllocatePoolZero(NonPagedPool, sizeof(*i), 'fSbV');
    if (!i) return;
    VBOX_HGCM_ARG a[5] = { VBOX_U32(v->Root), VBOX_U64(f->Handle), VBOX_U32(SHFL_INFO_GET | SHFL_INFO_FILE), VBOX_U32(sizeof(*i)),
                           VBOX_BUF(i, sizeof(*i), 3) };
    if (VBoxHgcmCall(SfClient, SHFL_FN_INFORMATION, a, 5, 30000) >= 0) f->Info = *i;
    ExFreePool(i);
}

static NTSTATUS SfQueryInfo(PSF_VCB v, PIRP Irp, PIO_STACK_LOCATION sp, PULONG_PTR Info)
{
    PSF_FCB f = sp->FileObject->FsContext;
    ULONG len = sp->Parameters.QueryFile.Length;
    SfRefresh(v, f);
    switch (sp->Parameters.QueryFile.FileInformationClass) {
    case FileBasicInformation: {
        if (len < sizeof(FILE_BASIC_INFORMATION)) return STATUS_BUFFER_TOO_SMALL;
        FILE_BASIC_INFORMATION *b = Irp->UserBuffer;
        b->CreationTime = SfTime(f->Info.Birth);
        b->LastAccessTime = SfTime(f->Info.Access);
        b->LastWriteTime = SfTime(f->Info.Modified);
        b->ChangeTime = SfTime(f->Info.Change);
        b->FileAttributes = SfAttributes(&f->Info) | (f->Directory ? FILE_ATTRIBUTE_DIRECTORY : 0);
        *Info = sizeof(*b);
        return STATUS_SUCCESS;
    }
    case FileStandardInformation: {
        if (len < sizeof(FILE_STANDARD_INFORMATION)) return STATUS_BUFFER_TOO_SMALL;
        FILE_STANDARD_INFORMATION *s = Irp->UserBuffer;
        s->EndOfFile.QuadPart = f->Directory ? 0 : f->Info.Size;
        s->AllocationSize.QuadPart = f->Info.Allocated;
        s->NumberOfLinks = 1;
        s->DeletePending = FALSE;
        s->Directory = f->Directory;
        *Info = sizeof(*s);
        return STATUS_SUCCESS;
    }
    default:
        return STATUS_INVALID_PARAMETER;
    }
}

static NTSTATUS SfSetInfo(PSF_VCB v, PIRP Irp, PIO_STACK_LOCATION sp)
{
    PSF_FCB f = sp->FileObject->FsContext;
    if (f->Path[0] == '\\' && !f->Path[1]) return STATUS_ACCESS_DENIED;     /* the share itself */
    switch (sp->Parameters.SetFile.FileInformationClass) {
    case FileDispositionInformation: {
        FILE_DISPOSITION_INFORMATION *d = Irp->SystemBuffer;
        if (!d->DeleteFile) return STATUS_SUCCESS;
        /* hosts won't remove an open file: let ours go first */
        SfCloseHandle(v, f);
        ULONG sb;
        PUCHAR s = SfString(f->Path, (ULONG)wcslen(f->Path), &sb);
        if (!s) return STATUS_INSUFFICIENT_RESOURCES;
        VBOX_HGCM_ARG a[3] = { VBOX_U32(v->Root), VBOX_BUF(s, sb, 1), VBOX_U32(f->Directory ? SHFL_REMOVE_DIR : SHFL_REMOVE_FILE) };
        LONG rc = VBoxHgcmCall(SfClient, SHFL_FN_REMOVE, a, 3, 30000);
        ExFreePool(s);
        return SfStatus(rc);
    }
    case FileRenameInformation: {
        FILE_RENAME_INFORMATION *r = Irp->SystemBuffer;
        ULONG total = r->FileNameLength / 2;
        WCHAR dst[260];
        if (total && r->FileName[0] == '\\') SfMakePath(r->FileName, total, dst, ARRAYSIZE(dst));
        else {
            /* a new name in the same folder */
            wcscpy(dst, f->Path);
            PWCHAR slash = wcsrchr(dst, '\\');
            ULONG keep = slash ? (ULONG)(slash - dst) + 1 : 0;
            if (keep + total + 1 > ARRAYSIZE(dst)) return STATUS_OBJECT_NAME_INVALID;
            memcpy(dst + keep, r->FileName, total * 2);
            dst[keep + total] = 0;
        }
        SfCloseHandle(v, f);
        ULONG sa, sb;
        PUCHAR a1 = SfString(f->Path, (ULONG)wcslen(f->Path), &sa), a2 = SfString(dst, (ULONG)wcslen(dst), &sb);
        if (!a1 || !a2) { if (a1) ExFreePool(a1); if (a2) ExFreePool(a2); return STATUS_INSUFFICIENT_RESOURCES; }
        VBOX_HGCM_ARG a[4] = { VBOX_U32(v->Root), VBOX_BUF(a1, sa, 1), VBOX_BUF(a2, sb, 1),
                               VBOX_U32((f->Directory ? SHFL_RENAME_DIR : SHFL_RENAME_FILE) | (r->ReplaceIfExists ? SHFL_RENAME_REPLACE : 0)) };
        LONG rc = VBoxHgcmCall(SfClient, SHFL_FN_RENAME, a, 4, 30000);
        ExFreePool(a1);
        ExFreePool(a2);
        if (rc >= 0) wcscpy(f->Path, dst);
        return SfStatus(rc);
    }
    case FileEndOfFileInformation: {
        if (f->Directory || f->Handle == SHFL_HANDLE_NIL) return STATUS_INVALID_PARAMETER;
        SHFL_OBJINFO *i = ExAllocatePoolZero(NonPagedPool, sizeof(*i), 'fSbV');
        if (!i) return STATUS_INSUFFICIENT_RESOURCES;
        i->Size = ((FILE_END_OF_FILE_INFORMATION *)Irp->SystemBuffer)->EndOfFile.QuadPart;
        VBOX_HGCM_ARG a[5] = { VBOX_U32(v->Root), VBOX_U64(f->Handle), VBOX_U32(SHFL_INFO_SET | SHFL_INFO_SIZE), VBOX_U32(sizeof(*i)),
                               VBOX_BUF(i, sizeof(*i), 3) };
        LONG rc = VBoxHgcmCall(SfClient, SHFL_FN_INFORMATION, a, 5, 30000);
        if (rc >= 0) f->Info.Size = i->Size;
        ExFreePool(i);
        return SfStatus(rc);
    }
    case FileBasicInformation:
        return STATUS_SUCCESS;          /* times and attributes stay as the host has them */
    default:
        return STATUS_INVALID_PARAMETER;
    }
}

static NTSTATUS SfQueryVolume(PSF_VCB v, PIRP Irp, PIO_STACK_LOCATION sp, PULONG_PTR Info)
{
    PSF_FCB f = sp->FileObject->FsContext;
    ULONG len = sp->Parameters.QueryVolume.Length;
    switch (sp->Parameters.QueryVolume.FsInformationClass) {
    case FileFsVolumeInformation: {
        if (len < sizeof(FILE_FS_VOLUME_INFORMATION)) return STATUS_BUFFER_TOO_SMALL;
        FILE_FS_VOLUME_INFORMATION *o = Irp->UserBuffer;
        memset(o, 0, sizeof(*o));
        o->VolumeSerialNumber = 0x5F000000u | v->Root;
        ULONG n = MIN((ULONG)wcslen(v->Name), 31u);
        o->VolumeLabelLength = n * 2;
        memcpy(o->VolumeLabel, v->Name, n * 2);
        *Info = sizeof(*o);
        return STATUS_SUCCESS;
    }
    case FileFsSizeInformation: {
        if (len < sizeof(FILE_FS_SIZE_INFORMATION)) return STATUS_BUFFER_TOO_SMALL;
        FILE_FS_SIZE_INFORMATION *o = Irp->UserBuffer;
        SHFL_VOLINFO *vi = ExAllocatePoolZero(NonPagedPool, sizeof(*vi), 'fSbV');
        if (!vi) return STATUS_INSUFFICIENT_RESOURCES;
        LONG rc = -1;
        if (f && f->Handle != SHFL_HANDLE_NIL) {
            VBOX_HGCM_ARG a[5] = { VBOX_U32(v->Root), VBOX_U64(f->Handle), VBOX_U32(SHFL_INFO_GET | SHFL_INFO_VOLUME), VBOX_U32(sizeof(*vi)),
                                   VBOX_BUF(vi, sizeof(*vi), 3) };
            rc = VBoxHgcmCall(SfClient, SHFL_FN_INFORMATION, a, 5, 30000);
        }
        ULONG unit = rc >= 0 && vi->BytesPerUnit ? vi->BytesPerUnit : 4096;
        o->BytesPerSector = rc >= 0 && vi->BytesPerSector ? vi->BytesPerSector : 512;
        o->SectorsPerAllocationUnit = MAX(unit / o->BytesPerSector, 1u);
        o->TotalAllocationUnits.QuadPart = rc >= 0 ? (LONGLONG)UDiv64(vi->Total, unit) : 0;
        o->AvailableAllocationUnits.QuadPart = rc >= 0 ? (LONGLONG)UDiv64(vi->Available, unit) : 0;
        ExFreePool(vi);
        *Info = sizeof(*o);
        return STATUS_SUCCESS;
    }
    case FileFsAttributeInformation: {
        if (len < sizeof(FILE_FS_ATTRIBUTE_INFORMATION)) return STATUS_BUFFER_TOO_SMALL;
        FILE_FS_ATTRIBUTE_INFORMATION *o = Irp->UserBuffer;
        memset(o, 0, sizeof(*o));
        o->FileSystemAttributes = FILE_CASE_PRESERVED_NAMES | FILE_UNICODE_ON_DISK;
        o->MaximumComponentNameLength = 255;
        o->FileSystemNameLength = 10;
        memcpy(o->FileSystemName, L"VBoxSF", 12);
        o->FileSystemNameLength = 12;
        *Info = sizeof(*o);
        return STATUS_SUCCESS;
    }
    default:
        return STATUS_INVALID_PARAMETER;
    }
}

/* ------------------------------------------------------------ dispatch */
static NTSTATUS SfDispatch(PDEVICE_OBJECT Dev, PIRP Irp)
{
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    PSF_VCB v = Dev->DeviceExtension;
    if (!v || !v->Name[0]) return FsRtlComplete(Irp, STATUS_INVALID_DEVICE_REQUEST, 0);
    ULONG_PTR info = 0;
    NTSTATUS st;
    ExAcquireFastMutex(&v->Lock);
    switch (sp->MajorFunction) {
    case IRP_MJ_CREATE:
        st = SfCreate(v, Irp, sp);
        info = Irp->IoStatus.Information;
        break;
    case IRP_MJ_CLEANUP:
        st = STATUS_SUCCESS;
        break;
    case IRP_MJ_CLOSE: {
        PSF_FCB f = sp->FileObject->FsContext;
        if (f) {
            SfCloseHandle(v, f);
            if (f->List) ExFreePool(f->List);
            ExFreePool(f);
        }
        sp->FileObject->FsContext = NULL;
        st = STATUS_SUCCESS;
        break;
    }
    case IRP_MJ_READ: st = SfRead(v, Irp, sp, &info); break;
    case IRP_MJ_WRITE: st = SfWrite(v, Irp, sp, &info); break;
    case IRP_MJ_DIRECTORY_CONTROL: st = SfQueryDirectory(v, Irp, sp, &info); break;
    case IRP_MJ_QUERY_INFORMATION: st = SfQueryInfo(v, Irp, sp, &info); break;
    case IRP_MJ_SET_INFORMATION: st = SfSetInfo(v, Irp, sp); break;
    case IRP_MJ_QUERY_VOLUME_INFORMATION: st = SfQueryVolume(v, Irp, sp, &info); break;
    case IRP_MJ_FLUSH_BUFFERS: {
        PSF_FCB f = sp->FileObject ? sp->FileObject->FsContext : NULL;
        if (f && f->Handle != SHFL_HANDLE_NIL) {
            VBOX_HGCM_ARG a[2] = { VBOX_U32(v->Root), VBOX_U64(f->Handle) };
            VBoxHgcmCall(SfClient, SHFL_FN_FLUSH, a, 2, 30000);
        }
        st = STATUS_SUCCESS;
        break;
    }
    default: st = STATUS_INVALID_DEVICE_REQUEST; break;
    }
    ExReleaseFastMutex(&v->Lock);
    return FsRtlComplete(Irp, st, info);
}

static NTSTATUS SfDriverEntry(PDRIVER_OBJECT Drv, PUNICODE_STRING Reg)
{
    UNREFERENCED_PARAMETER(Reg);
    SfDriver = Drv;
    for (int i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++) Drv->MajorFunction[i] = SfDispatch;
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------ mapping the shares */
static BOOLEAN SfMapOne(ULONG Root)
{
    /* its name */
    PUCHAR nm = ExAllocatePoolZero(NonPagedPool, 4 + 2 * 128, 'fSbV');
    if (!nm) return FALSE;
    *(PUSHORT)nm = 2 * 128;
    VBOX_HGCM_ARG q[2] = { VBOX_U32(Root), VBOX_BUF(nm, 4 + 2 * 128, 3) };
    LONG rc = VBoxHgcmCall(SfClient, SHFL_FN_QUERY_MAP_NAME, q, 2, 10000);
    if (rc < 0) { ExFreePool(nm); return FALSE; }
    WCHAR name[64];
    ULONG chars = MIN(*(PUSHORT)(nm + 2) / 2u, 63u);
    memcpy(name, nm + 4, chars * 2);
    name[chars] = 0;
    /* map it: the root id we use from now on */
    ULONG sb;
    PUCHAR s = SfString(name, chars, &sb);
    ExFreePool(nm);
    if (!s) return FALSE;
    VBOX_HGCM_ARG m[4] = { VBOX_BUF(s, sb, 1), VBOX_U32(0), VBOX_U32('\\'), VBOX_U32(0) };
    rc = VBoxHgcmCall(SfClient, SHFL_FN_MAP_FOLDER, m, 4, 10000);
    if (rc < 0) {
        VBOX_HGCM_ARG o[3] = { VBOX_BUF(s, sb, 1), VBOX_U32(0), VBOX_U32('\\') };
        rc = VBoxHgcmCall(SfClient, SHFL_FN_MAP_FOLDER_OLD, o, 3, 10000);
        m[1].Value = o[1].Value;
    }
    ExFreePool(s);
    if (rc < 0) { DbgPrint("VBoxSF: can't map \"%S\" (%d)\n", name, rc); return FALSE; }
    ULONG root = (ULONG)m[1].Value;

    WCHAR devName[32];
    _snwprintf(devName, ARRAYSIZE(devName), L"\\Device\\VBoxSf%u", SfCount);
    PDEVICE_OBJECT real, vol;
    if (!NT_SUCCESS(IoCreateDevice(SfDriver, 0, devName, FILE_DEVICE_DISK, FILE_REMOTE_DEVICE, FALSE, &real))) return FALSE;
    if (!NT_SUCCESS(IoCreateDevice(SfDriver, sizeof(SF_VCB), NULL, FILE_DEVICE_DISK_FILE_SYSTEM, 0, FALSE, &vol))) return FALSE;
    PSF_VCB v = vol->DeviceExtension;
    v->Root = root;
    wcscpy(v->Name, name);
    ExInitializeFastMutex(&v->Lock);
    _snprintf(real->Description, sizeof(real->Description), "Shared folder %S", name);
    strcpy(vol->Description, "VirtualBox shared folder");
    PVPB vpb = IoAllocateVpb(real);
    if (!vpb) return FALSE;
    vpb->DeviceObject = vol;
    vpb->Flags |= VPB_MOUNTED;
    memcpy(vpb->VolumeLabel, name, MIN(wcslen(name), 31u) * 2);
    WCHAR letter = IoFreeDriveLetter('E');
    if (!letter) return FALSE;
    v->Letter = letter;
    IoAssignDriveLetter(letter, devName);
    if (SfCount < GA_MAX_SHARES) { wcsncpy(GaShares[SfCount].Name, name, 63); GaShares[SfCount].Letter = letter; }
    SfCount++;
    DbgPrint("VBoxSF: shared folder \"%S\" is %c:\n", name, (CHAR)letter);
    return TRUE;
}

/* every folder VirtualBox shares with this VM gets a drive letter; returns how many */
ULONG VBoxSfMountAll(VOID)
{
    if (!VBoxHgcmAvailable() || SfClient) return SfCount;
    if (!NT_SUCCESS(VBoxHgcmConnect("VBoxSharedFolders", &SfClient))) { SfClient = 0; return 0; }
    if (!SfDriver && !NT_SUCCESS(IoCreateDriver(L"\\FileSystem\\VBoxSF", SfDriverEntry, "VirtualBox shared folders"))) return 0;
    SHFL_MAPPING *maps = ExAllocatePoolZero(NonPagedPool, 64 * sizeof(SHFL_MAPPING), 'fSbV');
    if (!maps) return 0;
    VBOX_HGCM_ARG a[3] = { VBOX_U32(0), VBOX_U32(64), VBOX_BUF(maps, 64 * sizeof(SHFL_MAPPING), 2) };
    LONG rc = VBoxHgcmCall(SfClient, SHFL_FN_QUERY_MAPPINGS, a, 3, 10000);
    ULONG n = rc >= 0 ? MIN((ULONG)a[1].Value, 64u) : 0;
    DbgPrint("VBoxSF: %u shared folders (rc %d)\n", n, rc);
    for (ULONG i = 0; i < n; i++) SfMapOne(maps[i].Root);
    ExFreePool(maps);
    return SfCount;
}
