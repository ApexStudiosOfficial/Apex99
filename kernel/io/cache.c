/*
 * cache.c - block cache (a small Cc): caches device sectors for the file
 * systems. Reads fill the cache; writes go straight to the disk and update
 * the cache (write-through), so nothing is lost if the VM is switched off.
 */
#include "../inc/apex.h"

#define CC_ENTRIES      4096
#define CC_BUCKETS      2048
#define CC_BLOCK_MAX    2048
#define CC_RUN_MAX      32          /* sectors per device request on a miss */
#define CC_NONE         0xFFFF

typedef struct _CC_ENTRY {
    PDEVICE_OBJECT Device;
    ULONGLONG Lba;
    USHORT Next;
    UCHAR Referenced;
    UCHAR Valid;
} CC_ENTRY;

static CC_ENTRY *CcEntries;
static PUCHAR CcData;
static USHORT CcBuckets[CC_BUCKETS];
static ULONG CcHand;
static FAST_MUTEX CcLock;
static PUCHAR CcRunBuffer;
static BOOLEAN CcReady;
ULONG CcHits, CcMisses;

static BOOLEAN CcInit(VOID)
{
    if (CcReady) return TRUE;
    CcEntries = ExAllocatePoolZero(NonPagedPool, sizeof(CC_ENTRY) * CC_ENTRIES, 'tEcC');
    CcData = ExAllocatePoolWithTag(NonPagedPool, CC_ENTRIES * CC_BLOCK_MAX, 'taDC');
    CcRunBuffer = ExAllocatePoolWithTag(NonPagedPool, CC_RUN_MAX * CC_BLOCK_MAX, 'nuRC');
    if (!CcEntries || !CcData || !CcRunBuffer) return FALSE;
    for (int i = 0; i < CC_BUCKETS; i++) CcBuckets[i] = CC_NONE;
    ExInitializeFastMutex(&CcLock);
    CcReady = TRUE;
    return TRUE;
}

static inline ULONG CcHash(PDEVICE_OBJECT Dev, ULONGLONG Lba)
{
    return (ULONG)(((ULONG_PTR)Dev >> 4) * 2654435761u + (ULONG)Lba * 40503u + (ULONG)(Lba >> 32)) % CC_BUCKETS;
}

static CC_ENTRY *CcLookup(PDEVICE_OBJECT Dev, ULONGLONG Lba)
{
    for (USHORT i = CcBuckets[CcHash(Dev, Lba)]; i != CC_NONE; i = CcEntries[i].Next)
        if (CcEntries[i].Valid && CcEntries[i].Device == Dev && CcEntries[i].Lba == Lba)
            return &CcEntries[i];
    return NULL;
}

static VOID CcUnlink(USHORT Index)
{
    CC_ENTRY *e = &CcEntries[Index];
    USHORT *pp = &CcBuckets[CcHash(e->Device, e->Lba)];
    while (*pp != CC_NONE && *pp != Index) pp = &CcEntries[*pp].Next;
    if (*pp == Index) *pp = e->Next;
    e->Valid = 0;
}

static VOID CcInsert(PDEVICE_OBJECT Dev, ULONGLONG Lba, PVOID Data, ULONG Size)
{
    CC_ENTRY *e = CcLookup(Dev, Lba);
    if (!e) {
        /* clock (second chance) replacement */
        for (;;) {
            CcHand = (CcHand + 1) % CC_ENTRIES;
            CC_ENTRY *v = &CcEntries[CcHand];
            if (!v->Valid) break;
            if (v->Referenced) { v->Referenced = 0; continue; }
            CcUnlink((USHORT)CcHand);
            break;
        }
        e = &CcEntries[CcHand];
        e->Device = Dev;
        e->Lba = Lba;
        e->Valid = 1;
        ULONG b = CcHash(Dev, Lba);
        e->Next = CcBuckets[b];
        CcBuckets[b] = (USHORT)CcHand;
    }
    e->Referenced = 1;
    memcpy(CcData + (e - CcEntries) * CC_BLOCK_MAX, Data, Size);
}

NTSTATUS CcReadDevice(PDEVICE_OBJECT Device, ULONGLONG Offset, PVOID Buffer, ULONG Length)
{
    ULONG ss = Device->SectorSize ? Device->SectorSize : 512;
    if ((Offset % ss) || (Length % ss) || ss > CC_BLOCK_MAX) return STATUS_INVALID_PARAMETER;
    if (!CcInit()) return IoReadWriteDevice(Device, FALSE, Offset, Buffer, Length);
    ExAcquireFastMutex(&CcLock);
    ULONGLONG lba = Offset / ss;
    ULONG count = Length / ss;
    PUCHAR out = Buffer;
    NTSTATUS st = STATUS_SUCCESS;
    ULONG i = 0;
    while (i < count) {
        CC_ENTRY *e = CcLookup(Device, lba + i);
        if (e) {
            e->Referenced = 1;
            memcpy(out + i * ss, CcData + (e - CcEntries) * CC_BLOCK_MAX, ss);
            CcHits++;
            i++;
            continue;
        }
        /* read a run of misses in one request */
        ULONG run = 1;
        while (i + run < count && run < CC_RUN_MAX && !CcLookup(Device, lba + i + run)) run++;
        /* read ahead a little past the request when it's cheap */
        ULONG fetch = run;
        if (i + run == count && fetch < 8) fetch = 8;
        st = IoReadWriteDevice(Device, FALSE, (lba + i) * ss, CcRunBuffer, fetch * ss);
        if (!NT_SUCCESS(st) && fetch != run) {
            fetch = run;
            st = IoReadWriteDevice(Device, FALSE, (lba + i) * ss, CcRunBuffer, fetch * ss);
        }
        if (!NT_SUCCESS(st)) break;
        CcMisses += run;
        for (ULONG k = 0; k < fetch; k++)
            CcInsert(Device, lba + i + k, CcRunBuffer + k * ss, ss);
        memcpy(out + i * ss, CcRunBuffer, run * ss);
        i += run;
    }
    ExReleaseFastMutex(&CcLock);
    return st;
}

NTSTATUS CcWriteDevice(PDEVICE_OBJECT Device, ULONGLONG Offset, PVOID Buffer, ULONG Length)
{
    ULONG ss = Device->SectorSize ? Device->SectorSize : 512;
    if ((Offset % ss) || (Length % ss)) return STATUS_INVALID_PARAMETER;
    NTSTATUS st = IoReadWriteDevice(Device, TRUE, Offset, Buffer, Length);
    if (!NT_SUCCESS(st) || !CcInit()) return st;
    ExAcquireFastMutex(&CcLock);
    for (ULONG i = 0; i < Length / ss; i++)
        CcInsert(Device, Offset / ss + i, (PUCHAR)Buffer + i * ss, ss);
    ExReleaseFastMutex(&CcLock);
    return st;
}

/* also called by a removable-media driver from inside a cached read (a disk was changed): the lock is ours then */
VOID CcPurgeDevice(PDEVICE_OBJECT Device)
{
    if (!CcReady) return;
    BOOLEAN held = CcLock.Count == 0 && CcLock.Owner == KeGetCurrentThread();
    if (!held) ExAcquireFastMutex(&CcLock);
    for (USHORT i = 0; i < CC_ENTRIES; i++)
        if (CcEntries[i].Valid && CcEntries[i].Device == Device) CcUnlink(i);
    if (!held) ExReleaseFastMutex(&CcLock);
}
