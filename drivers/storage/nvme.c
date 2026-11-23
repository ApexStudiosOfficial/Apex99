/*
 * nvme.c - NVMe drives: M.2 and PCIe SSDs, and VirtualBox's and QEMU's NVMe controllers (Milestone 37)
 *
 * One admin queue pair and one I/O queue pair per controller, both polled (phase bits), commands
 * one at a time. Namespace 1 becomes a disk like any other (atapi.c, AtaAhciFound): partitions,
 * drive letters, Setup, the crash record. Transfers go through a 64 KB bounce buffer with its PRP
 * list, so any buffer works. Namespaces with 4 KB blocks are shown as 512-byte sectors (read and
 * written as whole blocks underneath). At shutdown the controller is told (IoShutdownSystem), so it
 * puts its cache on the flash.
 */
#include "../../kernel/inc/apex.h"

#define REG_CAP    0x00
#define REG_VS     0x08
#define REG_CC     0x14
#define REG_CSTS   0x1C
#define REG_AQA    0x24
#define REG_ASQ    0x28
#define REG_ACQ    0x30

#define QDEPTH     16
#define BOUNCE     0x10000

typedef struct _NVME_QUEUE {
    volatile ULONG *Sq;             /* 64-byte entries */
    volatile ULONG *Cq;             /* 16-byte entries */
    volatile ULONG *SqDoorbell, *CqDoorbell;
    USHORT SqTail, CqHead, Id;
    UCHAR Phase;
} NVME_QUEUE;

typedef struct _NVME {
    volatile UCHAR *Regs;
    ULONG Number;
    ULONG Timeout;                  /* ms */
    NVME_QUEUE Admin, Io;
    PUCHAR Bounce;                  /* 64 KB */
    PULONGLONG PrpList;             /* one page: the bounce buffer's pages after the first */
    ULONG BlockSize;                /* the namespace's: 512 or 4096 */
    ULONGLONG Blocks;
    CHAR Model[44];
    FAST_MUTEX Lock;
} NVME, *PNVME;

static PNVME Drives[4];
static ULONG DriveCount;

extern VOID AtaAhciFound(PVOID Port, BOOLEAN Atapi, USHORT *Id,
                         NTSTATUS (*Transfer)(PVOID, BOOLEAN, ULONGLONG, ULONG, PUCHAR),
                         NTSTATUS (*Packet)(PVOID, UCHAR *, PUCHAR, ULONG, PULONG, BOOLEAN));

static inline ULONG Rd32(PNVME n, ULONG r) { return *(volatile ULONG *)(n->Regs + r); }
static inline VOID Wr32(PNVME n, ULONG r, ULONG v) { *(volatile ULONG *)(n->Regs + r) = v; }
static inline VOID Wr64(PNVME n, ULONG r, ULONGLONG v) { Wr32(n, r, (ULONG)v); Wr32(n, r + 4, (ULONG)(v >> 32)); }
static inline ULONGLONG Rd64(PNVME n, ULONG r) { return Rd32(n, r) | (ULONGLONG)Rd32(n, r + 4) << 32; }

static BOOLEAN AllocQueue(PNVME n, NVME_QUEUE *q, USHORT Id, ULONG Stride)
{
    PUCHAR m = MmAllocateContiguousMemory(0x2000, 0xFFFFFFFFull);
    if (!m) return FALSE;
    memset(m, 0, 0x2000);
    q->Sq = (volatile ULONG *)m;
    q->Cq = (volatile ULONG *)(m + 0x1000);
    q->Id = Id;
    q->SqTail = q->CqHead = 0;
    q->Phase = 1;
    q->SqDoorbell = (volatile ULONG *)(n->Regs + 0x1000 + (2 * Id) * Stride);
    q->CqDoorbell = (volatile ULONG *)(n->Regs + 0x1000 + (2 * Id + 1) * Stride);
    return TRUE;
}

/* one command, waited for; returns the completion's status field (0 = success) */
static NTSTATUS Submit(PNVME n, NVME_QUEUE *q, const ULONG Cmd[16], PULONG Dw0)
{
    static USHORT cid;
    volatile ULONG *e = q->Sq + q->SqTail * 16;
    for (int i = 0; i < 16; i++) e[i] = Cmd[i];
    e[0] = (Cmd[0] & 0xFFFF) | ((ULONG)++cid << 16);
    __sync_synchronize();
    q->SqTail = (USHORT)((q->SqTail + 1) % QDEPTH);
    *q->SqDoorbell = q->SqTail;
    ULONGLONG until = KeQueryTickCount() + n->Timeout;
    for (;;) {
        volatile ULONG *c = q->Cq + q->CqHead * 4;
        ULONG st = c[3];
        if (((st >> 16) & 1) == q->Phase) {
            if (Dw0) *Dw0 = c[0];
            q->CqHead = (USHORT)((q->CqHead + 1) % QDEPTH);
            if (!q->CqHead) q->Phase ^= 1;
            *q->CqDoorbell = q->CqHead;
            ULONG code = (st >> 17) & 0x7FF;
            if (code) { DbgPrint("nvme%u: command %02x failed: status %03x\n", n->Number, Cmd[0] & 0xFF, code); return STATUS_IO_DEVICE_ERROR; }
            return STATUS_SUCCESS;
        }
        if (KeQueryTickCount() > until) { DbgPrint("nvme%u: command %02x timed out\n", n->Number, Cmd[0] & 0xFF); return STATUS_IO_TIMEOUT; }
        KeStallExecutionProcessor(20);
    }
}

/* PRP1 and PRP2 for Bytes of the bounce buffer */
static VOID Prps(PNVME n, ULONG Cmd[16], ULONG Bytes)
{
    ULONGLONG b = MmGetPhysicalAddress(n->Bounce);
    Cmd[6] = (ULONG)b; Cmd[7] = (ULONG)(b >> 32);
    ULONG pages = (Bytes + 0xFFF) / 0x1000;
    ULONGLONG p2 = 0;
    if (pages == 2) p2 = MmGetPhysicalAddress(n->Bounce + 0x1000);
    else if (pages > 2) {
        for (ULONG i = 1; i < pages; i++) n->PrpList[i - 1] = MmGetPhysicalAddress(n->Bounce + i * 0x1000);
        p2 = MmGetPhysicalAddress(n->PrpList);
    }
    Cmd[8] = (ULONG)p2; Cmd[9] = (ULONG)(p2 >> 32);
}

static NTSTATUS Blocks(PNVME n, BOOLEAN Write, ULONGLONG Block, ULONG Count)
{
    ULONG cmd[16] = { Write ? 0x01u : 0x02u, 1 };            /* write / read, namespace 1 */
    Prps(n, cmd, Count * n->BlockSize);
    cmd[10] = (ULONG)Block; cmd[11] = (ULONG)(Block >> 32);
    cmd[12] = (Count - 1) & 0xFFFF;
    return Submit(n, &n->Io, cmd, NULL);
}

/* 512-byte sectors, whatever the namespace's block size */
NTSTATUS NvmeTransfer(PVOID Port, BOOLEAN Write, ULONGLONG Lba, ULONG Count, PUCHAR Buf)
{
    PNVME n = Port;
    ULONG per = n->BlockSize / 512;                           /* sectors in a block */
    BOOLEAN locked = !KeBugCheckInProgress;
    if (locked) ExAcquireFastMutex(&n->Lock);
    NTSTATUS st = STATUS_SUCCESS;
    while (Count && NT_SUCCESS(st)) {
        ULONGLONG blk = Lba / per;
        ULONG skip = (ULONG)(Lba % per);
        ULONG blocks = MIN((skip + Count + per - 1) / per, BOUNCE / n->BlockSize);
        ULONG sectors = MIN(Count, blocks * per - skip);
        if (Write) {
            if (skip || (sectors % per))                      /* part of a block: read it first */
                st = Blocks(n, FALSE, blk, blocks);
            if (NT_SUCCESS(st)) { memcpy(n->Bounce + skip * 512, Buf, sectors * 512); st = Blocks(n, TRUE, blk, blocks); }
        } else {
            st = Blocks(n, FALSE, blk, blocks);
            if (NT_SUCCESS(st)) memcpy(Buf, n->Bounce + skip * 512, sectors * 512);
        }
        Lba += sectors; Buf += sectors * 512; Count -= sectors;
    }
    if (NT_SUCCESS(st) && Write) {                            /* FLUSH: on the flash before we say so */
        ULONG cmd[16] = { 0x00, 1 };
        Submit(n, &n->Io, cmd, NULL);
    }
    if (locked) ExReleaseFastMutex(&n->Lock);
    return st;
}

BOOLEAN NvmeIsDrive(PVOID Port)
{
    for (ULONG i = 0; i < DriveCount; i++) if (Drives[i] == Port) return TRUE;
    return FALSE;
}

/* the normal shutdown notification: CC.SHN = 01, then CSTS.SHST says it's done */
VOID NvmeShutdown(VOID)
{
    for (ULONG i = 0; i < DriveCount; i++) {
        PNVME n = Drives[i];
        Wr32(n, REG_CC, (Rd32(n, REG_CC) & ~(3u << 14)) | (1u << 14));
        ULONGLONG until = KeQueryTickCount() + 2000;
        while (((Rd32(n, REG_CSTS) >> 2) & 3) != 2 && KeQueryTickCount() < until) KeStallExecutionProcessor(1000);
        DbgPrint("nvme%u: shut down %s\n", n->Number, ((Rd32(n, REG_CSTS) >> 2) & 3) == 2 ? "cleanly" : "(no answer)");
    }
}

static BOOLEAN StartController(PPCI_DEVICE_INFO d)
{
    ULONGLONG bar = d->Bar[0] & ~0xFull;
    if (((d->Bar[0] >> 1) & 3) == 2) bar |= (ULONGLONG)d->Bar[1] << 32;
    if (!bar || DriveCount >= ARRAYSIZE(Drives)) return FALSE;
    HalPciEnableBusMaster(d);
    PNVME n = ExAllocatePoolZero(NonPagedPool, sizeof(NVME), 'emvN');
    if (!n) return FALSE;
    n->Regs = MmMapIoSpace(bar, 0x2000, MmNonCached);
    n->Number = DriveCount;
    ExInitializeFastMutex(&n->Lock);
    ULONGLONG cap = Rd64(n, REG_CAP);
    ULONG stride = 4u << ((cap >> 32) & 0xF);
    n->Timeout = MAX(500u, (ULONG)((cap >> 24) & 0xFF) * 500);
    if (((cap >> 37) & 1) == 0) { DbgPrint("nvme: %04x:%04x doesn't do the NVM command set\n", d->VendorId, d->DeviceId); return FALSE; }

    /* reset: disabled, the admin queues, enabled */
    Wr32(n, REG_CC, Rd32(n, REG_CC) & ~1u);
    ULONGLONG until = KeQueryTickCount() + n->Timeout;
    while ((Rd32(n, REG_CSTS) & 1) && KeQueryTickCount() < until) KeSleepMs(1);
    if (!AllocQueue(n, &n->Admin, 0, stride) || !AllocQueue(n, &n->Io, 1, stride)) return FALSE;
    PUCHAR buf = MmAllocateContiguousMemory(BOUNCE + 0x1000, 0xFFFFFFFFull);
    if (!buf) return FALSE;
    n->Bounce = buf;
    n->PrpList = (PULONGLONG)(buf + BOUNCE);
    Wr32(n, REG_AQA, ((QDEPTH - 1) << 16) | (QDEPTH - 1));
    Wr64(n, REG_ASQ, MmGetPhysicalAddress((PVOID)n->Admin.Sq));
    Wr64(n, REG_ACQ, MmGetPhysicalAddress((PVOID)n->Admin.Cq));
    Wr32(n, REG_CC, (6u << 16) | (4u << 20) | 1u);             /* 64-byte SQ entries, 16-byte CQ entries, enable */
    until = KeQueryTickCount() + n->Timeout;
    while (!(Rd32(n, REG_CSTS) & 1) && KeQueryTickCount() < until) KeSleepMs(1);
    if (!(Rd32(n, REG_CSTS) & 1) || (Rd32(n, REG_CSTS) & 2)) { DbgPrint("nvme: controller %04x:%04x didn't start\n", d->VendorId, d->DeviceId); return FALSE; }

    /* who it is, and namespace 1 */
    ULONG cmd[16] = { 0x06, 0, 0, 0, 0, 0 };
    Prps(n, cmd, 4096);
    cmd[10] = 1;                                              /* CNS 1: the controller */
    if (!NT_SUCCESS(Submit(n, &n->Admin, cmd, NULL))) return FALSE;
    memcpy(n->Model, n->Bounce + 24, 40);
    for (int i = 39; i >= 0 && (n->Model[i] == ' ' || !n->Model[i]); i--) n->Model[i] = 0;
    ULONG nn = *(PULONG)(n->Bounce + 516);
    if (!nn) { DbgPrint("nvme: %s has no namespaces\n", n->Model); return FALSE; }
    memset(cmd, 0, sizeof(cmd));
    cmd[0] = 0x06; cmd[1] = 1;                                /* CNS 0: namespace 1 */
    Prps(n, cmd, 4096);
    if (!NT_SUCCESS(Submit(n, &n->Admin, cmd, NULL))) return FALSE;
    n->Blocks = *(PULONGLONG)n->Bounce;
    UCHAR flbas = n->Bounce[26] & 0xF;
    ULONG lbaf = *(PULONG)(n->Bounce + 128 + flbas * 4);
    n->BlockSize = 1u << ((lbaf >> 16) & 0xFF);
    if (n->BlockSize != 512 && n->BlockSize != 4096) { DbgPrint("nvme: %s: %u-byte blocks aren't supported\n", n->Model, n->BlockSize); return FALSE; }

    /* the I/O queues: completion first */
    memset(cmd, 0, sizeof(cmd));
    cmd[0] = 0x05;
    ULONGLONG cq = MmGetPhysicalAddress((PVOID)n->Io.Cq), sq = MmGetPhysicalAddress((PVOID)n->Io.Sq);
    cmd[6] = (ULONG)cq; cmd[7] = (ULONG)(cq >> 32);
    cmd[10] = ((QDEPTH - 1) << 16) | 1;
    cmd[11] = 1;                                              /* physically contiguous, no interrupts */
    if (!NT_SUCCESS(Submit(n, &n->Admin, cmd, NULL))) return FALSE;
    memset(cmd, 0, sizeof(cmd));
    cmd[0] = 0x01;
    cmd[6] = (ULONG)sq; cmd[7] = (ULONG)(sq >> 32);
    cmd[10] = ((QDEPTH - 1) << 16) | 1;
    cmd[11] = (1u << 16) | 1;                                 /* completions to queue 1, contiguous */
    if (!NT_SUCCESS(Submit(n, &n->Admin, cmd, NULL))) return FALSE;

    Drives[DriveCount++] = n;
    ULONGLONG sectors = n->Blocks * (n->BlockSize / 512);
    DbgPrint("nvme%u: %s, %u MB (%u-byte blocks)\n", n->Number, n->Model, (ULONG)(sectors / 2048), n->BlockSize);

    /* to the disk class as an ATA disk: an IDENTIFY page with the model, LBA48 and the size */
    USHORT id[256];
    memset(id, 0, sizeof(id));
    CHAR model[40];
    memset(model, ' ', sizeof(model));
    memcpy(model, n->Model, MIN(strlen(n->Model), sizeof(model)));
    for (int i = 0; i < 20; i++) id[27 + i] = (USHORT)((UCHAR)model[2 * i] << 8 | (UCHAR)model[2 * i + 1]);
    id[83] = 1 << 10;
    for (int i = 0; i < 4; i++) id[100 + i] = (USHORT)(sectors >> (16 * i));
    AtaAhciFound(n, FALSE, id, NvmeTransfer, NULL);
    return TRUE;
}

VOID NvmeScan(VOID)
{
    static PCI_DEVICE_INFO pci[64];
    ULONG c = HalPciEnumerate(pci, 64);
    for (ULONG i = 0; i < c; i++)
        if (pci[i].ClassCode == 0x01 && pci[i].SubClass == 0x08 && pci[i].ProgIf == 0x02) StartController(&pci[i]);
}
