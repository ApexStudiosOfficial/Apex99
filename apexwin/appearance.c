/*
 * appearance.c - your own colours and desktop background, on top of the
 * themes: the "Desktop Background" and "Window Color" applets.
 *
 *   Desktop Background  a theme wallpaper, a solid colour, or any picture (BMP, PNG, JPG, GIF)
 *                       on a drive, shown Fill / Fit / Stretch / Tile / Center
 *   Window Color        16 colours or any colour from the mixer (hue,
 *                       saturation, brightness) for the glass, taskbar and
 *                       Start menu, plus intensity and transparency
 *
 * Both apply as you click, like Windows 7; Cancel puts things back. Picking a
 * theme in Personalize resets both to the theme's own.
 */
#include "shell.h"

#ifndef ABS
#define ABS(x) ((x) < 0 ? -(x) : (x))
#endif

SH_APPEARANCE ShAppearance = { FALSE, RGB(40, 160, 230), WS_THEME, 0, L"", RGB(26, 72, 128), WP_FILL };

const PCSTR ShWallPositions[5] = { "Fill", "Fit", "Stretch", "Tile", "Center" };

/* ------------------------------------------------------------ colour helpers */
VOID ShRgbToHsv(ULONG c, PULONG H, PULONG S, PULONG V)
{
    LONG r = GetR(c), g = GetG(c), b = GetB(c);
    LONG mx = MAX(r, MAX(g, b)), mn = MIN(r, MIN(g, b)), d = mx - mn;
    *V = (ULONG)(mx * 100 / 255);
    *S = mx ? (ULONG)(d * 100 / mx) : 0;
    LONG h = 0;
    if (d) {
        if (mx == r) h = 60 * (g - b) / d;
        else if (mx == g) h = 120 + 60 * (b - r) / d;
        else h = 240 + 60 * (r - g) / d;
        if (h < 0) h += 360;
    }
    *H = (ULONG)h;
}

ULONG ShHsvToRgb(ULONG H, ULONG S, ULONG V)
{
    H %= 360;
    LONG v = (LONG)V * 255 / 100, s = (LONG)S;
    LONG c = v * s / 100, x = c * (60 - ABS((LONG)(H % 120) - 60)) / 60, m = v - c;
    LONG r, g, b;
    switch (H / 60) {
    case 0: r = c; g = x; b = 0; break;
    case 1: r = x; g = c; b = 0; break;
    case 2: r = 0; g = c; b = x; break;
    case 3: r = 0; g = x; b = c; break;
    case 4: r = x; g = 0; b = c; break;
    default: r = c; g = 0; b = x; break;
    }
    return RGB(r + m, g + m, b + m);
}

/* the theme-like set of colours that goes with a custom glass colour */
VOID ShCustomPalette(ULONG Tint, PULONG Accent, PULONG Taskbar)
{
    ULONG h, s, v;
    ShRgbToHsv(Tint, &h, &s, &v);
    *Accent = ShHsvToRgb(h, MAX(s, 30u), CLAMP(v, 55u, 85u));
    *Taskbar = ShHsvToRgb(h, MIN(s + 10, 100u), CLAMP(v / 4, 5u, 22u));
}

/* ------------------------------------------------------------ building the wallpaper */
static PSURFACE Solid(ULONG Color)
{
    PSURFACE s = GdiCreateSurface(Apxw.Width, Apxw.Height);
    if (s) GdiFillRect(s, MakeRect(0, 0, Apxw.Width, Apxw.Height), Color | 0xFF000000);
    return s;
}

/* a picture shown in one of the five ways; NULL when the file can't be read */
static PSURFACE FromPicture(PCWSTR Path, ULONG Pos, ULONG Back)
{
    PVOID data;
    ULONG size;
    if (!Path || !NT_SUCCESS(IoReadWholeFile(Path, &data, &size))) return NULL;
    LONG W = Apxw.Width, H = Apxw.Height, sw, sh;
    PSURFACE out = NULL;
    if (!ImgBitmapSize(data, size, &sw, &sh)) { ExFreePool(data); return NULL; }
    if ((Pos == WP_CENTER || Pos == WP_TILE) && (ULONGLONG)sw * sh > 4000000) Pos = WP_FILL;   /* too big to keep whole */
    if (Pos == WP_STRETCH) out = ImgDecodeBitmapScaled(data, size, W, H);
    else {
        LONG tw, th;
        if (Pos == WP_CENTER || Pos == WP_TILE) { tw = sw; th = sh; }
        else if ((Pos == WP_FILL) == ((LONGLONG)W * sh > (LONGLONG)H * sw)) { tw = W; th = (LONG)((LONGLONG)sh * W / sw); }
        else { th = H; tw = (LONG)((LONGLONG)sw * H / sh); }
        tw = MAX(tw, 1);
        th = MAX(th, 1);
        PSURFACE pic = ImgDecodeBitmapScaled(data, size, tw, th);
        out = Solid(Back);
        if (pic && out) {
            GdiSetClip(out, NULL);
            if (Pos == WP_TILE)
                for (LONG y = 0; y < H; y += th) for (LONG x = 0; x < W; x += tw) GdiBlit(out, x, y, pic);
            else GdiBlit(out, (W - tw) / 2, (H - th) / 2, pic);       /* Fill crops, Fit and Center leave bars */
        }
        if (pic) GdiFreeSurface(pic);
        if (!pic && out) { GdiFreeSurface(out); out = NULL; }
    }
    ExFreePool(data);
    return out;
}

PSURFACE ShBuildWallpaper(VOID)
{
    SH_APPEARANCE *a = &ShAppearance;
    switch (a->WallSource) {
    case WS_COLOR: return Solid(a->WallColor);
    case WS_BUILTIN: if (a->WallIndex < SH_THEME_COUNT && ShThemes[a->WallIndex].Wallpaper) return FromPicture(ShThemes[a->WallIndex].Wallpaper, a->WallPos, a->WallColor); break;
    case WS_FILE: return FromPicture(a->WallPath, a->WallPos, a->WallColor);
    default: break;
    }
    return NULL;                                /* the theme's own */
}

/* ------------------------------------------------------------ settings */
static ULONG ParseHex(PCSTR v)
{
    ULONG x = 0;
    for (; *v; v++) {
        CHAR c = *v;
        if (c >= '0' && c <= '9') x = x * 16 + (c - '0');
        else if (c >= 'a' && c <= 'f') x = x * 16 + (c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') x = x * 16 + (c - 'A' + 10);
        else break;
    }
    return x & 0xFFFFFF;
}

BOOLEAN ShAppearanceSetting(PCSTR Key, PCSTR Value)
{
    ULONG v = 0;
    for (PCSTR q = Value; *q >= '0' && *q <= '9'; q++) v = v * 10 + (*q - '0');
    SH_APPEARANCE *a = &ShAppearance;
    if (!_stricmp(Key, "CustomColor")) a->CustomColor = v != 0;
    else if (!_stricmp(Key, "Color")) a->Color = ParseHex(Value);
    else if (!_stricmp(Key, "Background")) a->WallSource = MIN(v, (ULONG)WS_COLOR);
    else if (!_stricmp(Key, "BackgroundPicture")) a->WallIndex = MIN(v, (ULONG)SH_THEME_COUNT - 1);
    else if (!_stricmp(Key, "BackgroundFile")) {
        ULONG n = 0;
        const UCHAR *s = (const UCHAR *)Value;
        while (*s && n + 1 < ARRAYSIZE(a->WallPath)) {     /* UTF-8 -> UTF-16 (BMP code points) */
            ULONG c = *s++;
            if (c >= 0xC0 && c < 0xE0 && *s) c = ((c & 0x1F) << 6) | (*s++ & 0x3F);
            else if (c >= 0xE0 && s[0] && s[1]) { c = ((c & 0x0F) << 12) | ((s[0] & 0x3F) << 6) | (s[1] & 0x3F); s += 2; }
            a->WallPath[n++] = (WCHAR)c;
        }
        a->WallPath[n] = 0;
    }
    else if (!_stricmp(Key, "BackgroundColor")) a->WallColor = ParseHex(Value);
    else if (!_stricmp(Key, "PicturePosition")) a->WallPos = MIN(v, (ULONG)WP_CENTER);
    else return FALSE;
    return TRUE;
}

ULONG ShAppearanceWriteSettings(PCHAR Out, ULONG Size)
{
    SH_APPEARANCE *a = &ShAppearance;
    CHAR path[300];
    ShUtf16ToUtf8(path, sizeof(path), a->WallPath, (ULONG)wcslen(a->WallPath));
    return (ULONG)_snprintf(Out, Size, "[Appearance]\r\nCustomColor=%u\r\nColor=%06X\r\nBackground=%u\r\nBackgroundPicture=%u\r\n"
                            "BackgroundFile=%s\r\nBackgroundColor=%06X\r\nPicturePosition=%u\r\n",
                            a->CustomColor ? 1 : 0, a->Color & 0xFFFFFF, a->WallSource, a->WallIndex, path,
                            a->WallColor & 0xFFFFFF, a->WallPos);
}

/* ================================================================ Desktop Background */
SHWINDOW BackgroundWindow;

enum { BG_THUMB = EL_FIRST, BG_COLOR = 60, BG_BROWSE = 80, BG_POS, BG_SAVE, BG_CANCEL, CMD_POS = 100 };

#define THUMB_W     76
#define THUMB_H     57
#define PICTURES    SH_WALL_PICTURES        /* the themes that have a wallpaper picture */
#define SWATCHES    12

static const ULONG SolidColors[SWATCHES] = {
    RGB(26, 72, 128), RGB(10, 30, 60), RGB(0, 110, 120), RGB(40, 110, 50), RGB(120, 150, 40), RGB(200, 150, 30),
    RGB(170, 70, 30), RGB(150, 30, 60), RGB(90, 40, 120), RGB(60, 60, 70), RGB(130, 130, 140), RGB(0, 0, 0),
};

static PAPXIMAGE Thumbs[SH_THEME_COUNT];
/* the edition's own wallpaper (Milestone 22, like Windows XP's logo background): after the theme pictures */
static const WCHAR EdWall[] = L"\\SystemRoot\\WEB\\EDITION.JPG";
static PAPXIMAGE EdThumb;
static BOOLEAN EdTried, EdHave;
#define BG_EDITION (BG_THUMB + PICTURES)
static BOOLEAN EdSelected(VOID) { return ShAppearance.WallSource == WS_FILE && !_wcsicmp(ShAppearance.WallPath, EdWall); }
static SH_APPEARANCE SavedLook;
static ULONG SavedTheme;
static BOOLEAN Changed;

VOID ShApplyAppearance(BOOLEAN Background);         /* shell.c */

static RECT BgThumbRect(RECT c, ULONG i) { return MakeRect(c.left + 24 + (i % 7) * (THUMB_W + 8), c.top + 84 + (i / 7) * 92, THUMB_W, THUMB_H); }
static RECT BgSwatchRect(RECT c, ULONG i) { return MakeRect(c.left + 24 + i * 46, c.top + 306, 38, 38); }
static RECT BgBrowseRect(RECT c) { return MakeRect(c.left + 24, c.top + 388, 110, 28); }
static RECT BgPosRect(RECT c) { return MakeRect(c.left + 150, c.top + 458, 160, 26); }
static RECT BgButton(RECT c, int Id) { return MakeRect(c.right - 12 - (BG_CANCEL - Id + 1) * 112 + 4, c.bottom - 38, 104, 26); }

static VOID LoadThumbs(VOID)
{
    if (!EdTried) {
        EdTried = TRUE;
        HANDLE h;
        if (NT_SUCCESS(ZwOpenFile(&h, EdWall, FILE_NON_DIRECTORY_FILE))) { EdHave = TRUE; ZwClose(h); }
        PVOID d;
        ULONG n;
        if (NT_SUCCESS(IoReadWholeFile(L"\\SystemRoot\\WEB\\EDTHUMB.AIM", &d, &n)) && !(EdThumb = ImgFromBuffer(d, n))) ExFreePool(d);
    }
    for (ULONG i = 0; i < SH_THEME_COUNT; i++) {
        if (Thumbs[i]) continue;
        PVOID data;
        ULONG size;
        if (ShThemes[i].Thumbnail && NT_SUCCESS(IoReadWholeFile(ShThemes[i].Thumbnail, &data, &size))) {
            Thumbs[i] = ImgFromBuffer(data, size);
            if (!Thumbs[i]) ExFreePool(data);
        }
    }
}

static BOOLEAN ThumbSelected(ULONG i)
{
    i = ShWallPictureTheme(i);
    return (ShAppearance.WallSource == WS_BUILTIN && ShAppearance.WallIndex == i) ||
           (ShAppearance.WallSource == WS_THEME && ShSettings.Theme == i);
}

static VOID SectionTitle(PSURFACE s, RECT c, LONG y, PCSTR Text)
{
    FontDraw(s, Apxw.FontUiBold, c.left + 24, y, Text, RGB(40, 52, 68));
    LONG w = FontMeasure(Apxw.FontUiBold, Text);
    GdiFillRect(s, MakeRect(c.left + 32 + w, y - 5, c.right - c.left - 56 - w, 1), RGB(214, 224, 236));
}

static VOID PaintBg(PSHWINDOW w, PSURFACE s, RECT c)
{
    LoadThumbs();
    FontDraw(s, Apxw.FontUiBold, c.left + 24, c.top + 28, "Choose your desktop background", ShColors.Heading);
    FontDraw(s, Apxw.FontUi, c.left + 24, c.top + 48, "Click a picture or a colour to use it. The desktop changes straight away.", RGB(96, 110, 126));
    SectionTitle(s, c, c.top + 76, "ApexOS Wallpapers");
    for (ULONG i = 0; i < PICTURES; i++) {
        RECT r = BgThumbRect(c, i);
        BOOLEAN sel = ThumbSelected(i);
        ULONG t = ShWallPictureTheme(i);
        if (sel || w->Hot == (int)(BG_THUMB + i)) ShDrawSelection(s, InflateRectR(r, 4), sel, w->Hot == (int)(BG_THUMB + i));
        if (Thumbs[t]) GdiDrawImageScaled(s, Thumbs[t], r, 255);
        else GdiFillRect(s, r, RGB(ShThemes[t].Accent[0], ShThemes[t].Accent[1], ShThemes[t].Accent[2]));
        GdiRoundFrame(s, r, 0, ARGB(120, 0, 0, 0));
        PCSTR nm = t == 5 ? "Fluent" : ShThemes[t].Name;
        LONG nw = FontMeasure(Apxw.FontSmall, nm);
        FontDrawFit(s, Apxw.FontSmall, r.left + MAX(0, (THUMB_W - nw) / 2), r.bottom + 14, nm, RGB(40, 52, 68), THUMB_W);
    }
    if (EdHave) {
        RECT r = BgThumbRect(c, PICTURES);
        BOOLEAN sel = EdSelected(), hot = w->Hot == BG_EDITION;
        if (sel || hot) ShDrawSelection(s, InflateRectR(r, 4), sel, hot);
        if (EdThumb) GdiDrawImageScaled(s, EdThumb, r, 255);
        else GdiFillRect(s, r, RGB(48, 110, 230));
        GdiRoundFrame(s, r, 0, ARGB(120, 0, 0, 0));
        PCSTR nm = ShEditionName();
        LONG nw = FontMeasure(Apxw.FontSmall, nm);
        FontDrawFit(s, Apxw.FontSmall, r.left + MAX(0, (THUMB_W - nw) / 2), r.bottom + 14, nm, RGB(40, 52, 68), THUMB_W);
    }
    SectionTitle(s, c, c.top + 298, "Solid Colors");
    for (ULONG i = 0; i < SWATCHES; i++) {
        RECT r = BgSwatchRect(c, i);
        BOOLEAN sel = ShAppearance.WallSource == WS_COLOR && (ShAppearance.WallColor & 0xFFFFFF) == (SolidColors[i] & 0xFFFFFF);
        if (sel || w->Hot == (int)(BG_COLOR + i)) ShDrawSelection(s, InflateRectR(r, 4), sel, w->Hot == (int)(BG_COLOR + i));
        GdiFillRect(s, r, SolidColors[i]);
        GdiRoundFrame(s, r, 0, ARGB(120, 0, 0, 0));
    }
    SectionTitle(s, c, c.top + 380, "Your Own Picture");
    ShDrawButton(s, BgBrowseRect(c), "Browse...", w->Hot == BG_BROWSE, w->Pressed == BG_BROWSE);
    CHAR b[300];
    if (ShAppearance.WallSource == WS_FILE && !EdSelected()) {
        ShUtf16ToUtf8(b, sizeof(b), ShAppearance.WallPath, (ULONG)wcslen(ShAppearance.WallPath));
        FontDrawFit(s, Apxw.FontUi, c.left + 146, c.top + 408, b, RGB(20, 70, 150), c.right - c.left - 170);
    } else {
        FontDrawFit(s, Apxw.FontUi, c.left + 146, c.top + 408, "Pick a picture (BMP, PNG, JPG or GIF) from any drive.", RGB(110, 120, 132),
                    c.right - c.left - 170);
    }
    BOOLEAN pic = ShAppearance.WallSource == WS_BUILTIN || ShAppearance.WallSource == WS_FILE;
    FontDraw(s, Apxw.FontUi, c.left + 24, c.top + 476, "Picture position:", pic ? RGB(20, 20, 20) : RGB(150, 150, 150));
    ShDrawCombo(s, BgPosRect(c), ShWallPositions[ShAppearance.WallPos], w->Hot == BG_POS && pic, pic);
    if (pic && (ShAppearance.WallPos == WP_FIT || ShAppearance.WallPos == WP_CENTER))
        FontDrawFit(s, Apxw.FontSmall, c.left + 326, c.top + 476, "The bars use the selected solid colour.", RGB(110, 120, 132),
                    c.right - c.left - 340);

    RECT f = { c.left, c.bottom - 50, c.right, c.bottom };
    GdiFillRect(s, f, RGB(240, 240, 240));
    GdiFillRect(s, MakeRect(f.left, f.top, f.right - f.left, 1), RGB(223, 223, 223));
    ShDrawButton(s, BgButton(c, BG_SAVE), "Save changes", w->Hot == BG_SAVE, w->Pressed == BG_SAVE);
    ShDrawButton(s, BgButton(c, BG_CANCEL), "Cancel", w->Hot == BG_CANCEL, w->Pressed == BG_CANCEL);
}

static int HitBg(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    RECT r;
    for (ULONG i = 0; i < PICTURES; i++) { r = BgThumbRect(c, i); if (PtInRect(&r, x, y)) return BG_THUMB + (int)i; }
    if (EdHave) { r = BgThumbRect(c, PICTURES); if (PtInRect(&r, x, y)) return BG_EDITION; }
    for (ULONG i = 0; i < SWATCHES; i++) { r = BgSwatchRect(c, i); if (PtInRect(&r, x, y)) return BG_COLOR + (int)i; }
    r = BgBrowseRect(c); if (PtInRect(&r, x, y)) return BG_BROWSE;
    r = BgPosRect(c); if (PtInRect(&r, x, y)) return BG_POS;
    for (int id = BG_SAVE; id <= BG_CANCEL; id++) { r = BgButton(c, id); if (PtInRect(&r, x, y)) return id; }
    return 0;
}

static VOID Restore(VOID)
{
    BOOLEAN themeChanged = ShSettings.Theme != SavedTheme;
    ShAppearance = SavedLook;
    if (themeChanged) ShSettings.Theme = SavedTheme;
    ShApplyAppearance(TRUE);
}

static VOID BrowseDone(PVOID Ctx, PCWSTR Path)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (!Path) return;
    PVOID data;
    ULONG size;
    LONG pw, ph;
    BOOLEAN ok = NT_SUCCESS(IoReadWholeFile(Path, &data, &size));
    if (ok) { ok = ImgBitmapSize(data, size, &pw, &ph); ExFreePool(data); }
    if (!ok) {
        ShErrorBox(&BackgroundWindow, "Desktop Background",
                   "ApexOS can't show this picture.\n\nPictures must be BMP, PNG, JPG or GIF files.");
        return;
    }
    wcsncpy(ShAppearance.WallPath, Path, ARRAYSIZE(ShAppearance.WallPath) - 1);
    ShAppearance.WallSource = WS_FILE;
    Changed = TRUE;
    ShApplyAppearance(TRUE);
    ShInvalidateWindow(&BackgroundWindow);
}

static VOID ClickBg(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl);
    RECT c = ShClientRect(w);
    if (id >= BG_THUMB && id < BG_THUMB + PICTURES) {
        ShAppearance.WallSource = WS_BUILTIN;
        ShAppearance.WallIndex = ShWallPictureTheme((ULONG)(id - BG_THUMB));
        Changed = TRUE;
        ShApplyAppearance(TRUE);
    } else if (id == BG_EDITION) {
        wcscpy(ShAppearance.WallPath, EdWall);
        ShAppearance.WallSource = WS_FILE;
        Changed = TRUE;
        ShApplyAppearance(TRUE);
    } else if (id >= BG_COLOR && id < BG_COLOR + SWATCHES) {
        ShAppearance.WallColor = SolidColors[id - BG_COLOR] & 0xFFFFFF;
        if (ShAppearance.WallSource != WS_FILE && ShAppearance.WallSource != WS_BUILTIN) ShAppearance.WallSource = WS_COLOR;
        else if (ShAppearance.WallPos != WP_FIT && ShAppearance.WallPos != WP_CENTER) ShAppearance.WallSource = WS_COLOR;
        Changed = TRUE;
        ShApplyAppearance(TRUE);
    } else if (id == BG_BROWSE) {
        ShFileDialog(w, FALSE, "Browse for a picture", ShAppearance.WallSource == WS_FILE ? NULL : L"C:\\", NULL, BrowseDone, NULL);
    } else if (id == BG_POS && (ShAppearance.WallSource == WS_BUILTIN || ShAppearance.WallSource == WS_FILE)) {
        SH_MENU_ITEM m[5];
        for (ULONG i = 0; i < 5; i++) m[i] = (SH_MENU_ITEM){ ShWallPositions[i], CMD_POS + (int)i, FALSE, ShAppearance.WallPos == i, .Radio = TRUE };
        RECT r = BgPosRect(c);
        ShShowPopupMenu(w, m, 5, r.left, r.bottom + 1);
    } else if (id == BG_SAVE) {
        ShSaveSettings();
        Changed = FALSE;
        ShCloseWindow(w);
        return;
    } else if (id == BG_CANCEL) {
        if (Changed) Restore();
        Changed = FALSE;
        ShCloseWindow(w);
        return;
    }
    ShInvalidateWindow(w);
}

static VOID MenuBg(PSHWINDOW w, int Cmd)
{
    if (Cmd >= CMD_POS && Cmd < CMD_POS + 5) {
        ShAppearance.WallPos = (ULONG)(Cmd - CMD_POS);
        Changed = TRUE;
        ShApplyAppearance(TRUE);
    }
    ShInvalidateWindow(w);
}

static BOOLEAN QueryCloseBg(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    if (Changed) Restore();                     /* closing with X = Cancel */
    Changed = FALSE;
    return TRUE;
}

static VOID KeyBg(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Code == 0x01 && !k->E0) ShRequestClose(w);
}

static VOID OpenedLook(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    SavedLook = ShAppearance;
    SavedTheme = ShSettings.Theme;
    Changed = FALSE;
}

/* ================================================================ Window Color */
SHWINDOW WindowColorWindow;

enum { WC_SWATCH = EL_FIRST, WC_TRANSP = 40, WC_INTENSITY, WC_HUE, WC_SAT, WC_BRI, WC_SAVE, WC_CANCEL };

#define COLORS  16
static const struct { PCSTR Name; ULONG Color; } Presets[COLORS] = {
    { "Theme", 0 }, { "Sky", RGB(40, 160, 230) }, { "Twilight", RGB(30, 60, 150) }, { "Sea", RGB(0, 130, 140) },
    { "Leaf", RGB(50, 150, 50) }, { "Lime", RGB(140, 200, 30) }, { "Sun", RGB(240, 200, 20) }, { "Pumpkin", RGB(240, 120, 20) },
    { "Blush", RGB(230, 90, 140) }, { "Heart", RGB(200, 20, 40) }, { "Violet", RGB(150, 40, 170) }, { "Lavender", RGB(150, 120, 220) },
    { "Taupe", RGB(150, 130, 110) }, { "Chocolate", RGB(100, 60, 30) }, { "Slate", RGB(90, 100, 110) }, { "Frost", RGB(200, 215, 230) },
};
static ULONG Mh, Ms, Mv;                    /* the mixer's colour */
static ULONG SavedIntensity;
static BOOLEAN SavedTransp, ColorChanged;

static RECT WcSwatch(RECT c, int i) { return MakeRect(c.left + 24 + (i % 8) * 64, c.top + 70 + (i / 8) * 66, 54, 40); }
static RECT WcTransp(RECT c) { return MakeRect(c.left + 24, c.top + 214, 200, 18); }
static RECT WcTrack(RECT c, int Id)
{
    LONG y = Id == WC_INTENSITY ? 252 : Id == WC_HUE ? 314 : Id == WC_SAT ? 346 : 378;
    return (RECT){ c.left + 150, c.top + y, c.right - 40, c.top + y + 6 };
}
static RECT WcHit(RECT c, int Id) { RECT t = WcTrack(c, Id); return (RECT){ t.left - 8, t.top - 10, t.right + 8, t.bottom + 10 }; }
static RECT WcButton(RECT c, int Id) { return MakeRect(c.right - 12 - (WC_CANCEL - Id + 1) * 112 + 4, c.bottom - 38, 104, 26); }

static ULONG ThemeTint(VOID)
{
    const APX_THEME *t = &ShThemes[ShSettings.Theme];
    return RGB(t->Tint[0], t->Tint[1], t->Tint[2]);
}

static VOID SyncMixer(VOID)
{
    ShRgbToHsv(ShAppearance.CustomColor ? ShAppearance.Color : ThemeTint(), &Mh, &Ms, &Mv);
}

static VOID PaintSlider(PSHWINDOW w, PSURFACE s, RECT c, int Id, PCSTR Label, LONG Value, LONG Max)
{
    RECT t = WcTrack(c, Id);
    FontDraw(s, Apxw.FontUi, c.left + 40, t.top + 9, Label, RGB(20, 20, 20));
    /* the track shows what the slider changes */
    LONG wdt = t.right - t.left;
    RECT tt = InflateRectR(t, 2);
    for (LONG x = 0; x < wdt; x++) {
        ULONG col;
        if (Id == WC_HUE) col = ShHsvToRgb((ULONG)(x * 359 / MAX(wdt - 1, 1)), 90, 90);
        else if (Id == WC_SAT) col = ShHsvToRgb(Mh, (ULONG)(x * 100 / MAX(wdt - 1, 1)), MAX(Mv, 30u));
        else if (Id == WC_BRI) col = ShHsvToRgb(Mh, Ms, (ULONG)(x * 100 / MAX(wdt - 1, 1)));
        else col = ShMix(RGB(225, 228, 232), ShColors.Accent, (ULONG)(x * 255 / MAX(wdt - 1, 1)));
        GdiFillRect(s, MakeRect(t.left + x, tt.top, 1, tt.bottom - tt.top), col);
    }
    GdiRoundFrame(s, tt, 1, RGB(150, 156, 164));
    LONG tx = t.left + wdt * Value / MAX(Max, 1);
    RECT thumb = MakeRect(tx - 6, t.top - 8, 12, 22);
    BOOLEAN hot = w->Hot == Id || w->Pressed == Id;
    GdiRoundRect(s, thumb, 3, hot ? ShColors.HotTop : RGB(250, 250, 250), hot ? ShColors.SelBottom : RGB(214, 214, 214));
    GdiRoundFrame(s, thumb, 3, hot ? ShColors.SelBorder : RGB(112, 112, 112));
}

static VOID PaintWc(PSHWINDOW w, PSURFACE s, RECT c)
{
    FontDraw(s, Apxw.FontUiBold, c.left + 24, c.top + 28, "Change the colour of your windows, Start menu and taskbar", ShColors.Heading);
    FontDraw(s, Apxw.FontUi, c.left + 24, c.top + 48, "Click a colour, or mix your own below.", RGB(96, 110, 126));
    ULONG cur = ShAppearance.CustomColor ? ShAppearance.Color & 0xFFFFFF : 0;
    for (int i = 0; i < COLORS; i++) {
        RECT r = WcSwatch(c, i);
        BOOLEAN sel = i == 0 ? !ShAppearance.CustomColor : ShAppearance.CustomColor && cur == (Presets[i].Color & 0xFFFFFF);
        BOOLEAN hot = w->Hot == WC_SWATCH + i;
        if (sel || hot) ShDrawSelection(s, InflateRectR(r, 4), sel, hot);
        ULONG col = i == 0 ? ThemeTint() : Presets[i].Color;
        GdiRoundRect(s, r, 5, ShMix(col, RGB(255, 255, 255), 70), col);
        GdiRoundRect(s, MakeRect(r.left + 3, r.top + 2, r.right - r.left - 6, 14), 4, ARGB(140, 255, 255, 255), ARGB(20, 255, 255, 255));
        GdiRoundFrame(s, r, 5, ARGB(150, 0, 0, 0));
        if (i == 0) FontDraw(s, Apxw.FontSmall, r.left + 9, r.top + 30, "Theme", RGB(255, 255, 255));
    }
    if (w->Hot >= WC_SWATCH && w->Hot < WC_SWATCH + COLORS) {
        RECT r = WcSwatch(c, w->Hot - WC_SWATCH);
        PCSTR n = Presets[w->Hot - WC_SWATCH].Name;
        FontDraw(s, Apxw.FontSmall, r.left + (54 - FontMeasure(Apxw.FontSmall, n)) / 2, r.bottom + 13, n, RGB(60, 70, 82));
    }
    RECT ck = WcTransp(c);
    ShDrawCheckbox(s, ck.left, ck.top + 1, ShSettings.Transparency, w->Hot == WC_TRANSP);
    FontDraw(s, Apxw.FontUi, ck.left + 22, ck.top + 13, "Enable transparency", RGB(20, 20, 20));
    PaintSlider(w, s, c, WC_INTENSITY, "Colour intensity:", (LONG)ShSettings.Intensity, 100);
    FontDraw(s, Apxw.FontUiBold, c.left + 24, c.top + 294, "Colour mixer", RGB(40, 52, 68));
    GdiFillRect(s, MakeRect(c.left + 124, c.top + 289, c.right - c.left - 148, 1), RGB(214, 224, 236));
    PaintSlider(w, s, c, WC_HUE, "Hue:", (LONG)Mh, 359);
    PaintSlider(w, s, c, WC_SAT, "Saturation:", (LONG)Ms, 100);
    PaintSlider(w, s, c, WC_BRI, "Brightness:", (LONG)Mv, 100);

    RECT f = { c.left, c.bottom - 50, c.right, c.bottom };
    GdiFillRect(s, f, RGB(240, 240, 240));
    GdiFillRect(s, MakeRect(f.left, f.top, f.right - f.left, 1), RGB(223, 223, 223));
    ShDrawButton(s, WcButton(c, WC_SAVE), "Save changes", w->Hot == WC_SAVE, w->Pressed == WC_SAVE);
    ShDrawButton(s, WcButton(c, WC_CANCEL), "Cancel", w->Hot == WC_CANCEL, w->Pressed == WC_CANCEL);
}

static int HitWc(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    RECT r;
    for (int i = 0; i < COLORS; i++) { r = WcSwatch(c, i); if (PtInRect(&r, x, y)) return WC_SWATCH + i; }
    r = WcTransp(c); if (PtInRect(&r, x, y)) return WC_TRANSP;
    for (int id = WC_INTENSITY; id <= WC_BRI; id++) { r = WcHit(c, id); if (PtInRect(&r, x, y)) return id; }
    for (int id = WC_SAVE; id <= WC_CANCEL; id++) { r = WcButton(c, id); if (PtInRect(&r, x, y)) return id; }
    return 0;
}

static VOID SetColor(ULONG Color)
{
    ShAppearance.CustomColor = TRUE;
    ShAppearance.Color = Color & 0xFFFFFF;
    ColorChanged = TRUE;
    ShApplyAppearance(FALSE);
}

static VOID SliderTo(PSHWINDOW w, int Id, LONG x)
{
    RECT t = WcTrack(ShClientRect(w), Id);
    LONG max = Id == WC_HUE ? 359 : 100;
    LONG v = CLAMP((x - t.left) * max / MAX(t.right - t.left, 1), 0, max);
    if (Id == WC_INTENSITY) { if ((ULONG)v != ShSettings.Intensity) { ShApplyGlass((ULONG)v, ShSettings.Transparency); ColorChanged = TRUE; } }
    else {
        if (Id == WC_HUE) Mh = (ULONG)v; else if (Id == WC_SAT) Ms = (ULONG)v; else Mv = (ULONG)v;
        SetColor(ShHsvToRgb(Mh, Ms, Mv));
    }
    ShInvalidateWindow(w);
}

static VOID DragWc(PSHWINDOW w, int id, LONG x, LONG y, DRAG_PHASE Phase)
{
    UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Phase);
    if (id >= WC_INTENSITY && id <= WC_BRI) SliderTo(w, id, x);
}

static VOID RestoreColor(VOID)
{
    ShAppearance.CustomColor = SavedLook.CustomColor;
    ShAppearance.Color = SavedLook.Color;
    ShApplyGlass(SavedIntensity, SavedTransp);
    ShApplyAppearance(FALSE);
}

static VOID ClickWc(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl);
    if (id >= WC_SWATCH && id < WC_SWATCH + COLORS) {
        if (id == WC_SWATCH) { ShAppearance.CustomColor = FALSE; ColorChanged = TRUE; ShApplyAppearance(FALSE); }
        else SetColor(Presets[id - WC_SWATCH].Color);
        SyncMixer();
    } else if (id == WC_TRANSP) {
        ShApplyGlass(ShSettings.Intensity, !ShSettings.Transparency);
        ColorChanged = TRUE;
    } else if (id >= WC_INTENSITY && id <= WC_BRI) {
        SliderTo(w, id, x);
    } else if (id == WC_SAVE) {
        ShSaveSettings();
        ColorChanged = FALSE;
        ShCloseWindow(w);
        return;
    } else if (id == WC_CANCEL) {
        if (ColorChanged) RestoreColor();
        ColorChanged = FALSE;
        ShCloseWindow(w);
        return;
    }
    ShInvalidateWindow(w);
}

static BOOLEAN QueryCloseWc(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    if (ColorChanged) RestoreColor();
    ColorChanged = FALSE;
    return TRUE;
}

static VOID KeyWc(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Code == 0x01 && !k->E0) ShRequestClose(w);
}

static VOID OpenedWc(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    SavedLook = ShAppearance;
    SavedIntensity = ShSettings.Intensity;
    SavedTransp = ShSettings.Transparency;
    ColorChanged = FALSE;
    SyncMixer();
}

VOID AppearanceInitialize(VOID)
{
    SHWINDOW *w = &BackgroundWindow;
    w->Title = "Desktop Background";
    w->Icon = ShIcons.Picture16;
    w->Rect = MakeRect(200, 40, 620 + 2 * FRAME, 566 + TITLE_H + FRAME);
    w->FixedSize = TRUE;
    w->Paint = PaintBg;
    w->HitTest = HitBg;
    w->Click = ClickBg;
    w->Key = KeyBg;
    w->MenuCommand = MenuBg;
    w->QueryClose = QueryCloseBg;
    w->Opened = OpenedLook;

    w = &WindowColorWindow;
    w->Title = "Window Color and Appearance";
    w->Icon = ShIcons.Palette16;
    w->Rect = MakeRect(230, 80, 560 + 2 * FRAME, 460 + TITLE_H + FRAME);
    w->FixedSize = TRUE;
    w->Paint = PaintWc;
    w->HitTest = HitWc;
    w->Click = ClickWc;
    w->Drag = DragWc;
    w->Key = KeyWc;
    w->QueryClose = QueryCloseWc;
    w->Opened = OpenedWc;
}
