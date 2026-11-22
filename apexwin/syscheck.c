/*
 * syscheck.c - "System Information": the computer's hardware and one status
 * line per feature, so a part that isn't working is easy to spot.
 *
 *   green  working        amber  needs setup
 *   gray   turned off     red    not found / failed
 */
#include "shell.h"

#define DOT_OK      RGB(46, 180, 90)
#define DOT_WARN    RGB(232, 162, 30)
#define DOT_OFF     RGB(150, 158, 168)
#define DOT_BAD     RGB(212, 62, 50)

SHWINDOW SysCheckWindow;

static struct {
    AUD_DEVICE_INFO Aud;
    APX_MOUSE_ATTRIBUTES Mouse;
    STORAGE_DEVICE_SUMMARY Storage[8];
    ULONG StorageCount;
    struct { BOOLEAN Present; CHAR Label[40]; CHAR Fs[12]; ULONGLONG Free, Total; } Vol[2];   /* C:, D: */
} St;

static PDEVICE_OBJECT MouDev;

static VOID QueryVolume(WCHAR Letter, int Slot)
{
    WCHAR root[] = L"X:\\";
    root[0] = Letter;
    HANDLE h;
    memset(&St.Vol[Slot], 0, sizeof(St.Vol[Slot]));
    if (!NT_SUCCESS(ZwOpenFile(&h, root, FILE_DIRECTORY_FILE))) return;
    FILE_FS_SIZE_INFORMATION si;
    FILE_FS_VOLUME_INFORMATION vi;
    FILE_FS_ATTRIBUTE_INFORMATION ai;
    if (NT_SUCCESS(ZwQueryVolumeInformationFile(h, &si, sizeof(si), FileFsSizeInformation))) {
        ULONGLONG cl = (ULONGLONG)si.SectorsPerAllocationUnit * si.BytesPerSector;
        St.Vol[Slot].Total = si.TotalAllocationUnits.QuadPart * cl;
        St.Vol[Slot].Free = si.AvailableAllocationUnits.QuadPart * cl;
    }
    if (NT_SUCCESS(ZwQueryVolumeInformationFile(h, &vi, sizeof(vi), FileFsVolumeInformation)))
        ShUtf16ToUtf8(St.Vol[Slot].Label, sizeof(St.Vol[Slot].Label), vi.VolumeLabel, vi.VolumeLabelLength / 2);
    if (NT_SUCCESS(ZwQueryVolumeInformationFile(h, &ai, sizeof(ai), FileFsAttributeInformation)))
        ShUtf16ToUtf8(St.Vol[Slot].Fs, sizeof(St.Vol[Slot].Fs), ai.FileSystemName, ai.FileSystemNameLength / 2);
    St.Vol[Slot].Present = TRUE;
    ZwClose(h);
}

static VOID Refresh(VOID)
{
    if (Apxw.WaveDevice)
        IoSyncDeviceControl(Apxw.WaveDevice, IOCTL_AUD_QUERY_INFO, NULL, 0, &St.Aud, sizeof(St.Aud), NULL);
    if (MouDev)
        IoSyncDeviceControl(MouDev, IOCTL_MOUSE_QUERY_ATTRIBUTES, NULL, 0, &St.Mouse, sizeof(St.Mouse), NULL);
    St.StorageCount = KeHasBootOption("/NODISK") ? 0 : IoQueryStorageDevices(St.Storage, 8);
    QueryVolume('C', 0);
    QueryVolume('D', 1);
}

static VOID FeatureRow(PSURFACE s, LONG x, LONG y, LONG maxw, PCSTR Label, ULONG Dot, PCSTR Text)
{
    FontDraw(s, Apxw.FontUi, x, y, Label, RGB(96, 110, 126));
    ShDrawStatusDot(s, x + 96, y - 10, Dot);
    FontDrawFit(s, Apxw.FontUi, x + 114, y, Text, Dot == DOT_OFF ? RGB(120, 128, 138) : RGB(24, 32, 44), maxw - 114);
}

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    LONG x = c.left + 16, y = c.top + 14, maxw = c.right - c.left - 32;
    CHAR b[192], t1[32], t2[32];
    GdiDrawImage(s, Apxw.Orb, x, y, 255);
    FontDraw(s, Apxw.FontUiBold, x + 52, y + 17, ShEditionName(), ShColors.Heading);
    PCSTR mode = KeHasBootOption("/SAFEMODE") ? "Safe Mode" : KeHasBootOption("/NOSOUND") ? "started without sound"
               : KeHasBootOption("/NODISK") ? "started without disks"
               : KeHasBootOption("/NOMOUSEINTEGRATION") ? "started without mouse integration" : "normal start";
    _snprintf(b, sizeof(b), "Version %u.%u, build %u, %u-bit  \xC2\xB7  %s  \xC2\xB7  %s", APEX_VERSION_MAJOR, APEX_VERSION_MINOR,
              NtBuildNumber, APEX_BITS, KeHasBootOption("/BOOTMEDIA=HDD") ? "installed on C:" : "running from the disc", mode);
    FontDraw(s, Apxw.FontUi, x + 52, y + 35, b, RGB(96, 110, 126));
    y += 54;
    GdiFillRect(s, MakeRect(x, y, maxw, 1), RGB(200, 214, 228));
    y += 22;

    FontDraw(s, Apxw.FontUi, x, y, "Processor", RGB(96, 110, 126));
    FontDrawFit(s, Apxw.FontUi, x + 96, y, KeProcessorInfo.BrandString, RGB(24, 32, 44), maxw - 96);
    y += 21;
    _snprintf(b, sizeof(b), "%u MB installed  \xC2\xB7  %u MB free", MmStatistics.InstalledMegabytes,
              MmStatistics.FreePages / 256);
    FontDraw(s, Apxw.FontUi, x, y, "Memory", RGB(96, 110, 126));
    FontDraw(s, Apxw.FontUi, x + 96, y, b, RGB(24, 32, 44));
    y += 21;
    ULONG secs = (ULONG)(ShTicks() / 1000);
    _snprintf(b, sizeof(b), "%u:%02u:%02u  \xC2\xB7  %u kernel threads", secs / 3600, (secs / 60) % 60, secs % 60,
              KeEnumerateThreads(NULL, 0));
    FontDraw(s, Apxw.FontUi, x, y, "Uptime", RGB(96, 110, 126));
    FontDraw(s, Apxw.FontUi, x + 96, y, b, RGB(24, 32, 44));
    y += 30;

    FontDraw(s, Apxw.FontUiBold, x, y, "Features", ShColors.Heading);
    y += 24;
    _snprintf(b, sizeof(b), "%u \xC3\x97 %u, %u-bit  \xC2\xB7  %s", Apxw.Video.Width, Apxw.Video.Height,
              Apxw.Video.BitsPerPixel, Apxw.Video.AdapterName);
    FeatureRow(s, x, y, maxw, "Display", DOT_OK, b);
    y += 21;
    _snprintf(b, sizeof(b), "PS/2 keyboard  \xC2\xB7  last key: %s", ShLastKey);
    FeatureRow(s, x, y, maxw, "Keyboard", DOT_OK, b);
    y += 21;
    if (St.Mouse.AbsoluteActive)
        _snprintf(b, sizeof(b), "Mouse integration  \xC2\xB7  %u clicks", ShClicks);
    else if (KeHasBootOption("/NOMOUSEINTEGRATION"))
        _snprintf(b, sizeof(b), "%s  \xC2\xB7  integration turned off  \xC2\xB7  %u clicks", St.Mouse.PortName, ShClicks);
    else
        _snprintf(b, sizeof(b), "%s  \xC2\xB7  %u clicks", St.Mouse.PortName, ShClicks);
    FeatureRow(s, x, y, maxw, "Mouse", strcmp(St.Mouse.PortName, "none") ? DOT_OK : DOT_BAD, b);
    y += 21;
    if (KeHasBootOption("/NOSOUND"))
        FeatureRow(s, x, y, maxw, "Sound", DOT_OFF, "Turned off by the boot menu option");
    else if (St.Aud.Present) {
        _snprintf(b, sizeof(b), "%s  \xC2\xB7  %u Hz  \xC2\xB7  %u playing", St.Aud.HardwareName, St.Aud.SampleRate,
                  St.Aud.ActiveVoices);
        FeatureRow(s, x, y, maxw, "Sound", DOT_OK, b);
    } else
        FeatureRow(s, x, y, maxw, "Sound", DOT_BAD, "No supported sound card (ICH AC97 or Sound Blaster 16)");
    y += 21;

    /* storage */
    STORAGE_DEVICE_SUMMARY *disk = NULL, *cd = NULL;
    for (ULONG i = 0; i < St.StorageCount; i++) {
        if (!disk && St.Storage[i].Type == FILE_DEVICE_DISK) disk = &St.Storage[i];
        if (!cd && St.Storage[i].Type == FILE_DEVICE_CD_ROM) cd = &St.Storage[i];
    }
    if (KeHasBootOption("/NODISK"))
        FeatureRow(s, x, y, maxw, "Hard disk", DOT_OFF, "Turned off by the boot menu option");
    else if (!disk)
        FeatureRow(s, x, y, maxw, "Hard disk", DOT_BAD, "None found (ApexOS supports IDE hard disks)");
    else if (!disk->Initialized || !St.Vol[0].Present) {
        ShFormatSize(t1, sizeof(t1), disk->SizeBytes);
        _snprintf(b, sizeof(b), "%s  \xC2\xB7  %s  \xC2\xB7  not set up yet (open Computer)", disk->Model, t1);
        FeatureRow(s, x, y, maxw, "Hard disk", DOT_WARN, b);
    } else {
        ShFormatSize(t1, sizeof(t1), St.Vol[0].Free);
        ShFormatSize(t2, sizeof(t2), St.Vol[0].Total);
        _snprintf(b, sizeof(b), "C: %s  \xC2\xB7  %s free of %s  \xC2\xB7  %s", St.Vol[0].Fs, t1, t2, disk->Model);
        FeatureRow(s, x, y, maxw, "Hard disk", DOT_OK, b);
    }
    y += 21;
    if (KeHasBootOption("/NODISK"))
        FeatureRow(s, x, y, maxw, "CD drive", DOT_OFF, "Turned off by the boot menu option");
    else if (!cd)
        FeatureRow(s, x, y, maxw, "CD drive", DOT_BAD, "None found");
    else if (!St.Vol[1].Present)
        FeatureRow(s, x, y, maxw, "CD drive", DOT_WARN, "No readable disc");
    else {
        _snprintf(b, sizeof(b), "D: %s  \xC2\xB7  \"%s\"  \xC2\xB7  %s", St.Vol[1].Fs, St.Vol[1].Label, cd->Model);
        FeatureRow(s, x, y, maxw, "CD drive", DOT_OK, b);
    }
    y += 21;
    _snprintf(b, sizeof(b), "%s  \xC2\xB7  glass %u%%%s  \xC2\xB7  %s", ShThemes[ShSettings.Theme].Name,
              ShSettings.Intensity, ShSettings.Transparency ? "" : ", opaque", ShSettingsStatus);
    FeatureRow(s, x, y, maxw, "Theme", Apxw.CursorWE ? DOT_OK : DOT_WARN, b);

}

static ULONGLONG LastRefresh;
static BOOLEAN KeyDirty;
static ULONGLONG LastKeyPaint;

VOID SysCheckNoteKey(VOID) { KeyDirty = TRUE; }

static VOID Tick(PSHWINDOW w)
{
    ULONGLONG now = ShTicks();
    if (KeyDirty && now - LastKeyPaint >= 250) {
        KeyDirty = FALSE;
        LastKeyPaint = now;
        if (!w->Minimized) ShInvalidate(ShClientRect(w));
    }
    if (now - LastRefresh >= 1000) {
        LastRefresh = now;
        Refresh();
        if (!w->Minimized) ShInvalidate(ShClientRect(w));      /* the frame doesn't change */
    }
}

VOID SysCheckInitialize(VOID)
{
    IoGetDeviceObjectPointer(L"\\Device\\PointerClass0", &MouDev);
    strcpy(St.Mouse.PortName, "none");
    SHWINDOW *w = &SysCheckWindow;
    w->Title = "System Information";
    w->Icon = Apxw.Orb;
    w->Rect = MakeRect(170, 120, 600, 420);
    w->MinW = 520;
    w->MinH = 420;
    w->Paint = Paint;
    w->Tick = Tick;
    Refresh();
}
