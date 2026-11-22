/*
 * apxinit.c - ApexWin initialization, framebuffer presentation, boot splash
 */
#include "apxwin.h"

APXW_GLOBALS Apxw;
static volatile BOOLEAN DisplayTakenOver;     /* the display driver switched the screen to memory of its own */

extern VOID DesktopThread(PVOID Context);

/* ------------------------------------------------------------ presentation */

VOID ApxwPresent(PSURFACE Src, RECT R)
{
    RECT full = { 0, 0, Apxw.Width, Apxw.Height };
    if (!IntersectRect(&R, &R, &full)) return;
    /* a display driver that took over shows the screen from memory of its own (virtio-gpu: ordinary RAM,
       SVGA: its own mode). What the old screen showed isn't on the new one: show the whole picture again. */
    if (InbvFrameBuffer() != Apxw.Video.FrameBuffer && InbvScreenWidth() == (ULONG)Apxw.Width &&
        InbvScreenHeight() == (ULONG)Apxw.Height && Apxw.Video.BitsPerPixel == 32) {
        Apxw.Video.FrameBuffer = InbvFrameBuffer();
        Apxw.Video.Pitch = InbvScreenPitch();
        R = full;
        DisplayTakenOver = TRUE;
    }
    PUCHAR fb = Apxw.Video.FrameBuffer;
    ULONG pitch = Apxw.Video.Pitch;
    BOOLEAN swap = Apxw.Video.RedPosition == 0 && Apxw.Video.BluePosition == 16;
    LONG w = R.right - R.left;
    if (Apxw.Video.BitsPerPixel == 32) {
        for (LONG y = R.top; y < R.bottom; y++) {
            PULONG dst = (PULONG)(fb + y * pitch) + R.left;
            PULONG src = Src->Bits + y * Src->Stride + R.left;
            if (!swap) memcpy(dst, src, w * 4);
            else for (LONG x = 0; x < w; x++) {
                ULONG c = src[x];
                dst[x] = (c & 0xFF00FF00) | ((c >> 16) & 0xFF) | ((c & 0xFF) << 16);
            }
        }
    } else {                                    /* 24-bit */
        for (LONG y = R.top; y < R.bottom; y++) {
            PUCHAR dst = fb + y * pitch + R.left * 3;
            PULONG src = Src->Bits + y * Src->Stride + R.left;
            for (LONG x = 0; x < w; x++) {
                ULONG c = src[x];
                dst[0] = swap ? GetR(c) : GetB(c);
                dst[1] = GetG(c);
                dst[2] = swap ? GetB(c) : GetR(c);
                dst += 3;
            }
        }
    }
    VidUpdate(R.left, R.top, R.right - R.left, R.bottom - R.top);
}

/* A full-screen game's frame, scaled straight into the frame buffer: one pass over the screen
   instead of two (into the back buffer, then out of it), which is most of what full screen costs
   besides the game's own drawing. Only for 32-bit screens in the usual byte order; FALSE = the
   caller does it the ordinary way. */
BOOLEAN ApxwPresentScaled(const ULONG *Src, LONG SW, LONG SH)
{
    LONG W = Apxw.Width, H = Apxw.Height;
    if (!Src || SW <= 0 || SH <= 0 || Apxw.Video.BitsPerPixel != 32) return FALSE;
    if (InbvFrameBuffer() != Apxw.Video.FrameBuffer) return FALSE;     /* a driver is taking over: the ordinary way */
    if (Apxw.Video.RedPosition == 0 && Apxw.Video.BluePosition == 16) return FALSE;
    PUCHAR fb = Apxw.Video.FrameBuffer;
    ULONG pitch = Apxw.Video.Pitch;
    if (SW == W && SH == H) {
        for (LONG y = 0; y < H; y++) memcpy(fb + y * pitch, Src + y * SW, (SIZE_T)W * 4);
    } else if (SW * 2 == W && SH * 2 == H) {
        /* every pixel twice, every row twice: build a row in fast memory, write it out twice */
        static ULONG row[4096];
        if (W > 4096) return FALSE;
        for (LONG y = 0; y < SH; y++) {
            const ULONG *s = Src + y * SW;
            for (LONG x = 0; x < SW; x++) { ULONG c = s[x] | 0xFF000000u; row[x * 2] = c; row[x * 2 + 1] = c; }
            memcpy(fb + (y * 2) * pitch, row, (SIZE_T)W * 4);
            memcpy(fb + (y * 2 + 1) * pitch, row, (SIZE_T)W * 4);
        }
    } else {
        static LONG xs[4096];
        static ULONG row[4096];
        if (W > 4096) return FALSE;
        for (LONG x = 0; x < W; x++) xs[x] = x * SW / W;
        LONG lastSy = -1;
        for (LONG y = 0; y < H; y++) {
            LONG sy = y * SH / H;
            if (sy != lastSy) {                     /* a new source row: scale it once */
                const ULONG *s = Src + sy * SW;
                for (LONG x = 0; x < W; x++) row[x] = s[xs[x]] | 0xFF000000u;
                lastSy = sy;
            }
            memcpy(fb + y * pitch, row, (SIZE_T)W * 4);
        }
    }
    VidUpdate(0, 0, W, H);
    return TRUE;
}

VOID ApxwPlaySound(PVOID Wave, ULONG Size, ULONG Volume)
{
    if (!Apxw.WaveDevice || !Wave) return;
    AUD_PLAY_REQUEST rq = { Wave, Size, Volume };
    IoSyncDeviceControl(Apxw.WaveDevice, IOCTL_AUD_PLAY_WAVE, &rq, sizeof(rq), NULL, 0, NULL);
}

/* ------------------------------------------------------------ display modes */
static PDEVICE_OBJECT VideoDevice(VOID)
{
    static PDEVICE_OBJECT dev;
    if (!dev) IoGetDeviceObjectPointer(L"\\Device\\Video0", &dev);
    return dev;
}

NTSTATUS ApxwQueryModes(VIDEO_MODE_LIST *Out)
{
    PDEVICE_OBJECT dev = VideoDevice();
    if (!dev) return STATUS_NO_SUCH_DEVICE;
    return IoSyncDeviceControl(dev, IOCTL_VIDEO_QUERY_MODES, NULL, 0, Out, sizeof(*Out), NULL);
}

NTSTATUS ApxwSetMode(ULONG Width, ULONG Height)
{
    PDEVICE_OBJECT dev = VideoDevice();
    if (!dev) return STATUS_NO_SUCH_DEVICE;
    PSURFACE back = GdiCreateSurface(Width, Height), scratch = GdiCreateSurface(Width, Height);
    if (!back || !scratch) {
        if (back) GdiFreeSurface(back);
        if (scratch) GdiFreeSurface(scratch);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    VIDEO_MODE m = { (USHORT)Width, (USHORT)Height };
    ExAcquireFastMutex(&Apxw.ScreenLock);
    NTSTATUS st = IoSyncDeviceControl(dev, IOCTL_VIDEO_SET_MODE, &m, sizeof(m), NULL, 0, NULL);
    if (NT_SUCCESS(st)) {
        VIDEO_FRAMEBUFFER_INFO vi;
        if (NT_SUCCESS(IoSyncDeviceControl(dev, IOCTL_VIDEO_QUERY_FRAMEBUFFER, NULL, 0, &vi, sizeof(vi), NULL))) {
            Apxw.Video.FrameBuffer = vi.FrameBuffer;
            Apxw.Video.Width = vi.Width;
            Apxw.Video.Height = vi.Height;
            Apxw.Video.Pitch = vi.Pitch;
        }
        GdiFreeSurface(Apxw.Back);
        GdiFreeSurface(Apxw.Scratch);
        Apxw.Back = back;
        Apxw.Scratch = scratch;
        Apxw.Width = (LONG)Width;
        Apxw.Height = (LONG)Height;
    }
    ExReleaseFastMutex(&Apxw.ScreenLock);
    if (!NT_SUCCESS(st)) { GdiFreeSurface(back); GdiFreeSurface(scratch); }
    return st;
}

/* ------------------------------------------------------------ init */
NTSTATUS ApxwInitialize(VOID)
{
    BOOT_FRAMEBUFFER *fb = &KeLoaderBlock->Framebuffer;
    if (!fb->PhysicalBase || !InbvIsAvailable() || (fb->BitsPerPixel != 32 && fb->BitsPerPixel != 24))
        return STATUS_NO_SUCH_DEVICE;
    Apxw.Video.FrameBuffer = InbvFrameBuffer();
    Apxw.Video.PhysicalAddress = fb->PhysicalBase;
    Apxw.Video.Width = fb->Width;
    Apxw.Video.Height = fb->Height;
    Apxw.Video.Pitch = fb->Pitch;
    Apxw.Video.BitsPerPixel = fb->BitsPerPixel;
    Apxw.Video.RedPosition = fb->RedPosition;
    Apxw.Video.GreenPosition = fb->GreenPosition;
    Apxw.Video.BluePosition = fb->BluePosition;
    strcpy(Apxw.Video.AdapterName, "VESA compatible display adapter");
    Apxw.Width = fb->Width;
    Apxw.Height = fb->Height;

    Apxw.Back = GdiCreateSurface(Apxw.Width, Apxw.Height);
    Apxw.Scratch = GdiCreateSurface(Apxw.Width, Apxw.Height);
    if (!Apxw.Back || !Apxw.Scratch) return STATUS_INSUFFICIENT_RESOURCES;

    Apxw.FontUi = FontLoad("\\APEX\\FONTS\\APXUI.FNT");
    Apxw.FontUiBold = FontLoad("\\APEX\\FONTS\\APXUIB.FNT");
    Apxw.FontDisplay = FontLoad("\\APEX\\FONTS\\APXDISP.FNT");
    Apxw.FontSmall = FontLoad("\\APEX\\FONTS\\APXSMALL.FNT");
    Apxw.FontMono = FontLoad("\\APEX\\FONTS\\APXMONO.FNT");
    Apxw.Cursor = ImgLoad("\\APEX\\CURSORS\\ARROW.AIM");
    Apxw.Orb = ImgLoad("\\APEX\\SYSTEM32\\ORB.AIM");
    Apxw.OrbHot = ImgLoad("\\APEX\\SYSTEM32\\ORBHOT.AIM");
    Apxw.OrbBig = ImgLoad("\\APEX\\SYSTEM32\\ORBBIG.AIM");
    Apxw.Logo = ImgLoad("\\APEX\\SYSTEM32\\LOGO.AIM");
    Apxw.LogoBlack = ImgLoad("\\APEX\\SYSTEM32\\LOGOBLK.AIM");            /* the plain mark (boot screens); older installs: none */
    Apxw.StartupWave = KeFindBootModule("\\APEX\\MEDIA\\STARTUP.WAV", &Apxw.StartupWaveSize);
    Apxw.ClickWave = KeFindBootModule("\\APEX\\MEDIA\\CLICK.WAV", &Apxw.ClickWaveSize);
    if (!Apxw.FontUi || !Apxw.FontUiBold || !Apxw.FontDisplay || !Apxw.FontSmall || !Apxw.Cursor)
        return STATUS_NOT_FOUND;
    ExInitializeFastMutex(&Apxw.ScreenLock);
    DbgPrint("ApexWin: %dx%d, fonts and images loaded\n", Apxw.Width, Apxw.Height);
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------ splash */
static volatile BOOLEAN SplashRunning;
static KEVENT SplashStopped;
static CHAR SplashText[96] = "Starting ApexOS";
static volatile ULONG SplashTextSerial;
static ULONGLONG SplashStartTick;

static VOID SplashBackground(PSURFACE S, RECT Clip)
{
    GdiSetClip(S, &Clip);
    GdiGradientRect(S, MakeRect(0, 0, Apxw.Width, Apxw.Height), RGB(2, 8, 22), RGB(4, 22, 44));
    GdiSoftGlow(S, Apxw.Width / 2, Apxw.Height + 120, Apxw.Width / 2, ARGB(90, 20, 140, 200));
}

/*
 * The boot screen of an installed ApexOS, like Windows XP's: black, the ApexOS logo with the
 * edition's name, and under it a framed bar where three blocks glide across, again and again,
 * in the edition's colour. Setup wrote the edition into the boot files (\APEX\EDITION.INI, a
 * boot module: the disk isn't readable yet when this starts).
 */
static ULONG EditionColor(PCSTR Name)
{
    if (!Name) return RGB(48, 110, 230);                        /* no edition: Windows XP's blue */
    if (!_stricmp(Name, "Home")) return RGB(70, 190, 60);
    if (!_stricmp(Name, "Professional")) return RGB(110, 185, 255);
    if (!_stricmp(Name, "Workstation")) return RGB(30, 70, 190);
    if (!_stricmp(Name, "Media Center")) return RGB(0, 160, 160);
    if (!_stricmp(Name, "Server")) return RGB(150, 150, 150);
    if (!_stricmp(Name, "Ultimate")) return RGB(235, 180, 40);
    return RGB(48, 110, 230);
}

static PCSTR BootEdition(PCHAR Buf, ULONG Size)
{
    ULONG n;
    PCHAR d = KeFindBootModule("\\APEX\\EDITION.INI", &n);
    if (!d) return NULL;
    for (ULONG i = 0; i + 8 < n; i++) {
        if ((i && d[i - 1] != '\n') || _strnicmp(d + i, "Edition=", 8)) continue;
        ULONG k = 0;
        for (ULONG j = i + 8; j < n && d[j] != '\r' && d[j] != '\n' && k + 1 < Size; j++) Buf[k++] = d[j];
        Buf[k] = 0;
        return k ? Buf : NULL;
    }
    return NULL;
}

static ULONG Shade(ULONG c, int Pct)                            /* lighter (+) or darker (-) */
{
    LONG r = GetR(c), g = GetG(c), b = GetB(c);
    if (Pct >= 0) { r += (255 - r) * Pct / 100; g += (255 - g) * Pct / 100; b += (255 - b) * Pct / 100; }
    else { r = r * (100 + Pct) / 100; g = g * (100 + Pct) / 100; b = b * (100 + Pct) / 100; }
    return RGB(r, g, b);
}

static VOID SplashThread(PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
    PSURFACE s = Apxw.Back;
    LONG W = Apxw.Width, H = Apxw.Height;
    RECT full = { 0, 0, W, H };
    CHAR edBuf[40];
    PCSTR edition = BootEdition(edBuf, sizeof(edBuf));
    ULONG color = EditionColor(edition);

    /* the logo: the orb, "ApexOS", and the edition beside it, like "Windows XP Professional" */
    PCSTR name = "ApexOS";
    PAPXIMAGE mark = Apxw.Logo ? Apxw.Logo : Apxw.OrbBig;
    LONG orb = 72, nw = FontMeasure(Apxw.FontDisplay, name), ew = edition ? FontMeasure(Apxw.FontUiBold, edition) : 0;
    LONG lw = orb + 14 + MAX(nw, nw / 2 + ew), lx = W / 2 - lw / 2, ly = H / 2 - 70;
    GdiFillRect(s, full, RGB(0, 0, 0));
    if (mark) GdiDrawImageScaled(s, mark, MakeRect(lx, ly, orb, orb), 255);
    FontDraw(s, Apxw.FontDisplay, lx + orb + 14, ly + 44, name, RGB(255, 255, 255));
    if (edition) FontDraw(s, Apxw.FontUiBold, lx + orb + 14 + nw / 2, ly + 66, edition, Shade(color, 25));

    /* the bar: a rounded frame, black inside, three blocks going round */
    LONG bw = 122, bh = 20;
    RECT bar = MakeRect(W / 2 - bw / 2, H / 2 + 52, bw, bh);
    RECT inner = MakeRect(bar.left + 3, bar.top + 3, bw - 6, bh - 6);
    GdiRoundRect(s, bar, 5, RGB(0, 0, 0), RGB(0, 0, 0));
    GdiRoundFrame(s, bar, 5, RGB(190, 190, 196));
    GdiRoundFrame(s, InflateRectR(bar, -1), 4, RGB(70, 70, 76));
    GdiSetClip(s, NULL);
    ApxwPresent(s, full);

    ULONG top = Shade(color, 45), bottom = Shade(color, -30);
    LONG blk = 9, gap = 2, run = 3 * (blk + gap), span = (inner.right - inner.left) + run;
    ULONG frame = 0;
    while (SplashRunning) {
        if (DisplayTakenOver || (frame && frame % 15 == 0)) {   /* the whole screen again (see the Setup screen) */
            DisplayTakenOver = FALSE;
            GdiSetClip(s, NULL);
            ApxwPresent(s, full);
        }
        GdiSetClip(s, &inner);
        GdiFillRect(s, inner, RGB(0, 0, 0));
        LONG x0 = inner.left - run + (LONG)((frame * 3) % (ULONG)span);
        for (LONG i = 0; i < 3; i++) {
            RECT b = MakeRect(x0 + i * (blk + gap), inner.top + 1, blk, inner.bottom - inner.top - 2);
            GdiRoundRect(s, b, 2, top, bottom);
            GdiFillRect(s, MakeRect(b.left + 1, b.top + 1, blk - 2, 2), ARGB(110, 255, 255, 255));
        }
        GdiSetClip(s, NULL);
        ApxwPresent(s, inner);
        frame++;
        KeSleepMs(33);
    }
    KeSetEvent(&SplashStopped, 0, FALSE);
}

/*
 * The Setup boot screen (starting from the disc), like Windows Vista's "Windows is loading
 * files...": a calm dark-blue screen with the orb in the corner, the ApexOS Setup name, a
 * progress bar that fills while the drivers start, a light that sweeps along it, and the
 * driver being started under it. The installed system keeps the spark animation above.
 */
static VOID SetupSplashBackground(PSURFACE S, RECT Clip)
{
    LONG W = Apxw.Width, H = Apxw.Height;
    GdiSetClip(S, &Clip);
    GdiGradientRect(S, MakeRect(0, 0, W, H), RGB(4, 26, 58), RGB(1, 8, 22));
    GdiSoftGlow(S, W / 2, H / 2 - 40, W / 3, ARGB(70, 30, 110, 190));
    /* two soft light ribbons across the bottom, like the Setup background */
    for (LONG x = 0; x < W; x += 2) {
        LONG y1 = H - 150 + 40 * GdiSin(x * 1024 / W) / 4096, y2 = H - 110 + 30 * GdiSin(x * 1024 / W + 300) / 4096;
        GdiFillRect(S, MakeRect(x, y1, 2, 2), ARGB(70, 120, 200, 255));
        GdiFillRect(S, MakeRect(x, y2, 2, 2), ARGB(45, 140, 230, 255));
    }
}

static VOID SetupSplashThread(PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
    PSURFACE s = Apxw.Back;
    LONG W = Apxw.Width, H = Apxw.Height, cx = W / 2;
    RECT full = { 0, 0, W, H };
    LONG barW = MIN(W - 160, 520), barH = 14, barY = H / 2 + 40;
    RECT bar = MakeRect(cx - barW / 2, barY, barW, barH);
    RECT stage = MakeRect(0, H / 2 - 160, W, 300);
    PCSTR title = "ApexOS Setup", sub = "ApexOS is loading files...";
    SetupSplashBackground(s, full);
    GdiSetClip(s, NULL);
    ApxwPresent(s, full);
    ULONG frame = 0;
    while (SplashRunning) {
        if (DisplayTakenOver || frame % 15 == 0) {              /* see SplashThread: the display may have changed modes */
            DisplayTakenOver = FALSE;
            SetupSplashBackground(s, full);
            GdiSetClip(s, NULL);
            ApxwPresent(s, full);
        }
        SetupSplashBackground(s, stage);
        GdiSetClip(s, &stage);
        ULONG a = MIN(frame * 10, 255u);
        if (Apxw.LogoBlack) {                               /* the black logo, on a pool of light so it shows on the blue */
            GdiSoftGlow(s, cx, H / 2 - 110, 70, ARGB(a * 3 / 4, 200, 225, 255));
            GdiDrawImageScaled(s, Apxw.LogoBlack, MakeRect(cx - 40, H / 2 - 150, 80, 80), a);
        } else if (Apxw.OrbBig) GdiDrawImageScaled(s, Apxw.OrbBig, MakeRect(cx - 40, H / 2 - 150, 80, 80), a);
        LONG tw = FontMeasure(Apxw.FontDisplay, title);
        FontDrawGlow(s, Apxw.FontDisplay, cx - tw / 2, H / 2 - 22, title, ARGB(a, 240, 248, 255), ARGB(a / 2, 20, 90, 180));
        FontDraw(s, Apxw.FontUi, bar.left, barY - 10, sub, ARGB(a, 170, 205, 235));
        /* the bar: fills towards 90% while the drivers start (it can't know how long they'll take) */
        ULONG ms = (ULONG)(KeQueryTickCount() - SplashStartTick);
        LONG fill = (LONG)((ULONGLONG)(barW - 4) * 900 / 1000 * ms / (ms + 2600));
        GdiRoundRect(s, bar, 7, ARGB(160, 10, 30, 60), ARGB(160, 20, 50, 90));
        GdiRoundFrame(s, bar, 7, ARGB(200, 90, 150, 210));
        if (fill > 6) {
            RECT f = MakeRect(bar.left + 2, bar.top + 2, fill, barH - 4);
            GdiRoundRect(s, f, 5, RGB(120, 230, 140), RGB(30, 160, 70));
            GdiRoundRect(s, MakeRect(f.left, f.top, fill, (barH - 4) / 2), 5, ARGB(110, 255, 255, 255), ARGB(20, 255, 255, 255));
            RECT clip = f;
            GdiSetClip(s, &clip);
            LONG sx = f.left + (LONG)((frame * 12) % (ULONG)(fill + 160)) - 80;
            GdiSoftGlow(s, sx, f.top + 5, 50, ARGB(120, 255, 255, 255));
            GdiSetClip(s, &stage);
        }
        CHAR buf[96];
        strcpy(buf, SplashText);
        LONG w = FontMeasure(Apxw.FontSmall, buf);
        FontDraw(s, Apxw.FontSmall, cx - w / 2, barY + barH + 26, buf, ARGB(a, 120, 160, 200));
        ApxwPresent(s, stage);
        GdiSetClip(s, NULL);
        frame++;
        KeSleepMs(33);
    }
    KeSetEvent(&SplashStopped, 0, FALSE);
}

VOID ApxwStartSplash(VOID)
{
    SplashRunning = TRUE;
    SplashStartTick = KeQueryTickCount();
    KeInitializeEvent(&SplashStopped, NotificationEvent, FALSE);
    BOOLEAN setup = KeHasBootOption("/BOOTMEDIA=CD");          /* the disc starts into Setup */
    if (setup) strcpy(SplashText, "Starting ApexOS Setup");
    PsCreateSystemThread(NULL, setup ? SetupSplashThread : SplashThread, NULL, 13, "Splash");
}

VOID ApxwSplashStatus(PCSTR Text)
{
    strncpy(SplashText, Text, sizeof(SplashText) - 1);
    SplashTextSerial++;
    DbgPrint("Boot: %s\n", Text);
    KeSleepMs(140);                             /* let the user read it */
}

VOID ApxwStartDesktop(VOID)
{
    ApxwSplashStatus("Preparing your desktop...");

    PDEVICE_OBJECT dev;
    if (NT_SUCCESS(IoGetDeviceObjectPointer(L"\\Device\\Video0", &dev))) {
        VIDEO_FRAMEBUFFER_INFO vi;
        if (NT_SUCCESS(IoSyncDeviceControl(dev, IOCTL_VIDEO_QUERY_FRAMEBUFFER, NULL, 0, &vi, sizeof(vi), NULL))) {
            strcpy(Apxw.Video.AdapterName, vi.AdapterName);
            /* the driver may show the screen from memory of its own (virtio-gpu draws from RAM, not the VBE aperture) */
            if (vi.FrameBuffer && vi.Width == (ULONG)Apxw.Width && vi.Height == (ULONG)Apxw.Height && vi.BitsPerPixel == Apxw.Video.BitsPerPixel) {
                Apxw.Video.FrameBuffer = vi.FrameBuffer;
                Apxw.Video.Pitch = vi.Pitch;
                Apxw.Video.RedPosition = vi.RedPosition;
                Apxw.Video.GreenPosition = vi.GreenPosition;
                Apxw.Video.BluePosition = vi.BluePosition;
            }
        }
    }
    if (NT_SUCCESS(IoGetDeviceObjectPointer(L"\\Device\\Wave0", &dev)))
        Apxw.WaveDevice = dev;

    /* an installed system keeps the large files in C:\ApexOS rather than in the boot area */
    PVOID data;
    ULONG size;
    if (!Apxw.StartupWave && NT_SUCCESS(IoReadWholeFile(L"\\SystemRoot\\MEDIA\\STARTUP.WAV", &data, &size))) {
        Apxw.StartupWave = data;
        Apxw.StartupWaveSize = size;
    }
    if (!Apxw.ClickWave && NT_SUCCESS(IoReadWholeFile(L"\\SystemRoot\\MEDIA\\CLICK.WAV", &data, &size))) {
        Apxw.ClickWave = data;
        Apxw.ClickWaveSize = size;
    }
    Apxw.Wallpaper = ImgLoadBitmapScaled("\\APEX\\WEB\\AURORA.BMP", Apxw.Width, Apxw.Height);
    if (!Apxw.Wallpaper && NT_SUCCESS(IoReadWholeFile(L"\\SystemRoot\\WEB\\AURORA.BMP", &data, &size))) {
        Apxw.Wallpaper = ImgDecodeBitmapScaled(data, size, Apxw.Width, Apxw.Height);
        ExFreePool(data);
    }
    if (!Apxw.Wallpaper) {
        Apxw.Wallpaper = GdiCreateSurface(Apxw.Width, Apxw.Height);
        GdiGradientRect(Apxw.Wallpaper, MakeRect(0, 0, Apxw.Width, Apxw.Height), RGB(8, 50, 110), RGB(40, 170, 220));
    }
    Apxw.WallBlur = GdiCreateSurface(Apxw.Width, Apxw.Height);
    GdiBoxBlur(Apxw.WallBlur, Apxw.Wallpaper, 10, 3);

    ULONGLONG elapsed = KeQueryTickCount() - SplashStartTick;
    if (elapsed < 3400) KeSleepMs((ULONG)(3400 - elapsed));      /* let the animation finish */
    SplashRunning = FALSE;
    KeWaitForSingleObject(&SplashStopped, Executive, KernelMode, FALSE, NULL);
    if (!KeHasBootOption("/BOOTMEDIA=CD")) {
        /* like Windows XP: the boot screen cuts to black for a moment, and the Welcome screen
           fades in from the black (the desktop thread fades from Scratch, a copy of this) */
        GdiSetClip(Apxw.Back, NULL);
        GdiFillRect(Apxw.Back, MakeRect(0, 0, Apxw.Width, Apxw.Height), RGB(0, 0, 0));
        ApxwPresent(Apxw.Back, MakeRect(0, 0, Apxw.Width, Apxw.Height));
        KeSleepMs(700);
    }

    GdiCopySurface(Apxw.Scratch, Apxw.Back, MakeRect(0, 0, Apxw.Width, Apxw.Height));
    PsCreateSystemThread(NULL, DesktopThread, NULL, 15, "Desktop");
}
