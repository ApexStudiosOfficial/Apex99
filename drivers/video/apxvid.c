/*
 * apxvid.c - display miniport for the linear framebuffer set up by the boot
 * loader. Publishes \Device\Video0.
 *
 * On adapters with the Bochs VBE "DISPI" interface (VirtualBox's VGA and
 * VMSVGA adapters, QEMU, Bochs) it can also change the resolution while
 * ApexOS runs, which is what the Screen Resolution applet uses.
 */
#include "../../kernel/inc/apex.h"

#define DISPI_INDEX         0x01CE
#define DISPI_DATA          0x01CF
#define DISPI_ID            0
#define DISPI_XRES          1
#define DISPI_YRES          2
#define DISPI_BPP           3
#define DISPI_ENABLE        4
#define DISPI_VIRT_WIDTH    6
#define DISPI_VIRT_HEIGHT   7
#define DISPI_X_OFFSET      8
#define DISPI_Y_OFFSET      9
#define DISPI_VIDEO_MEMORY  10                  /* in 64 KB units (newer Bochs/QEMU) */
#define DISPI_ENABLED       0x01
#define DISPI_GETCAPS       0x02
#define DISPI_LFB_ENABLED   0x40
#define DISPI_NOCLEARMEM    0x80

#define MAP_BYTES           (32u * 1024 * 1024)  /* map enough of the aperture for any mode we offer */

static VIDEO_FRAMEBUFFER_INFO VidInfo;
static VIDEO_MODE_LIST Modes;
static ULONG MaxX = 1920, MaxY = 1200;
static BOOLEAN VirtioFound;                     /* QEMU's virtio-gpu is the adapter, whether or not its driver runs */

static const VIDEO_MODE Candidates[] = {
    { 800, 600 }, { 1024, 768 }, { 1152, 864 }, { 1280, 720 }, { 1280, 768 }, { 1280, 800 }, { 1280, 960 },
    { 1280, 1024 }, { 1360, 768 }, { 1366, 768 }, { 1440, 900 }, { 1600, 900 }, { 1600, 1200 }, { 1680, 1050 },
    { 1920, 1080 }, { 1920, 1200 },
};

static USHORT DispiRead(USHORT Index) { WRITE_PORT_USHORT(DISPI_INDEX, Index); return READ_PORT_USHORT(DISPI_DATA); }
static VOID DispiWrite(USHORT Index, USHORT Value) { WRITE_PORT_USHORT(DISPI_INDEX, Index); WRITE_PORT_USHORT(DISPI_DATA, Value); }

static VOID BuildModeList(VOID)
{
    BOOLEAN own = SvgaActive() || VgpuActive();     /* the SVGA and virtio-gpu drivers set their own limits */
    USHORT id = own ? 0 : DispiRead(DISPI_ID);
    if (!own) Modes.CanChange = Modes.AnySize = id >= 0xB0C0 && id <= 0xB0CF && VidInfo.BitsPerPixel == 32;
    if (Modes.CanChange && !own) {
        /* GETCAPS: with this bit set, XRES/YRES/BPP read back as the adapter's maximums */
        USHORT en = DispiRead(DISPI_ENABLE);
        DispiWrite(DISPI_ENABLE, (USHORT)(en | DISPI_GETCAPS));
        USHORT mx = DispiRead(DISPI_XRES), my = DispiRead(DISPI_YRES);
        DispiWrite(DISPI_ENABLE, en);
        if (mx >= 800 && my >= 600) { MaxX = mx; MaxY = my; }
        if (id >= 0xB0C5) {
            USHORT mem = DispiRead(DISPI_VIDEO_MEMORY);
            if (mem >= 16 && mem <= 8192) Modes.VideoMemory = (ULONG)mem * 65536;
        }
    }
    ULONG limit = MIN(Modes.VideoMemory ? Modes.VideoMemory : 16u * 1024 * 1024, MAP_BYTES);
    Modes.Count = 0;
    for (ULONG i = 0; i < ARRAYSIZE(Candidates) && Modes.Count < ARRAYSIZE(Modes.Modes); i++) {
        const VIDEO_MODE *m = &Candidates[i];
        BOOLEAN current = m->Width == VidInfo.Width && m->Height == VidInfo.Height;
        if (!current && (!Modes.CanChange || m->Width > MaxX || m->Height > MaxY ||
                         (ULONG)m->Width * m->Height * 4 > limit)) continue;
        Modes.Modes[Modes.Count++] = *m;
    }
    if (!Modes.Count) { Modes.Modes[0].Width = (USHORT)VidInfo.Width; Modes.Modes[0].Height = (USHORT)VidInfo.Height; Modes.Count = 1; }
    Modes.MaxWidth = (USHORT)MaxX;
    Modes.MaxHeight = (USHORT)MaxY;
}

static NTSTATUS SetMode(ULONG W, ULONG H)
{
    if (!Modes.CanChange) return STATUS_NOT_SUPPORTED;
    /* any size up to the maximum (auto-resize asks for the window's), in steps of 8 pixels across */
    if (!SvgaActive() && !VgpuActive()) W &= ~7u; /* VBE wants whole 8-pixel steps; SVGA and virtio-gpu take any width */
    if (W < 640 || H < 480 || W > MaxX || H > MaxY ||
        (ULONGLONG)W * H * 4 > MIN(Modes.VideoMemory ? Modes.VideoMemory : 16u * 1024 * 1024, MAP_BYTES))
        return STATUS_INVALID_PARAMETER;
    if (SvgaActive()) {
        ULONG pitch;
        NTSTATUS st = SvgaSetMode(W, H, &pitch);
        if (!NT_SUCCESS(st)) return st;
        VidInfo.FrameBuffer = SvgaFrameBuffer();
        VidInfo.Width = W;
        VidInfo.Height = H;
        VidInfo.Pitch = pitch;
        InbvSetMode(VidInfo.FrameBuffer, W, H, pitch);
        Svga3dModeChanged(W, H);
        SvgaUpdate(0, 0, (LONG)W, (LONG)H);
        return STATUS_SUCCESS;
    }
    if (VgpuActive()) {
        NTSTATUS st = VgpuSetMode(W, H);
        if (!NT_SUCCESS(st)) return st;
        VidInfo.FrameBuffer = VgpuFrameBuffer();
        VidInfo.Width = W;
        VidInfo.Height = H;
        VidInfo.Pitch = VgpuPitch();
        InbvSetMode(VidInfo.FrameBuffer, W, H, VidInfo.Pitch);
        VirglModeChanged(W, H);
        VgpuUpdate(0, 0, (LONG)W, (LONG)H);
        return STATUS_SUCCESS;
    }
    DispiWrite(DISPI_ENABLE, 0);
    DispiWrite(DISPI_XRES, (USHORT)W);
    DispiWrite(DISPI_YRES, (USHORT)H);
    DispiWrite(DISPI_BPP, 32);
    DispiWrite(DISPI_VIRT_WIDTH, (USHORT)W);
    DispiWrite(DISPI_X_OFFSET, 0);
    DispiWrite(DISPI_Y_OFFSET, 0);
    DispiWrite(DISPI_ENABLE, DISPI_ENABLED | DISPI_LFB_ENABLED | DISPI_NOCLEARMEM);
    if (DispiRead(DISPI_XRES) != W || DispiRead(DISPI_YRES) != H) {
        /* the adapter refused: go back to what worked */
        DispiWrite(DISPI_ENABLE, 0);
        DispiWrite(DISPI_XRES, (USHORT)VidInfo.Width);
        DispiWrite(DISPI_YRES, (USHORT)VidInfo.Height);
        DispiWrite(DISPI_BPP, 32);
        DispiWrite(DISPI_VIRT_WIDTH, (USHORT)(VidInfo.Pitch / 4));
        DispiWrite(DISPI_ENABLE, DISPI_ENABLED | DISPI_LFB_ENABLED | DISPI_NOCLEARMEM);
        return STATUS_DEVICE_DATA_ERROR;
    }
    ULONG vw = DispiRead(DISPI_VIRT_WIDTH);
    VidInfo.Width = W;
    VidInfo.Height = H;
    VidInfo.Pitch = MAX(vw, W) * 4;
    InbvSetMode(VidInfo.FrameBuffer, W, H, VidInfo.Pitch);
    DbgPrint("ApxVid: mode set to %ux%u, pitch %u\n", W, H, VidInfo.Pitch);
    return STATUS_SUCCESS;
}

static NTSTATUS VidDispatch(PDEVICE_OBJECT Dev, PIRP Irp)
{
    UNREFERENCED_PARAMETER(Dev);
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS st = STATUS_SUCCESS;
    ULONG_PTR info = 0;
    ULONG code = sp->Parameters.DeviceIoControl.IoControlCode;
    ULONG outLen = sp->Parameters.DeviceIoControl.OutputBufferLength;
    if (sp->MajorFunction == IRP_MJ_DEVICE_CONTROL && code == IOCTL_VIDEO_QUERY_FRAMEBUFFER) {
        if (outLen < sizeof(VidInfo)) st = STATUS_BUFFER_TOO_SMALL;
        else { memcpy(Irp->UserBuffer, &VidInfo, sizeof(VidInfo)); info = sizeof(VidInfo); }
    } else if (sp->MajorFunction == IRP_MJ_DEVICE_CONTROL && code == IOCTL_VIDEO_QUERY_MODES) {
        if (outLen < sizeof(Modes)) st = STATUS_BUFFER_TOO_SMALL;
        else { memcpy(Irp->UserBuffer, &Modes, sizeof(Modes)); info = sizeof(Modes); }
    } else if (sp->MajorFunction == IRP_MJ_DEVICE_CONTROL && code == IOCTL_VIDEO_SET_MODE) {
        if (sp->Parameters.DeviceIoControl.InputBufferLength < sizeof(VIDEO_MODE)) st = STATUS_BUFFER_TOO_SMALL;
        else {
            VIDEO_MODE *m = Irp->SystemBuffer;
            st = SetMode(m->Width, m->Height);
        }
    } else if (sp->MajorFunction != IRP_MJ_CREATE && sp->MajorFunction != IRP_MJ_CLOSE) {
        st = STATUS_INVALID_DEVICE_REQUEST;
    }
    Irp->IoStatus.Status = st;
    Irp->IoStatus.Information = info;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return st;
}

NTSTATUS ApxVidDriverEntry(PDRIVER_OBJECT Drv, PUNICODE_STRING Reg)
{
    UNREFERENCED_PARAMETER(Reg);
    BOOT_FRAMEBUFFER *fb = &KeLoaderBlock->Framebuffer;
    if (!fb->PhysicalBase) return STATUS_NO_SUCH_DEVICE;

    VidInfo.FrameBuffer = InbvFrameBuffer();
    VidInfo.PhysicalAddress = fb->PhysicalBase;
    VidInfo.Width = fb->Width;
    VidInfo.Height = fb->Height;
    VidInfo.Pitch = fb->Pitch;
    VidInfo.BitsPerPixel = fb->BitsPerPixel;
    VidInfo.RedPosition = fb->RedPosition;
    VidInfo.GreenPosition = fb->GreenPosition;
    VidInfo.BluePosition = fb->BluePosition;
    VidInfo.VbeMode = fb->VbeMode;

    PCI_DEVICE_INFO pci;
    PCSTR name = "VESA compatible display adapter";
    BOOLEAN svga = FALSE, vgpu = FALSE;
    /* VirtualBox's VMSVGA is a VMware SVGA II; VBoxSVGA is the VBoxVGA device with SVGA registers at BAR 0 */
    if (HalPciFindDevice(0x15AD, 0x0405, &pci)) {
        name = "VMware SVGA II compatible adapter";
        svga = fb->BitsPerPixel == 32 ? SvgaInitialize(&pci, fb->Width, fb->Height) : (SvgaSetStatusText("the boot display isn't 32-bit"), FALSE);
        if (svga) name = "VirtualBox VMSVGA (SVGA II)";
    } else if (HalPciFindDevice(0x80EE, 0xBEEF, &pci)) {
        /* VBoxVGA and VBoxSVGA share the ID; VBoxSVGA also has the SVGA registers (an I/O BAR) */
        BOOLEAN io = (pci.Bar[0] | pci.Bar[1] | pci.Bar[2]) & 1;
        name = "VirtualBox VBoxVGA (VBE)";
        if (io) {
            svga = fb->BitsPerPixel == 32 ? SvgaInitialize(&pci, fb->Width, fb->Height) : (SvgaSetStatusText("the boot display isn't 32-bit"), FALSE);
            name = svga ? "VirtualBox VBoxSVGA (SVGA II)" : "VirtualBox VBoxSVGA (VBE)";
        } else SvgaSetStatusText("this is VBoxVGA, which has no 3D: choose VBoxSVGA or VMSVGA");
    }
    else if (HalPciFindDevice(0x1AF4, 0x1050, &pci)) {
        /* QEMU's virtio-vga / virtio-vga-gl (or virtio-gpu-pci): paravirtual, 3D through VirGL */
        SvgaSetStatusText("this is QEMU's virtio-gpu, not an SVGA adapter");
        VirtioFound = TRUE;
        vgpu = fb->BitsPerPixel == 32 && VgpuInitialize(&pci, fb->Width, fb->Height);
        name = vgpu ? (VgpuHasVirgl() ? "QEMU virtio-gpu (VirGL 3D)" : "QEMU virtio-gpu") : "QEMU virtio-vga (VBE)";
    }
    else if (HalPciFindDevice(0x1234, 0x1111, &pci)) name = "Bochs/QEMU standard VGA";
    strncpy(VidInfo.AdapterName, name, sizeof(VidInfo.AdapterName) - 1);

    if (svga) {
        ULONG vram;
        SvgaVram(&vram, NULL);
        VidInfo.FrameBuffer = SvgaFrameBuffer();
        VidInfo.Pitch = fb->Width * 4;
        SvgaSetMode(fb->Width, fb->Height, &VidInfo.Pitch);
        VidInfo.RedPosition = 16;
        VidInfo.GreenPosition = 8;
        VidInfo.BluePosition = 0;
        /* entering SVGA mode, VirtualBox moves the first 512 KB of video memory aside (it's the legacy
           VGA memory), which blanks the top of the boot screen: ApexWin notices the new frame buffer
           and draws the whole screen again (ApxwPresent); this shows what's there meanwhile */
        InbvSetMode(VidInfo.FrameBuffer, VidInfo.Width, VidInfo.Height, VidInfo.Pitch);
        SvgaUpdate(0, 0, (LONG)VidInfo.Width, (LONG)VidInfo.Height);
        Modes.CanChange = TRUE;
        Modes.AnySize = TRUE;
        Modes.VideoMemory = vram;
        MaxX = SvgaMaxWidth();
        MaxY = SvgaMaxHeight();
    }
    if (vgpu) {
        /* carry over what the boot screen shows, then the driver's own memory is the screen */
        PUCHAR from = InbvFrameBuffer(), to = VgpuFrameBuffer();
        for (ULONG y = 0; from && y < fb->Height; y++) memcpy(to + y * VgpuPitch(), from + y * fb->Pitch, fb->Width * 4);
        VidInfo.FrameBuffer = VgpuFrameBuffer();
        VidInfo.Pitch = VgpuPitch();
        VidInfo.RedPosition = 16;
        VidInfo.GreenPosition = 8;
        VidInfo.BluePosition = 0;
        InbvSetMode(VidInfo.FrameBuffer, VidInfo.Width, VidInfo.Height, VidInfo.Pitch);
        VgpuUpdate(0, 0, (LONG)VidInfo.Width, (LONG)VidInfo.Height);
        Modes.CanChange = TRUE;
        Modes.AnySize = TRUE;
        Modes.VideoMemory = VgpuMaxWidth() * VgpuMaxHeight() * 4;
        MaxX = VgpuMaxWidth();
        MaxY = VgpuMaxHeight();
    }
    BuildModeList();
    if (Modes.CanChange && !svga && !vgpu) {
        /* map the whole aperture so bigger modes fit (the identity mapping makes this the same address) */
        PVOID va = MmMapIoSpace(fb->PhysicalBase, MAP_BYTES, MmWriteCombined);
        if (va) { VidInfo.FrameBuffer = va; InbvSetMode(va, VidInfo.Width, VidInfo.Height, VidInfo.Pitch); }
    }

    PDEVICE_OBJECT dev;
    NTSTATUS st = IoCreateDevice(Drv, 0, L"\\Device\\Video0", FILE_DEVICE_VIDEO, 0, FALSE, &dev);
    if (!NT_SUCCESS(st)) return st;
    strncpy(dev->Description, name, sizeof(dev->Description) - 1);
    for (int i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++)
        Drv->MajorFunction[i] = VidDispatch;
    DbgPrint("ApxVid: %s\n", VidStatusText());
    DbgPrint("ApxVid: %s, %ux%u %u-bit, %u modes%s\n", name, VidInfo.Width, VidInfo.Height, VidInfo.BitsPerPixel, Modes.Count,
             Modes.CanChange ? " (can change while running)" : "");
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------ one display, whichever driver runs it */
PCSTR VidStatusText(VOID)
{
    if (VirtioFound) return VgpuStatusText();
    return SvgaStatusText();
}

VOID VidUpdate(LONG X, LONG Y, LONG W, LONG H)
{
    if (VgpuActive()) VgpuUpdate(X, Y, W, H);
    else SvgaUpdate(X, Y, W, H);
}

VOID VidPanicUpdate(VOID)
{
    if (VgpuActive()) VgpuPanicUpdate();
    else SvgaPanicUpdate();
}

BOOLEAN VidHasCursor(VOID) { return VgpuActive() ? VgpuHasCursor() : SvgaHasCursor(); }

VOID VidDefineCursor(const ULONG *PremultipliedArgb, ULONG W, ULONG H, ULONG HotX, ULONG HotY)
{
    if (VgpuActive()) VgpuDefineCursor(PremultipliedArgb, W, H, HotX, HotY);
    else SvgaDefineCursor(PremultipliedArgb, W, H, HotX, HotY);
}

VOID VidMoveCursor(LONG X, LONG Y, BOOLEAN Visible)
{
    if (VgpuActive()) VgpuMoveCursor(X, Y, Visible);
    else SvgaMoveCursor(X, Y, Visible);
}

/* the host window's size: QEMU's display events or VirtualBox's display hints */
VOID VidGetDisplayHint(PULONG W, PULONG H, PULONG Gen)
{
    if (VgpuActive()) VgpuGetDisplayHint(W, H, Gen);
    else VBoxGetDisplayHint(W, H, Gen);
}

PCSTR VidHostName(VOID) { return VirtioFound ? "QEMU" : "VirtualBox"; }

BOOLEAN Vid3dEnableDesktop(BOOLEAN Enable, ULONG W, ULONG H)
{
    if (VirtioFound) return VirglEnableDesktop(Enable, W, H);
    return Svga3dEnableDesktop(Enable, W, H);
}

BOOLEAN Vid3dDesktopActive(VOID) { return VirglDesktopActive() || Svga3dDesktopActive(); }
PCSTR Vid3dStatus(VOID) { return VirtioFound ? VirglStatus() : Svga3dStatus(); }

BOOLEAN Vid3dAnimBegin(const ULONG *Img, ULONG ImgW, ULONG ImgH)
{
    if (VirglDesktopActive()) return VirglAnimBegin(Img, ImgW, ImgH);
    return Svga3dAnimBegin(Img, ImgW, ImgH);
}

VOID Vid3dAnimFrame(LONG RX, LONG RY, LONG RW, LONG RH, LONG DX0, LONG DY0, LONG DX1, LONG DY1, ULONG Alpha)
{
    if (VirglDesktopActive()) VirglAnimFrame(RX, RY, RW, RH, DX0, DY0, DX1, DY1, Alpha);
    else Svga3dAnimFrame(RX, RY, RW, RH, DX0, DY0, DX1, DY1, Alpha);
}
