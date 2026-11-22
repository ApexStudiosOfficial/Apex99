/*
 * drvprops.c - "Local Disk (C:) Properties": the drive's label, type, file
 * system, used and free space in bytes, and the familiar 3D pie chart.
 * Opened from Computer (right-click a drive > Properties, or Alt+Enter).
 */
#include "shell.h"

#define CLIENT_W    380
#define CLIENT_H    470
#define PIE_RX      78
#define PIE_RY      40
#define PIE_DEPTH   16

SHWINDOW DrivePropsWindow;

enum { EL_OK = EL_FIRST, EL_CANCEL, EL_TAB };

static struct {
    WCHAR Letter;
    BOOLEAN Cd, Present;
    CHAR Label[40], Fs[16], Title[64];
    ULONGLONG Total, Free;
    PSURFACE Pie;
} Dp;

static const ULONG UsedTop = RGB(58, 132, 230), UsedSide = RGB(26, 78, 160);
static const ULONG FreeTop = RGB(222, 70, 210), FreeSide = RGB(140, 26, 130);

/* "12,345,678" */
static VOID FormatBytes(PCHAR Out, ULONG Size, ULONGLONG v)
{
    CHAR rev[32];
    ULONG n = 0, digits = 0;
    do {
        if (digits && digits % 3 == 0) rev[n++] = ',';
        rev[n++] = (CHAR)('0' + v % 10);
        v /= 10;
        digits++;
    } while (v && n < sizeof(rev) - 2);
    ULONG i = 0;
    while (n && i + 1 < Size) Out[i++] = rev[--n];
    Out[i] = 0;
}

/* is (px, py) (circle space, y down) inside the slice that starts at 3 o'clock and runs clockwise for Frac/1024 of a turn? */
static BOOLEAN InSlice(LONGLONG px, LONGLONG py, LONG Frac, LONGLONG bx, LONGLONG by)
{
    if (Frac >= 1024) return TRUE;
    if (Frac <= 0) return FALSE;
    if (Frac <= 512) return py >= 0 && px * by - py * bx >= 0;
    return !(py < 0 && bx * py - by * px > 0);
}

/* draws the pie into its own surface (white background), anti-aliased with 4x4 samples */
static VOID RenderPie(VOID)
{
    LONG W = 2 * PIE_RX + 8, H = 2 * PIE_RY + PIE_DEPTH + 8;
    if (!Dp.Pie) Dp.Pie = GdiCreateSurface(W, H);
    if (!Dp.Pie) return;
    PSURFACE s = Dp.Pie;
    GdiFillRect(s, MakeRect(0, 0, W, H), RGB(255, 255, 255));
    ULONGLONG used = Dp.Total > Dp.Free ? Dp.Total - Dp.Free : 0;
    LONG frac = Dp.Total ? (LONG)(used * 1024 / Dp.Total) : 0;
    if (Dp.Cd) frac = 1024;
    if (used && frac == 0) frac = 1;                     /* a sliver, so a nearly empty disk still shows its used part */
    LONGLONG bx = GdiCos(frac), by = GdiSin(frac);
    LONG cx = W / 2, cy0 = 4 + PIE_RY;
    const LONG S = 4;                                    /* subsamples per axis */
    LONGLONG rx = PIE_RX * S, ry = PIE_RY * S;
    for (LONG layer = PIE_DEPTH; layer >= 0; layer--) {
        LONG cy = cy0 + layer;
        BOOLEAN top = layer == 0;
        for (LONG y = cy - PIE_RY - 1; y <= cy + PIE_RY + 1; y++) {
            if (y < 0 || y >= H) continue;
            for (LONG x = cx - PIE_RX - 1; x <= cx + PIE_RX + 1; x++) {
                ULONG inside = 0, usedN = 0;
                for (LONG sy = 0; sy < S; sy++)
                    for (LONG sx = 0; sx < S; sx++) {
                        LONGLONG dx = (x - cx) * S + sx - S / 2 + 1, dy = (y - cy) * S + sy - S / 2 + 1;
                        if (dx * dx * ry * ry + dy * dy * rx * rx > rx * rx * ry * ry) continue;
                        inside++;
                        if (InSlice(dx * ry, dy * rx, frac, bx, by)) usedN++;
                    }
                if (!inside) continue;
                ULONG cu, cf;
                if (top) {
                    /* a soft highlight towards the top of the face */
                    ULONG lift = (ULONG)CLAMP(120 - (y - (cy - PIE_RY)) * 120 / (2 * PIE_RY), 0, 120);
                    cu = ShMix(UsedTop, RGB(255, 255, 255), lift / 3);
                    cf = ShMix(FreeTop, RGB(255, 255, 255), lift / 3);
                } else {
                    ULONG shade = (ULONG)layer * 60 / PIE_DEPTH;
                    cu = ShMix(UsedSide, RGB(0, 0, 0), shade);
                    cf = ShMix(FreeSide, RGB(0, 0, 0), shade);
                }
                ULONG n = (ULONG)(S * S);
                ULONG col = usedN == inside ? cu : usedN == 0 ? cf : ShMix(cf, cu, usedN * 255 / inside);
                PULONG px = &s->Bits[y * s->Stride + x];
                *px = ShMix(*px, col, inside * 255 / n);
            }
        }
    }
    /* a thin rim where the top face meets the side */
    for (LONG x = cx - PIE_RX; x <= cx + PIE_RX; x++) {
        LONGLONG dx = x - cx;
        LONGLONG yy = 0;
        while ((yy + 1) * (yy + 1) * PIE_RX * PIE_RX + dx * dx * PIE_RY * PIE_RY <= (LONGLONG)PIE_RX * PIE_RX * PIE_RY * PIE_RY) yy++;
        LONG y = cy0 + (LONG)yy;
        if (y >= 0 && y < H) {
            PULONG px = &s->Bits[y * s->Stride + x];
            *px = ShMix(*px, RGB(255, 255, 255), 70);
        }
    }
}

static VOID Load(WCHAR Letter)
{
    memset(Dp.Label, 0, sizeof(Dp.Label));
    Dp.Letter = Letter;
    Dp.Present = FALSE;
    Dp.Total = Dp.Free = 0;
    Dp.Fs[0] = 0;
    Dp.Cd = FALSE;
    WCHAR root[] = L"X:\\";
    root[0] = Letter;
    HANDLE h;
    if (NT_SUCCESS(ZwOpenFile(&h, root, FILE_DIRECTORY_FILE))) {
        Dp.Present = TRUE;
        FILE_FS_SIZE_INFORMATION si;
        FILE_FS_VOLUME_INFORMATION vi;
        FILE_FS_ATTRIBUTE_INFORMATION ai;
        if (NT_SUCCESS(ZwQueryVolumeInformationFile(h, &si, sizeof(si), FileFsSizeInformation))) {
            ULONGLONG cl = (ULONGLONG)si.SectorsPerAllocationUnit * si.BytesPerSector;
            Dp.Total = si.TotalAllocationUnits.QuadPart * cl;
            Dp.Free = si.AvailableAllocationUnits.QuadPart * cl;
        }
        if (NT_SUCCESS(ZwQueryVolumeInformationFile(h, &vi, sizeof(vi), FileFsVolumeInformation)))
            ShUtf16ToUtf8(Dp.Label, sizeof(Dp.Label), vi.VolumeLabel, vi.VolumeLabelLength / 2);
        if (NT_SUCCESS(ZwQueryVolumeInformationFile(h, &ai, sizeof(ai), FileFsAttributeInformation))) {
            ShUtf16ToUtf8(Dp.Fs, sizeof(Dp.Fs), ai.FileSystemName, ai.FileSystemNameLength / 2);
            Dp.Cd = (ai.FileSystemAttributes & FILE_READ_ONLY_VOLUME) != 0;
        }
        ZwClose(h);
    }
    if (Dp.Cd) Dp.Free = 0;                              /* a disc is always full */
    _snprintf(Dp.Title, sizeof(Dp.Title), "%s (%c:) Properties", Dp.Cd ? (Dp.Label[0] ? Dp.Label : "CD Drive")
              : (Dp.Label[0] ? Dp.Label : "Local Disk"), (CHAR)Letter);
    DrivePropsWindow.Title = Dp.Title;
    RenderPie();
}

/* ------------------------------------------------------------ painting */
static RECT ButtonRect(RECT c, int Id) { return MakeRect(c.right - 12 - (EL_CANCEL - Id + 1) * 88 + 4, c.bottom - 38, 80, 26); }
static RECT PanelRect(RECT c) { return (RECT){ c.left + 10, c.top + 34, c.right - 10, c.bottom - 50 }; }

static VOID Separator(PSURFACE s, RECT p, LONG y)
{
    GdiFillRect(s, MakeRect(p.left + 12, y, p.right - p.left - 24, 1), RGB(214, 214, 214));
}

static VOID SpaceRow(PSURFACE s, RECT p, LONG y, ULONG Swatch, PCSTR Label, ULONGLONG Bytes)
{
    CHAR b[48], h[32];
    LONG x = p.left + 14;
    if (Swatch) {
        RECT sw = MakeRect(x, y - 11, 14, 14);
        GdiGradientRect(s, sw, ShMix(Swatch, RGB(255, 255, 255), 60), Swatch);
        GdiRoundFrame(s, sw, 1, ShMix(Swatch, RGB(0, 0, 0), 90));
    }
    FontDraw(s, Apxw.FontUi, x + 22, y, Label, RGB(20, 20, 20));
    FormatBytes(b, sizeof(b) - 6, Bytes);
    strcat(b, " bytes");
    FontDraw(s, Apxw.FontUi, x + 112, y, b, RGB(20, 20, 20));
    ShFormatSize(h, sizeof(h), Bytes);
    FontDraw(s, Apxw.FontUi, p.right - 16 - FontMeasure(Apxw.FontUi, h), y, h, RGB(20, 20, 20));
}

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    GdiFillRect(s, c, RGB(240, 240, 240));
    /* a single "General" tab, like the Windows property sheet */
    RECT tab = MakeRect(c.left + 10, c.top + 10, 72, 25);
    GdiFillRect(s, tab, RGB(255, 255, 255));
    GdiRoundFrame(s, tab, 1, RGB(137, 140, 149));
    FontDraw(s, Apxw.FontUi, tab.left + 14, tab.top + 17, "General", RGB(20, 20, 20));
    RECT p = PanelRect(c);
    GdiFillRect(s, p, RGB(255, 255, 255));
    GdiRoundFrame(s, p, 1, RGB(137, 140, 149));
    GdiFillRect(s, MakeRect(tab.left + 1, p.top, tab.right - tab.left - 2, 1), RGB(255, 255, 255));

    LONG x = p.left + 14, y = p.top + 14;
    GdiDrawImageScaled(s, Dp.Cd ? ShIcons.Cd : ShIcons.Hdd, MakeRect(x, y, 32, 32), 255);
    RECT name = MakeRect(x + 98, y + 4, p.right - x - 112, 24);
    GdiFillRect(s, name, RGB(255, 255, 255));
    GdiRoundFrame(s, name, 1, RGB(171, 173, 179));
    FontDrawFit(s, Apxw.FontUi, name.left + 5, name.top + 17, Dp.Label[0] ? Dp.Label : (Dp.Cd ? "CD Drive" : "Local Disk"),
                RGB(20, 20, 20), name.right - name.left - 10);
    y += 46;
    Separator(s, p, y);
    y += 24;
    FontDraw(s, Apxw.FontUi, x, y, "Type:", RGB(20, 20, 20));
    FontDraw(s, Apxw.FontUi, x + 112, y, Dp.Cd ? "CD Drive" : "Local Disk", RGB(20, 20, 20));
    y += 22;
    FontDraw(s, Apxw.FontUi, x, y, "File system:", RGB(20, 20, 20));
    FontDraw(s, Apxw.FontUi, x + 112, y, Dp.Fs[0] ? Dp.Fs : "Unknown", RGB(20, 20, 20));
    y += 14;
    Separator(s, p, y);
    y += 24;
    ULONGLONG used = Dp.Total > Dp.Free ? Dp.Total - Dp.Free : 0;
    SpaceRow(s, p, y, UsedTop, "Used space:", used);
    y += 24;
    SpaceRow(s, p, y, FreeTop, "Free space:", Dp.Free);
    y += 14;
    Separator(s, p, y);
    y += 24;
    SpaceRow(s, p, y, 0, "Capacity:", Dp.Total);
    y += 14;
    if (Dp.Pie) GdiBlit(s, (p.left + p.right) / 2 - Dp.Pie->Width / 2, y, Dp.Pie);
    y += Dp.Pie ? Dp.Pie->Height + 18 : 120;
    CHAR b[32];
    _snprintf(b, sizeof(b), "Drive %c:", (CHAR)Dp.Letter);
    FontDraw(s, Apxw.FontUi, (p.left + p.right) / 2 - FontMeasure(Apxw.FontUi, b) / 2, y, b, RGB(20, 20, 20));
    if (!Dp.Present)
        FontDraw(s, Apxw.FontUi, x, y + 24, "The drive isn't available right now.", RGB(170, 40, 30));
    else if (!Dp.Cd && Dp.Total && Dp.Free * 10 < Dp.Total)
        FontDrawFit(s, Apxw.FontUi, x, y + 22, "This drive is running out of space.", RGB(170, 40, 30), p.right - x - 14);

    ShDrawButton(s, ButtonRect(c, EL_OK), "OK", w->Hot == EL_OK, w->Pressed == EL_OK);
    ShDrawButton(s, ButtonRect(c, EL_CANCEL), "Cancel", w->Hot == EL_CANCEL, w->Pressed == EL_CANCEL);
}

static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    for (int id = EL_OK; id <= EL_CANCEL; id++) { RECT r = ButtonRect(c, id); if (PtInRect(&r, x, y)) return id; }
    return 0;
}

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl);
    if (id == EL_OK || id == EL_CANCEL) ShCloseWindow(w);
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Code == 0x1C || (k->Code == 0x01 && !k->E0)) ShCloseWindow(w);
}

VOID ShShowDriveProperties(WCHAR Letter)
{
    Load(RtlUpcaseUnicodeChar(Letter));
    PSHWINDOW w = &DrivePropsWindow;
    if (!w->Open) {
        RECT wa = ShWorkArea();
        LONG ww = CLIENT_W + 2 * FRAME, hh = CLIENT_H + TITLE_H + FRAME;
        w->Rect = MakeRect((wa.right - ww) / 2 + 60, MAX(0, (wa.bottom - hh) / 2), ww, hh);
    }
    ShOpenWindow(w);
    ShInvalidateWindow(w);
}

VOID DrivePropsInitialize(VOID)
{
    SHWINDOW *w = &DrivePropsWindow;
    w->Title = "Properties";
    w->Icon = ShIcons.Hdd16;
    w->Rect = MakeRect(320, 80, CLIENT_W + 2 * FRAME, CLIENT_H + TITLE_H + FRAME);
    w->FixedSize = TRUE;
    w->Paint = Paint;
    w->HitTest = HitTest;
    w->Click = Click;
    w->Key = Key;
}
