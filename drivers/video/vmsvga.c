/*
 * vmsvga.c - the VMware SVGA II adapter: VirtualBox's "VMSVGA" (PCI 15AD:0405) and
 * "VBoxSVGA" (80EE:BEEF with SVGA registers) graphics controllers.
 *
 * In SVGA mode the host only redraws what the guest says changed, so every present
 * ends with an UPDATE command in the FIFO (a ring of commands in device memory).
 * The adapter takes any resolution up to its maximum, draws the mouse pointer
 * itself (an alpha cursor moved with "cursor bypass 3"), and with VirtualBox's 3D
 * acceleration on it also runs SVGA3D commands (svga3d.c uses those).
 *
 *   registers      port + 0 (index), port + 1 (value), 32-bit
 *   FIFO           MEM_START, MEM_SIZE; the first words are its registers
 *   frame buffer   FB_START (+ FB_OFFSET), BYTES_PER_LINE apart
 *
 * /NOSVGA in the boot options leaves the adapter in VBE mode.
 */
#include "../../kernel/inc/apex.h"

#define SVGA_ID_2               0x90000002
#define SVGA_ID_1               0x90000001
#define SVGA_INDEX_PORT         0
#define SVGA_VALUE_PORT         1

enum {
    SVGA_REG_ID = 0, SVGA_REG_ENABLE = 1, SVGA_REG_WIDTH = 2, SVGA_REG_HEIGHT = 3, SVGA_REG_MAX_WIDTH = 4,
    SVGA_REG_MAX_HEIGHT = 5, SVGA_REG_DEPTH = 6, SVGA_REG_BITS_PER_PIXEL = 7, SVGA_REG_PSEUDOCOLOR = 8,
    SVGA_REG_RED_MASK = 9, SVGA_REG_GREEN_MASK = 10, SVGA_REG_BLUE_MASK = 11, SVGA_REG_BYTES_PER_LINE = 12,
    SVGA_REG_FB_START = 13, SVGA_REG_FB_OFFSET = 14, SVGA_REG_VRAM_SIZE = 15, SVGA_REG_FB_SIZE = 16,
    SVGA_REG_CAPABILITIES = 17, SVGA_REG_MEM_START = 18, SVGA_REG_MEM_SIZE = 19, SVGA_REG_CONFIG_DONE = 20,
    SVGA_REG_SYNC = 21, SVGA_REG_BUSY = 22, SVGA_REG_GUEST_ID = 23, SVGA_REG_CURSOR_ID = 24,
    SVGA_REG_CURSOR_X = 25, SVGA_REG_CURSOR_Y = 26, SVGA_REG_CURSOR_ON = 27,
};
#define SVGA_CAP_RECT_COPY      0x00000002
#define SVGA_CAP_CURSOR         0x00000020
#define SVGA_CAP_CURSOR_BYPASS  0x00000040
#define SVGA_CAP_CURSOR_BYPASS_2 0x00000080
#define SVGA_CAP_ALPHA_CURSOR   0x00000200
#define SVGA_CAP_3D             0x00004000
#define SVGA_CAP_EXTENDED_FIFO  0x00008000

enum {
    SVGA_FIFO_MIN = 0, SVGA_FIFO_MAX = 1, SVGA_FIFO_NEXT_CMD = 2, SVGA_FIFO_STOP = 3,
    SVGA_FIFO_CAPABILITIES = 4, SVGA_FIFO_FLAGS = 5, SVGA_FIFO_FENCE = 6, SVGA_FIFO_3D_HWVERSION = 7,
    SVGA_FIFO_PITCHLOCK = 8, SVGA_FIFO_CURSOR_ON = 9, SVGA_FIFO_CURSOR_X = 10, SVGA_FIFO_CURSOR_Y = 11,
    SVGA_FIFO_CURSOR_COUNT = 12, SVGA_FIFO_CURSOR_LAST_UPDATED = 13, SVGA_FIFO_RESERVED = 14,
    SVGA_FIFO_CURSOR_SCREEN_ID = 15, SVGA_FIFO_DEAD = 16, SVGA_FIFO_3D_HWVERSION_REVISED = 17,
    SVGA_FIFO_3D_CAPS = 32, SVGA_FIFO_3D_CAPS_LAST = 32 + 255, SVGA_FIFO_GUEST_3D_HWVERSION = 288,
    SVGA_FIFO_FENCE_GOAL = 289, SVGA_FIFO_BUSY = 290, SVGA_FIFO_NUM_REGS = 291,
};
#define SVGA_FIFO_CAP_FENCE             (1 << 0)
#define SVGA_FIFO_CAP_CURSOR_BYPASS_3   (1 << 4)
#define SVGA_FIFO_CAP_3D_HWVERSION_REVISED (1 << 9)

#define SVGA_CMD_UPDATE                 1
#define SVGA_CMD_DEFINE_ALPHA_CURSOR    22
#define SVGA_CMD_FENCE                  30

#define SVGA3D_HWVERSION_WS65_B1        0x00020000
#define SVGA3D_HWVERSION_WS8_B1         0x00020001

static USHORT Port;
static CHAR Why[128] = "no VMSVGA or VBoxSVGA adapter was found";
PCSTR SvgaStatusText(VOID) { return Why; }
VOID  SvgaSetStatusText(PCSTR Text) { strncpy(Why, Text, sizeof(Why) - 1); }
static PULONG Fifo;
static ULONG FifoSize;
static PUCHAR Vram;
static ULONG VramSize, FbOffset, Caps, FifoCaps, MaxW, MaxH, Pitch, Width, Height;
static BOOLEAN Active, Has3d, BypassCursor;
static ULONG NextFence = 1;
static FAST_MUTEX FifoLock;
static PULONG Bounce;                  /* a command that wraps around the end of the FIFO is built here */
static ULONG BounceBytes, ReservedBytes;

static ULONG ReadReg(ULONG Index) { WRITE_PORT_ULONG(Port + SVGA_INDEX_PORT, Index); return READ_PORT_ULONG(Port + SVGA_VALUE_PORT); }
static VOID WriteReg(ULONG Index, ULONG Value) { WRITE_PORT_ULONG(Port + SVGA_INDEX_PORT, Index); WRITE_PORT_ULONG(Port + SVGA_VALUE_PORT, Value); }

BOOLEAN SvgaActive(VOID) { return Active; }
/* the host fills in its 3D version when it gets to the FIFO, which can be a moment after the
   guest says it's configured: look again when asked (VirtualBox's FIFO thread runs on its own) */
static ULONG Hw3dVersion(VOID)
{
    if (!(Caps & SVGA_CAP_EXTENDED_FIFO)) return 0;
    ULONG fc = Fifo[SVGA_FIFO_CAPABILITIES];
    ULONG rev = (fc & SVGA_FIFO_CAP_3D_HWVERSION_REVISED) ? Fifo[SVGA_FIFO_3D_HWVERSION_REVISED] : 0;
    return rev ? rev : Fifo[SVGA_FIFO_3D_HWVERSION];
}
BOOLEAN SvgaHas3d(VOID)
{
    if (!Active || !(Caps & SVGA_CAP_3D)) return FALSE;
    if (!Has3d) {
        ULONG v = Hw3dVersion();
        Has3d = !v || v >= SVGA3D_HWVERSION_WS65_B1;      /* not filled in at all: let the self-test decide */
    }
    return Has3d;
}
BOOLEAN SvgaHasCursor(VOID) { return Active && (Caps & SVGA_CAP_ALPHA_CURSOR) && !KeHasBootOption("/NOHWCURSOR"); }
ULONG SvgaMaxWidth(VOID) { return MaxW; }
ULONG SvgaMaxHeight(VOID) { return MaxH; }
ULONG SvgaVramSize(VOID) { return VramSize; }

PUCHAR SvgaFrameBuffer(VOID) { return Vram + FbOffset; }
ULONG SvgaPitch(VOID) { return Pitch; }

PUCHAR SvgaVram(PULONG Size, PULONG ScreenBytes)
{
    if (Size) *Size = VramSize;
    if (ScreenBytes) *ScreenBytes = FbOffset + Pitch * Height;
    return Vram;
}

/* the host has run every command so far */
VOID SvgaSync(VOID)
{
    if (!Active) return;
    WriteReg(SVGA_REG_SYNC, 1);
    for (ULONG i = 0; ReadReg(SVGA_REG_BUSY); i++)
        if (i > 1000) KeSleepMs(1); else YieldProcessor();
}

/* wake the host's FIFO thread if it's idle (it clears SVGA_FIFO_BUSY when it goes to sleep) */
static VOID PingHost(VOID)
{
    if (Caps & SVGA_CAP_EXTENDED_FIFO) {
        if (Fifo[SVGA_FIFO_BUSY]) return;
        Fifo[SVGA_FIFO_BUSY] = 1;
    }
    WriteReg(SVGA_REG_SYNC, 1);
}

static ULONG FifoFree(VOID)
{
    ULONG min = Fifo[SVGA_FIFO_MIN], max = Fifo[SVGA_FIFO_MAX], next = Fifo[SVGA_FIFO_NEXT_CMD], stop = Fifo[SVGA_FIFO_STOP];
    ULONG used = next >= stop ? next - stop : (max - stop) + (next - min);
    return (max - min) - used - 4;                      /* never fill it completely: next == stop means empty */
}

/* room for a command; the caller writes it and calls SvgaFifoCommit. Holds the FIFO lock in between. */
PVOID SvgaFifoReserve(ULONG Bytes)
{
    if (!Active || (Bytes & 3) || Bytes > BounceBytes) return NULL;
    ExAcquireFastMutex(&FifoLock);
    ULONG max = Fifo[SVGA_FIFO_MAX], min = Fifo[SVGA_FIFO_MIN];
    if (Bytes > max - min - 8) { ExReleaseFastMutex(&FifoLock); return NULL; }
    while (FifoFree() < Bytes) {
        WriteReg(SVGA_REG_SYNC, 1);                     /* make the host take some */
        YieldProcessor();
    }
    ReservedBytes = Bytes;
    ULONG next = Fifo[SVGA_FIFO_NEXT_CMD];
    if (next + Bytes <= max) return (PUCHAR)Fifo + next;
    return Bounce;                                      /* it would wrap: copied in on commit */
}

VOID SvgaFifoCommit(ULONG Bytes)
{
    ULONG max = Fifo[SVGA_FIFO_MAX], min = Fifo[SVGA_FIFO_MIN], next = Fifo[SVGA_FIFO_NEXT_CMD];
    if (Bytes > ReservedBytes) Bytes = ReservedBytes;
    if (next + Bytes > max) {
        /* word by word around the end */
        PULONG src = Bounce;
        for (ULONG i = 0; i < Bytes / 4; i++) {
            Fifo[next / 4] = src[i];
            next += 4;
            if (next >= max) next = min;
        }
    } else {
        next += Bytes;
        if (next >= max) next = min;
    }
    __asm__ volatile("lock; addl $0, (%%esp)" ::: "memory");     /* the command before the new NEXT_CMD */
    Fifo[SVGA_FIFO_NEXT_CMD] = next;
    ReservedBytes = 0;
    PingHost();
    ExReleaseFastMutex(&FifoLock);
}

static VOID FifoCommand(const ULONG *Words, ULONG Count)
{
    PULONG p = SvgaFifoReserve(Count * 4);
    if (!p) return;
    for (ULONG i = 0; i < Count; i++) p[i] = Words[i];
    SvgaFifoCommit(Count * 4);
}

ULONG SvgaFence(VOID)
{
    if (!Active || !(FifoCaps & SVGA_FIFO_CAP_FENCE)) { SvgaSync(); return 0; }
    ULONG f = NextFence++;
    if (!NextFence) NextFence = 1;
    ULONG cmd[2] = { SVGA_CMD_FENCE, f };
    FifoCommand(cmd, 2);
    return f;
}

VOID SvgaWaitFence(ULONG Fence)
{
    if (!Fence) return;
    for (ULONG i = 0; (LONG)(Fifo[SVGA_FIFO_FENCE] - Fence) < 0; i++) {
        WriteReg(SVGA_REG_SYNC, 1);
        if (i > 100) KeSleepMs(1); else YieldProcessor();
        if (i > 3000) { DbgPrint("Svga: fence %u never came (at %u)\n", Fence, Fifo[SVGA_FIFO_FENCE]); break; }
    }
}

VOID SvgaUpdate(LONG X, LONG Y, LONG W, LONG H)
{
    if (!Active || W <= 0 || H <= 0) return;
    if (Svga3dDesktopActive()) { Svga3dPresentFrame(X, Y, W, H); return; }
    ULONG cmd[5] = { SVGA_CMD_UPDATE, (ULONG)X, (ULONG)Y, (ULONG)W, (ULONG)H };
    FifoCommand(cmd, 5);
}

/* the blue screen: no locks (whoever held the FIFO isn't coming back), just show it all */
VOID SvgaPanicUpdate(VOID)
{
    if (!Active) return;
    ULONG min = Fifo[SVGA_FIFO_MIN], max = Fifo[SVGA_FIFO_MAX], next = Fifo[SVGA_FIFO_NEXT_CMD];
    ULONG cmd[5] = { SVGA_CMD_UPDATE, 0, 0, Width, Height };
    WriteReg(SVGA_REG_SYNC, 1);
    for (int i = 0; i < 5; i++) { Fifo[next / 4] = cmd[i]; next += 4; if (next >= max) next = min; }
    Fifo[SVGA_FIFO_NEXT_CMD] = next;
    WriteReg(SVGA_REG_SYNC, 1);
    if (SvgaHasCursor()) SvgaMoveCursor(0, 0, FALSE);
}

VOID SvgaDefineCursor(const ULONG *Argb, ULONG W, ULONG H, ULONG HotX, ULONG HotY)
{
    if (!SvgaHasCursor() || W > 64 || H > 64) return;
    ULONG n = 6 + W * H;
    PULONG p = SvgaFifoReserve(n * 4);
    if (!p) return;
    p[0] = SVGA_CMD_DEFINE_ALPHA_CURSOR;
    p[1] = 0;                                           /* cursor id */
    p[2] = HotX;
    p[3] = HotY;
    p[4] = W;
    p[5] = H;
    memcpy(p + 6, Argb, W * H * 4);                     /* premultiplied 0xAARRGGBB, like APXIMAGE */
    SvgaFifoCommit(n * 4);
}

VOID SvgaMoveCursor(LONG X, LONG Y, BOOLEAN Visible)
{
    if (!SvgaHasCursor()) return;
    if (BypassCursor) {
        Fifo[SVGA_FIFO_CURSOR_ON] = Visible ? 1 : 0;
        Fifo[SVGA_FIFO_CURSOR_X] = (ULONG)X;
        Fifo[SVGA_FIFO_CURSOR_Y] = (ULONG)Y;
        __asm__ volatile("" ::: "memory");
        Fifo[SVGA_FIFO_CURSOR_COUNT]++;
        PingHost();
    } else {
        WriteReg(SVGA_REG_CURSOR_ID, 0);
        WriteReg(SVGA_REG_CURSOR_X, (ULONG)X);
        WriteReg(SVGA_REG_CURSOR_Y, (ULONG)Y);
        WriteReg(SVGA_REG_CURSOR_ON, Visible ? 1 : 0);
    }
}

NTSTATUS SvgaSetMode(ULONG W, ULONG H, PULONG PitchOut)
{
    if (!Active) return STATUS_NOT_SUPPORTED;
    if (W < 640 || H < 480 || W > MaxW || H > MaxH || (ULONGLONG)W * H * 4 > VramSize) return STATUS_INVALID_PARAMETER;
    SvgaSync();
    WriteReg(SVGA_REG_WIDTH, W);
    WriteReg(SVGA_REG_HEIGHT, H);
    WriteReg(SVGA_REG_BITS_PER_PIXEL, 32);
    WriteReg(SVGA_REG_ENABLE, 1);
    Pitch = ReadReg(SVGA_REG_BYTES_PER_LINE);
    FbOffset = ReadReg(SVGA_REG_FB_OFFSET);
    if (Pitch < W * 4) Pitch = W * 4;
    Width = W;
    Height = H;
    if (PitchOut) *PitchOut = Pitch;
    DbgPrint("Svga: %ux%u, pitch %u, offset %u\n", W, H, Pitch, FbOffset);
    return STATUS_SUCCESS;
}

BOOLEAN SvgaInitialize(PCI_DEVICE_INFO *Pci, ULONG W, ULONG H)
{
    if (KeHasBootOption("/NOSVGA")) { strcpy(Why, "SVGA is turned off in the boot options"); return FALSE; }
    if (KeHasBootOption("/SAFEMODE")) { strcpy(Why, "Safe Mode uses the plain VBE display"); return FALSE; }
    /* the SVGA registers are the I/O BAR: BAR 0 on VMSVGA (VMware's layout), BAR 1 on VBoxSVGA
       (which keeps the video memory at BAR 0, like VBoxVGA) */
    Port = 0;
    for (int b = 0; b < 3 && !Port; b++) if (Pci->Bar[b] & 1) Port = (USHORT)(Pci->Bar[b] & ~3u);
    if (!Port) { strcpy(Why, "this adapter has no SVGA registers (it's VBoxVGA)"); return FALSE; }
    WriteReg(SVGA_REG_ID, SVGA_ID_2);
    if (ReadReg(SVGA_REG_ID) != SVGA_ID_2) {
        _snprintf(Why, sizeof(Why), "the adapter at port %x didn't accept SVGA II (id %08x)", Port, ReadReg(SVGA_REG_ID));
        DbgPrint("Svga: %s\n", Why);
        return FALSE;
    }
    HalPciEnableBusMaster(Pci);
    Caps = ReadReg(SVGA_REG_CAPABILITIES);
    ULONG fbStart = ReadReg(SVGA_REG_FB_START), memStart = ReadReg(SVGA_REG_MEM_START);
    VramSize = ReadReg(SVGA_REG_VRAM_SIZE);
    FifoSize = ReadReg(SVGA_REG_MEM_SIZE);
    MaxW = ReadReg(SVGA_REG_MAX_WIDTH);
    MaxH = ReadReg(SVGA_REG_MAX_HEIGHT);
    if (!fbStart || !memStart || FifoSize < 65536 || VramSize < 4 * 1024 * 1024) {
        _snprintf(Why, sizeof(Why), "odd adapter (fb %08x, FIFO %08x/%u, VRAM %u)", fbStart, memStart, FifoSize, VramSize);
        DbgPrint("Svga: %s\n", Why);
        return FALSE;
    }
    if (VramSize > 128u * 1024 * 1024) VramSize = 128u * 1024 * 1024;
    MaxW = MIN(MaxW ? MaxW : 1920, 4096u);
    MaxH = MIN(MaxH ? MaxH : 1200, 4096u);
    Vram = MmMapIoSpace(fbStart, VramSize, MmWriteCombined);
    Fifo = MmMapIoSpace(memStart, FifoSize, MmCached);
    BounceBytes = 256 * 1024;
    Bounce = ExAllocatePoolWithTag(NonPagedPool, BounceBytes, 'agvS');
    if (!Vram || !Fifo || !Bounce) { strcpy(Why, "couldn't map the adapter's memory"); return FALSE; }
    ExInitializeFastMutex(&FifoLock);

    /* the FIFO: its registers, then the ring */
    /* the ring starts after the FIFO's registers: a page is room for every version's set */
    ULONG min = (Caps & SVGA_CAP_EXTENDED_FIFO) ? 4096 : 16;
    Fifo[SVGA_FIFO_MIN] = min;
    Fifo[SVGA_FIFO_MAX] = FifoSize;
    Fifo[SVGA_FIFO_NEXT_CMD] = min;
    Fifo[SVGA_FIFO_STOP] = min;
    if (Caps & SVGA_CAP_EXTENDED_FIFO) {
        Fifo[SVGA_FIFO_GUEST_3D_HWVERSION] = SVGA3D_HWVERSION_WS65_B1;
        FifoCaps = Fifo[SVGA_FIFO_CAPABILITIES];
    }
    WriteReg(SVGA_REG_GUEST_ID, 0x5010);              /* "other" */
    WriteReg(SVGA_REG_CONFIG_DONE, 1);
    /* give the host's FIFO thread a moment to fill in its capabilities and 3D version */
    ULONG hw3d = 0;
    for (int i = 0; i < 40; i++) {
        WriteReg(SVGA_REG_SYNC, 1);
        for (ULONG k = 0; ReadReg(SVGA_REG_BUSY) && k < 100000; k++) YieldProcessor();
        if (Caps & SVGA_CAP_EXTENDED_FIFO) FifoCaps = Fifo[SVGA_FIFO_CAPABILITIES];
        hw3d = Hw3dVersion();
        if (hw3d || !(Caps & SVGA_CAP_3D)) break;
        KeSleepMs(5);
    }
    BypassCursor = (FifoCaps & SVGA_FIFO_CAP_CURSOR_BYPASS_3) != 0;
    Has3d = (Caps & SVGA_CAP_3D) && (!hw3d || hw3d >= SVGA3D_HWVERSION_WS65_B1);
    Active = TRUE;
    if (!NT_SUCCESS(SvgaSetMode(W, H, NULL))) {
        Active = FALSE;
        WriteReg(SVGA_REG_ENABLE, 0);
        _snprintf(Why, sizeof(Why), "the adapter refused %ux%u", W, H);
        return FALSE;
    }
    _snprintf(Why, sizeof(Why), "SVGA II on port %x, %u MB video memory, 3D %s", Port, VramSize >> 20,
              Has3d ? "available" : (Caps & SVGA_CAP_3D) ? "too old" : "not turned on in VirtualBox");
    DbgPrint("Svga: %04x:%04x port %x, %u MB VRAM, FIFO %u KB, caps %08x, FIFO caps %08x, 3D %s (hw %08x), max %ux%u\n",
             Pci->VendorId, Pci->DeviceId, Port, VramSize >> 20, FifoSize >> 10, Caps, FifoCaps,
             Has3d ? "yes" : "no", hw3d, MaxW, MaxH);
    return TRUE;
}
