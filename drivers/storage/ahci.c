/*
 * ahci.c - SATA disks and DVD drives on an AHCI controller (Milestone 23)
 *
 * The default SATA mode of PCs since about 2010 (and VirtualBox's SATA controller, QEMU's q35).
 * Each port with a device gets a command list, a received-FIS area and one command table; commands
 * are issued in slot 0 and polled to completion, so this works with interrupts off too (the crash
 * record is written that way). Disks and DVD drives found here become the same \Device\HarddiskN
 * and \Device\CdRomN as the IDE ones (atapi.c, AtaAhciFound): the partitions, drive letters,
 * Setup and the crash record work the same on both.
 *
 * Transfers go through a 64 KB bounce buffer below 4 GB, so any buffer can be read into.
 */
#include "../../kernel/inc/apex.h"

/* HBA registers */
#define HBA_CAP     0x00
#define HBA_GHC     0x04
#define HBA_PI      0x0C
#define HBA_VS      0x10
#define HBA_BOHC    0x28
#define GHC_AE      (1u << 31)
#define GHC_HR      1u

/* port registers (0x100 + port * 0x80) */
#define PX_CLB      0x00
#define PX_CLBU     0x04
#define PX_FB       0x08
#define PX_FBU      0x0C
#define PX_IS       0x10
#define PX_IE       0x14
#define PX_CMD      0x18
#define PX_TFD      0x20
#define PX_SIG      0x24
#define PX_SSTS     0x28
#define PX_SCTL     0x2C
#define PX_SERR     0x30
#define PX_CI       0x38
#define CMD_ST      (1u << 0)
#define CMD_SUD     (1u << 1)
#define CMD_POD     (1u << 2)
#define CMD_FRE     (1u << 4)
#define CMD_FR      (1u << 14)
#define CMD_CR      (1u << 15)
#define CMD_ATAPI   (1u << 24)
#define TFD_ERR     0x01
#define TFD_DRQ     0x08
#define TFD_BSY     0x80

#define SIG_ATA     0x00000101
#define SIG_ATAPI   0xEB140101

#define BOUNCE      0x10000

typedef struct _AHCI_PORT {
    volatile UCHAR *Regs;
    ULONG Number;
    BOOLEAN Atapi, Lba48;
    PULONG CmdList;                 /* 32 headers of 32 bytes; slot 0 is used */
    PUCHAR Fis;                     /* 256 bytes received */
    PUCHAR Table;                   /* command FIS, ATAPI command, PRDT (8 entries) */
    PUCHAR Bounce;
} AHCI_PORT, *PAHCI_PORT;

extern VOID AtaAhciFound(PVOID Port, BOOLEAN Atapi, USHORT *Id,
                         NTSTATUS (*Transfer)(PVOID, BOOLEAN, ULONGLONG, ULONG, PUCHAR),
                         NTSTATUS (*Packet)(PVOID, UCHAR *, PUCHAR, ULONG, PULONG, BOOLEAN));

static inline ULONG Rd(PAHCI_PORT p, ULONG r) { return *(volatile ULONG *)(p->Regs + r); }
static inline VOID Wr(PAHCI_PORT p, ULONG r, ULONG v) { *(volatile ULONG *)(p->Regs + r) = v; }

static BOOLEAN WaitClear(PAHCI_PORT p, ULONG Reg, ULONG Bits, ULONG Ms)
{
    for (ULONG i = 0; i < Ms * 10; i++) {
        if (!(Rd(p, Reg) & Bits)) return TRUE;
        KeStallExecutionProcessor(100);
    }
    return FALSE;
}

static VOID Stop(PAHCI_PORT p)
{
    Wr(p, PX_CMD, Rd(p, PX_CMD) & ~CMD_ST);
    WaitClear(p, PX_CMD, CMD_CR, 500);
    Wr(p, PX_CMD, Rd(p, PX_CMD) & ~CMD_FRE);
    WaitClear(p, PX_CMD, CMD_FR, 500);
}

static VOID Start(PAHCI_PORT p)
{
    WaitClear(p, PX_CMD, CMD_CR, 500);
    Wr(p, PX_CMD, Rd(p, PX_CMD) | CMD_FRE | CMD_POD | CMD_SUD);
    Wr(p, PX_CMD, Rd(p, PX_CMD) | CMD_ST);
}

/* slot 0: the command in the table, Bytes of data through the bounce buffer */
static NTSTATUS Issue(PAHCI_PORT p, BOOLEAN Write, BOOLEAN Packet, ULONG Bytes, ULONG TimeoutMs)
{
    ULONG prdts = Bytes ? 1 : 0;
    PULONG h = p->CmdList;
    h[0] = 5 | (Write ? (1u << 6) : 0) | (Packet ? (1u << 5) : 0) | (prdts << 16);   /* FIS length 5 dwords */
    h[1] = 0;                                                                         /* bytes transferred */
    h[2] = (ULONG)MmGetPhysicalAddress(p->Table);
    h[3] = (ULONG)(MmGetPhysicalAddress(p->Table) >> 32);
    if (Bytes) {
        PULONG prd = (PULONG)(p->Table + 0x80);
        ULONGLONG b = MmGetPhysicalAddress(p->Bounce);
        prd[0] = (ULONG)b; prd[1] = (ULONG)(b >> 32); prd[2] = 0;
        prd[3] = (Bytes - 1) & 0x3FFFFF;
    }
    __sync_synchronize();
    Wr(p, PX_IS, 0xFFFFFFFF);
    if (!WaitClear(p, PX_TFD, TFD_BSY | TFD_DRQ, 1000)) {
        DbgPrint("ahci: port %u: busy before a command\n", p->Number);
        return STATUS_IO_DEVICE_ERROR;
    }
    Wr(p, PX_CI, 1);
    for (ULONG i = 0; i < TimeoutMs * 10; i++) {
        if (!(Rd(p, PX_CI) & 1)) break;
        if (Rd(p, PX_IS) & (1u << 30)) break;                 /* task file error */
        KeStallExecutionProcessor(100);
    }
    ULONG tfd = Rd(p, PX_TFD);
    if ((Rd(p, PX_CI) & 1) || (tfd & TFD_ERR)) {
        /* an error stops the port: start it again for the next command */
        Stop(p);
        Wr(p, PX_SERR, 0xFFFFFFFF);
        Wr(p, PX_IS, 0xFFFFFFFF);
        Start(p);
        if (Packet && (tfd & TFD_ERR)) {
            UCHAR sense = (UCHAR)(tfd >> 12) & 0xF;           /* the error register's sense key */
            return sense == 2 ? STATUS_NO_MEDIA_IN_DEVICE : sense == 6 ? STATUS_VERIFY_REQUIRED
                 : sense == 7 ? STATUS_MEDIA_WRITE_PROTECTED : STATUS_IO_DEVICE_ERROR;
        }
        return (tfd & TFD_ERR) ? STATUS_IO_DEVICE_ERROR : STATUS_IO_TIMEOUT;
    }
    return STATUS_SUCCESS;
}

static VOID Fis(PAHCI_PORT p, UCHAR Command, ULONGLONG Lba, ULONG Count, UCHAR Features)
{
    PUCHAR f = p->Table;
    memset(f, 0, 0x90);
    f[0] = 0x27;                                              /* register FIS, host to device */
    f[1] = 0x80;                                              /* a command */
    f[2] = Command;
    f[3] = Features;
    f[4] = (UCHAR)Lba; f[5] = (UCHAR)(Lba >> 8); f[6] = (UCHAR)(Lba >> 16);
    f[7] = 0x40;                                              /* LBA mode */
    f[8] = (UCHAR)(Lba >> 24); f[9] = (UCHAR)(Lba >> 32); f[10] = (UCHAR)(Lba >> 40);
    f[12] = (UCHAR)Count; f[13] = (UCHAR)(Count >> 8);
}

BOOLEAN AhciIdentify(PAHCI_PORT p, USHORT *Id)
{
    Fis(p, p->Atapi ? 0xA1 : 0xEC, 0, 0, 0);
    p->Table[7] = 0;
    if (!NT_SUCCESS(Issue(p, FALSE, FALSE, 512, 3000))) return FALSE;
    memcpy(Id, p->Bounce, 512);
    return TRUE;
}

/* disks: READ/WRITE DMA EXT (or the 28-bit ones), 128 sectors at a time */
NTSTATUS AhciTransfer(PVOID Port, BOOLEAN Write, ULONGLONG Lba, ULONG Count, PUCHAR Buf)
{
    PAHCI_PORT p = Port;
    while (Count) {
        ULONG n = MIN(Count, BOUNCE / 512);
        BOOLEAN ext = p->Lba48;
        if (!ext && Lba + n > 0x0FFFFFFF) return STATUS_INVALID_PARAMETER;
        if (Write) memcpy(p->Bounce, Buf, n * 512);
        Fis(p, Write ? (ext ? 0x35 : 0xCA) : (ext ? 0x25 : 0xC8), Lba, n, 0);
        if (!ext) p->Table[7] = 0x40 | (UCHAR)((Lba >> 24) & 0x0F);
        NTSTATUS st = Issue(p, Write, FALSE, n * 512, 10000);
        if (!NT_SUCCESS(st)) {
            DbgPrint("ahci: port %u: %s error at LBA %u (%08x, TFD %08x)\n", p->Number, Write ? "write" : "read", (ULONG)Lba, st, Rd(p, PX_TFD));
            return st;
        }
        if (!Write) memcpy(Buf, p->Bounce, n * 512);
        Lba += n;
        Buf += n * 512;
        Count -= n;
    }
    if (Write) {                                              /* FLUSH CACHE (EXT): on the disk before we say so */
        Fis(p, p->Lba48 ? 0xEA : 0xE7, 0, 0, 0);
        p->Table[7] = 0;
        Issue(p, FALSE, FALSE, 0, 15000);
    }
    return STATUS_SUCCESS;
}

/* DVD drives: one ATAPI packet (PACKET with the 12 bytes in the command table) */
NTSTATUS AhciPacket(PVOID Port, UCHAR *Cdb, PUCHAR Buf, ULONG MaxBytes, PULONG Got, BOOLEAN Write)
{
    PAHCI_PORT p = Port;
    if (Got) *Got = 0;
    ULONG n = MIN(MaxBytes, (ULONG)BOUNCE);
    if (Write && n) memcpy(p->Bounce, Buf, n);
    Fis(p, 0xA0, (ULONGLONG)(n & 0xFFFF) << 8, 0, n ? 1 : 0);     /* byte count limit in LBA 15:8, DMA */
    p->Table[7] = 0;
    memcpy(p->Table + 0x40, Cdb, 12);
    NTSTATUS st = Issue(p, Write, TRUE, n, 10000);
    if (!NT_SUCCESS(st)) return st;
    ULONG got = p->CmdList[1];                                /* what the port moved */
    if (!got && n) got = n;
    got = MIN(got, n);
    if (!Write && got) memcpy(Buf, p->Bounce, got);
    if (Got) *Got = got;
    return STATUS_SUCCESS;
}

static VOID Handoff(volatile UCHAR *Abar)
{
    volatile ULONG *bohc = (volatile ULONG *)(Abar + HBA_BOHC);
    if (!(*(volatile ULONG *)(Abar + 0x24) & 1)) return;      /* CAP2.BOH: no BIOS ownership to take */
    *bohc |= 2;                                               /* OS owned semaphore */
    for (int i = 0; i < 250 && (*bohc & 1); i++) KeSleepMs(10);
    KeSleepMs(10);
}

static ULONG AhciPorts;

VOID AhciScan(VOID)
{
    static PCI_DEVICE_INFO pci[64];
    ULONG n = HalPciEnumerate(pci, 64);
    for (ULONG i = 0; i < n; i++) {
        PPCI_DEVICE_INFO d = &pci[i];
        if (d->ClassCode != 0x01 || d->SubClass != 0x06 || d->ProgIf != 0x01) continue;
        ULONGLONG bar = d->Bar[5] & ~0xFull;
        if (!bar || (d->Bar[5] & 1)) continue;
        HalPciEnableBusMaster(d);
        volatile UCHAR *abar = MmMapIoSpace(bar, 0x1100, MmNonCached);
        if (!abar) continue;
        *(volatile ULONG *)(abar + HBA_GHC) |= GHC_AE;
        Handoff(abar);
        ULONG cap = *(volatile ULONG *)(abar + HBA_CAP), pi = *(volatile ULONG *)(abar + HBA_PI);
        DbgPrint("ahci: SATA controller %04x:%04x at %llx, %u ports (implemented %08x)\n", d->VendorId, d->DeviceId, bar, (cap & 31) + 1, pi);
        for (ULONG port = 0; port < 32; port++) {
            if (!(pi & (1u << port))) continue;
            PAHCI_PORT p = ExAllocatePoolZero(NonPagedPool, sizeof(AHCI_PORT), 'icHA');
            if (!p) break;
            p->Regs = abar + 0x100 + port * 0x80;
            p->Number = AhciPorts + port;
            Stop(p);
            /* the device there? (SStatus.DET 3: present and talking) */
            ULONGLONG until = KeQueryTickCount() + 50;
            while ((Rd(p, PX_SSTS) & 0xF) != 3 && KeQueryTickCount() < until) KeStallExecutionProcessor(1000);
            if ((Rd(p, PX_SSTS) & 0xF) != 3) {
                /* spin it up and look again (cold ports) */
                Wr(p, PX_CMD, Rd(p, PX_CMD) | CMD_SUD | CMD_POD);
                until = KeQueryTickCount() + 200;
                while ((Rd(p, PX_SSTS) & 0xF) != 3 && KeQueryTickCount() < until) KeSleepMs(10);
                if ((Rd(p, PX_SSTS) & 0xF) != 3) { ExFreePool(p); continue; }
            }
            PUCHAR mem = MmAllocateContiguousMemory(0x1000 + BOUNCE, 0xFFFFFFFFull);
            if (!mem) { ExFreePool(p); continue; }
            memset(mem, 0, 0x1000);
            p->CmdList = (PULONG)mem;                         /* 1 KB, 1 KB aligned */
            p->Fis = mem + 0x400;                             /* 256 bytes */
            p->Table = mem + 0x800;                           /* 128-byte aligned, room for 8 PRDs */
            p->Bounce = mem + 0x1000;
            ULONGLONG clb = MmGetPhysicalAddress(p->CmdList), fb = MmGetPhysicalAddress(p->Fis);
            Wr(p, PX_CLB, (ULONG)clb); Wr(p, PX_CLBU, (ULONG)(clb >> 32));
            Wr(p, PX_FB, (ULONG)fb); Wr(p, PX_FBU, (ULONG)(fb >> 32));
            Wr(p, PX_SERR, 0xFFFFFFFF);
            Wr(p, PX_IS, 0xFFFFFFFF);
            Wr(p, PX_IE, 0);                                  /* polled */
            Start(p);
            /* the signature arrives with the device's first D2H register FIS */
            until = KeQueryTickCount() + 1000;
            while ((Rd(p, PX_TFD) & TFD_BSY) && KeQueryTickCount() < until) KeSleepMs(5);
            ULONG sig = Rd(p, PX_SIG);
            if (sig != SIG_ATA && sig != SIG_ATAPI) {
                DbgPrint("ahci: port %u: device with signature %08x (not a disk or DVD drive)\n", port, sig);
                Stop(p);
                continue;
            }
            p->Atapi = sig == SIG_ATAPI;
            if (p->Atapi) Wr(p, PX_CMD, Rd(p, PX_CMD) | CMD_ATAPI);
            USHORT *id = ExAllocatePoolWithTag(NonPagedPool, 512, 'icHA');
            if (!id) continue;
            BOOLEAN ok = AhciIdentify(p, id);
            if (!ok) { KeSleepMs(200); ok = AhciIdentify(p, id); }
            if (!ok) { DbgPrint("ahci: port %u: IDENTIFY failed\n", port); ExFreePool(id); continue; }
            p->Lba48 = !p->Atapi && (id[83] & (1 << 10));
            AtaAhciFound(p, p->Atapi, id, AhciTransfer, p->Atapi ? AhciPacket : NULL);
            ExFreePool(id);
        }
        AhciPorts += 32;
    }
}
