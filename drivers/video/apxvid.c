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
    /* Milestone 35: on a real PC (no adapter this driver can switch), the modes the firmware offered
       at start-up (VBE's or GOP's), which Display settings saves for the next start */
    Modes.AtStartup = FALSE;
    BOOT_VIDEO_MODES *bm = (BOOT_VIDEO_MODES *)((PUCHAR)KeLoaderBlock + (LOADER_VMODES_PHYS - LOADER_BLOCK_PHYS));
    if (KeLoaderBlock && bm->Magic == LOADER_VMODES_MAGIC) {
        Modes.NativeWidth = bm->EdidWidth;
        Modes.NativeHeight = bm->EdidHeight;
        if (!Modes.CanChange && !own) {
            Modes.Count = 0;
            for (ULONG i = 0; i < bm->Count && i < 64; i++) {
                USHORT w = bm->Modes[i].Width, h = bm->Modes[i].Height;
                if (w < 800 || h < 600 || (ULONG)w * h * 4 > MAP_BYTES) continue;
                BOOLEAN dup = FALSE;
                for (ULONG k = 0; k < Modes.Count; k++) dup |= Modes.Modes[k].Width == w && Modes.Modes[k].Height == h;
                if (dup) continue;
                /* in order of size, the biggest kept when there are more than fit */
                ULONG at = Modes.Count;
                while (at > 0 && ((ULONG)Modes.Modes[at - 1].Width * Modes.Modes[at - 1].Height > (ULONG)w * h ||
                                  ((ULONG)Modes.Modes[at - 1].Width * Modes.Modes[at - 1].Height == (ULONG)w * h && Modes.Modes[at - 1].Width > w))) at--;
                if (Modes.Count == ARRAYSIZE(Modes.Modes)) { if (!at) continue; memmove(&Modes.Modes[0], &Modes.Modes[1], (at - 1) * sizeof(VIDEO_MODE)); at--; }
                else { memmove(&Modes.Modes[at + 1], &Modes.Modes[at], (Modes.Count - at) * sizeof(VIDEO_MODE)); Modes.Count++; }
                Modes.Modes[at].Width = w;
                Modes.Modes[at].Height = h;
            }
            Modes.AtStartup = Modes.Count > 1;
            BOOLEAN have = FALSE;
            for (ULONG k = 0; k < Modes.Count; k++) have |= Modes.Modes[k].Width == VidInfo.Width && Modes.Modes[k].Height == VidInfo.Height;
            if (!have && Modes.Count < ARRAYSIZE(Modes.Modes)) {
                Modes.Modes[Modes.Count].Width = (USHORT)VidInfo.Width;
                Modes.Modes[Modes.Count].Height = (USHORT)VidInfo.Height;
                Modes.Count++;
            }
        }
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

/* ------------------------------------------------------------ naming the real adapter */
typedef struct { USHORT From, To; PCSTR Name; } GPU_FAMILY;

/* by PCI device ID: the generation is enough to say what the card is */
static const GPU_FAMILY NvidiaFamilies[] = {
    { 0x2B00, 0x2FFF, "NVIDIA GeForce RTX 50 Series" },
    { 0x2680, 0x28FF, "NVIDIA GeForce RTX 40 Series" },
    { 0x2200, 0x25FF, "NVIDIA GeForce RTX 30 Series" },
    { 0x2180, 0x21FF, "NVIDIA GeForce GTX 16 Series" },
    { 0x1E00, 0x1FFF, "NVIDIA GeForce RTX 20 / GTX 16" },
    { 0x1B00, 0x1DFF, "NVIDIA GeForce GTX 10 Series" },
    { 0x1340, 0x17FF, "NVIDIA GeForce GTX 900 Series" },
    { 0x0FC0, 0x12FF, "NVIDIA GeForce GTX 600/700" },
};
static const GPU_FAMILY AmdFamilies[] = {
    { 0x7550, 0x75FF, "AMD Radeon RX 9000 Series" },
    { 0x7440, 0x74FF, "AMD Radeon RX 7000 Series" },
    { 0x73A0, 0x743F, "AMD Radeon RX 6000 Series" },
    { 0x7310, 0x734F, "AMD Radeon RX 5000 Series" },
    { 0x6860, 0x687F, "AMD Radeon RX Vega" },
    { 0x67C0, 0x67FF, "AMD Radeon RX 400/500 Series" },
    { 0x6980, 0x699F, "AMD Radeon RX 500 Series" },
    { 0x1300, 0x17FF, "AMD Radeon Graphics (built in)" },
    { 0x9800, 0x98FF, "AMD Radeon Graphics (built in)" },
};

static PCSTR FamilyName(const GPU_FAMILY *T, ULONG N, USHORT Id, PCSTR Fallback)
{
    for (ULONG i = 0; i < N; i++) if (Id >= T[i].From && Id <= T[i].To) return T[i].Name;
    return Fallback;
}

static CHAR StdName[48];
static CHAR StdStatus[160];

/* The adapter the Standard VGA driver draws through, named for Device Manager and the Screen
   Resolution applet, and a status line that says how it's driven. The one that started the PC
   (VGA-compatible, class 03 00) is named first: a laptop with switchable graphics has the Intel
   chip there and the NVIDIA one as a "3D controller" (03 02), which is mentioned too. */
static PCSTR StandardName(VOID)
{
    PCSTR gpu = NULL, other = NULL;
    USHORT gpuVendor = 0;
    for (int pass = 0; pass < 2 && !gpu; pass++)
        for (ULONG n = 0; n < 8 * 32; n++) {
            ULONG vd = HalPciReadConfig(n / 32, n % 32, 0, 0);
            if ((vd & 0xFFFF) == 0xFFFF || !(vd & 0xFFFF)) continue;
            ULONG cls = HalPciReadConfig(n / 32, n % 32, 0, 0x08) >> 16;
            if ((cls >> 8) != 0x03) continue;
            USHORT vendor = (USHORT)vd, id = (USHORT)(vd >> 16);
            PCSTR name;
            if (vendor == 0x8086)
                name = (id & 0xF000) == 0x2000 || (id & 0xFF00) == 0xA000 || id == 0x8108 || id == 0x8109 || (id & 0xFF00) == 0x0B00
                       ? "Intel GMA Graphics" : "Intel HD Graphics";
            else if (vendor == 0x10DE) name = FamilyName(NvidiaFamilies, ARRAYSIZE(NvidiaFamilies), id, "NVIDIA GeForce Graphics");
            else if (vendor == 0x1002) name = FamilyName(AmdFamilies, ARRAYSIZE(AmdFamilies), id, "AMD Radeon Graphics");
            else if (vendor == 0x80EE) name = "VirtualBox Graphics Adapter";
            else if (vendor == 0x15AD) name = "VMware SVGA II / VirtualBox VMSVGA";
            else name = NULL;
            BOOLEAN vga = (cls & 0xFF) == 0x00;
            if (pass == 0 && !vga) { if (name && !other) other = name; continue; }
            if (!gpu) { gpu = name; gpuVendor = vendor; }
            else if (name && !other && name != gpu) other = name;
        }
    strncpy(StdName, gpu ? gpu : "Standard VGA Graphics Adapter", sizeof(StdName) - 1);
    PCSTR maker = gpuVendor == 0x10DE ? "NVIDIA's" : gpuVendor == 0x1002 ? "AMD's" : gpuVendor == 0x8086 ? "Intel's" : NULL;
    if (maker)
        _snprintf(StdStatus, sizeof(StdStatus), "Standard VGA driver (VESA, 2D): %s drivers are for Windows only.%s%s", maker,
                  other ? " Also here: " : "", other ? other : "");
    else
        _snprintf(StdStatus, sizeof(StdStatus), "Standard VGA driver (VESA, 2D)");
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
    else SvgaSetStatusText(StdStatus);              /* a real PC: the Standard VGA driver, and why */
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
    {
        CHAR list[200];
        ULONG n = 0;
        for (ULONG k = 0; k < Modes.Count && n + 12 < sizeof(list); k++) n += (ULONG)_snprintf(list + n, sizeof(list) - n, " %ux%u", Modes.Modes[k].Width, Modes.Modes[k].Height);
        list[n] = 0;
        BOOT_VIDEO_MODES *bm = (BOOT_VIDEO_MODES *)((PUCHAR)KeLoaderBlock + (LOADER_VMODES_PHYS - LOADER_BLOCK_PHYS));
        DbgPrint("ApxVid: modes:%s%s; the monitor's own %ux%u; saved choice %ux%u\n", list, Modes.AtStartup ? " (at start-up)" : "",
                 Modes.NativeWidth, Modes.NativeHeight, bm->Magic == LOADER_VMODES_MAGIC ? bm->SavedWidth : 0, bm->Magic == LOADER_VMODES_MAGIC ? bm->SavedHeight : 0);
    }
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
