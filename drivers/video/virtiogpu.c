/*
 * virtiogpu.c - virtio-gpu, QEMU's paravirtual display (-device virtio-vga or
 * virtio-gpu-pci; -device virtio-vga-gl for 3D through VirGL, see virgl.c).
 *
 * A modern virtio-pci device: its configuration structures sit in a memory BAR,
 * found through the vendor capabilities in PCI configuration space. Two split
 * virtqueues: control (0) and cursor (1). The screen is a 2D resource whose
 * backing store is ordinary guest memory - ApexOS draws into it at memory speed,
 * then TRANSFER_TO_HOST_2D and RESOURCE_FLUSH show the changed rectangle.
 * The mouse pointer is a 64 x 64 cursor resource the host draws; when the QEMU
 * window changes size the device raises a display event, and ApexOS follows it.
 *
 * Commands complete in the order they were queued; the driver waits only when it
 * needs an answer or a request slot. /NOVIRTIOGPU leaves the adapter in VBE mode.
 */
#include "../../kernel/inc/apex.h"

/* virtio-pci */
#define VIRTIO_PCI_CAP_COMMON   1
#define VIRTIO_PCI_CAP_NOTIFY   2
#define VIRTIO_PCI_CAP_ISR      3
#define VIRTIO_PCI_CAP_DEVICE   4
#define VIRTIO_STATUS_ACK       1
#define VIRTIO_STATUS_DRIVER    2
#define VIRTIO_STATUS_DRIVER_OK 4
#define VIRTIO_STATUS_FEATURES_OK 8
#define VIRTIO_F_VERSION_1      32
#define VIRTIO_GPU_F_VIRGL      0
#define VIRTQ_DESC_F_NEXT       1
#define VIRTQ_DESC_F_WRITE      2

/* virtio-gpu */
#define CMD_GET_DISPLAY_INFO        0x0100
#define CMD_RESOURCE_CREATE_2D      0x0101
#define CMD_RESOURCE_UNREF          0x0102
#define CMD_SET_SCANOUT             0x0103
#define CMD_RESOURCE_FLUSH          0x0104
#define CMD_TRANSFER_TO_HOST_2D     0x0105
#define CMD_RESOURCE_ATTACH_BACKING 0x0106
#define CMD_RESOURCE_DETACH_BACKING 0x0107
#define CMD_UPDATE_CURSOR           0x0300
#define CMD_MOVE_CURSOR             0x0301
#define RESP_OK_NODATA              0x1100
#define RESP_OK_DISPLAY_INFO        0x1101
#define FORMAT_B8G8R8A8_UNORM       1
#define FORMAT_B8G8R8X8_UNORM       2
#define EVENT_DISPLAY               1
#define VGPU_MAX_W                  2560
#define VGPU_MAX_H                  1600

#pragma pack(push, 1)
typedef struct {
    ULONG DeviceFeatureSelect, DeviceFeature, DriverFeatureSelect, DriverFeature;
    USHORT MsixConfig, NumQueues;
    UCHAR DeviceStatus, ConfigGeneration;
    USHORT QueueSelect, QueueSize, QueueMsixVector, QueueEnable, QueueNotifyOff;
    ULONG QueueDescLo, QueueDescHi, QueueAvailLo, QueueAvailHi, QueueUsedLo, QueueUsedHi;
} VIRTIO_COMMON;
typedef struct { ULONG EventsRead, EventsClear, NumScanouts, NumCapsets; } GPU_CONFIG;
typedef struct { ULONGLONG Addr; ULONG Len; USHORT Flags, Next; } VQ_DESC;
#pragma pack(pop)

typedef struct {
    USHORT Size, Index;
    VQ_DESC *Desc;
    volatile USHORT *Avail;             /* flags, idx, ring[] */
    volatile UCHAR *Used;               /* flags, idx, { id, len }[] */
    USHORT LastUsed;
    volatile USHORT *Notify;
    ULONG Slots;                        /* request slots: two descriptors each */
    PUCHAR Buffers;                     /* per slot: SlotBytes, the request then the response */
    ULONG SlotBytes, ReqBytes;
    BOOLEAN *Busy;
    ULONG Next;
} VQUEUE;

static volatile VIRTIO_COMMON *Common;
static volatile GPU_CONFIG *DevCfg;
static volatile UCHAR *NotifyBase;
static ULONG NotifyMult;
static VQUEUE Ctrl, CursorQ;
static FAST_MUTEX Lock;
static BOOLEAN Active, HasVirgl;
static ULONG Width, Height, Pitch, ScreenRes, NextRes = 1;
static PUCHAR Fb;
static ULONG FbBytes;
static PULONG CursorMem;
static BOOLEAN CursorDefined;
static volatile ULONG HintW, HintH, HintGen;
static CHAR Why[128] = "no virtio-gpu adapter was found";

BOOLEAN VgpuActive(VOID) { return Active; }
BOOLEAN VgpuHasVirgl(VOID) { return Active && HasVirgl; }
PCSTR VgpuStatusText(VOID) { return Why; }
PUCHAR VgpuFrameBuffer(VOID) { return Fb; }
ULONG VgpuPitch(VOID) { return Pitch; }
ULONG VgpuScreenResource(VOID) { return ScreenRes; }
VOID VgpuGetDisplayHint(PULONG W, PULONG H, PULONG Gen) { *W = HintW; *H = HintH; *Gen = HintGen; }

static ULONG PciConfig(PCI_DEVICE_INFO *P, ULONG Off) { return HalPciReadConfig(P->Bus, P->Device, P->Function, Off); }

/* ------------------------------------------------------------ virtqueues */
static BOOLEAN QueueSetup(VQUEUE *q, USHORT Index, ULONG Slots, ULONG ReqBytes, ULONG RespBytes)
{
    Common->QueueSelect = Index;
    USHORT max = Common->QueueSize;
    if (!max) return FALSE;
    USHORT size = (USHORT)MIN((ULONG)max, 64u);
    while (size & (size - 1)) size &= size - 1;         /* a power of two */
    if (Slots * 2 > size) Slots = size / 2;
    Common->QueueSize = size;
    PUCHAR ring = MmAllocateContiguousMemory(3 * PAGE_SIZE, 0xFFFFFFFF);
    if (!ring) return FALSE;
    memset(ring, 0, 3 * PAGE_SIZE);
    q->Size = size;
    q->Index = Index;
    q->Desc = (VQ_DESC *)ring;
    q->Avail = (volatile USHORT *)(ring + PAGE_SIZE);
    q->Used = ring + 2 * PAGE_SIZE;
    q->LastUsed = 0;
    q->Slots = Slots;
    q->ReqBytes = ReqBytes;
    q->SlotBytes = ALIGN_UP(ReqBytes + RespBytes, 64);
    q->Buffers = MmAllocateContiguousMemory(Slots * q->SlotBytes, 0xFFFFFFFF);
    q->Busy = ExAllocatePoolZero(NonPagedPool, Slots, 'upgV');
    if (!q->Buffers || !q->Busy) return FALSE;
    for (ULONG s = 0; s < Slots; s++) {
        VQ_DESC *d = &q->Desc[2 * s];
        d[0].Addr = MmGetPhysicalAddress(q->Buffers + s * q->SlotBytes);
        d[0].Flags = VIRTQ_DESC_F_NEXT;
        d[0].Next = (USHORT)(2 * s + 1);
        d[1].Addr = MmGetPhysicalAddress(q->Buffers + s * q->SlotBytes + ReqBytes);
        d[1].Len = RespBytes;
        d[1].Flags = VIRTQ_DESC_F_WRITE;
    }
    ULONG desc = (ULONG)MmGetPhysicalAddress(q->Desc), avail = (ULONG)MmGetPhysicalAddress((PVOID)q->Avail),
          used = (ULONG)MmGetPhysicalAddress((PVOID)q->Used);
    Common->QueueDescLo = desc; Common->QueueDescHi = 0;
    Common->QueueAvailLo = avail; Common->QueueAvailHi = 0;
    Common->QueueUsedLo = used; Common->QueueUsedHi = 0;
    q->Notify = (volatile USHORT *)(NotifyBase + Common->QueueNotifyOff * NotifyMult);
    Common->QueueEnable = 1;
    return TRUE;
}

/* finished requests free their slots */
static VOID Reap(VQUEUE *q)
{
    USHORT usedIdx = *(volatile USHORT *)(q->Used + 2);
    while (q->LastUsed != usedIdx) {
        ULONG id = *(volatile ULONG *)(q->Used + 4 + 8 * (q->LastUsed % q->Size));
        if (id / 2 < q->Slots) q->Busy[id / 2] = FALSE;
        q->LastUsed++;
    }
}

static BOOLEAN WaitSlot(VQUEUE *q, ULONG Slot)
{
    for (ULONG i = 0; q->Busy[Slot]; i++) {
        Reap(q);
        if (!q->Busy[Slot]) break;
        if (i > 200) KeSleepMs(1); else YieldProcessor();
        if (i > 5000) { DbgPrint("Vgpu: queue %u slot %u never finished\n", q->Index, Slot); return FALSE; }
    }
    return TRUE;
}

/* a free slot's request buffer (call with the lock held) */
static ULONG GetSlot(VQUEUE *q)
{
    for (;;) {
        Reap(q);
        for (ULONG n = 0; n < q->Slots; n++) {
            ULONG s = (q->Next + n) % q->Slots;
            if (!q->Busy[s]) { q->Next = s + 1; return s; }
        }
        WaitSlot(q, q->Next % q->Slots);
    }
}

static VOID Kick(VQUEUE *q, ULONG Slot, ULONG ReqLen, ULONG RespLen)
{
    q->Desc[2 * Slot].Len = ReqLen;
    q->Desc[2 * Slot + 1].Len = RespLen;
    q->Busy[Slot] = TRUE;
    USHORT idx = q->Avail[1];
    q->Avail[2 + idx % q->Size] = (USHORT)(2 * Slot);
    __asm__ volatile("lock; addl $0, (%%esp)" ::: "memory");
    q->Avail[1] = (USHORT)(idx + 1);
    __asm__ volatile("lock; addl $0, (%%esp)" ::: "memory");
    *q->Notify = q->Index;
}

/* one command: Req (ReqLen bytes) in, a response of RespLen; Wait copies the response out */
static ULONG Command(VQUEUE *q, const VOID *Req, ULONG ReqLen, PVOID Resp, ULONG RespLen, BOOLEAN Wait)
{
    if (ReqLen > q->ReqBytes) return 0;
    ExAcquireFastMutex(&Lock);
    ULONG s = GetSlot(q);
    PUCHAR buf = q->Buffers + s * q->SlotBytes;
    memcpy(buf, Req, ReqLen);
    ULONG respLen = MAX(RespLen, 24u);
    memset(buf + q->ReqBytes, 0, respLen);
    Kick(q, s, ReqLen, respLen);
    ULONG type = RESP_OK_NODATA;
    if (Wait) {
        WaitSlot(q, s);
        type = *(PULONG)(buf + q->ReqBytes);
        if (Resp) memcpy(Resp, buf + q->ReqBytes, RespLen);
    }
    ExReleaseFastMutex(&Lock);
    return type;
}

/* the VirGL code builds its commands in place */
PVOID VgpuBeginCommand(ULONG ReqLen, PULONG Slot)
{
    if (!Active || ReqLen > Ctrl.ReqBytes) return NULL;
    ExAcquireFastMutex(&Lock);
    *Slot = GetSlot(&Ctrl);
    return Ctrl.Buffers + *Slot * Ctrl.SlotBytes;
}

ULONG VgpuEndCommand(ULONG Slot, ULONG ReqLen, BOOLEAN Wait, PVOID Resp, ULONG RespLen)
{
    PUCHAR buf = Ctrl.Buffers + Slot * Ctrl.SlotBytes;
    ULONG respLen = MAX(RespLen, 24u);
    memset(buf + Ctrl.ReqBytes, 0, respLen);
    Kick(&Ctrl, Slot, ReqLen, respLen);
    ULONG type = RESP_OK_NODATA;
    if (Wait) {
        WaitSlot(&Ctrl, Slot);
        type = *(PULONG)(buf + Ctrl.ReqBytes);
        if (Resp) memcpy(Resp, buf + Ctrl.ReqBytes, RespLen);
    }
    ExReleaseFastMutex(&Lock);
    return type;
}

ULONG VgpuMaxRequest(VOID) { return Ctrl.ReqBytes; }

/* wait until everything queued so far is done */
VOID VgpuFlushQueue(VOID)
{
    if (!Active) return;
    ExAcquireFastMutex(&Lock);
    for (ULONG s = 0; s < Ctrl.Slots; s++) WaitSlot(&Ctrl, s);
    ExReleaseFastMutex(&Lock);
}

/* ------------------------------------------------------------ resources */
static VOID Header(PULONG c, ULONG Type)
{
    memset(c, 0, 24);
    c[0] = Type;
}

static ULONG CreateResource2D(ULONG Format, ULONG W, ULONG H)
{
    ULONG id = NextRes++;
    ULONG c[10];
    Header(c, CMD_RESOURCE_CREATE_2D);
    c[6] = id; c[7] = Format; c[8] = W; c[9] = H;
    if (Command(&Ctrl, c, sizeof(c), NULL, 24, TRUE) != RESP_OK_NODATA) return 0;
    return id;
}

/* the memory behind a resource, as runs of physically contiguous pages */
static BOOLEAN AttachBacking(ULONG Res, PUCHAR Mem, ULONG Bytes)
{
    ULONG max = 64, n = 0;
    ULONG req[8 + 64 * 4];
    Header(req, CMD_RESOURCE_ATTACH_BACKING);
    req[6] = Res;
    PULONG e = req + 8;
    for (ULONG off = 0; off < Bytes;) {
        ULONG pa = (ULONG)MmGetPhysicalAddress(Mem + off), len = MIN(PAGE_SIZE - (pa & (PAGE_SIZE - 1)), Bytes - off);
        if (n && e[(n - 1) * 4] + e[(n - 1) * 4 + 2] == pa) e[(n - 1) * 4 + 2] += len;
        else {
            if (n == max) return FALSE;
            e[n * 4] = pa; e[n * 4 + 1] = 0; e[n * 4 + 2] = len; e[n * 4 + 3] = 0;
            n++;
        }
        off += len;
    }
    req[7] = n;
    return Command(&Ctrl, req, 32 + n * 16, NULL, 24, TRUE) == RESP_OK_NODATA;
}

static VOID Unref(ULONG Res)
{
    ULONG c[8];
    Header(c, CMD_RESOURCE_DETACH_BACKING);
    c[6] = Res;
    Command(&Ctrl, c, 32, NULL, 24, TRUE);
    Header(c, CMD_RESOURCE_UNREF);
    c[6] = Res;
    Command(&Ctrl, c, 32, NULL, 24, TRUE);
}

static BOOLEAN SetScanout(ULONG Res, ULONG W, ULONG H)
{
    ULONG c[12];
    Header(c, CMD_SET_SCANOUT);
    c[6] = 0; c[7] = 0; c[8] = W; c[9] = H;
    c[10] = 0;                                          /* scanout 0 */
    c[11] = Res;
    return Command(&Ctrl, c, sizeof(c), NULL, 24, TRUE) == RESP_OK_NODATA;
}

static VOID Transfer(ULONG Res, ULONG X, ULONG Y, ULONG W, ULONG H, ULONG ResPitch)
{
    ULONG c[14];
    Header(c, CMD_TRANSFER_TO_HOST_2D);
    c[6] = X; c[7] = Y; c[8] = W; c[9] = H;
    c[10] = Y * ResPitch + X * 4; c[11] = 0;            /* offset into the backing */
    c[12] = Res; c[13] = 0;
    Command(&Ctrl, c, sizeof(c), NULL, 24, FALSE);
}

static VOID FlushRect(ULONG Res, ULONG X, ULONG Y, ULONG W, ULONG H)
{
    ULONG c[12];
    Header(c, CMD_RESOURCE_FLUSH);
    c[6] = X; c[7] = Y; c[8] = W; c[9] = H;
    c[10] = Res; c[11] = 0;
    Command(&Ctrl, c, sizeof(c), NULL, 24, FALSE);
}

static BOOLEAN Panic;
static VOID PanicCommand(const ULONG *Req, ULONG Len)
{
    ULONG s = 0;
    memcpy(Ctrl.Buffers, Req, Len);
    Kick(&Ctrl, s, Len, 24);
    for (ULONG i = 0; i < 5000000 && Ctrl.Busy[s]; i++) { Reap(&Ctrl); YieldProcessor(); }
}

/* a rectangle of the screen changed */
VOID VgpuUpdate(LONG X, LONG Y, LONG W, LONG H)
{
    if (!Active || W <= 0 || H <= 0) return;
    if (X < 0) { W += X; X = 0; }
    if (Y < 0) { H += Y; Y = 0; }
    W = MIN(W, (LONG)Width - X);
    H = MIN(H, (LONG)Height - Y);
    if (W <= 0 || H <= 0) return;
    if (VirglDesktopActive()) { VirglPresentFrame(X, Y, W, H); return; }
    Transfer(ScreenRes, (ULONG)X, (ULONG)Y, (ULONG)W, (ULONG)H, Pitch);
    FlushRect(ScreenRes, (ULONG)X, (ULONG)Y, (ULONG)W, (ULONG)H);
}

NTSTATUS VgpuSetMode(ULONG W, ULONG H)
{
    if (!Active) return STATUS_NOT_SUPPORTED;
    if (W < 640 || H < 480 || W > VGPU_MAX_W || H > VGPU_MAX_H) return STATUS_INVALID_PARAMETER;
    /* the screen memory is kept and reused while it's big enough (room for 1920 x 1200 from the start) */
    ULONG bytes = ALIGN_UP(W * H * 4, PAGE_SIZE);
    PUCHAR mem = Fb;
    ULONG memBytes = FbBytes;
    if (!mem || bytes > FbBytes) {
        memBytes = MAX(bytes, (ULONG)ALIGN_UP(1920 * 1200 * 4, PAGE_SIZE));
        mem = MmAllocateContiguousMemory(memBytes, 0xFFFFFFFF);
        if (!mem) return STATUS_INSUFFICIENT_RESOURCES;
        if (Fb) memcpy(mem, Fb, MIN(memBytes, FbBytes));
    }
    ULONG res = CreateResource2D(FORMAT_B8G8R8X8_UNORM, W, H);
    if (!res || !AttachBacking(res, mem, W * H * 4) || !SetScanout(res, W, H)) {
        if (res) Unref(res);
        if (mem != Fb) MmFreeContiguousMemory(mem, memBytes);
        return STATUS_DEVICE_DATA_ERROR;
    }
    ULONG oldRes = ScreenRes, oldBytes = FbBytes;
    PUCHAR old = Fb;
    ScreenRes = res;
    Fb = mem;
    FbBytes = memBytes;
    Width = W;
    Height = H;
    Pitch = W * 4;
    if (oldRes) Unref(oldRes);
    if (old && old != mem) MmFreeContiguousMemory(old, oldBytes);
    Transfer(ScreenRes, 0, 0, W, H, Pitch);
    FlushRect(ScreenRes, 0, 0, W, H);
    DbgPrint("Vgpu: %ux%u, resource %u, screen at %p (physical %08x)\n", W, H, res, Fb, (ULONG)MmGetPhysicalAddress(Fb));
    return STATUS_SUCCESS;
}

ULONG VgpuMaxWidth(VOID) { return VGPU_MAX_W; }
ULONG VgpuMaxHeight(VOID) { return VGPU_MAX_H; }

/* the blue screen: no locks, no waiting on anything but the device */
VOID VgpuPanicUpdate(VOID)
{
    if (!Active || !Fb) return;
    Panic = TRUE;
    for (ULONG i = 0; i < 2000000 && Ctrl.Busy; i++) {
        Reap(&Ctrl);
        BOOLEAN busy = FALSE;
        for (ULONG s = 0; s < Ctrl.Slots; s++) busy |= Ctrl.Busy[s];
        if (!busy) break;
        YieldProcessor();
    }
    for (ULONG s = 0; s < Ctrl.Slots; s++) Ctrl.Busy[s] = FALSE;     /* whatever is stuck, stays stuck */
    /* back to the 2D screen, which is backed by the frame buffer the blue screen was drawn into */
    ULONG c[14];
    memset(c, 0, sizeof(c));
    Header(c, CMD_SET_SCANOUT);
    c[8] = Width; c[9] = Height; c[11] = ScreenRes;
    PanicCommand(c, 48);
    memset(c, 0, sizeof(c));
    Header(c, CMD_TRANSFER_TO_HOST_2D);
    c[8] = Width; c[9] = Height; c[12] = ScreenRes;
    PanicCommand(c, 56);
    memset(c, 0, sizeof(c));
    Header(c, CMD_RESOURCE_FLUSH);
    c[8] = Width; c[9] = Height; c[10] = ScreenRes;
    PanicCommand(c, 48);
}

/* ------------------------------------------------------------ the pointer */
BOOLEAN VgpuHasCursor(VOID) { return Active && CursorMem && !KeHasBootOption("/NOHWCURSOR"); }

static ULONG CursorRes;

static VOID CursorCommand(ULONG Type, LONG X, LONG Y, ULONG Res, ULONG HotX, ULONG HotY)
{
    ULONG c[14];
    Header(c, Type);
    c[6] = 0;                                           /* scanout */
    c[7] = (ULONG)X; c[8] = (ULONG)Y; c[9] = 0;
    c[10] = Res; c[11] = HotX; c[12] = HotY; c[13] = 0;
    Command(&CursorQ, c, sizeof(c), NULL, 24, FALSE);
}

static ULONG CurHotX, CurHotY;
static BOOLEAN CurShown, CurNew;

VOID VgpuDefineCursor(const ULONG *Argb, ULONG W, ULONG H, ULONG HotX, ULONG HotY)
{
    if (!VgpuHasCursor() || W > 64 || H > 64) return;
    /* the host wants straight (not premultiplied) alpha */
    memset(CursorMem, 0, 64 * 64 * 4);
    for (ULONG y = 0; y < H; y++)
        for (ULONG x = 0; x < W; x++) {
            ULONG p = Argb[y * W + x], a = p >> 24;
            if (a && a < 255) {
                ULONG r = MIN(((p >> 16) & 255) * 255 / a, 255u), g = MIN(((p >> 8) & 255) * 255 / a, 255u), b = MIN((p & 255) * 255 / a, 255u);
                p = (a << 24) | (r << 16) | (g << 8) | b;
            }
            CursorMem[y * 64 + x] = p;
        }
    ULONG c[14];
    Header(c, CMD_TRANSFER_TO_HOST_2D);
    c[6] = 0; c[7] = 0; c[8] = 64; c[9] = 64;
    c[10] = 0; c[11] = 0; c[12] = CursorRes; c[13] = 0;
    Command(&Ctrl, c, sizeof(c), NULL, 24, TRUE);       /* the image is there before the cursor uses it */
    CurHotX = HotX;
    CurHotY = HotY;
    CursorDefined = TRUE;
    CurNew = TRUE;
}

VOID VgpuMoveCursor(LONG X, LONG Y, BOOLEAN Visible)
{
    if (!VgpuHasCursor() || !CursorDefined) return;
    if (!Visible) {
        if (CurShown) CursorCommand(CMD_UPDATE_CURSOR, X, Y, 0, 0, 0);
        CurShown = FALSE;
        return;
    }
    /* a new image, or showing it again, needs UPDATE; just moving needs MOVE */
    if (!CurShown || CurNew) CursorCommand(CMD_UPDATE_CURSOR, X, Y, CursorRes, CurHotX, CurHotY);
    else CursorCommand(CMD_MOVE_CURSOR, X, Y, CursorRes, CurHotX, CurHotY);
    CurShown = TRUE;
    CurNew = FALSE;
}

/* ------------------------------------------------------------ the QEMU window's size */
static VOID HintThread(PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    for (;;) {
        KeSleepMs(300);
        if (!(DevCfg->EventsRead & EVENT_DISPLAY)) continue;
        DevCfg->EventsClear = EVENT_DISPLAY;
        ULONG c[6], info[6 + 16 * 6];
        Header(c, CMD_GET_DISPLAY_INFO);
        if (Command(&Ctrl, c, 24, info, sizeof(info), TRUE) != RESP_OK_DISPLAY_INFO) continue;
        ULONG w = info[6 + 2], h = info[6 + 3], en = info[6 + 4];
        if (en && w && h && (w != HintW || h != HintH)) {
            HintW = w;
            HintH = h;
            HintGen++;
            DbgPrint("Vgpu: the host would like %ux%u\n", w, h);
        }
    }
}

/* ------------------------------------------------------------ start */
BOOLEAN VgpuInitialize(PCI_DEVICE_INFO *Pci, ULONG W, ULONG H)
{
    if (KeHasBootOption("/NOVIRTIOGPU")) { strcpy(Why, "virtio-gpu is turned off in the boot options"); return FALSE; }
    if (KeHasBootOption("/SAFEMODE")) { strcpy(Why, "Safe Mode uses the plain VBE display"); return FALSE; }
    if (!(PciConfig(Pci, 0x04) & 0x00100000)) { strcpy(Why, "virtio-gpu without capabilities (a legacy device?)"); return FALSE; }
    /* the virtio structures, through the vendor capabilities */
    ULONG bars[6];
    for (int i = 0; i < 6; i++) bars[i] = Pci->Bar[i];
    volatile UCHAR *mapped[6] = { 0 };
    ULONG cap = PciConfig(Pci, 0x34) & 0xFC;
    for (int guard = 0; cap && guard < 32; guard++) {
        ULONG d0 = PciConfig(Pci, cap);
        if ((d0 & 0xFF) == 0x09) {
            ULONG d1 = PciConfig(Pci, cap + 4), off = PciConfig(Pci, cap + 8), len = PciConfig(Pci, cap + 12);
            UCHAR type = (UCHAR)(d0 >> 24), bar = (UCHAR)d1;
            if (bar < 6 && !(bars[bar] & 1)) {
                if (!mapped[bar]) {
                    if ((bars[bar] & 6) == 4 && bar < 5 && bars[bar + 1]) {
                        _snprintf(Why, sizeof(Why), "virtio-gpu's registers are above 4 GB (BAR %u); use -machine pc", bar);
                        return FALSE;
                    }
                    mapped[bar] = MmMapIoSpace(bars[bar] & ~0xFu, 0x10000, MmNonCached);
                }
                volatile UCHAR *p = mapped[bar] ? mapped[bar] + off : NULL;
                if (type == VIRTIO_PCI_CAP_COMMON) Common = (volatile VIRTIO_COMMON *)p;
                else if (type == VIRTIO_PCI_CAP_DEVICE) DevCfg = (volatile GPU_CONFIG *)p;
                else if (type == VIRTIO_PCI_CAP_NOTIFY) { NotifyBase = p; NotifyMult = PciConfig(Pci, cap + 16); }
                UNREFERENCED_PARAMETER(len);
            }
        }
        cap = (d0 >> 8) & 0xFC;
    }
    if (!Common || !DevCfg || !NotifyBase) { strcpy(Why, "virtio-gpu's configuration wasn't found"); return FALSE; }
    HalPciEnableBusMaster(Pci);
    ExInitializeFastMutex(&Lock);

    /* reset, then say hello, agree on features, set up the queues */
    Common->DeviceStatus = 0;
    while (Common->DeviceStatus) YieldProcessor();
    Common->DeviceStatus = VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRIVER;
    Common->DeviceFeatureSelect = 0;
    ULONG f0 = Common->DeviceFeature;
    Common->DeviceFeatureSelect = 1;
    ULONG f1 = Common->DeviceFeature;
    if (!(f1 & 1)) { _snprintf(Why, sizeof(Why), "virtio-gpu doesn't offer VIRTIO_F_VERSION_1 (features %08x %08x, BAR4 %08x %08x, common %p)", f0, f1, bars[4], bars[5], Common); return FALSE; }
    HasVirgl = (f0 & (1 << VIRTIO_GPU_F_VIRGL)) != 0 && !KeHasBootOption("/NO3D");
    Common->DriverFeatureSelect = 0;
    Common->DriverFeature = HasVirgl ? (1 << VIRTIO_GPU_F_VIRGL) : 0;
    Common->DriverFeatureSelect = 1;
    Common->DriverFeature = 1;                          /* VERSION_1 */
    Common->DeviceStatus = VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRIVER | VIRTIO_STATUS_FEATURES_OK;
    if (!(Common->DeviceStatus & VIRTIO_STATUS_FEATURES_OK)) { strcpy(Why, "virtio-gpu refused the features"); return FALSE; }
    if (!QueueSetup(&Ctrl, 0, 24, 64 * 1024, 4096) || !QueueSetup(&CursorQ, 1, 8, 64, 64)) {
        strcpy(Why, "virtio-gpu's queues couldn't be set up");
        Common->DeviceStatus = 0;
        return FALSE;
    }
    Common->DeviceStatus = VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRIVER | VIRTIO_STATUS_FEATURES_OK | VIRTIO_STATUS_DRIVER_OK;
    Active = TRUE;

    if (!NT_SUCCESS(VgpuSetMode(W, H))) {
        Active = FALSE;
        Common->DeviceStatus = 0;
        strcpy(Why, "virtio-gpu didn't take the screen");
        return FALSE;
    }
    /* the pointer: a 64 x 64 resource */
    PULONG cur = MmAllocateContiguousMemory(64 * 64 * 4, 0xFFFFFFFF);
    if (cur && (CursorRes = CreateResource2D(FORMAT_B8G8R8A8_UNORM, 64, 64)) && AttachBacking(CursorRes, (PUCHAR)cur, 64 * 64 * 4))
        CursorMem = cur;
    DevCfg->EventsClear = EVENT_DISPLAY;
    PsCreateSystemThread(NULL, HintThread, NULL, 9, "VirtioGpu");
    _snprintf(Why, sizeof(Why), "virtio-gpu, %u scanout(s), 3D %s", DevCfg->NumScanouts,
              HasVirgl ? "available (VirGL)" : "not offered (use virtio-vga-gl and gl=on)");
    DbgPrint("Vgpu: %s, features %08x %08x\n", Why, f0, f1);
    return TRUE;
}
