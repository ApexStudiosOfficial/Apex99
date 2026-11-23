/*
 * ext4.c - Linux's ext4 file system (and ext2/ext3, which it reads the same way), read-only
 * (Milestone 38): a Linux partition on a dual-boot disk or a USB drive formatted on Linux shows up in
 * Computer with its files, which can be opened and copied off. Nothing is ever written to it.
 *
 *   superblock   1024 bytes in: sizes, features, the volume's name
 *   groups       the block group descriptors (32 bytes, or 64 with the 64bit feature) say where each
 *                group's inode table is
 *   inodes       mode, size, times and where the data is: an extent tree (ext4: a header, then
 *                index entries down to leaf extents of contiguous blocks; "uninitialized" extents
 *                read as zeros) or the old block map (12 direct blocks, then single, double and
 *                triple indirect ones), or inline data (tiny files and folders inside the inode)
 *   directories  linear entries (inode, record length, name length, type, name); hashed (htree)
 *                directories read the same way, their index blocks look like empty entries
 *
 * Names are UTF-8 on disk and matched without regard to case here, like Windows does (the first
 * match wins when Linux has two that differ only by case). Names starting with a dot are hidden.
 * Symbolic links show as small files holding their target.
 */
#include "../fsrtl.h"

#define EXT4_MAGIC          0xEF53
#define INCOMPAT_FILETYPE   0x0002
#define INCOMPAT_RECOVER    0x0004
#define INCOMPAT_EXTENTS    0x0040
#define INCOMPAT_64BIT      0x0080
#define INCOMPAT_INLINE     0x8000
#define INCOMPAT_ENCRYPT    0x10000
#define INCOMPAT_CASEFOLD   0x20000
#define INODE_EXTENTS       0x00080000
#define INODE_INLINE        0x10000000
#define ROOT_INODE          2
#define S_IFMT              0xF000
#define S_IFDIR             0x4000
#define S_IFREG             0x8000
#define S_IFLNK             0xA000

typedef struct _E4_VCB {
    PDEVICE_OBJECT Real;
    ULONG BlockSize, InodeSize, InodesPerGroup, DescSize, Groups;
    ULONGLONG Blocks, FreeBlocks, GdtBlock;
    ULONG FirstDataBlock;
    BOOLEAN Is64;
    ULONG Serial;
    LARGE_INTEGER Created;
    WCHAR Label[17];
    CHAR Kind[8];                           /* "ext4", "ext3", "ext2" */
    FAST_MUTEX Lock;
    PUCHAR Block, Node;                     /* scratch: a block; an extent-tree node */
    UCHAR Inode[1024];
} E4_VCB, *PE4_VCB;

typedef struct _E4_FCB {
    ULONG Ino;
    USHORT Mode;
    ULONG Flags;
    ULONGLONG Size;
    LARGE_INTEGER Created, Modified, Accessed;
    UCHAR Map[60 + 960];                    /* i_block: the extent root, block map or inline data; inline
                                               data past 60 bytes (the "system.data" attribute) follows */
    ULONG InlineLen;                        /* inline data: how many bytes of Map hold it */
} E4_FCB, *PE4_FCB;

typedef struct _E4_CCB { ULONGLONG DirOffset; } E4_CCB, *PE4_CCB;

static PDRIVER_OBJECT E4Driver;

static LARGE_INTEGER UnixTime(ULONG Seconds)
{
    LARGE_INTEGER t;
    t.QuadPart = (LONGLONG)Seconds * 10000000LL + 116444736000000000LL;
    return t;
}

static NTSTATUS ReadBlock(PE4_VCB v, ULONGLONG Block, PUCHAR Out)
{
    if (Block >= v->Blocks) return STATUS_FILE_CORRUPT_ERROR;
    return CcReadDevice(v->Real, Block * v->BlockSize, Out, v->BlockSize);
}

/* ------------------------------------------------------------ inodes */
static NTSTATUS LoadInode(PE4_VCB v, ULONG Ino, PE4_FCB Out)
{
    if (!Ino || Ino > v->InodesPerGroup * v->Groups) return STATUS_FILE_CORRUPT_ERROR;
    ULONG group = (Ino - 1) / v->InodesPerGroup, index = (Ino - 1) % v->InodesPerGroup;
    /* the group's descriptor */
    ULONGLONG descOff = v->GdtBlock * v->BlockSize + (ULONGLONG)group * v->DescSize;
    UCHAR d[64];
    NTSTATUS st = FsRtlReadBytes(v->Real, descOff, d, MIN(v->DescSize, 64u));
    if (!NT_SUCCESS(st)) return st;
    ULONGLONG table = *(PULONG)(d + 8) | (v->Is64 && v->DescSize >= 64 ? (ULONGLONG)*(PULONG)(d + 0x28) << 32 : 0);
    st = FsRtlReadBytes(v->Real, table * v->BlockSize + (ULONGLONG)index * v->InodeSize, v->Inode, MIN(v->InodeSize, 1024u));
    if (!NT_SUCCESS(st)) return st;
    PUCHAR i = v->Inode;
    memset(Out, 0, sizeof(*Out));
    Out->Ino = Ino;
    Out->Mode = *(PUSHORT)i;
    Out->Size = *(PULONG)(i + 4) | ((ULONGLONG)*(PULONG)(i + 108) << 32);
    Out->Accessed = UnixTime(*(PULONG)(i + 8));
    Out->Modified = UnixTime(*(PULONG)(i + 16));
    Out->Created = UnixTime(v->InodeSize > 128 && *(PUSHORT)(i + 128) >= 24 ? *(PULONG)(i + 144) : *(PULONG)(i + 12));
    Out->Flags = *(PULONG)(i + 32);
    memcpy(Out->Map, i + 40, 60);
    Out->InlineLen = 60;
    /* inline data past the first 60 bytes lives in the in-inode extended attribute "system.data" */
    ULONG isz = MIN(v->InodeSize, 1024u);
    if ((Out->Flags & INODE_INLINE) && isz > 128 + 4) {
        ULONG ea = 128 + *(PUSHORT)(i + 128);
        if (ea + 4 <= isz && *(PULONG)(i + ea) == 0xEA020000) {
            ULONG first = ea + 4, o = first;
            while (o + 16 <= isz && *(PULONG)(i + o)) {
                UCHAR nl = i[o], idx = i[o + 1];
                USHORT voff = *(PUSHORT)(i + o + 2);
                ULONG vsize = *(PULONG)(i + o + 8);
                if (o + 16 + nl > isz) break;
                if (idx == 7 && nl == 4 && !memcmp(i + o + 16, "data", 4)) {
                    if (first + voff + vsize <= isz && vsize <= sizeof(Out->Map) - 60) {
                        memcpy(Out->Map + 60, i + first + voff, vsize);
                        Out->InlineLen = 60 + vsize;
                    }
                    break;
                }
                o += (16 + nl + 3) & ~3u;
            }
        }
    }
    if ((Out->Mode & S_IFMT) == S_IFDIR) Out->Size = *(PULONG)(i + 4) | ((ULONGLONG)*(PULONG)(i + 108) << 32);
    return STATUS_SUCCESS;
}

static BOOLEAN IsDir(PE4_FCB f) { return (f->Mode & S_IFMT) == S_IFDIR; }
static BOOLEAN FastLink(PE4_FCB f) { return (f->Mode & S_IFMT) == S_IFLNK && f->Size < 60 && !(f->Flags & (INODE_EXTENTS | INODE_INLINE)); }

/* the disk block holding logical block Lbn of a file (0: a hole, or unwritten: zeros); *Run: how
   many blocks from there are contiguous */
static NTSTATUS MapBlock(PE4_VCB v, PE4_FCB f, ULONG Lbn, PULONGLONG Phys, PULONG Run)
{
    *Phys = 0;
    *Run = 1;
    if (f->Flags & INODE_EXTENTS) {
        PUCHAR node = f->Map;
        ULONG nodeSize = 60;
        for (ULONG level = 0; level < 8; level++) {
            if (*(PUSHORT)node != 0xF30A) return STATUS_FILE_CORRUPT_ERROR;
            USHORT entries = *(PUSHORT)(node + 2), depth = *(PUSHORT)(node + 6);
            if (12 + entries * 12u > nodeSize) return STATUS_FILE_CORRUPT_ERROR;
            PUCHAR e = node + 12;
            if (!depth) {
                for (ULONG k = 0; k < entries; k++, e += 12) {
                    ULONG first = *(PULONG)e, len = *(PUSHORT)(e + 4);
                    BOOLEAN unwritten = len > 32768;
                    if (unwritten) len -= 32768;
                    if (Lbn >= first && Lbn < first + len) {
                        if (unwritten) { *Run = first + len - Lbn; return STATUS_SUCCESS; }
                        *Phys = (((ULONGLONG)*(PUSHORT)(e + 6) << 32) | *(PULONG)(e + 8)) + (Lbn - first);
                        *Run = first + len - Lbn;
                        return STATUS_SUCCESS;
                    }
                }
                return STATUS_SUCCESS;                        /* a hole */
            }
            /* an index: the last entry whose first block is at or before Lbn */
            LONG pick = -1;
            for (ULONG k = 0; k < entries; k++) if (*(PULONG)(e + k * 12) <= Lbn) pick = (LONG)k;
            if (pick < 0) return STATUS_SUCCESS;
            PUCHAR ix = e + pick * 12;
            ULONGLONG leaf = ((ULONGLONG)*(PUSHORT)(ix + 8) << 32) | *(PULONG)(ix + 4);
            NTSTATUS st = ReadBlock(v, leaf, v->Node);
            if (!NT_SUCCESS(st)) return st;
            node = v->Node;
            nodeSize = v->BlockSize;
        }
        return STATUS_FILE_CORRUPT_ERROR;
    }
    /* the block map */
    PULONG map = (PULONG)f->Map;
    ULONG per = v->BlockSize / 4;
    if (Lbn < 12) { *Phys = map[Lbn]; return STATUS_SUCCESS; }
    Lbn -= 12;
    ULONG levels, top;
    if (Lbn < per) { levels = 1; top = map[12]; }
    else if ((Lbn -= per) < per * per) { levels = 2; top = map[13]; }
    else { Lbn -= per * per; levels = 3; top = map[14]; }
    ULONG blk = top;
    for (ULONG l = levels; l > 0 && blk; l--) {
        NTSTATUS st = ReadBlock(v, blk, v->Node);
        if (!NT_SUCCESS(st)) return st;
        ULONG div = 1;
        for (ULONG k = 1; k < l; k++) div *= per;
        blk = ((PULONG)v->Node)[(Lbn / div) % per];
    }
    *Phys = blk;
    return STATUS_SUCCESS;
}

/* bytes of a file into Out (the caller keeps within its size) */
static NTSTATUS ReadData(PE4_VCB v, PE4_FCB f, ULONGLONG Off, PUCHAR Out, ULONG Len)
{
    if (FastLink(f) || (f->Flags & INODE_INLINE)) {           /* the data is in the inode itself */
        memset(Out, 0, Len);
        if (Off < f->InlineLen) memcpy(Out, f->Map + Off, (ULONG)MIN((ULONGLONG)Len, f->InlineLen - Off));
        return STATUS_SUCCESS;
    }
    ULONG done = 0;
    while (done < Len) {
        ULONGLONG pos = Off + done;
        ULONG lbn = (ULONG)(pos / v->BlockSize), in = (ULONG)(pos % v->BlockSize);
        ULONGLONG phys;
        ULONG run;
        NTSTATUS st = MapBlock(v, f, lbn, &phys, &run);
        if (!NT_SUCCESS(st)) return st;
        if (!in && Len - done >= v->BlockSize) {              /* whole blocks: straight into Out, a run at a time */
            ULONG blocks = MIN(MIN(run, (Len - done) / v->BlockSize), 64u);
            if (phys) st = CcReadDevice(v->Real, phys * v->BlockSize, Out + done, blocks * v->BlockSize);
            else memset(Out + done, 0, blocks * v->BlockSize);
            if (!NT_SUCCESS(st)) return st;
            done += blocks * v->BlockSize;
            continue;
        }
        ULONG n = MIN(v->BlockSize - in, Len - done);
        if (phys) {
            st = ReadBlock(v, phys, v->Block);
            if (!NT_SUCCESS(st)) return st;
            memcpy(Out + done, v->Block + in, n);
        } else memset(Out + done, 0, n);
        done += n;
    }
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------ directories */
typedef struct { ULONG Ino; UCHAR Type; WCHAR Name[256]; ULONG NameLen; } E4_DIRENT;

static ULONG Utf8ToUtf16(PWCHAR Out, ULONG Max, const UCHAR *In, ULONG Len)
{
    ULONG n = 0;
    for (ULONG i = 0; i < Len && n + 1 < Max;) {
        ULONG c = In[i++];
        if (c >= 0xC0 && c < 0xE0 && i < Len) c = ((c & 0x1F) << 6) | (In[i++] & 0x3F);
        else if (c >= 0xE0 && c < 0xF0 && i + 1 < Len) { c = ((c & 0x0F) << 12) | ((In[i] & 0x3F) << 6) | (In[i + 1] & 0x3F); i += 2; }
        else if (c >= 0xF0 && i + 2 < Len) { i += 3; c = '?'; }
        else if (c >= 0x80) c = '?';
        Out[n++] = (WCHAR)c;
    }
    Out[n] = 0;
    return n;
}

/* the entry at *Offset (bytes into the directory), skipping empty ones, "." and ".." */
static NTSTATUS NextEntry(PE4_VCB v, PE4_FCB Dir, PULONGLONG Offset, E4_DIRENT *Out)
{
    if (Dir->Flags & INODE_INLINE) {
        /* inline: the parent's inode number, then entries, in the 60 bytes of i_block and on into
           "system.data" (LoadInode put it after them) */
        if (*Offset < 4) *Offset = 4;
        while (*Offset + 8 <= Dir->InlineLen) {
            PUCHAR e = Dir->Map + *Offset;
            USHORT rec = *(PUSHORT)(e + 4);
            UCHAR nl = e[6];
            if (rec < 8 || *Offset + rec > Dir->InlineLen) break;
            *Offset += rec;
            ULONG ino = *(PULONG)e;
            if (!ino || 8 + nl > rec) continue;
            Out->Ino = ino; Out->Type = e[7];
            Out->NameLen = Utf8ToUtf16(Out->Name, ARRAYSIZE(Out->Name), e + 8, nl);
            return STATUS_SUCCESS;
        }
        return STATUS_NO_MORE_FILES;
    }
    while (*Offset < Dir->Size) {
        ULONG in = (ULONG)(*Offset % v->BlockSize);
        ULONGLONG phys;
        ULONG run;
        NTSTATUS st = MapBlock(v, Dir, (ULONG)(*Offset / v->BlockSize), &phys, &run);
        if (!NT_SUCCESS(st)) return st;
        if (!phys) { *Offset += v->BlockSize - in; continue; }
        st = ReadBlock(v, phys, v->Block);
        if (!NT_SUCCESS(st)) return st;
        PUCHAR e = v->Block + in;
        if (in + 8 > v->BlockSize) { *Offset += v->BlockSize - in; continue; }
        USHORT rec = *(PUSHORT)(e + 4);
        UCHAR nl = e[6];
        if (rec < 8 || in + rec > v->BlockSize || (rec & 3)) { *Offset += v->BlockSize - in; continue; }   /* damaged: next block */
        *Offset += rec;
        ULONG ino = *(PULONG)e;
        if (!ino || !nl || 8 + nl > rec) continue;
        if ((nl == 1 && e[8] == '.') || (nl == 2 && e[8] == '.' && e[9] == '.')) continue;
        Out->Ino = ino;
        Out->Type = e[7];
        Out->NameLen = Utf8ToUtf16(Out->Name, ARRAYSIZE(Out->Name), e + 8, nl);
        return STATUS_SUCCESS;
    }
    return STATUS_NO_MORE_FILES;
}

static ULONG Attributes(PE4_FCB f, PCWSTR Name)
{
    ULONG a = FILE_ATTRIBUTE_READONLY | (IsDir(f) ? FILE_ATTRIBUTE_DIRECTORY : 0);
    if (Name && Name[0] == '.') a |= FILE_ATTRIBUTE_HIDDEN;
    return a;
}

/* ------------------------------------------------------------ mount */
static NTSTATUS E4Mount(PIO_STACK_LOCATION sp)
{
    PDEVICE_OBJECT real = sp->Parameters.MountVolume.DeviceObject;
    PVPB vpb = sp->Parameters.MountVolume.Vpb;
    UCHAR *sb = ExAllocatePoolWithTag(NonPagedPool, 1024, 'b4tE');
    if (!sb) return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS st = FsRtlReadBytes(real, 1024, sb, 1024);
    if (!NT_SUCCESS(st) || *(PUSHORT)(sb + 56) != EXT4_MAGIC) { ExFreePool(sb); return NT_SUCCESS(st) ? STATUS_UNRECOGNIZED_VOLUME : st; }
    ULONG logBlock = *(PULONG)(sb + 24), incompat = *(PULONG)(sb + 96), compat = *(PULONG)(sb + 92);
    ULONG bs = 1024u << MIN(logBlock, 6u);
    ULONG ipg = *(PULONG)(sb + 40), bpg = *(PULONG)(sb + 32), rev = *(PULONG)(sb + 76);
    ULONG isz = rev ? *(PUSHORT)(sb + 88) : 128;
    BOOLEAN is64 = (incompat & INCOMPAT_64BIT) != 0;
    ULONG dsz = is64 ? MAX((ULONG)*(PUSHORT)(sb + 254), 32u) : 32;
    ULONGLONG blocks = *(PULONG)(sb + 4) | (is64 ? (ULONGLONG)*(PULONG)(sb + 336) << 32 : 0);
    ULONGLONG freeBlocks = *(PULONG)(sb + 12) | (is64 ? (ULONGLONG)*(PULONG)(sb + 344) << 32 : 0);
    ULONG first = *(PULONG)(sb + 20);
    /* what can't be read: encrypted folders, case-folded lookups are fine (read-only) */
    if (logBlock > 6 || !ipg || !bpg || isz < 128 || isz > 1024 || (isz & (isz - 1)) || dsz > 64 || !blocks) {
        ExFreePool(sb);
        return STATUS_UNRECOGNIZED_VOLUME;
    }
    PDEVICE_OBJECT vol;
    st = IoCreateDevice(E4Driver, sizeof(E4_VCB), NULL, FILE_DEVICE_DISK_FILE_SYSTEM, 0, FALSE, &vol);
    if (!NT_SUCCESS(st)) { ExFreePool(sb); return st; }
    PE4_VCB v = vol->DeviceExtension;
    memset(v, 0, sizeof(*v));
    v->Real = real;
    v->BlockSize = bs;
    v->InodeSize = isz;
    v->InodesPerGroup = ipg;
    v->DescSize = dsz;
    v->Blocks = blocks;
    v->FreeBlocks = freeBlocks;
    v->FirstDataBlock = first;
    v->Groups = (ULONG)((blocks - first + bpg - 1) / bpg);
    v->GdtBlock = first + 1;
    v->Is64 = is64;
    v->Serial = *(PULONG)(sb + 104) ^ *(PULONG)(sb + 108);
    v->Created = UnixTime(*(PULONG)(sb + 264) ? *(PULONG)(sb + 264) : *(PULONG)(sb + 44));
    UCHAR name[17];
    memcpy(name, sb + 120, 16);
    name[16] = 0;
    Utf8ToUtf16(v->Label, ARRAYSIZE(v->Label), name, (ULONG)strlen((PCHAR)name));
    strcpy(v->Kind, (incompat & (INCOMPAT_EXTENTS | INCOMPAT_64BIT)) ? "ext4" : (compat & 4) ? "ext3" : "ext2");
    ExInitializeFastMutex(&v->Lock);
    v->Block = ExAllocatePoolWithTag(NonPagedPool, bs, 'B4tE');
    v->Node = ExAllocatePoolWithTag(NonPagedPool, bs, 'N4tE');
    ExFreePool(sb);
    E4_FCB root;
    if (!v->Block || !v->Node || !NT_SUCCESS(LoadInode(v, ROOT_INODE, &root)) || !IsDir(&root)) {
        if (v->Block) ExFreePool(v->Block);
        if (v->Node) ExFreePool(v->Node);
        IoDeleteDevice(vol);
        return STATUS_UNRECOGNIZED_VOLUME;
    }
    strcpy(vol->Description, "ext4 volume");
    vpb->DeviceObject = vol;
    vpb->Flags |= VPB_MOUNTED;
    memcpy(vpb->VolumeLabel, v->Label, sizeof(v->Label));
    DbgPrint("Ext4: mounted %s (%s, %u-byte blocks, %u groups%s), label \"%S\", read-only%s\n", real->Description, v->Kind, bs, v->Groups,
             is64 ? ", 64-bit" : "", v->Label, (incompat & INCOMPAT_RECOVER) ? " (Linux didn't shut down cleanly: what's in its journal isn't shown)" : "");
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------ create (open) */
static NTSTATUS E4Create(PE4_VCB v, PIRP Irp, PIO_STACK_LOCATION sp)
{
    PFILE_OBJECT fo = sp->FileObject;
    ULONG disp = sp->Parameters.Create.Options >> 24, opts = sp->Parameters.Create.Options & 0xFFFFFF;
    if (disp != FILE_OPEN && disp != FILE_OPEN_IF) return STATUS_MEDIA_WRITE_PROTECTED;
    E4_FCB cur;
    NTSTATUS st = LoadInode(v, ROOT_INODE, &cur);
    if (!NT_SUCCESS(st)) return st;
    PCWSTR path = fo->FileName.Buffer, comp;
    ULONG n;
    while ((n = FsRtlNextComponent(&path, &comp)) != 0) {
        if (!IsDir(&cur)) return STATUS_OBJECT_PATH_NOT_FOUND;
        ULONGLONG off = 0;
        E4_DIRENT e;
        BOOLEAN found = FALSE;
        while ((st = NextEntry(v, &cur, &off, &e)) == STATUS_SUCCESS)
            if (FsRtlNamesEqual(e.Name, e.NameLen, comp, n)) { found = TRUE; break; }
        if (!found) {
            if (st != STATUS_NO_MORE_FILES) return st;
            return *path ? STATUS_OBJECT_PATH_NOT_FOUND : STATUS_OBJECT_NAME_NOT_FOUND;
        }
        st = LoadInode(v, e.Ino, &cur);
        if (!NT_SUCCESS(st)) return st;
    }
    if ((opts & FILE_DIRECTORY_FILE) && !IsDir(&cur)) return STATUS_NOT_A_DIRECTORY;
    if ((opts & FILE_NON_DIRECTORY_FILE) && IsDir(&cur)) return STATUS_FILE_IS_A_DIRECTORY;
    PE4_FCB fcb = ExAllocatePoolWithTag(NonPagedPool, sizeof(E4_FCB), 'F4tE');
    PE4_CCB ccb = ExAllocatePoolZero(NonPagedPool, sizeof(E4_CCB), 'C4tE');
    if (!fcb || !ccb) { if (fcb) ExFreePool(fcb); if (ccb) ExFreePool(ccb); return STATUS_INSUFFICIENT_RESOURCES; }
    *fcb = cur;
    fo->FsContext = fcb;
    fo->FsContext2 = ccb;
    Irp->IoStatus.Information = FILE_OPENED;
    return STATUS_SUCCESS;
}

static NTSTATUS E4Read(PE4_VCB v, PIRP Irp, PIO_STACK_LOCATION sp, PULONG_PTR Info)
{
    PE4_FCB f = sp->FileObject->FsContext;
    if (IsDir(f)) return STATUS_FILE_IS_A_DIRECTORY;
    ULONGLONG off = (ULONGLONG)sp->Parameters.Read.ByteOffset.QuadPart;
    ULONG len = sp->Parameters.Read.Length;
    if (off >= f->Size) return STATUS_END_OF_FILE;
    if (off + len > f->Size) len = (ULONG)(f->Size - off);
    NTSTATUS st = ReadData(v, f, off, Irp->SystemBuffer, len);
    if (NT_SUCCESS(st)) *Info = len;
    return st;
}

static NTSTATUS E4QueryDirectory(PE4_VCB v, PIRP Irp, PIO_STACK_LOCATION sp, PULONG_PTR Info)
{
    PE4_FCB dir = sp->FileObject->FsContext;
    PE4_CCB ccb = sp->FileObject->FsContext2;
    if (!IsDir(dir)) return STATUS_NOT_A_DIRECTORY;
    if (sp->Parameters.QueryDirectory.RestartScan) ccb->DirOffset = 0;
    FSRTL_DIR_BUILDER b = { Irp->UserBuffer, sp->Parameters.QueryDirectory.Length, 0, NULL, 0 };
    E4_DIRENT *e = ExAllocatePoolWithTag(NonPagedPool, sizeof(E4_DIRENT), 'D4tE');
    if (!e) return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS result = STATUS_SUCCESS;
    for (;;) {
        ULONGLONG save = ccb->DirOffset;
        NTSTATUS st = NextEntry(v, dir, &ccb->DirOffset, e);
        if (st == STATUS_NO_MORE_FILES) break;
        if (!NT_SUCCESS(st)) { result = st; break; }
        E4_FCB f;
        if (!NT_SUCCESS(LoadInode(v, e->Ino, &f))) continue;
        USHORT type = f.Mode & S_IFMT;
        if (type != S_IFDIR && type != S_IFREG && type != S_IFLNK) continue;      /* devices, pipes, sockets */
        if (!FsRtlAddDirEntry(&b, e->Name, e->NameLen, Attributes(&f, e->Name), IsDir(&f) ? 0 : f.Size,
                              ALIGN_UP(f.Size, v->BlockSize), f.Created, f.Modified, f.Accessed, (ULONG)save)) {
            ccb->DirOffset = save;
            if (!b.Count) result = STATUS_BUFFER_OVERFLOW;
            break;
        }
        if (sp->Parameters.QueryDirectory.ReturnSingleEntry) break;
    }
    ExFreePool(e);
    if (!NT_SUCCESS(result)) return result;
    *Info = b.Used;
    return b.Count ? STATUS_SUCCESS : STATUS_NO_MORE_FILES;
}

static NTSTATUS E4QueryInfo(PE4_VCB v, PIRP Irp, PIO_STACK_LOCATION sp, PULONG_PTR Info)
{
    PE4_FCB f = sp->FileObject->FsContext;
    ULONG len = sp->Parameters.QueryFile.Length;
    switch (sp->Parameters.QueryFile.FileInformationClass) {
    case FileBasicInformation: {
        if (len < sizeof(FILE_BASIC_INFORMATION)) return STATUS_BUFFER_TOO_SMALL;
        FILE_BASIC_INFORMATION *b = Irp->UserBuffer;
        b->CreationTime = f->Created;
        b->LastAccessTime = f->Accessed;
        b->LastWriteTime = b->ChangeTime = f->Modified;
        b->FileAttributes = Attributes(f, NULL);
        *Info = sizeof(*b);
        return STATUS_SUCCESS;
    }
    case FileStandardInformation: {
        if (len < sizeof(FILE_STANDARD_INFORMATION)) return STATUS_BUFFER_TOO_SMALL;
        FILE_STANDARD_INFORMATION *s = Irp->UserBuffer;
        s->EndOfFile.QuadPart = IsDir(f) ? 0 : (LONGLONG)f->Size;
        s->AllocationSize.QuadPart = ALIGN_UP(f->Size, v->BlockSize);
        s->NumberOfLinks = 1;
        s->DeletePending = FALSE;
        s->Directory = IsDir(f);
        *Info = sizeof(*s);
        return STATUS_SUCCESS;
    }
    default:
        return STATUS_INVALID_PARAMETER;
    }
}

static NTSTATUS E4QueryVolume(PE4_VCB v, PIRP Irp, PIO_STACK_LOCATION sp, PULONG_PTR Info)
{
    ULONG len = sp->Parameters.QueryVolume.Length;
    switch (sp->Parameters.QueryVolume.FsInformationClass) {
    case FileFsVolumeInformation: {
        if (len < sizeof(FILE_FS_VOLUME_INFORMATION)) return STATUS_BUFFER_TOO_SMALL;
        FILE_FS_VOLUME_INFORMATION *f = Irp->UserBuffer;
        memset(f, 0, sizeof(*f));
        f->VolumeCreationTime = v->Created;
        f->VolumeSerialNumber = v->Serial;
        f->VolumeLabelLength = (ULONG)wcslen(v->Label) * 2;
        memcpy(f->VolumeLabel, v->Label, f->VolumeLabelLength);
        *Info = sizeof(*f);
        return STATUS_SUCCESS;
    }
    case FileFsSizeInformation: {
        if (len < sizeof(FILE_FS_SIZE_INFORMATION)) return STATUS_BUFFER_TOO_SMALL;
        FILE_FS_SIZE_INFORMATION *f = Irp->UserBuffer;
        f->TotalAllocationUnits.QuadPart = (LONGLONG)v->Blocks;
        f->AvailableAllocationUnits.QuadPart = (LONGLONG)v->FreeBlocks;
        f->SectorsPerAllocationUnit = v->BlockSize / 512;
        f->BytesPerSector = 512;
        *Info = sizeof(*f);
        return STATUS_SUCCESS;
    }
    case FileFsAttributeInformation: {
        if (len < sizeof(FILE_FS_ATTRIBUTE_INFORMATION)) return STATUS_BUFFER_TOO_SMALL;
        FILE_FS_ATTRIBUTE_INFORMATION *f = Irp->UserBuffer;
        memset(f, 0, sizeof(*f));
        f->FileSystemAttributes = FILE_READ_ONLY_VOLUME | FILE_CASE_PRESERVED_NAMES | FILE_UNICODE_ON_DISK;
        f->MaximumComponentNameLength = 255;
        f->FileSystemNameLength = 8;
        for (int i = 0; i < 4; i++) f->FileSystemName[i] = v->Kind[i];
        *Info = sizeof(*f);
        return STATUS_SUCCESS;
    }
    default:
        return STATUS_INVALID_PARAMETER;
    }
}

static NTSTATUS E4Dispatch(PDEVICE_OBJECT Dev, PIRP Irp)
{
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    if (!Dev->DeviceExtension) {
        if (sp->MajorFunction == IRP_MJ_FILE_SYSTEM_CONTROL && sp->MinorFunction == IRP_MN_MOUNT_VOLUME)
            return FsRtlComplete(Irp, E4Mount(sp), 0);
        return FsRtlComplete(Irp, STATUS_INVALID_DEVICE_REQUEST, 0);
    }
    PE4_VCB v = Dev->DeviceExtension;
    ULONG_PTR info = 0;
    NTSTATUS st;
    ExAcquireFastMutex(&v->Lock);
    switch (sp->MajorFunction) {
    case IRP_MJ_CREATE: st = E4Create(v, Irp, sp); info = Irp->IoStatus.Information; break;
    case IRP_MJ_CLEANUP: case IRP_MJ_FLUSH_BUFFERS: st = STATUS_SUCCESS; break;
    case IRP_MJ_CLOSE:
        if (sp->FileObject->FsContext) ExFreePool(sp->FileObject->FsContext);
        if (sp->FileObject->FsContext2) ExFreePool(sp->FileObject->FsContext2);
        sp->FileObject->FsContext = sp->FileObject->FsContext2 = NULL;
        st = STATUS_SUCCESS;
        break;
    case IRP_MJ_READ: st = E4Read(v, Irp, sp, &info); break;
    case IRP_MJ_WRITE: case IRP_MJ_SET_INFORMATION: st = STATUS_MEDIA_WRITE_PROTECTED; break;
    case IRP_MJ_DIRECTORY_CONTROL: st = E4QueryDirectory(v, Irp, sp, &info); break;
    case IRP_MJ_QUERY_INFORMATION: st = E4QueryInfo(v, Irp, sp, &info); break;
    case IRP_MJ_QUERY_VOLUME_INFORMATION: st = E4QueryVolume(v, Irp, sp, &info); break;
    default: st = STATUS_INVALID_DEVICE_REQUEST; break;
    }
    ExReleaseFastMutex(&v->Lock);
    return FsRtlComplete(Irp, st, info);
}

NTSTATUS Ext4DriverEntry(PDRIVER_OBJECT Drv, PUNICODE_STRING Reg)
{
    UNREFERENCED_PARAMETER(Reg);
    E4Driver = Drv;
    PDEVICE_OBJECT ctl;
    NTSTATUS st = IoCreateDevice(Drv, 0, L"\\Device\\Ext4", FILE_DEVICE_DISK_FILE_SYSTEM, 0, FALSE, &ctl);
    if (!NT_SUCCESS(st)) return st;
    strcpy(ctl->Description, "ext4 file system");
    for (int i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++) Drv->MajorFunction[i] = E4Dispatch;
    return IoRegisterFileSystem(ctl);
}
