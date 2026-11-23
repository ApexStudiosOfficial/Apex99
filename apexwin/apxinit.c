/*
 * apxinit.c - ApexWin initialization, framebuffer presentation, boot splash
 */
#include "apxwin.h"
extern BOOLEAN ShNightLight;      /* actioncenter.c */

APXW_GLOBALS Apxw;
static volatile BOOLEAN DisplayTakenOver;     /* the display driver switched the screen to memory of its own */

extern VOID DesktopThread(PVOID Context);

/* ------------------------------------------------------------ presentation */

/* ------------------------------------------------------------ colour filters (Milestone 37)
   High contrast: lightness turned over with the hue kept (white pages go black, black text goes
   white, blue stays blue), then the contrast pushed hard, so text stands out on everything, the
   programs' own drawing included. The colour-blindness filters move what one kind of cone can't
   tell apart into colours it can (daltonizing). */
static UCHAR HcCurve[256];
static BOOLEAN HcReady;

static ULONG FilterPixel(ULONG c, ULONG f)
{
    LONG r = (c >> 16) & 255, g = (c >> 8) & 255, b = c & 255;
    switch (f) {
    case APXW_FILTER_HIGHCONTRAST: {
        if (!HcReady) {
            for (int i = 0; i < 256; i++) { int v = (i - 48) * 255 / (255 - 96); HcCurve[i] = (UCHAR)(v < 0 ? 0 : v > 255 ? 255 : v); }
            HcReady = TRUE;
        }
        LONG mx = MAX(r, MAX(g, b)), mn = MIN(r, MIN(g, b)), k = 255 - mx - mn;
        r = HcCurve[r + k]; g = HcCurve[g + k]; b = HcCurve[b + k];
        break;
    }
    case APXW_FILTER_INVERT: r = 255 - r; g = 255 - g; b = 255 - b; break;
    case APXW_FILTER_GRAY: r = g = b = (77 * r + 150 * g + 29 * b) >> 8; break;
    case APXW_FILTER_GRAYINVERT: r = g = b = 255 - ((77 * r + 150 * g + 29 * b) >> 8); break;
    case APXW_FILTER_DEUTERANOPIA: case APXW_FILTER_PROTANOPIA: case APXW_FILTER_TRITANOPIA: {
        /* what that eye sees (Machado-style matrices, x1000), and the difference shifted into the channels it can see */
        static const SHORT sim[3][9] = {
            { 367, 861, -228, 280, 673, 47, -12, 43, 969 },          /* deuteranopia */
            { 152, 1053, -205, 115, 786, 99, -4, -48, 1052 },        /* protanopia */
            { 1256, -77, -179, -78, 931, 148, 5, 691, 304 } };       /* tritanopia */
        const SHORT *m = sim[f - APXW_FILTER_DEUTERANOPIA];
        LONG sr = (m[0] * r + m[1] * g + m[2] * b) / 1000, sg = (m[3] * r + m[4] * g + m[5] * b) / 1000, sb = (m[6] * r + m[7] * g + m[8] * b) / 1000;
        LONG er = r - sr, eg = g - sg, eb = b - sb;
        if (f == APXW_FILTER_TRITANOPIA) { r += (er * 7 + eg * 7) / 10; g += eb * 7 / 10 / 2; }
        else { g += er * 7 / 10; b += er * 7 / 10 + eg * 7 / 10 / 2; }
        r = CLAMP(r, 0, 255); g = CLAMP(g, 0, 255); b = CLAMP(b, 0, 255);
        break;
    }
    }
    return ((ULONG)r << 16) | ((ULONG)g << 8) | (ULONG)b;
}

static inline ULONG ShadeColor(ULONG c, BOOLEAN night, ULONG filter)
{
    if (filter) c = FilterPixel(c, filter);
    if (night) c = (c & 0xFF0000) | ((((c >> 8) & 255) * 225 >> 8) << 8) | ((c & 255) * 150 >> 8);
    return c;
}

/* display scaling (Milestone 27) and Magnifier (Milestone 37): the desktop is drawn at Width x Height
   and enlarged to the screen as it's shown, F percent, from (OX, OY) - smoothly (bilinear) at in-between
   sizes, pixel for pixel at whole multiples */
static VOID PresentScaled(PSURFACE Src, RECT R, PUCHAR fb, ULONG pitch, BOOLEAN swap, ULONG F, LONG OX, LONG OY)
{
    LONG pw = (LONG)Apxw.Video.Width, ph = (LONG)Apxw.Video.Height;
    LONG x0 = MAX(0, (LONG)((R.left - OX) * (LONG)F / 100) - 1), y0 = MAX(0, (LONG)((R.top - OY) * (LONG)F / 100) - 1);
    LONG x1 = MIN(pw, (LONG)(((R.right - OX) * (LONG)F + 99) / 100) + 1), y1 = MIN(ph, (LONG)(((R.bottom - OY) * (LONG)F + 99) / 100) + 1);
    if (x0 >= x1 || y0 >= y1) return;
    LONG sw = Src->Width, sh = Src->Height;
    BOOLEAN night = ShNightLight, whole = F % 100 == 0;
    ULONG filter = Apxw.Filter;
    for (LONG y = y0; y < y1; y++) {
        PULONG dst = (PULONG)(fb + y * pitch);
        LONG fy = OY * 256 + (LONG)((ULONGLONG)y * 100 * 256 / F) - (whole ? 0 : 128);       /* 8.8 fixed point, pixel centres */
        if (fy < 0) fy = 0;
        LONG sy = MIN(fy >> 8, sh - 1), sy1 = MIN(sy + 1, sh - 1), ty = whole ? 0 : fy & 255;
        PULONG r0 = Src->Bits + sy * Src->Stride, r1 = Src->Bits + sy1 * Src->Stride;
        for (LONG x = x0; x < x1; x++) {
            LONG fx = OX * 256 + (LONG)((ULONGLONG)x * 100 * 256 / F) - (whole ? 0 : 128);
            if (fx < 0) fx = 0;
            LONG sx = MIN(fx >> 8, sw - 1), sx1 = MIN(sx + 1, sw - 1), tx = whole ? 0 : fx & 255;
            ULONG c;
            if (!tx && !ty) c = r0[sx];
            else {
                ULONG a = r0[sx], b = r0[sx1], cc = r1[sx], d = r1[sx1];
                ULONG wa = (256 - tx) * (256 - ty), wb = tx * (256 - ty), wc = (256 - tx) * ty, wd = tx * ty;
                ULONG rr = (((a >> 16) & 255) * wa + ((b >> 16) & 255) * wb + ((cc >> 16) & 255) * wc + ((d >> 16) & 255) * wd) >> 16;
                ULONG gg = (((a >> 8) & 255) * wa + ((b >> 8) & 255) * wb + ((cc >> 8) & 255) * wc + ((d >> 8) & 255) * wd) >> 16;
                ULONG bb = ((a & 255) * wa + (b & 255) * wb + (cc & 255) * wc + (d & 255) * wd) >> 16;
                c = (rr << 16) | (gg << 8) | bb;
            }
            if (night || filter) c = ShadeColor(c, night, filter);
            dst[x] = swap ? (c & 0xFF00FF00) | ((c >> 16) & 0xFF) | ((c & 0xFF) << 16) : c;
        }
    }
    VidUpdate(x0, y0, x1 - x0, y1 - y0);
}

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
    if ((Apxw.Scale > 100 || Apxw.Zoom > 100) && Apxw.Video.BitsPerPixel == 32) {
        ULONG z = Apxw.Zoom > 100 ? Apxw.Zoom : 100;
        PresentScaled(Src, R, fb, pitch, swap, Apxw.Scale * z / 100, z > 100 ? Apxw.ViewX : 0, z > 100 ? Apxw.ViewY : 0);
        return;
    }
    LONG w = R.right - R.left;
    if (Apxw.Video.BitsPerPixel == 32) {
        for (LONG y = R.top; y < R.bottom; y++) {
            PULONG dst = (PULONG)(fb + y * pitch) + R.left;
            PULONG src = Src->Bits + y * Src->Stride + R.left;
            if (ShNightLight || Apxw.Filter) {        /* Night light (Milestone 27), colour filters (Milestone 37) */
                BOOLEAN night = ShNightLight;
                ULONG filter = Apxw.Filter;
                for (LONG x = 0; x < w; x++) {
                    ULONG c = ShadeColor(src[x], night, filter);
                    dst[x] = swap ? (c & 0xFF00FF00) | ((c >> 16) & 0xFF) | ((c & 0xFF) << 16) : c;
                }
            } else if (!swap) memcpy(dst, src, w * 4);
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
    LONG W = (LONG)Apxw.Video.Width, H = (LONG)Apxw.Video.Height;      /* the screen's own size (display scaling) */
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
    ULONG sc = Apxw.Scale ? Apxw.Scale : 100, lw = Width * 100 / sc, lh = Height * 100 / sc;
    PSURFACE back = GdiCreateSurface(lw, lh), scratch = GdiCreateSurface(lw, lh);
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
        Apxw.Width = (LONG)lw;
        Apxw.Height = (LONG)lh;
    }
    ExReleaseFastMutex(&Apxw.ScreenLock);
    if (!NT_SUCCESS(st)) { GdiFreeSurface(back); GdiFreeSurface(scratch); }
    return st;
}

NTSTATUS ApxwSetScale(ULONG Percent)
{
    if (Percent < 100 || Percent > 300 || Percent % 25) return STATUS_INVALID_PARAMETER;      /* 100% to 300%, in 25% steps */
    if (Percent != 100 && Apxw.Video.BitsPerPixel != 32) return STATUS_NOT_SUPPORTED;
    ULONG lw = Apxw.Video.Width * 100 / Percent, lh = Apxw.Video.Height * 100 / Percent;
    if (Percent != 100 && (lw < 800 || lh < 600)) return STATUS_NOT_SUPPORTED;   /* like Windows: only scales that leave a usable desktop */
    PSURFACE back = GdiCreateSurface(lw, lh), scratch = GdiCreateSurface(lw, lh);
    if (!back || !scratch) {
        if (back) GdiFreeSurface(back);
        if (scratch) GdiFreeSurface(scratch);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    ExAcquireFastMutex(&Apxw.ScreenLock);
    GdiFreeSurface(Apxw.Back);
    GdiFreeSurface(Apxw.Scratch);
    Apxw.Back = back;
    Apxw.Scratch = scratch;
    Apxw.Scale = Percent;
    Apxw.Width = (LONG)lw;
    Apxw.Height = (LONG)lh;
    ExReleaseFastMutex(&Apxw.ScreenLock);
    DbgPrint("Display: scaling %u%%: the desktop is %ux%u on a %ux%u screen\n", Percent, lw, lh, Apxw.Video.Width, Apxw.Video.Height);
    return STATUS_SUCCESS;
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
    Apxw.Scale = 100;
    Apxw.Zoom = 100;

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
VOID ShRestoreAtStart(VOID (*Status)(PCSTR));    /* restore.c */
VOID ShCrashReportAtStart(VOID);                 /* crashscreen.c */
static CHAR SplashNote[96];                 /* a line under the boot animation: System Restore, the disk check */

/* System Restore's progress at start-up (restore.c) */
static VOID RestoreStatus(PCSTR Text) { strncpy(SplashNote, Text ? Text : "", sizeof(SplashNote) - 1); }

/* ------------------------------------------------------------ the disk check at start-up (Milestone 38)
   C: that wasn't marked clean (the computer was turned off, or ApexOS stopped), or CHKDSK /F
   scheduled for the next start: checked and repaired before the desktop, like Windows's autochk,
   with the progress under the boot animation and the results in C:\ApexOS\Logs\CHKDSK.LOG. */
static KEVENT CheckDone;
static volatile ULONG CheckPermille;
static IO_CHECK_RESULT CheckResult;
static NTSTATUS CheckStatus;

static VOID CheckThread(PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
    CheckStatus = IoCheckVolume('C', &CheckResult);
    KeSetEvent(&CheckDone, 0, FALSE);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID StartupDiskCheck(VOID)
{
    PVOID flag;
    ULONG size;
    BOOLEAN scheduled = NT_SUCCESS(IoReadWholeFile(IO_CHKDSK_FLAG, &flag, &size));
    if (scheduled) ExFreePool(flag);
    BOOLEAN dirty = IoVolumeWasDirty('C');
    if (!scheduled && !dirty) return;
    DbgPrint("Boot: checking C: (%s)\n", dirty ? "it wasn't shut down properly" : "CHKDSK /F asked for it");
    KeInitializeEvent(&CheckDone, NotificationEvent, FALSE);
    CheckPermille = 0;
    memset(&CheckResult, 0, sizeof(CheckResult));
    CheckResult.Fix = TRUE;
    CheckResult.Permille = &CheckPermille;
    strcpy(SplashNote, "Scanning and repairing drive (C:): 0% complete");
    if (!NT_SUCCESS(PsCreateSystemThread(NULL, CheckThread, NULL, 12, "Chkdsk"))) { SplashNote[0] = 0; return; }
    LARGE_INTEGER step = { .QuadPart = KE_MS_TO_RELATIVE(200) };
    do _snprintf(SplashNote, sizeof(SplashNote), "Scanning and repairing drive (C:): %u%% complete", MIN(CheckPermille, 990u) / 10);
    while (KeWaitForSingleObject(&CheckDone, Executive, KernelMode, FALSE, &step) != STATUS_SUCCESS);
    strcpy(SplashNote, "Scanning and repairing drive (C:): 100% complete");
    KeSleepMs(1200);
    SplashNote[0] = 0;
    if (scheduled) ZwDeleteFile(IO_CHKDSK_FLAG);

    IO_CHECK_RESULT *r = &CheckResult;
    ULONG problems = r->BadEntries + r->CrossLinked + r->BadSizes + r->LostChains + (r->FatsDiffer ? 1 : 0);
    TIME_FIELDS tf;
    memset(&tf, 0, sizeof(tf));
    HalQueryRealTimeClock(&tf);
    PCHAR log = ExAllocatePoolWithTag(PagedPool, 2048, 'kdhC');
    if (log) {
        ULONG n = (ULONG)_snprintf(log, 2048,
            "Checking file system on C: (%04u-%02u-%02u %02u:%02u)\r\nWhy: %s\r\n\r\n%u files and %u folders checked.\r\n"
            "  Directory entries that pointed at nothing:  %u\r\n"
            "  Clusters claimed by two files (cross-links): %u\r\n"
            "  File sizes that didn't match their data:    %u\r\n"
            "  Lost chains freed:                          %u (%u KB)\r\n"
            "  FAT copies that didn't agree:               %s\r\n\r\n%s\r\n%u KB total disk space, %u KB available.\r\n%s%s",
            tf.Year, tf.Month, tf.Day, tf.Hour, tf.Minute,
            dirty ? "C: wasn't shut down properly (the computer was turned off, or ApexOS stopped)" : "CHKDSK /F was scheduled",
            r->Files, r->Folders, r->BadEntries, r->CrossLinked, r->BadSizes, r->LostChains, r->LostKb,
            r->FatsDiffer ? "repaired" : "no",
            problems ? "ApexOS found problems and fixed them." : "ApexOS has scanned the file system and found no problems.",
            r->TotalKb, r->FreeKb, NT_SUCCESS(CheckStatus) ? "" : "\r\n", NT_SUCCESS(CheckStatus) ? "" : "The check couldn't finish.");
        HANDLE h;
        if (NT_SUCCESS(ZwCreateFile(&h, L"C:\\ApexOS\\Logs", FILE_OPEN_IF, FILE_DIRECTORY_FILE, 0, NULL))) ZwClose(h);
        IoWriteWholeFile(L"C:\\ApexOS\\Logs\\CHKDSK.LOG", log, n);
        ExFreePool(log);
    }
    DbgPrint("Boot: disk check done (%08x): %u problem(s) %s\n", CheckStatus, problems, problems ? "fixed" : "");
}

/*
 * The Kid's Toy boot screen of an installed ApexOS, like Windows XP's: black, the ApexOS logo with the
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
    if (!_stricmp(Name, "Starter")) return RGB(240, 120, 40);          /* Milestone 30 */
    return RGB(48, 110, 230);
}

/* a "Key=" line of \APEX\EDITION.INI (Setup's boot module; Personalize rewrites its BootScreen= line) */
static PCSTR BootIni(PCSTR Key, PCHAR Buf, ULONG Size)
{
    ULONG n, kl = (ULONG)strlen(Key);
    PCHAR d = KeFindBootModule("\\APEX\\EDITION.INI", &n);
    if (!d) return NULL;
    for (ULONG i = 0; i + kl < n; i++) {
        if ((i && d[i - 1] != '\n') || _strnicmp(d + i, Key, kl)) continue;
        ULONG k = 0;
        for (ULONG j = i + kl; j < n && d[j] != '\r' && d[j] != '\n' && k + 1 < Size; j++) Buf[k++] = d[j];
        while (k && Buf[k - 1] == ' ') k--;
        Buf[k] = 0;
        return k ? Buf : NULL;
    }
    return NULL;
}
static PCSTR BootEdition(PCHAR Buf, ULONG Size) { return BootIni("Edition=", Buf, Size); }

/* which boot screen: Fluent unless the boot files say otherwise (the order of SCREEN_* in shell.h) */
enum { BS_FLUENT, BS_METRO8, BS_METRO10, BS_AERO, BS_XP, BS_CLASSIC };
static ULONG BootScreen(VOID)
{
    CHAR b[8];
    PCSTR v = BootIni("BootScreen=", b, sizeof(b));
    return v && v[0] >= '0' && v[0] <= '5' ? (ULONG)(v[0] - '0') : BS_FLUENT;
}

static ULONG Shade(ULONG c, int Pct)                            /* lighter (+) or darker (-) */
{
    LONG r = GetR(c), g = GetG(c), b = GetB(c);
    if (Pct >= 0) { r += (255 - r) * Pct / 100; g += (255 - g) * Pct / 100; b += (255 - b) * Pct / 100; }
    else { r = r * (100 + Pct) / 100; g = g * (100 + Pct) / 100; b = b * (100 + Pct) / 100; }
    return RGB(r, g, b);
}

/*
 * Kid's Toy (redrawn in Milestone 32): XP's calm black screen and its little "working" strip, in
 * ApexOS's own toy-box way - a night-blue glow behind the logo, the edition on an orange tag,
 * and three toy balls (orange, green, blue) rolling and hopping along a rounded track.
 */
static ULONG Mix(ULONG A, ULONG B, ULONG T)                     /* T 0..255 of B */
{
    return RGB((GetR(A) * (255 - T) + GetR(B) * T) / 255, (GetG(A) * (255 - T) + GetG(B) * T) / 255, (GetB(A) * (255 - T) + GetB(B) * T) / 255);
}

static VOID ToyBall(PSURFACE s, LONG x, LONG y, LONG d, ULONG Color)
{
    GdiRoundRect(s, MakeRect(x + 1, y + 2, d, d), d / 2, ARGB(90, 0, 0, 0), ARGB(40, 0, 0, 0));
    GdiRoundRect(s, MakeRect(x, y, d, d), d / 2, Shade(Color, 35), Shade(Color, -25));
    GdiRoundRect(s, MakeRect(x + d / 4, y + 2, d / 2, d / 3), d / 4, ARGB(150, 255, 255, 255), ARGB(30, 255, 255, 255));
}

static VOID XpSplash(VOID)
{
    PSURFACE s = Apxw.Back;
    LONG W = Apxw.Width, H = Apxw.Height;
    RECT full = { 0, 0, W, H };
    CHAR edBuf[40];
    PCSTR edition = BootEdition(edBuf, sizeof(edBuf));

    GdiFillRect(s, full, RGB(0, 0, 0));
    GdiSoftGlow(s, W / 2, H / 2 - 30, MIN(W, H) / 2, ARGB(70, 20, 50, 130));
    /* the logo and the name; the edition on a tag above the name's end */
    PCSTR name = "ApexOS";
    PAPXIMAGE mark = Apxw.Logo ? Apxw.Logo : Apxw.OrbBig;
    LONG orb = 80, nw = FontMeasure(Apxw.FontDisplay, name);
    LONG ew = edition ? FontMeasure(Apxw.FontUiBold, edition) + 22 : 0;
    LONG lw = orb + 16 + nw + (edition ? 10 + ew : 0), lx = W / 2 - lw / 2, ly = H / 2 - 78;
    if (mark) GdiDrawImageScaled(s, mark, MakeRect(lx, ly, orb, orb), 255);
    FontDrawGlow(s, Apxw.FontDisplay, lx + orb + 16, ly + 52, name, RGB(255, 255, 255), ARGB(120, 40, 90, 200));
    if (edition) {
        RECT tag = MakeRect(lx + orb + 16 + nw + 10, ly + 22, ew, 22);
        ULONG ec = EditionColor(edition);                       /* each edition its colour, as XP had */
        GdiRoundRect(s, tag, 11, Shade(ec, 25), Shade(ec, -20));
        FontDraw(s, Apxw.FontUiBold, tag.left + 11, tag.top + 16, edition, RGB(255, 255, 255));
    }
    /* the track */
    LONG tw = 168, th = 26;
    RECT track = MakeRect(W / 2 - tw / 2, H / 2 + 44, tw, th);
    RECT inner = MakeRect(track.left + 4, track.top + 4, tw - 8, th - 8);
    GdiRoundRect(s, track, th / 2, RGB(30, 34, 48), RGB(10, 12, 20));
    GdiRoundFrame(s, track, th / 2, RGB(120, 130, 160));
    /* along the bottom: who made it, and the little mark */
    PCSTR copy = "Copyright (C) The ApexOS Project";
    FontDraw(s, Apxw.FontSmall, 28, H - 26, copy, RGB(120, 124, 136));
    if (Apxw.Orb) GdiDrawImageScaled(s, Apxw.Orb, MakeRect(W - 116, H - 42, 22, 22), 255);
    FontDraw(s, Apxw.FontUiBold, W - 88, H - 26, "ApexOS", RGB(150, 154, 168));
    GdiSetClip(s, NULL);
    ApxwPresent(s, full);

    static const ULONG balls[3] = { RGB(255, 150, 40), RGB(80, 200, 70), RGB(60, 160, 240) };
    LONG d = inner.bottom - inner.top - 2, gap = 6, run = 3 * (d + gap), span = (inner.right - inner.left) + run;
    ULONG frame = 0;
    while (SplashRunning) {
        if (DisplayTakenOver || (frame && frame % 15 == 0)) {   /* the whole screen again (see the Setup screen) */
            DisplayTakenOver = FALSE;
            GdiSetClip(s, NULL);
            ApxwPresent(s, full);
        }
        RECT area = track;
        GdiSetClip(s, &area);
        GdiRoundRect(s, track, th / 2, RGB(30, 34, 48), RGB(10, 12, 20));
        GdiRoundFrame(s, track, th / 2, RGB(120, 130, 160));
        GdiSetClip(s, &inner);
        LONG x0 = inner.left - run + (LONG)((frame * 6 + (ULONG)run + 20) % (ULONG)span);   /* in view from the first frame */
        for (LONG i = 0; i < 3; i++) {
            LONG bx = x0 + i * (d + gap);
            LONG hop = (LONG)(((frame * 3 + (ULONG)i * 40) / 2) % 64);   /* a little hop as they roll */
            LONG up = hop < 32 ? hop * (32 - hop) / 128 : 0;
            ToyBall(s, bx, inner.top + 1 - up, d, balls[i]);
        }
        GdiSetClip(s, NULL);
        ApxwPresent(s, area);
        if (SplashNote[0]) {
            RECT note = MakeRect(0, track.bottom + 40, W, 30);
            GdiFillRect(s, note, RGB(0, 0, 0));
            CHAR t[96];
            strcpy(t, SplashNote);
            LONG nw2 = FontMeasure(Apxw.FontUi, t);
            FontDraw(s, Apxw.FontUi, W / 2 - nw2 / 2, note.top + 18, t, RGB(220, 220, 220));
            ApxwPresent(s, note);
        }
        frame++;
        KeSleepMs(33);
    }
}

/*
 * Classic (Milestone 32), in the spirit of Windows 2000's start-up screen: a white page, the logo on
 * a little stack of coloured cards (ApexOS's own blue, green, gold and red), the name in heavy black
 * type with the edition under it, "Built on Apex Technology"; then a blue stripe and a grey band
 * along the bottom with "Starting up..." and a bar of blocks.
 */
PAPXFONT WebFont(UCHAR Family, BOOLEAN Bold, BOOLEAN Italic, LONG Size);   /* weblayout.c: the big type */

static VOID Bevel(PSURFACE s, RECT r, BOOLEAN Raised)
{
    ULONG hi = Raised ? RGB(255, 255, 255) : RGB(128, 128, 128), lo = Raised ? RGB(128, 128, 128) : RGB(255, 255, 255);
    GdiFillRect(s, MakeRect(r.left, r.top, r.right - r.left, 1), hi);
    GdiFillRect(s, MakeRect(r.left, r.top, 1, r.bottom - r.top), hi);
    GdiFillRect(s, MakeRect(r.left, r.bottom - 1, r.right - r.left, 1), lo);
    GdiFillRect(s, MakeRect(r.right - 1, r.top, 1, r.bottom - r.top), lo);
}

/* the big type lives on the disk (\SystemRoot\FONTS\HTML), which may not be there yet when the
   splash starts: it's tried again each time, and the words wait for it (a few seconds at most) */
static PAPXFONT BigFont(LONG Px, BOOLEAN Bold)
{
    WCHAR path[48];
    _snwprintf(path, ARRAYSIZE(path), L"\\SystemRoot\\FONTS\\HTML\\S%c%ld.FNT", Bold ? L'B' : L'R', Px);
    return FontLoadFile(path);
}

typedef struct { LONG W, H, Cx, Cy, Cs, Step; PCSTR Edition; } CLASSIC_WORDS;
static BOOLEAN ClassicWords(PSURFACE s, const CLASSIC_WORDS *c, BOOLEAN Fallback)
{
    static PAPXFONT big, ed, tag;
    BOOLEAN tall = c->H >= 700;
    if (!big) big = BigFont(tall ? 64 : 48, TRUE);
    if (!ed) ed = BigFont(tall ? 40 : 32, TRUE);
    if (!tag) tag = BigFont(tall ? 18 : 16, TRUE);
    PAPXFONT b = big, e = ed, t = tag;
    if (!b || !e || !t) {
        if (!Fallback) return FALSE;
        if (!b) b = Apxw.FontDisplay ? Apxw.FontDisplay : Apxw.FontUiBold;
        if (!e) e = Apxw.FontUiBold;
        if (!t) t = Apxw.FontUiBold;
    }
    PCSTR name = "ApexOS", built = "Built on Apex Technology";
    LONG nw = FontMeasure(b, name);
    LONG top = c->Cy + c->Cs + c->Step * 6;                                  /* under the cards */
    LONG ty = top + Apxw.FontUi->LineHeight + b->Ascent;
    LONG right = c->W / 2 + nw / 2 + c->W / 14;                             /* the block's right edge */
    LONG nx = right - nw;
    FontDraw(s, Apxw.FontUi, nx + 2, top + Apxw.FontUi->Ascent, "The ApexOS Project", RGB(0, 0, 0));
    FontDraw(s, b, nx, ty, name, RGB(0, 0, 0));
    LONG ey = ty + e->LineHeight;
    if (c->Edition) FontDraw(s, e, right - FontMeasure(e, c->Edition), ey, c->Edition, RGB(0, 0, 0));
    FontDraw(s, t, right - FontMeasure(t, built), ey + t->LineHeight + 6, built, RGB(30, 30, 30));
    return TRUE;
}

static VOID ClassicSplash(VOID)
{
    PSURFACE s = Apxw.Back;
    LONG W = Apxw.Width, H = Apxw.Height;
    RECT full = { 0, 0, W, H };
    CHAR edBuf[40];
    PCSTR edition = BootEdition(edBuf, sizeof(edBuf));
    LONG band = H * 13 / 100, stripe = MAX(H / 70, 8), by = H - band;      /* the grey band at the bottom */
    GdiFillRect(s, full, RGB(255, 255, 255));

    /* the cards: four flat layers stepping down and to the left, a white one on top with the logo */
    LONG cs = H * 28 / 100, cx = W / 2 - cs / 3, cy = H * 7 / 100, step = cs / 14;
    static const ULONG layers[4] = { RGB(251, 192, 45), RGB(67, 160, 71), RGB(30, 120, 220), RGB(229, 57, 53) };
    for (int k = 0; k < 4; k++) {
        LONG o = (3 - k) * step;
        GdiFillRect(s, MakeRect(cx - o, cy + o + step, cs, cs), layers[k]);
    }
    RECT card = MakeRect(cx + step / 2, cy, cs - step, cs - step);
    GdiFillRect(s, card, RGB(255, 255, 255));
    GdiFillRect(s, MakeRect(card.left, card.top, card.right - card.left, step / 2), RGB(229, 57, 53));      /* a red edge, like a frame */
    GdiFillRect(s, MakeRect(card.right - step / 2, card.top, step / 2, card.bottom - card.top), RGB(229, 57, 53));
    PAPXIMAGE mark = Apxw.Logo ? Apxw.Logo : Apxw.OrbBig;
    LONG ls = (card.right - card.left) * 3 / 4;
    if (mark) GdiDrawImageScaled(s, mark, MakeRect((card.left + card.right - step / 2) / 2 - ls / 2, (card.top + card.bottom) / 2 - ls / 2 + step / 4, ls, ls), 255);

    /* the words (when their type can be read) */
    CLASSIC_WORDS words = { W, H, cx, cy, cs, step, edition };
    BOOLEAN wordsDone = ClassicWords(s, &words, FALSE);
    /* top right: the small mark */
    if (Apxw.Orb) GdiDrawImageScaled(s, Apxw.Orb, MakeRect(W - 150, 24, 24, 24), 255);
    FontDraw(s, Apxw.FontUiBold, W - 120, 42, "ApexOS", RGB(0, 0, 0));

    /* the stripe and the band */
    for (LONG x = 0; x < W; x++) {
        ULONG c = x < W * 4 / 5 ? Mix(RGB(10, 36, 140), RGB(30, 110, 230), (ULONG)(x * 255 / (W * 4 / 5))) : RGB(16, 50, 150);
        GdiFillRect(s, MakeRect(x, by - stripe, 1, stripe), c);
    }
    GdiFillRect(s, MakeRect(0, by, W, band), RGB(204, 204, 204));
    PAPXFONT sf = Apxw.FontUi;
    PCSTR start = "Starting up...";
    LONG pw = W * 18 / 100, ph = 16, sw = FontMeasure(sf, start);
    LONG gx = W / 2 - (sw + 10 + pw) / 2, gy = by + band / 2 - 14;
    FontDraw(s, sf, gx, gy + 13, start, RGB(0, 0, 0));
    RECT bar = MakeRect(gx + sw + 10, gy, pw, ph);
    GdiFillRect(s, bar, RGB(232, 232, 232));
    Bevel(s, bar, FALSE);
    PCSTR copy = "Copyright (C) The ApexOS Project";
    FontDraw(s, sf, W / 2 - FontMeasure(sf, copy) / 2, gy + ph + 24, copy, RGB(0, 0, 0));
    GdiSetClip(s, NULL);
    ApxwPresent(s, full);

    RECT in = InflateRectR(bar, -2);
    LONG blk = 9, gap = 2, slots = (in.right - in.left) / (blk + gap);
    ULONG frame = 0;
    while (SplashRunning) {
        if (!wordsDone && frame % 6 == 5 && (wordsDone = ClassicWords(s, &words, frame > 120))) DisplayTakenOver = TRUE;
        if (DisplayTakenOver || (frame && frame % 15 == 0)) { DisplayTakenOver = FALSE; GdiSetClip(s, NULL); ApxwPresent(s, full); }
        /* fills over about ten seconds, then again */
        LONG filled = (LONG)((frame / 5) % (ULONG)(slots + 4));
        GdiFillRect(s, in, RGB(232, 232, 232));
        for (LONG k = 0; k < MIN(filled, slots); k++) GdiFillRect(s, MakeRect(in.left + k * (blk + gap), in.top, blk, in.bottom - in.top), RGB(16, 50, 190));
        ApxwPresent(s, in);
        if (SplashNote[0]) {
            RECT note = MakeRect(0, by - stripe - 30, W, 26);
            GdiFillRect(s, note, RGB(255, 255, 255));
            CHAR t[96];
            strcpy(t, SplashNote);
            FontDraw(s, sf, W / 2 - FontMeasure(sf, t) / 2, note.top + 18, t, RGB(0, 0, 0));
            ApxwPresent(s, note);
        }
        frame++;
        KeSleepMs(33);
    }
}

/*
 * The other boot screens (Milestone 26), all on black:
 *   Aero (Windows 7): four coloured lights swirl in and become the glowing logo, "Starting ApexOS" under it
 *   Metro Classic (Windows 8): the logo, and dots chasing round a ring under it
 *   Metro 2015 (Windows 10): the same, the logo smaller and higher, the dots further down
 *   Fluent (Windows 11): the logo, and an arc turning under it
 */
static VOID SplashDots(PSURFACE s, LONG cx, LONG cy, LONG R, ULONG Ms)
{
    ULONG t = Ms % 2200;
    for (int i = 0; i < 5; i++) {
        LONG p = (LONG)t - i * 120;
        if (p < 0 || p > 1700) continue;
        LONG u = p * 1024 / 1700, ang = u + 768 - 150 * GdiSin(u) / 4096;
        LONG x = cx + R * GdiCos(ang) / 4096, y = cy + R * GdiSin(ang) / 4096;
        ULONG a = p > 1500 ? (ULONG)(1700 - p) * 255 / 200 : 255;
        GdiRoundRect(s, MakeRect(x - 2, y - 2, 5, 5), 2, ARGB(a, 255, 255, 255), ARGB(a, 255, 255, 255));
    }
}
static VOID SplashArc(PSURFACE s, LONG cx, LONG cy, LONG R, ULONG Ms)
{
    LONG start = (LONG)(Ms % 1000) * 1024 / 1000;
    LONG len = 120 + (LONG)(380 * (GdiSin((LONG)(Ms % 1600) * 1024 / 1600) + 4096) / 8192);
    for (LONG k = 0; k <= len; k += 6) {
        LONG ang = start + k, x = cx + R * GdiCos(ang) / 4096, y = cy + R * GdiSin(ang) / 4096;
        GdiRoundRect(s, MakeRect(x - 2, y - 2, 4, 4), 2, RGB(255, 255, 255), RGB(255, 255, 255));
    }
}

static VOID ModernSplash(ULONG Style)
{
    PSURFACE s = Apxw.Back;
    LONG W = Apxw.Width, H = Apxw.Height, cx = W / 2;
    RECT full = { 0, 0, W, H };
    PAPXIMAGE mark = Apxw.Logo ? Apxw.Logo : Apxw.OrbBig;
    LONG logo = Style == BS_METRO8 ? 128 : Style == BS_METRO10 ? 104 : Style == BS_FLUENT ? 96 : 112;
    LONG ly = Style == BS_METRO10 ? H / 2 - 150 : Style == BS_AERO ? H / 2 - 110 : H / 2 - 120;
    LONG sy = Style == BS_METRO10 ? H / 2 + 130 : H / 2 + 90;          /* the spinner */
    RECT stage = MakeRect(0, ly - 80, W, sy + 60 - (ly - 80));
    GdiSetClip(s, NULL);
    GdiFillRect(s, full, RGB(0, 0, 0));
    ApxwPresent(s, full);
    ULONGLONG start = KeQueryTickCount();
    ULONG frame = 0;
    while (SplashRunning) {
        ULONG ms = (ULONG)(KeQueryTickCount() - start);
        if (DisplayTakenOver || (frame && frame % 15 == 0)) {
            DisplayTakenOver = FALSE;
            GdiSetClip(s, NULL);
            GdiFillRect(s, full, RGB(0, 0, 0));
            ApxwPresent(s, full);
        }
        GdiSetClip(s, &stage);
        GdiFillRect(s, stage, RGB(0, 0, 0));
        if (Style == BS_AERO) {
            /* the lights: red, green, blue and yellow, circling in for 1.6 s, then the logo glowing */
            static const ULONG lights[4] = { RGB(240, 70, 40), RGB(120, 200, 40), RGB(40, 140, 240), RGB(250, 200, 40) };
            LONG lcx = cx, lcy = ly + logo / 2;
            if (ms < 1600) {
                LONG left = 1600 - (LONG)ms, r = 150 * left / 1600;
                for (int i = 0; i < 4; i++) {
                    LONG ang = i * 256 + (LONG)ms * 700 / 1000;
                    LONG x = lcx + r * GdiCos(ang) / 4096, y = lcy + r * GdiSin(ang) / 4096 * 2 / 3;
                    GdiSoftGlow(s, x, y, 26 + (1600 - left) / 60, (ULONG)(200 << 24) | (lights[i] & 0xFFFFFF));
                    GdiSoftGlow(s, x, y, 8, ARGB(230, 255, 255, 255));
                }
            }
            ULONG a = ms < 1300 ? 0 : MIN((ms - 1300) * 255 / 700, 255u);
            if (a) {
                ULONG pulse = 60 + (ULONG)(30 * (GdiSin((LONG)(ms % 2400) * 1024 / 2400) + 4096) / 8192);
                GdiSoftGlow(s, lcx, lcy, logo, ARGB(pulse * a / 255, 60, 140, 255));
                if (mark) GdiDrawImageScaled(s, mark, MakeRect(cx - logo / 2, ly, logo, logo), a);
                PCSTR t = "Starting ApexOS";
                LONG tw = FontMeasure(Apxw.FontDisplay, t);
                FontDraw(s, Apxw.FontDisplay, cx - tw / 2, ly + logo + 70, t, ARGB(a, 255, 255, 255));
            }
        } else {
            ULONG a = MIN(ms * 255 / 500, 255u);
            if (mark) GdiDrawImageScaled(s, mark, MakeRect(cx - logo / 2, ly, logo, logo), a);
            if (ms > 600) {
                if (Style == BS_FLUENT) SplashArc(s, cx, sy, 16, ms);
                else SplashDots(s, cx, sy, Style == BS_METRO8 ? 20 : 17, ms);
            }
        }
        GdiSetClip(s, NULL);
        ApxwPresent(s, stage);
        frame++;
        KeSleepMs(25);
    }
}

/*
 * ApexOS Server's own boot screen, plain like a server's: dark grey, the logo with "ApexOS" and
 * "Server", a thin bar with a block going back and forth, and what's being started under it.
 */
static VOID ServerSplash(VOID)
{
    PSURFACE s = Apxw.Back;
    LONG W = Apxw.Width, H = Apxw.Height, cx = W / 2;
    RECT full = { 0, 0, W, H };
    PAPXIMAGE mark = Apxw.Logo ? Apxw.Logo : Apxw.OrbBig;
    LONG nw = FontMeasure(Apxw.FontDisplay, "ApexOS"), sw = FontMeasure(Apxw.FontDisplay, "Server");
    LONG lw = 64 + 16 + nw + 12 + sw, lx = cx - lw / 2, ly = H / 2 - 80;
    RECT bar = MakeRect(cx - 150, H / 2 + 20, 300, 8);
    RECT stage = MakeRect(0, bar.top - 4, W, 60);
    GdiSetClip(s, NULL);
    GdiGradientRect(s, full, RGB(28, 30, 34), RGB(12, 13, 15));
    if (mark) GdiDrawImageScaled(s, mark, MakeRect(lx, ly, 64, 64), 255);
    FontDraw(s, Apxw.FontDisplay, lx + 80, ly + 44, "ApexOS", RGB(240, 240, 240));
    FontDraw(s, Apxw.FontDisplay, lx + 80 + nw + 12, ly + 44, "Server", RGB(150, 156, 166));
    GdiFillRect(s, MakeRect(lx, ly + 78, lw, 1), RGB(70, 74, 80));
    ApxwPresent(s, full);
    ULONGLONG start = KeQueryTickCount();
    ULONG frame = 0;
    while (SplashRunning) {
        ULONG ms = (ULONG)(KeQueryTickCount() - start);
        if (DisplayTakenOver || (frame && frame % 15 == 0)) {
            DisplayTakenOver = FALSE;
            GdiSetClip(s, NULL);
            ApxwPresent(s, full);
        }
        GdiSetClip(s, &stage);
        GdiGradientRect(s, full, RGB(28, 30, 34), RGB(12, 13, 15));
        GdiFillRect(s, bar, RGB(40, 43, 48));
        GdiRoundFrame(s, InflateRectR(bar, 1), 0, RGB(84, 88, 96));
        LONG span = bar.right - bar.left - 60, p = (LONG)(ms / 4 % (ULONG)(2 * span));
        if (p > span) p = 2 * span - p;
        GdiFillRect(s, MakeRect(bar.left + p, bar.top, 60, bar.bottom - bar.top), RGB(90, 140, 210));
        CHAR t[96];
        strcpy(t, SplashText);
        LONG tw = FontMeasure(Apxw.FontUi, t);
        FontDraw(s, Apxw.FontUi, cx - tw / 2, bar.bottom + 30, t, RGB(170, 176, 186));
        GdiSetClip(s, NULL);
        ApxwPresent(s, stage);
        frame++;
        KeSleepMs(30);
    }
}

static VOID SplashThread(PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
    ULONG style = BootScreen();
    CHAR ed[40];
    PCSTR edition = BootEdition(ed, sizeof(ed));
    if (edition && !_stricmp(edition, "Server")) {      /* Server: its own, whatever the setting */
        DbgPrint("Boot: boot screen Server\n");
        ServerSplash();
        KeSetEvent(&SplashStopped, 0, FALSE);
        return;
    }
    DbgPrint("Boot: boot screen %u\n", style);
    if (style == BS_XP) XpSplash();
    else if (style == BS_CLASSIC) ClassicSplash();
    else ModernSplash(style);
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

/* F8 "Show boot messages": the messages are the boot screen; this only answers "stopped" */
static VOID BootLogSplashThread(PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
    while (SplashRunning) KeSleepMs(50);
    KeSetEvent(&SplashStopped, 0, FALSE);
}

VOID ApxwStartSplash(VOID)
{
    SplashRunning = TRUE;
    SplashStartTick = KeQueryTickCount();
    KeInitializeEvent(&SplashStopped, NotificationEvent, FALSE);
    BOOLEAN setup = KeHasBootOption("/BOOTMEDIA=CD");          /* the disc starts into Setup */
    if (setup) strcpy(SplashText, "Starting ApexOS Setup");
    PsCreateSystemThread(NULL, KeHasBootOption("/BOOTLOG") ? BootLogSplashThread : setup ? SetupSplashThread : SplashThread,
                         NULL, 13, "Splash");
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
    ApxwSplashStatus(KeHasBootOption("/BOOTMEDIA=CD") ? "Starting Setup..." : "Preparing your desktop...");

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

    if (!KeHasBootOption("/BOOTMEDIA=CD")) {
        StartupDiskCheck();
        ShRestoreAtStart(RestoreStatus);       /* System Restore asked to put a restore point back (Milestone 27) */
        ShCrashReportAtStart();                /* the last stop's crash record */
    }

    ULONGLONG elapsed = KeQueryTickCount() - SplashStartTick;
    if (elapsed < 3400) KeSleepMs((ULONG)(3400 - elapsed));      /* let the animation finish */
    { extern BOOLEAN KdBootLogOn; KdBootLogOn = FALSE; }         /* the desktop takes the screen */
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
