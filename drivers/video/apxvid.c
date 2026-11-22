/*
 * apxvid.c - display miniport for the linear framebuffer set up by the boot
 * loader. Publishes \Device\Video0.
 *
 * Two drivers in one, like Windows' "Standard VGA Graphics Adapter" and a vendor's driver:
 *
 *   Standard VGA   always: the VESA (VBE) framebuffer the boot manager set up, at the screen's
 *                  own resolution on real hardware (the boot manager reads it from the monitor's
 *                  EDID). It touches no adapter registers, so it works on any PC: Intel HD
 *                  Graphics, AMD, NVIDIA. The adapter is named from its PCI ID.
 *   VirtualBox     only when Apex Guest Additions are installed (VidStartGuestDisplay, after the
 *                  disks are up): VBoxSVGA/VMSVGA through the SVGA II registers (3D, any size,
 *                  following the window), VBoxVGA through the Bochs "DISPI" registers.
 *
 * QEMU's adapters (Bochs VGA's DISPI, virtio-gpu) keep their drivers: they aren't VirtualBox.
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
static BOOLEAN DispiOk;                         /* the DISPI registers may be used (Bochs VGA, or VirtualBox's driver) */
static PCI_DEVICE_INFO VBoxPci;                 /* VirtualBox's adapter, for its driver */
static enum { VBOX_NONE, VBOX_SVGA2, VBOX_VGA } VBoxKind;
static PDEVICE_OBJECT VidDevice;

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
    USHORT id = own || !DispiOk ? 0 : DispiRead(DISPI_ID);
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

/* the Standard VGA driver's name for the adapter it drives (Device Manager shows it) */
static CHAR StdName[64];
static PCSTR StandardName(VOID)
{
    PCSTR gpu = NULL;
    /* the display controllers on the first buses (the PCI list isn't made yet this early in the boot) */
    for (ULONG n = 0; n < 8 * 32 && !gpu; n++) {
        ULONG vd = HalPciReadConfig(n / 32, n % 32, 0, 0);
        if ((vd & 0xFFFF) == 0xFFFF || (HalPciReadConfig(n / 32, n % 32, 0, 0x08) >> 24) != 0x03) continue;
        USHORT vendor = (USHORT)vd, id = (USHORT)(vd >> 16);
        struct { USHORT VendorId; } dd = { vendor }, *d = &dd;
        if (d->VendorId == 0x8086)
            gpu = (id & 0xF000) == 0x2000 || (id & 0xFF00) == 0xA000 || id == 0x8108 || id == 0x8109 || (id & 0xFF00) == 0x0B00
                  ? "Intel GMA Graphics" : "Intel HD Graphics";
        else if (d->VendorId == 0x1002) gpu = "AMD Radeon Graphics";
        else if (d->VendorId == 0x10DE) gpu = "NVIDIA GeForce Graphics";
        else if (d->VendorId == 0x80EE) gpu = "VirtualBox Graphics Adapter";
        else if (d->VendorId == 0x15AD) gpu = "VMware SVGA II / VirtualBox VMSVGA";
    }
    if (gpu) _snprintf(StdName, sizeof(StdName), "Standard VGA Graphics Adapter (%s)", gpu);
    else strcpy(StdName, "Standard VGA Graphics Adapter");
    return StdName;
}

/* Apex Guest Additions installed: VirtualBox's display driver replaces the Standard VGA one. Called
   once the disks are up (Guest Additions live on C:); ApexWin notices the new screen memory. */
VOID VidStartGuestDisplay(VOID)
{
    BOOT_FRAMEBUFFER *fb = &KeLoaderBlock->Framebuffer;
    if (VBoxKind == VBOX_NONE || !KeHasBootOption("/BOOTMEDIA=HDD")) return;
    HANDLE h;
    if (!NT_SUCCESS(ZwOpenFile(&h, L"C:\\Program Files\\Apex Guest Additions\\GUESTADD.EXE", FILE_NON_DIRECTORY_FILE))) {
        DbgPrint("ApxVid: Apex Guest Additions aren't installed: Standard VGA driver\n");
        return;
    }
    ZwClose(h);
    PCSTR name;
    if (VBoxKind == VBOX_VGA) {
        DispiOk = TRUE;
        name = "VirtualBox VBoxVGA";
    } else {
        BOOLEAN svga = fb->BitsPerPixel == 32 ? SvgaInitialize(&VBoxPci, fb->Width, fb->Height)
                                              : (SvgaSetStatusText("the boot display isn't 32-bit"), FALSE);
        BOOLEAN vmsvga = VBoxPci.VendorId == 0x15AD;
        if (!svga) { DispiOk = !vmsvga; name = vmsvga ? "VirtualBox VMSVGA (VBE)" : "VirtualBox VBoxSVGA (VBE)"; }
        else {
            name = vmsvga ? "VirtualBox VMSVGA (SVGA II)" : "VirtualBox VBoxSVGA (SVGA II)";
            ULONG vram;
            SvgaVram(&vram, NULL);
            VidInfo.FrameBuffer = SvgaFrameBuffer();
            VidInfo.Pitch = fb->Width * 4;
            SvgaSetMode(fb->Width, fb->Height, &VidInfo.Pitch);
            VidInfo.RedPosition = 16;
            VidInfo.GreenPosition = 8;
            VidInfo.BluePosition = 0;
            /* entering SVGA mode, VirtualBox moves the first 512 KB of video memory aside (it's the legacy
               VGA memory), which blanks the top of the screen: ApexWin notices the new frame buffer and
               draws the whole screen again (ApxwPresent); this shows what's there meanwhile */
            InbvSetMode(VidInfo.FrameBuffer, VidInfo.Width, VidInfo.Height, VidInfo.Pitch);
            SvgaUpdate(0, 0, (LONG)VidInfo.Width, (LONG)VidInfo.Height);
            Modes.CanChange = TRUE;
            Modes.AnySize = TRUE;
            Modes.VideoMemory = vram;
            MaxX = SvgaMaxWidth();
            MaxY = SvgaMaxHeight();
        }
    }
    BuildModeList();
    if (Modes.CanChange && !SvgaActive()) {
        PVOID va = MmMapIoSpace(fb->PhysicalBase, MAP_BYTES, MmWriteCombined);
        if (va) { VidInfo.FrameBuffer = va; InbvSetMode(va, VidInfo.Width, VidInfo.Height, VidInfo.Pitch); }
    }
    memset(VidInfo.AdapterName, 0, sizeof(VidInfo.AdapterName));
    strncpy(VidInfo.AdapterName, name, sizeof(VidInfo.AdapterName) - 1);
    if (VidDevice) { memset(VidDevice->Description, 0, sizeof(VidDevice->Description)); strncpy(VidDevice->Description, name, sizeof(VidDevice->Description) - 1); }
    DbgPrint("ApxVid: Apex Guest Additions: %s, %u modes%s\n", name, Modes.Count, Modes.CanChange ? " (can change while running)" : "");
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
    PCSTR name = StandardName();
    BOOLEAN vgpu = FALSE;
    if (HalPciFindDevice(0x15AD, 0x0405, &pci)) {
        /* VirtualBox's VMSVGA is a VMware SVGA II */
        VBoxPci = pci; VBoxKind = VBOX_SVGA2;
        SvgaSetStatusText("the VirtualBox display driver comes with Apex Guest Additions");
    } else if (HalPciFindDevice(0x80EE, 0xBEEF, &pci)) {
        /* VBoxVGA and VBoxSVGA share the ID; VBoxSVGA also has the SVGA registers (an I/O BAR) */
        BOOLEAN io = (pci.Bar[0] | pci.Bar[1] | pci.Bar[2]) & 1;
        VBoxPci = pci; VBoxKind = io ? VBOX_SVGA2 : VBOX_VGA;
        SvgaSetStatusText(io ? "the VirtualBox display driver comes with Apex Guest Additions"
                             : "this is VBoxVGA, which has no 3D: choose VBoxSVGA or VMSVGA");
    }
    else if (HalPciFindDevice(0x1AF4, 0x1050, &pci)) {
        /* QEMU's virtio-vga / virtio-vga-gl (or virtio-gpu-pci): paravirtual, 3D through VirGL */
        SvgaSetStatusText("this is QEMU's virtio-gpu, not an SVGA adapter");
        VirtioFound = TRUE;
        vgpu = fb->BitsPerPixel == 32 && VgpuInitialize(&pci, fb->Width, fb->Height);
        name = vgpu ? (VgpuHasVirgl() ? "QEMU virtio-gpu (VirGL 3D)" : "QEMU virtio-gpu") : "QEMU virtio-vga (VBE)";
    }
    else if (HalPciFindDevice(0x1234, 0x1111, &pci)) { name = "Bochs/QEMU standard VGA"; DispiOk = TRUE; }
    strncpy(VidInfo.AdapterName, name, sizeof(VidInfo.AdapterName) - 1);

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
    if (Modes.CanChange && !vgpu) {
        /* map the whole aperture so bigger modes fit (the identity mapping makes this the same address) */
        PVOID va = MmMapIoSpace(fb->PhysicalBase, MAP_BYTES, MmWriteCombined);
        if (va) { VidInfo.FrameBuffer = va; InbvSetMode(va, VidInfo.Width, VidInfo.Height, VidInfo.Pitch); }
    }

    PDEVICE_OBJECT dev;
    NTSTATUS st = IoCreateDevice(Drv, 0, L"\\Device\\Video0", FILE_DEVICE_VIDEO, 0, FALSE, &dev);
    if (!NT_SUCCESS(st)) return st;
    VidDevice = dev;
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
