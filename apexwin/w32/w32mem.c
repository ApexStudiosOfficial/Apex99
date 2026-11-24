/*
 * w32mem.c - memory for Windows programs: the low 2 GB (VirtualAlloc) and heaps.
 *
 * Each Windows program has its own low 2 GB (an MM_SPACE): the regions list holds every
 * program's, told apart by Pid, and the work on a program's pages happens in its space.
 * Reservations are 64 KB aligned like Windows'; committed pages are zeroed 4 KB pages.
 *
 * Heaps: segments of committed memory carved into blocks with 16-byte headers (size,
 * previous size, the size asked for, a check word), free blocks in size bins, merged with
 * their neighbours when freed. Blocks of 512 KB and more get their own region.
 */
#include "w32.h"

typedef struct _W32_REGION {
    LIST_ENTRY Link;
    ULONG Base, Size;                       /* bytes, a multiple of 4 KB */
    ULONG Pid;
    ULONG Type;                             /* MEM_PRIVATE or MEM_IMAGE */
    ULONG Protect;
    PULONG Committed;                       /* a bit per page */
} W32_REGION;

static LIST_ENTRY Regions;                   /* sorted by Base */
static FAST_MUTEX VmLock;
static BOOLEAN VmReady;
static ULONG VmPid;                          /* whose regions the helpers below look at */
static PMM_SPACE VmOldSpace;

static VOID VmEnter(PW32_PROCESS P)
{
    if (P == W32_SHARED) {
        /* the shared top of the low 2 GB (thread stacks): mapped in every space */
        ExAcquireFastMutex(&VmLock);
        VmPid = 0;
        VmOldSpace = MmAttachSpace(KeGetCurrentThread()->AddressSpace);
        return;
    }
    if (!P) P = W32CurrentProcess();
    ExAcquireFastMutex(&VmLock);
    VmPid = P ? P->Pid : 0xFFFFFFFF;
    VmOldSpace = P && P->Space ? MmAttachSpace(P->Space) : MmAttachSpace(KeGetCurrentThread()->AddressSpace);
}
static VOID VmLeave(VOID)
{
    MmAttachSpace(VmOldSpace);
    ExReleaseFastMutex(&VmLock);
}
#define MINE(r) ((r)->Pid == VmPid || (r)->Pid == 0)
#define LOW_END (VmPid ? MM_SHARED_BASE : TOP_START)
#define LOW_START (VmPid ? DYN_START : MM_SHARED_BASE)

#define LOW_LIMIT   0x00010000u
#define DYN_START   0x20000000u              /* where allocations without an address go (images sit lower) */
#define TOP_START   MM_SHARED_END            /* the last page table's worth is each space's own */

static VOID VmInit(VOID)
{
    if (VmReady) return;
    InitializeListHead(&Regions);
    ExInitializeFastMutex(&VmLock);
    VmReady = TRUE;
}

static W32_REGION *FindRegion(ULONG Va)
{
    for (PLIST_ENTRY e = Regions.Flink; e != &Regions; e = e->Flink) {
        W32_REGION *r = CONTAINING_RECORD(e, W32_REGION, Link);
        if (!MINE(r)) continue;
        if (Va >= r->Base && Va < r->Base + r->Size) return r;
        if (r->Base > Va) break;
    }
    return NULL;
}

static BOOLEAN RangeFree(ULONG Base, ULONG Size)
{
    if (Base < LOW_LIMIT || Base + Size > (VmPid ? MM_SHARED_BASE : TOP_START) || Base + Size < Base) return FALSE;
    if (!VmPid && Base < MM_SHARED_BASE) return FALSE;
    for (PLIST_ENTRY e = Regions.Flink; e != &Regions; e = e->Flink) {
        W32_REGION *r = CONTAINING_RECORD(e, W32_REGION, Link);
        if (MINE(r) && Base < r->Base + r->Size && r->Base < Base + Size) return FALSE;
    }
    return TRUE;
}

static ULONG FindFree(ULONG Size, BOOLEAN TopDown)
{
    ULONG sz = ALIGN_UP(Size, 0x10000);
    if (TopDown) {
        for (ULONG b = ALIGN_DOWN(LOW_END - sz, 0x10000); b >= LOW_START; b -= 0x10000) {
            if (RangeFree(b, sz)) return b;
            /* skip below the region in the way */
            W32_REGION *r = NULL;
            for (PLIST_ENTRY e = Regions.Flink; e != &Regions; e = e->Flink) {
                W32_REGION *x = CONTAINING_RECORD(e, W32_REGION, Link);
                if (MINE(x) && b < x->Base + x->Size && x->Base < b + sz) { r = x; break; }
            }
            if (r && r->Base >= sz) b = ALIGN_DOWN(r->Base - sz, 0x10000) + 0x10000;
            if (b < LOW_START + 0x10000) break;
        }
        return 0;
    }
    ULONG b = LOW_START;
    for (PLIST_ENTRY e = Regions.Flink; e != &Regions; e = e->Flink) {
        W32_REGION *r = CONTAINING_RECORD(e, W32_REGION, Link);
        if (!MINE(r) || r->Base + r->Size <= b) continue;
        if (r->Base >= b + sz) break;
        b = ALIGN_UP(r->Base + r->Size, 0x10000);
    }
    return b + sz <= LOW_END ? b : 0;
}

static VOID InsertRegion(W32_REGION *n)
{
    PLIST_ENTRY e = Regions.Flink;
    for (; e != &Regions; e = e->Flink) if (CONTAINING_RECORD(e, W32_REGION, Link)->Base > n->Base) break;
    InsertTailList(e, &n->Link);    /* before e */
}

static BOOLEAN CommitPages(W32_REGION *r, ULONG Va, ULONG Size)
{
    for (ULONG a = ALIGN_DOWN(Va, PAGE_SIZE); a < Va + Size; a += PAGE_SIZE) {
        ULONG i = (a - r->Base) / PAGE_SIZE;
        if (r->Committed[i >> 5] & (1u << (i & 31))) continue;
        PVOID page = MiAllocatePages(1);
        if (!page) return FALSE;
        memset(page, 0, PAGE_SIZE);
        if (!MmMapUserPage(a, page)) { MiFreePages(page, 1); return FALSE; }
        r->Committed[i >> 5] |= 1u << (i & 31);
    }
    return TRUE;
}

static VOID DecommitPages(W32_REGION *r, ULONG Va, ULONG Size)
{
    for (ULONG a = ALIGN_DOWN(Va, PAGE_SIZE); a < Va + Size && a < r->Base + r->Size; a += PAGE_SIZE) {
        ULONG i = (a - r->Base) / PAGE_SIZE;
        if (!(r->Committed[i >> 5] & (1u << (i & 31)))) continue;
        PVOID page = MmUnmapUserPage(a);
        if (page) MiFreePages(page, 1);
        r->Committed[i >> 5] &= ~(1u << (i & 31));
    }
}

PVOID W32VirtualAlloc(PW32_PROCESS P, ULONG Address, ULONG Size, ULONG Type, ULONG Protect)
{
    VmInit();
    if (!Size) { W32SetLastError(ERROR_INVALID_PARAMETER); return NULL; }
    VmEnter(P);
    PVOID result = NULL;
    if (Type & MEM_RESERVE) {
        ULONG base, size;
        if (Address) {
            base = ALIGN_DOWN(Address, 0x10000);
            size = ALIGN_UP(Address + Size, PAGE_SIZE) - base;
            if (!RangeFree(base, size)) { VmLeave(); W32SetLastError(ERROR_INVALID_ADDRESS); return NULL; }
        } else {
            size = ALIGN_UP(Size, PAGE_SIZE);
            base = FindFree(size, (Type & MEM_TOP_DOWN) != 0);
            if (!base) { VmLeave(); W32SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
        }
        W32_REGION *r = ExAllocatePoolZero(NonPagedPool, sizeof(W32_REGION), 'gR23');
        PULONG bits = ExAllocatePoolZero(NonPagedPool, ALIGN_UP(size / PAGE_SIZE, 32) / 8 + 4, 'gR23');
        if (!r || !bits) {
            if (r) ExFreePool(r);
            if (bits) ExFreePool(bits);
            VmLeave();
            W32SetLastError(ERROR_NOT_ENOUGH_MEMORY);
            return NULL;
        }
        r->Base = base;
        r->Size = size;
        r->Pid = VmPid;
        r->Type = (Type & MEM_IMAGE) ? MEM_IMAGE : MEM_PRIVATE;
        r->Protect = Protect;
        r->Committed = bits;
        InsertRegion(r);
        result = (PVOID)(Address ? Address : base);
        if (Type & MEM_COMMIT) {
            if (!CommitPages(r, Address ? Address : base, Address ? Size : size)) {
                DecommitPages(r, base, size);
                RemoveEntryList(&r->Link);
                ExFreePool(r->Committed);
                ExFreePool(r);
                VmLeave();
                W32SetLastError(ERROR_NOT_ENOUGH_MEMORY);
                return NULL;
            }
            result = (PVOID)ALIGN_DOWN(Address ? Address : base, PAGE_SIZE);
        } else result = (PVOID)base;
    } else if (Type & MEM_COMMIT) {
        W32_REGION *r = FindRegion(Address);
        if (!r || Address + Size > r->Base + r->Size) { VmLeave(); W32SetLastError(ERROR_INVALID_ADDRESS); return NULL; }
        if (!CommitPages(r, Address, Size)) { VmLeave(); W32SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
        result = (PVOID)ALIGN_DOWN(Address, PAGE_SIZE);
    } else W32SetLastError(ERROR_INVALID_PARAMETER);
    VmLeave();
    return result;
}

BOOL W32VirtualFree(PW32_PROCESS P, ULONG Address, ULONG Size, ULONG Type)
{
    VmInit();
    UNREFERENCED_PARAMETER(P);
    VmEnter(P);
    W32_REGION *r = FindRegion(Address);
    if (!r) { VmLeave(); W32SetLastError(ERROR_INVALID_ADDRESS); return FALSE; }
    if (Type & MEM_RELEASE) {
        if (Address != r->Base) { VmLeave(); W32SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
        DecommitPages(r, r->Base, r->Size);
        RemoveEntryList(&r->Link);
        ExFreePool(r->Committed);
        ExFreePool(r);
    } else if (Type & MEM_DECOMMIT) {
        DecommitPages(r, Address, Size ? Size : r->Base + r->Size - Address);
    }
    VmLeave();
    return TRUE;
}

BOOLEAN W32VirtualQuery(ULONG Address, PULONG Base, PULONG AllocBase, PULONG Size, PULONG State, PULONG Protect, PULONG Type)
{
    VmInit();
    VmEnter(NULL);
    W32_REGION *r = FindRegion(Address);
    ULONG page = ALIGN_DOWN(Address, PAGE_SIZE);
    if (!r) {
        /* free: up to the next region */
        ULONG end = MM_USER_LIMIT;
        for (PLIST_ENTRY e = Regions.Flink; e != &Regions; e = e->Flink) {
            W32_REGION *x = CONTAINING_RECORD(e, W32_REGION, Link);
            if (MINE(x) && x->Base > page) { end = x->Base; break; }
        }
        *Base = page; *AllocBase = 0; *Size = end - page; *State = MEM_FREE; *Protect = PAGE_NOACCESS; *Type = 0;
        VmLeave();
        return Address < MM_USER_LIMIT;
    }
    ULONG i = (page - r->Base) / PAGE_SIZE, n = r->Size / PAGE_SIZE;
    BOOLEAN c = (r->Committed[i >> 5] >> (i & 31)) & 1;
    ULONG j = i;
    while (j < n && (BOOLEAN)((r->Committed[j >> 5] >> (j & 31)) & 1) == c) j++;
    *Base = page; *AllocBase = r->Base; *Size = (j - i) * PAGE_SIZE;
    *State = c ? MEM_COMMIT : MEM_RESERVE;
    *Protect = c ? (r->Protect ? r->Protect : PAGE_READWRITE) : 0;
    *Type = r->Type;
    VmLeave();
    return TRUE;
}

BOOLEAN W32IsMapped(ULONG Address, ULONG Size)
{
    if (Address >= MM_USER_LIMIT) return Address >= MM_KSEG0_BASE;   /* the kernel's own memory */
    if (!Address) return FALSE;
    for (ULONG a = ALIGN_DOWN(Address, PAGE_SIZE); a < Address + Size; a += PAGE_SIZE) {
        if (!MmUserPageAddress(a)) return FALSE;
        if (a + PAGE_SIZE < a) break;
    }
    return TRUE;
}

VOID W32FreeProcessMemory(PW32_PROCESS P)
{
    VmInit();
    /* heaps are made of regions, so they go with them */
    while (!IsListEmpty(&P->Heaps)) {
        PLIST_ENTRY e = RemoveHeadList(&P->Heaps);
        ExFreePool(e);       /* W32_HEAP starts with its link (below) */
    }
    VmEnter(P);
    for (PLIST_ENTRY e = Regions.Flink; e != &Regions;) {
        W32_REGION *r = CONTAINING_RECORD(e, W32_REGION, Link);
        e = e->Flink;
        if (r->Pid != VmPid || !VmPid) continue;
        DecommitPages(r, r->Base, r->Size);
        RemoveEntryList(&r->Link);
        ExFreePool(r->Committed);
        ExFreePool(r);
    }
    VmLeave();
}

/* ------------------------------------------------------------ heaps */
#define HB_USED     1u
#define HB_LAST     2u                       /* the last block of its segment */
#define HB_MAGIC    0x48A9
#define HDR         16u
#define MIN_BLOCK   32u
#define NBINS       64                       /* 32, 40, ... 536 bytes; then the big list */
#define SEG_SIZE    0x100000u                /* 1 MB segments */
#define BIG_BLOCK   0x80000u                 /* 512 KB: a region of its own */

typedef struct _HBLOCK {
    ULONG Size;                              /* with the header, a multiple of 8; low bits: flags */
    ULONG Prev;                              /* the size of the block before (0 = first) */
    ULONG Asked;                             /* what the program asked for */
    USHORT Magic, Heap;                      /* check word and the heap's number */
} HBLOCK;
typedef struct _HFREE { HBLOCK H; struct _HFREE *Next, *PrevFree; } HFREE;

typedef struct _W32_HEAP {
    LIST_ENTRY Link;                         /* the process's heaps */
    ULONG Magic;
    USHORT Number;
    ULONG Flags, Max;
    PW32_PROCESS Process;
    FAST_MUTEX Lock;
    HFREE *Bins[NBINS + 1];
    ULONG Segments[64];                      /* bases */
    ULONG SegmentCount;
    ULONG Big[256];                          /* big blocks: their regions */
    ULONG BigCount;
    ULONG Allocated;
} W32_HEAP;
#define HEAP_MAGIC 0x50414548               /* 'HEAP' */
static USHORT HeapNumbers;

static inline ULONG BSize(HBLOCK *b) { return b->Size & ~7u; }
static inline HBLOCK *NextBlock(HBLOCK *b) { return (HBLOCK *)((PUCHAR)b + BSize(b)); }
static inline HBLOCK *PrevBlock(HBLOCK *b) { return b->Prev ? (HBLOCK *)((PUCHAR)b - b->Prev) : NULL; }
static inline ULONG BinOf(ULONG Size) { return Size < MIN_BLOCK + NBINS * 8 ? (Size - MIN_BLOCK) / 8 : NBINS; }

static VOID BinInsert(W32_HEAP *h, HFREE *f)
{
    ULONG bin = BinOf(BSize(&f->H));
    f->PrevFree = NULL;
    f->Next = h->Bins[bin];
    if (f->Next) f->Next->PrevFree = f;
    h->Bins[bin] = f;
}

static VOID BinRemove(W32_HEAP *h, HFREE *f)
{
    ULONG bin = BinOf(BSize(&f->H));
    if (f->PrevFree) f->PrevFree->Next = f->Next; else h->Bins[bin] = f->Next;
    if (f->Next) f->Next->PrevFree = f->PrevFree;
}

static W32_HEAP *HeapOf(HANDLE Heap)
{
    W32_HEAP *h = (W32_HEAP *)Heap;
    if (!h || (ULONG)h < MM_KSEG0_BASE || h->Magic != HEAP_MAGIC) return NULL;
    return h;
}

static BOOLEAN AddSegment(W32_HEAP *h, ULONG Need)
{
    if (h->SegmentCount >= ARRAYSIZE(h->Segments)) return FALSE;
    ULONG size = MAX(SEG_SIZE, ALIGN_UP(Need + 64, 0x10000));
    PUCHAR seg = W32VirtualAlloc(h->Process, 0, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!seg) return FALSE;
    h->Segments[h->SegmentCount++] = (ULONG)seg;
    HFREE *f = (HFREE *)seg;
    f->H.Size = size | HB_LAST;
    f->H.Prev = 0;
    f->H.Magic = HB_MAGIC;
    f->H.Heap = h->Number;
    BinInsert(h, f);
    return TRUE;
}

HANDLE W32HeapCreate(PW32_PROCESS P, ULONG Flags, ULONG Initial, ULONG Max)
{
    UNREFERENCED_PARAMETER(Initial);
    W32_HEAP *h = ExAllocatePoolZero(NonPagedPool, sizeof(W32_HEAP), 'pH23');
    if (!h) return NULL;
    h->Magic = HEAP_MAGIC;
    h->Number = ++HeapNumbers;
    h->Flags = Flags;
    h->Max = Max;
    h->Process = P;
    ExInitializeFastMutex(&h->Lock);
    if (P) InsertTailList(&P->Heaps, &h->Link);
    else InitializeListHead(&h->Link);
    return h;
}

BOOL W32HeapDestroy(HANDLE Heap)
{
    W32_HEAP *h = HeapOf(Heap);
    if (!h) return FALSE;
    if (h->Process && Heap == h->Process->ProcessHeap) return FALSE;
    for (ULONG i = 0; i < h->SegmentCount; i++) W32VirtualFree(h->Process, h->Segments[i], 0, MEM_RELEASE);
    for (ULONG i = 0; i < h->BigCount; i++) if (h->Big[i]) W32VirtualFree(h->Process, h->Big[i], 0, MEM_RELEASE);
    RemoveEntryList(&h->Link);
    h->Magic = 0;
    ExFreePool(h);
    return TRUE;
}

static HBLOCK *BlockOf(W32_HEAP *h, LPCVOID Ptr)
{
    if (!Ptr || ((ULONG)Ptr & 7) || (ULONG)Ptr < HDR) return NULL;
    HBLOCK *b = (HBLOCK *)((PUCHAR)Ptr - HDR);
    if (!W32IsMapped((ULONG)b, HDR)) return NULL;
    if (b->Magic != HB_MAGIC || (h && b->Heap != h->Number) || !(b->Size & HB_USED)) return NULL;
    return b;
}

static PVOID BigAlloc(W32_HEAP *h, ULONG Size, ULONG Flags)
{
    ULONG total = ALIGN_UP(Size + HDR, PAGE_SIZE);
    PUCHAR r = W32VirtualAlloc(h->Process, 0, total, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!r) return NULL;
    ULONG slot = h->BigCount;
    for (ULONG i = 0; i < h->BigCount; i++) if (!h->Big[i]) { slot = i; break; }
    if (slot >= ARRAYSIZE(h->Big)) { W32VirtualFree(h->Process, (ULONG)r, 0, MEM_RELEASE); return NULL; }
    h->Big[slot] = (ULONG)r;
    if (slot == h->BigCount) h->BigCount++;
    HBLOCK *b = (HBLOCK *)r;
    b->Size = total | HB_USED | HB_LAST | 4;     /* 4: a big block */
    b->Prev = 0;
    b->Asked = Size;
    b->Magic = HB_MAGIC;
    b->Heap = h->Number;
    UNREFERENCED_PARAMETER(Flags);           /* the pages come zeroed */
    return r + HDR;
}

static PVOID AllocLocked(W32_HEAP *h, ULONG Size, ULONG Flags)
{
    if (Size >= BIG_BLOCK) return BigAlloc(h, Size, Flags);
    ULONG need = MAX(ALIGN_UP(Size + HDR, 8), MIN_BLOCK);
    for (int pass = 0; pass < 2; pass++) {
        for (ULONG bin = BinOf(need); bin <= NBINS; bin++) {
            HFREE *best = NULL;
            for (HFREE *f = h->Bins[bin]; f; f = f->Next) {
                if (BSize(&f->H) < need) continue;
                if (bin < NBINS) { best = f; break; }
                if (!best || BSize(&f->H) < BSize(&best->H)) best = f;     /* the big list: best fit */
                if (BSize(&f->H) == need) break;
            }
            if (!best) continue;
            BinRemove(h, best);
            HBLOCK *b = &best->H;
            ULONG have = BSize(b);
            BOOLEAN last = (b->Size & HB_LAST) != 0;
            if (have - need >= MIN_BLOCK) {
                /* split: the rest stays free */
                HFREE *rest = (HFREE *)((PUCHAR)b + need);
                rest->H.Size = (have - need) | (last ? HB_LAST : 0);
                rest->H.Prev = need;
                rest->H.Magic = HB_MAGIC;
                rest->H.Heap = h->Number;
                if (!last) NextBlock(&rest->H)->Prev = have - need;
                BinInsert(h, rest);
                b->Size = need | HB_USED;
            } else b->Size = have | HB_USED | (last ? HB_LAST : 0);
            b->Asked = Size;
            PUCHAR p = (PUCHAR)b + HDR;
            if (Flags & HEAP_ZERO_MEMORY) memset(p, 0, Size);
            h->Allocated += BSize(b);
            return p;
        }
        if (pass || !AddSegment(h, need)) break;
    }
    return NULL;
}

static VOID FreeLocked(W32_HEAP *h, HBLOCK *b)
{
    if (b->Size & 4) {          /* big */
        for (ULONG i = 0; i < h->BigCount; i++)
            if (h->Big[i] == (ULONG)b) { h->Big[i] = 0; W32VirtualFree(h->Process, (ULONG)b, 0, MEM_RELEASE); return; }
        return;
    }
    h->Allocated -= BSize(b);
    ULONG size = BSize(b);
    BOOLEAN last = (b->Size & HB_LAST) != 0;
    /* merge with the next block */
    if (!last) {
        HBLOCK *n = NextBlock(b);
        if (!(n->Size & HB_USED)) {
            BinRemove(h, (HFREE *)n);
            last = (n->Size & HB_LAST) != 0;
            size += BSize(n);
        }
    }
    /* and the previous one */
    HBLOCK *p = PrevBlock(b);
    if (p && !(p->Size & HB_USED)) {
        BinRemove(h, (HFREE *)p);
        size += BSize(p);
        b = p;
    }
    b->Size = size | (last ? HB_LAST : 0);
    b->Magic = HB_MAGIC;
    b->Heap = h->Number;
    if (!last) NextBlock(b)->Prev = size;
    BinInsert(h, (HFREE *)b);
}

PVOID W32HeapAlloc(HANDLE Heap, ULONG Flags, ULONG Size)
{
    W32_HEAP *h = HeapOf(Heap);
    if (!h) { W32SetLastError(ERROR_INVALID_HANDLE); return NULL; }
    if (Size > 0x7FF00000) { W32SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    ExAcquireFastMutex(&h->Lock);
    PVOID p = AllocLocked(h, Size, Flags);
    ExReleaseFastMutex(&h->Lock);
    if (!p) {
        W32SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        if ((Flags | h->Flags) & HEAP_GENERATE_EXCEPTIONS) W32RaiseException(0xC0000017, 0, 0, NULL);
    }
    return p;
}

BOOL W32HeapFree(HANDLE Heap, ULONG Flags, PVOID Ptr)
{
    UNREFERENCED_PARAMETER(Flags);
    if (!Ptr) return TRUE;
    W32_HEAP *h = HeapOf(Heap);
    if (!h) { W32SetLastError(ERROR_INVALID_HANDLE); return FALSE; }
    ExAcquireFastMutex(&h->Lock);
    HBLOCK *b = BlockOf(h, Ptr);
    if (b) FreeLocked(h, b);
    ExReleaseFastMutex(&h->Lock);
    if (!b) { W32LOG("W32: HeapFree of a bad pointer %p\n", Ptr); W32SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    return TRUE;
}

ULONG W32HeapSize(HANDLE Heap, ULONG Flags, LPCVOID Ptr)
{
    UNREFERENCED_PARAMETER(Flags);
    W32_HEAP *h = HeapOf(Heap);
    HBLOCK *b = h ? BlockOf(h, Ptr) : NULL;
    if (!b) { W32SetLastError(ERROR_INVALID_PARAMETER); return (ULONG)-1; }
    return b->Asked;
}

BOOLEAN W32HeapValid(HANDLE Heap, LPCVOID Ptr)
{
    W32_HEAP *h = HeapOf(Heap);
    return h && (!Ptr || BlockOf(h, Ptr) != NULL);
}

PVOID W32HeapReAlloc(HANDLE Heap, ULONG Flags, PVOID Ptr, ULONG Size)
{
    W32_HEAP *h = HeapOf(Heap);
    if (!h) { W32SetLastError(ERROR_INVALID_HANDLE); return NULL; }
    if (!Ptr) return (Flags & HEAP_REALLOC_IN_PLACE_ONLY) ? NULL : W32HeapAlloc(Heap, Flags, Size);
    ExAcquireFastMutex(&h->Lock);
    HBLOCK *b = BlockOf(h, Ptr);
    if (!b) { ExReleaseFastMutex(&h->Lock); W32SetLastError(ERROR_INVALID_PARAMETER); return NULL; }
    ULONG old = b->Asked;
    ULONG need = MAX(ALIGN_UP(Size + HDR, 8), MIN_BLOCK);
    if (!(b->Size & 4) && Size < BIG_BLOCK) {
        ULONG have = BSize(b);
        if (need <= have) {
            /* shrinking (or a little growth that fits): stays put; give back a big enough tail */
            if (have - need >= MIN_BLOCK * 4) {
                BOOLEAN last = (b->Size & HB_LAST) != 0;
                b->Size = need | HB_USED;
                HBLOCK *t = (HBLOCK *)((PUCHAR)b + need);
                t->Size = (have - need) | HB_USED | (last ? HB_LAST : 0);
                t->Prev = need;
                t->Magic = HB_MAGIC;
                t->Heap = h->Number;
                if (!last) NextBlock(t)->Prev = have - need;
                FreeLocked(h, t);
            }
            if ((Flags & HEAP_ZERO_MEMORY) && Size > old) memset((PUCHAR)Ptr + old, 0, Size - old);
            b->Asked = Size;
            ExReleaseFastMutex(&h->Lock);
            return Ptr;
        }
        /* growing into a free neighbour */
        if (!(b->Size & HB_LAST)) {
            HBLOCK *n = NextBlock(b);
            if (!(n->Size & HB_USED) && have + BSize(n) >= need) {
                BinRemove(h, (HFREE *)n);
                BOOLEAN last = (n->Size & HB_LAST) != 0;
                ULONG total = have + BSize(n);
                if (total - need >= MIN_BLOCK) {
                    HFREE *rest = (HFREE *)((PUCHAR)b + need);
                    rest->H.Size = (total - need) | (last ? HB_LAST : 0);
                    rest->H.Prev = need;
                    rest->H.Magic = HB_MAGIC;
                    rest->H.Heap = h->Number;
                    if (!last) NextBlock(&rest->H)->Prev = total - need;
                    BinInsert(h, rest);
                    b->Size = need | HB_USED;
                } else {
                    b->Size = total | HB_USED | (last ? HB_LAST : 0);
                    if (!last) NextBlock(b)->Prev = total;
                }
                h->Allocated += BSize(b) - have;
                if (Flags & HEAP_ZERO_MEMORY) memset((PUCHAR)Ptr + old, 0, Size - old);
                b->Asked = Size;
                ExReleaseFastMutex(&h->Lock);
                return Ptr;
            }
        }
    } else if ((b->Size & 4) && Size <= BSize(b) - HDR && Size >= BIG_BLOCK / 2) {
        if ((Flags & HEAP_ZERO_MEMORY) && Size > old) memset((PUCHAR)Ptr + old, 0, Size - old);
        b->Asked = Size;
        ExReleaseFastMutex(&h->Lock);
        return Ptr;
    }
    if (Flags & HEAP_REALLOC_IN_PLACE_ONLY) { ExReleaseFastMutex(&h->Lock); W32SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    PVOID n = AllocLocked(h, Size, Flags & HEAP_ZERO_MEMORY);
    if (n) {
        memcpy(n, Ptr, MIN(old, Size));
        FreeLocked(h, BlockOf(h, Ptr));
    }
    ExReleaseFastMutex(&h->Lock);
    if (!n) W32SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return n;
}

/* ApexOS's own allocations for a program (strings it hands back, structures): the process heap */
PVOID W32Alloc(ULONG Size)
{
    PW32_PROCESS P = W32CurrentProcess();
    if (P && P->ProcessHeap) return W32HeapAlloc(P->ProcessHeap, HEAP_ZERO_MEMORY, Size);
    return ExAllocatePoolZero(NonPagedPool, Size ? Size : 1, 'lA23');
}

VOID W32Free(PVOID Ptr)
{
    if (!Ptr) return;
    if ((ULONG)Ptr >= MM_KSEG0_BASE) { ExFreePool(Ptr); return; }
    HBLOCK *b = BlockOf(NULL, Ptr);
    if (!b) return;
    PW32_PROCESS P = W32CurrentProcess();
    if (P && P->ProcessHeap) W32HeapFree(P->ProcessHeap, 0, Ptr);
}
