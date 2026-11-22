/*
 * pool.c - executive pool allocator (nonpaged; there is no paging yet)
 *
 * Small blocks come from 1 MB arenas with an address-ordered free list and
 * coalescing; blocks of 256 KB or more get whole pages from Mm.
 */
#include "../inc/apex.h"

#define POOL_ALIGN          16
#define POOL_MAGIC          0x4C50          /* 'PL' */
#define POOL_FLAG_FREE      0x0001
#define POOL_FLAG_LARGE     0x0002
#define POOL_ARENA_SIZE     (1024 * 1024)
#define POOL_LARGE_LIMIT    (256 * 1024)

typedef struct _POOL_HEADER {
    ULONG Size;                 /* whole block including header */
    ULONG Tag;
    USHORT Flags;
    USHORT Magic;
    struct _POOL_HEADER *NextFree;   /* valid only while free */
} __attribute__((aligned(POOL_ALIGN))) POOL_HEADER;   /* 16 bytes on x86, 32 on x86-64 */

_Static_assert(sizeof(POOL_HEADER) % POOL_ALIGN == 0, "pool header must keep blocks aligned");

static POOL_HEADER *ExpFreeList;
static POOL_STATISTICS ExpStats;

static BOOLEAN ExpAddArena(ULONG MinBytes)
{
    ULONG bytes = MAX((ULONG)POOL_ARENA_SIZE, ALIGN_UP(MinBytes + sizeof(POOL_HEADER), PAGE_SIZE));
    POOL_HEADER *h = MiAllocatePages(bytes / PAGE_SIZE);
    if (!h) return FALSE;
    h->Size = bytes;
    h->Tag = 0;
    h->Flags = POOL_FLAG_FREE;
    h->Magic = POOL_MAGIC;
    ExpStats.BytesFree += bytes;

    /* insert in address order and coalesce with neighbours */
    POOL_HEADER **pp = &ExpFreeList, *prev = NULL;
    while (*pp && *pp < h) { prev = *pp; pp = &(*pp)->NextFree; }
    h->NextFree = *pp;
    *pp = h;
    if (h->NextFree && (PUCHAR)h + h->Size == (PUCHAR)h->NextFree) {
        h->Size += h->NextFree->Size;
        h->NextFree = h->NextFree->NextFree;
    }
    if (prev && (PUCHAR)prev + prev->Size == (PUCHAR)h) {
        prev->Size += h->Size;
        prev->NextFree = h->NextFree;
    }
    return TRUE;
}

VOID ExInitializePool(VOID)
{
    ExpFreeList = NULL;
    if (!ExpAddArena(4 * POOL_ARENA_SIZE))
        KeBugCheckEx(PHASE0_INITIALIZATION_FAILED, 2, 0, 0, 0);
}

PVOID ExAllocatePoolWithTag(POOL_TYPE PoolType, SIZE_T NumberOfBytes, ULONG Tag)
{
    UNREFERENCED_PARAMETER(PoolType);
    if (NumberOfBytes == 0) NumberOfBytes = 1;
    ULONG need = ALIGN_UP(NumberOfBytes + sizeof(POOL_HEADER), POOL_ALIGN);

    if (need >= POOL_LARGE_LIMIT) {
        ULONG pages = BYTES_TO_PAGES(need);
        POOL_HEADER *h = MiAllocatePages(pages);
        if (!h) return NULL;
        h->Size = pages * PAGE_SIZE;
        h->Tag = Tag;
        h->Flags = POOL_FLAG_LARGE;
        h->Magic = POOL_MAGIC;
        ULONG f = KiDisableInterrupts();
        ExpStats.LargeAllocations++;
        ExpStats.BytesAllocated += h->Size;
        KiRestoreInterrupts(f);
        return h + 1;
    }

    ULONG f = KiDisableInterrupts();
    for (int attempt = 0; attempt < 2; attempt++) {
        POOL_HEADER **pp = &ExpFreeList;
        while (*pp) {
            POOL_HEADER *b = *pp;
            if (b->Size >= need) {
                if (b->Size - need >= 64) {          /* split; remainder stays in place */
                    POOL_HEADER *rest = (POOL_HEADER *)((PUCHAR)b + need);
                    rest->Size = b->Size - need;
                    rest->Tag = 0;
                    rest->Flags = POOL_FLAG_FREE;
                    rest->Magic = POOL_MAGIC;
                    rest->NextFree = b->NextFree;
                    *pp = rest;
                    b->Size = need;
                } else {
                    *pp = b->NextFree;
                }
                b->Flags = 0;
                b->Tag = Tag;
                b->NextFree = NULL;
                ExpStats.Allocations++;
                ExpStats.BytesAllocated += b->Size;
                ExpStats.BytesFree -= b->Size;
                KiRestoreInterrupts(f);
                return b + 1;
            }
            pp = &b->NextFree;
        }
        if (!ExpAddArena(need)) break;
    }
    KiRestoreInterrupts(f);
    return NULL;
}

PVOID ExAllocatePoolZero(POOL_TYPE PoolType, SIZE_T NumberOfBytes, ULONG Tag)
{
    PVOID p = ExAllocatePoolWithTag(PoolType, NumberOfBytes, Tag);
    if (p) memset(p, 0, NumberOfBytes);
    return p;
}

VOID ExFreePoolWithTag(PVOID P, ULONG Tag)
{
    UNREFERENCED_PARAMETER(Tag);
    if (!P) return;
    POOL_HEADER *h = (POOL_HEADER *)P - 1;
    if (h->Magic != POOL_MAGIC || (h->Flags & POOL_FLAG_FREE))
        KeBugCheckEx(BAD_POOL_HEADER, 3, (ULONG_PTR)P, h->Magic, h->Flags);

    if (h->Flags & POOL_FLAG_LARGE) {
        ULONG f = KiDisableInterrupts();
        ExpStats.BytesAllocated -= h->Size;
        ExpStats.LargeAllocations--;
        KiRestoreInterrupts(f);
        h->Magic = 0;
        MiFreePages(h, h->Size / PAGE_SIZE);
        return;
    }

    ULONG f = KiDisableInterrupts();
    ExpStats.Allocations--;
    ExpStats.BytesAllocated -= h->Size;
    ExpStats.BytesFree += h->Size;
    h->Flags = POOL_FLAG_FREE;
    POOL_HEADER **pp = &ExpFreeList, *prev = NULL;
    while (*pp && *pp < h) { prev = *pp; pp = &(*pp)->NextFree; }
    h->NextFree = *pp;
    *pp = h;
    if (h->NextFree && (PUCHAR)h + h->Size == (PUCHAR)h->NextFree) {
        h->Size += h->NextFree->Size;
        h->NextFree = h->NextFree->NextFree;
    }
    if (prev && (PUCHAR)prev + prev->Size == (PUCHAR)h) {
        prev->Size += h->Size;
        prev->NextFree = h->NextFree;
    }
    KiRestoreInterrupts(f);
}

VOID ExQueryPoolStatistics(POOL_STATISTICS *Stats)
{
    ULONG f = KiDisableInterrupts();
    *Stats = ExpStats;
    KiRestoreInterrupts(f);
}

/* ------------------------------------------------------------ fast mutex */
VOID ExInitializeFastMutex(PFAST_MUTEX M)
{
    M->Count = 1;
    M->Owner = NULL;
    KeInitializeEvent(&M->Event, SynchronizationEvent, FALSE);
}

VOID ExAcquireFastMutex(PFAST_MUTEX M)
{
    for (;;) {
        ULONG f = KiDisableInterrupts();
        if (M->Count == 1) {
            M->Count = 0;
            M->Owner = KeGetCurrentThread();
            KiRestoreInterrupts(f);
            return;
        }
        KiRestoreInterrupts(f);
        KeWaitForSingleObject(&M->Event, Executive, KernelMode, FALSE, NULL);
    }
}

VOID ExReleaseFastMutex(PFAST_MUTEX M)
{
    ULONG f = KiDisableInterrupts();
    M->Count = 1;
    M->Owner = NULL;
    KiRestoreInterrupts(f);
    KeSetEvent(&M->Event, 0, FALSE);
}
