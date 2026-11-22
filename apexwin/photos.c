/*
 * photos.c - Photos: looks at pictures, like Windows' Photos app. Opening a
 * picture shows it fitted to the window on a dark backdrop, with the other
 * pictures in its folder a click (or an arrow key) away; the mouse wheel and
 * + / - zoom, dragging pans, Ctrl+R rotates, F5 runs a slideshow, Delete sends
 * the picture to the Garbage Bin, and animated GIFs play. Opened on its own,
 * it shows a collection of your Pictures folder and the Sample Pictures.
 */
#include "shell.h"

SHWINDOW PhotosWindow;

#define BAR_H     44
#define MAX_FILES 200
#define THUMB     132
#define CELL      150

typedef struct { WCHAR Path[260]; PSURFACE Thumb; BOOLEAN Tried; } PHOTO;

static PHOTO *Files;
static ULONG FileCount;
static int Cur = -1;                        /* the picture showing; -1 = the collection */
static ApxImageInfo Img;                     /* the current picture, all frames */
static BOOLEAN Loaded, LoadFailed;
static int Frame;
static ULONGLONG NextFrameAt;
static LONG Zoom;                           /* percent; 0 = fit */
static LONG PanX, PanY;
static PSURFACE View;                        /* the current frame scaled for the window */
static LONG ViewZoom = -1, ViewW, ViewH;
static int ViewFrame = -1;
static BOOLEAN Slideshow;
static ULONGLONG SlideAt;
static LONG DragX, DragY, DragPanX, DragPanY;
static int GridScroll;
static CHAR TitleBuf[300];
static WCHAR Folder[260];

enum { PH_PREV = EL_FIRST, PH_NEXT, PH_ZOOMIN, PH_ZOOMOUT, PH_FIT, PH_ROTATE, PH_DELETE, PH_SLIDE, PH_EDIT, PH_BACK, PH_IMAGE, PH_THUMB = 100 };

/* ------------------------------------------------------------ the file list */
static VOID AddFile(PCWSTR Path)
{
    if (!Files) Files = ExAllocatePoolZero(NonPagedPool, sizeof(PHOTO) * MAX_FILES, 'otoP');
    if (!Files || FileCount >= MAX_FILES) return;
    for (ULONG i = 0; i < FileCount; i++) if (!_wcsicmp(Files[i].Path, Path)) return;
    memset(&Files[FileCount], 0, sizeof(PHOTO));
    wcsncpy(Files[FileCount].Path, Path, 259);
    FileCount++;
}

static VOID ClearFiles(VOID)
{
    for (ULONG i = 0; i < FileCount; i++) if (Files[i].Thumb) GdiFreeSurface(Files[i].Thumb);
    FileCount = 0;
}

static VOID AddFolder(PCWSTR Dir)
{
    HANDLE h;
    if (!NT_SUCCESS(ZwOpenFile(&h, Dir, FILE_DIRECTORY_FILE))) return;
    PUCHAR buf = ExAllocatePoolWithTag(NonPagedPool, 4096, 'otoP');
    BOOLEAN restart = TRUE;
    ULONG got;
    while (buf && NT_SUCCESS(ZwQueryDirectoryFile(h, buf, 4096, FALSE, restart, &got))) {
        restart = FALSE;
        PFILE_DIRECTORY_INFORMATION d = (PFILE_DIRECTORY_INFORMATION)buf;
        for (;;) {
            WCHAR name[128];
            ULONG n = MIN(d->FileNameLength / 2, 127u);
            memcpy(name, d->FileName, n * 2);
            name[n] = 0;
            if (!(d->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) && ShIsPictureFileName(name)) {
                WCHAR p[260];
                ShJoinPath(p, ARRAYSIZE(p), Dir, name);
                AddFile(p);
            }
            if (!d->NextEntryOffset) break;
            d = (PFILE_DIRECTORY_INFORMATION)((PUCHAR)d + d->NextEntryOffset);
        }
    }
    if (buf) ExFreePool(buf);
    ZwClose(h);
}

static VOID SortFiles(VOID)
{
    for (ULONG i = 1; i < FileCount; i++)
        for (ULONG k = i; k && _wcsicmp(ShLeafName(Files[k - 1].Path), ShLeafName(Files[k].Path)) > 0; k--) {
            PHOTO t = Files[k]; Files[k] = Files[k - 1]; Files[k - 1] = t;
        }
}

static VOID LoadCollection(VOID)
{
    ClearFiles();
    Folder[0] = 0;
    WCHAR p[260];
    if (ShGetUserFolder(L"Pictures", p, ARRAYSIZE(p), FALSE)) AddFolder(p);
    AddFolder(L"\\SystemRoot\\MEDIA\\PICTURES");
}

/* ------------------------------------------------------------ the current picture */
static VOID FreeCurrent(VOID)
{
    ShFreePicture(&Img);
    memset(&Img, 0, sizeof(Img));
    if (View) { GdiFreeSurface(View); View = NULL; }
    ViewZoom = -1;
    ViewFrame = -1;
    Loaded = LoadFailed = FALSE;
}

static VOID SetTitle(VOID)
{
    if (Cur >= 0) {
        CHAR n[200];
        PCWSTR leaf = ShLeafName(Files[Cur].Path);
        ShUtf16ToUtf8(n, sizeof(n), leaf, (ULONG)wcslen(leaf));
        _snprintf(TitleBuf, sizeof(TitleBuf), "%s - Photos", n);
    } else strcpy(TitleBuf, "Photos");
    PhotosWindow.Title = TitleBuf;
    ShInvalidateTaskbar();
}

static VOID Show(int i)
{
    FreeCurrent();
    Cur = i;
    Zoom = 0;
    PanX = PanY = 0;
    Frame = 0;
    if (i >= 0 && (ULONG)i < FileCount) {
        Loaded = ShDecodePictureFile(Files[i].Path, &Img);
        LoadFailed = !Loaded;
        NextFrameAt = KeQueryTickCount() + (Img.Delays && Img.Delays[0] > 10 ? (ULONG)Img.Delays[0] : 100);
    }
    SetTitle();
    ShInvalidateWindow(&PhotosWindow);
}

/* scale one frame into a surface, with simple box/bilinear filtering in fixed point */
static PSURFACE ScaleFrame(const ULONG *Src, LONG SW, LONG SH, LONG DW, LONG DH)
{
    PSURFACE d = GdiCreateSurface(MAX(DW, 1), MAX(DH, 1));
    if (!d) return NULL;
    BOOLEAN down = DW < SW;
    for (LONG y = 0; y < DH; y++) {
        PULONG row = d->Bits + y * d->Stride;
        for (LONG x = 0; x < DW; x++) {
            ULONG a = 0, r = 0, g = 0, b = 0, n = 0;
            if (down) {                                  /* average the source block */
                LONG x0 = x * SW / DW, x1 = MAX(x0 + 1, (x + 1) * SW / DW), y0 = y * SH / DH, y1 = MAX(y0 + 1, (y + 1) * SH / DH);
                LONG sx = MAX(1, (x1 - x0) / 3), sy = MAX(1, (y1 - y0) / 3);     /* sample at most ~9 points */
                for (LONG yy = y0; yy < y1; yy += sy)
                    for (LONG xx = x0; xx < x1; xx += sx) {
                        ULONG c = Src[yy * SW + xx];
                        a += GetA(c); r += GetR(c); g += GetG(c); b += GetB(c); n++;
                    }
            } else {                                     /* bilinear */
                LONG fx = x * 256 * (SW - 1) / MAX(DW - 1, 1), fy = y * 256 * (SH - 1) / MAX(DH - 1, 1);
                LONG ix = fx >> 8, iy = fy >> 8, tx = fx & 255, ty = fy & 255;
                LONG ix1 = MIN(ix + 1, SW - 1), iy1 = MIN(iy + 1, SH - 1);
                ULONG c00 = Src[iy * SW + ix], c10 = Src[iy * SW + ix1], c01 = Src[iy1 * SW + ix], c11 = Src[iy1 * SW + ix1];
                #define LERP2(f) (((f(c00) * (256 - tx) + f(c10) * tx) * (256 - ty) + (f(c01) * (256 - tx) + f(c11) * tx) * ty) >> 16)
                a = LERP2(GetA); r = LERP2(GetR); g = LERP2(GetG); b = LERP2(GetB); n = 1;
                #undef LERP2
            }
            a /= n; r /= n; g /= n; b /= n;
            /* over the dark backdrop (transparent PNGs and GIFs) */
            r = (r * a + 32 * (255 - a)) / 255; g = (g * a + 32 * (255 - a)) / 255; b = (b * a + 36 * (255 - a)) / 255;
            row[x] = RGB(r, g, b);
        }
    }
    return d;
}

static RECT Stage(RECT c) { return (RECT){ c.left, c.top + BAR_H, c.right, c.bottom }; }

static LONG FitZoom(RECT c)
{
    if (!Loaded) return 100;
    RECT s = Stage(c);
    LONG zw = (s.right - s.left - 24) * 100 / Img.Width, zh = (s.bottom - s.top - 24) * 100 / Img.Height;
    return MAX(1, MIN(100, MIN(zw, zh)));
}

static LONG EffZoom(RECT c) { return Zoom ? Zoom : FitZoom(c); }

static VOID EnsureView(RECT c)
{
    if (!Loaded) return;
    LONG z = EffZoom(c);
    if (View && ViewZoom == z && ViewFrame == Frame) return;
    if (View) GdiFreeSurface(View);
    LONG w = MAX(1, Img.Width * z / 100), h = MAX(1, Img.Height * z / 100);
    w = MIN(w, 4000); h = MIN(h, 4000);
    View = ScaleFrame(Img.Pixels + (SIZE_T)Frame * Img.Width * Img.Height, Img.Width, Img.Height, w, h);
    ViewZoom = z; ViewW = w; ViewH = h; ViewFrame = Frame;
}

static PSURFACE MakeThumb(PCWSTR Path)
{
    ApxImageInfo t;
    if (!ShDecodePictureFile(Path, &t)) return NULL;
    LONG w = t.Width, h = t.Height, tw = THUMB, th = THUMB;
    if (w > h) th = MAX(1, THUMB * h / w); else tw = MAX(1, THUMB * w / h);
    PSURFACE s = ScaleFrame(t.Pixels, w, h, tw, th);
    ShFreePicture(&t);
    return s;
}

/* ------------------------------------------------------------ painting */
static RECT BtnRect(RECT c, int id)
{
    LONG cx = (c.left + c.right) / 2;
    switch (id) {
    case PH_BACK: return MakeRect(c.left + 8, c.top + 8, 92, 28);
    case PH_ZOOMOUT: return MakeRect(cx - 150, c.top + 8, 34, 28);
    case PH_FIT: return MakeRect(cx - 112, c.top + 8, 70, 28);
    case PH_ZOOMIN: return MakeRect(cx - 38, c.top + 8, 34, 28);
    case PH_ROTATE: return MakeRect(cx + 4, c.top + 8, 70, 28);
    case PH_SLIDE: return MakeRect(cx + 78, c.top + 8, 86, 28);
    case PH_EDIT: return MakeRect(c.right - 196, c.top + 8, 92, 28);
    case PH_DELETE: return MakeRect(c.right - 100, c.top + 8, 92, 28);
    case PH_PREV: { RECT s = Stage(c); return MakeRect(s.left + 10, (s.top + s.bottom) / 2 - 30, 40, 60); }
    case PH_NEXT: { RECT s = Stage(c); return MakeRect(s.right - 50, (s.top + s.bottom) / 2 - 30, 40, 60); }
    }
    return MakeRect(0, 0, 0, 0);
}

static VOID BarButton(PSURFACE s, RECT r, PCSTR Text, BOOLEAN Hot)
{
    GdiRoundRect(s, r, 4, ARGB(Hot ? 70 : 30, 255, 255, 255), ARGB(Hot ? 45 : 15, 255, 255, 255));
    LONG w = FontMeasure(Apxw.FontUi, Text);
    FontDraw(s, Apxw.FontUi, (r.left + r.right - w) / 2, r.top + 19, Text, RGB(235, 238, 245));
}

static VOID Arrow(PSURFACE s, RECT r, BOOLEAN Right, BOOLEAN Hot)
{
    GdiRoundRect(s, r, 6, ARGB(Hot ? 150 : 70, 0, 0, 0), ARGB(Hot ? 150 : 70, 0, 0, 0));
    LONG cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    for (LONG i = 0; i < 9; i++) {
        LONG x = Right ? cx - 4 + i : cx + 4 - i;
        GdiFillRect(s, MakeRect(x, cy - 9 + i, 2, 18 - 2 * i), RGB(240, 240, 245));
    }
}

static RECT ThumbRect(RECT c, int i)
{
    RECT s = Stage(c);
    LONG cols = MAX(1, (s.right - s.left - 20) / CELL);
    LONG x0 = s.left + (s.right - s.left - cols * CELL) / 2;
    return MakeRect(x0 + (i % cols) * CELL + 6, s.top + 46 + (i / cols - GridScroll) * (CELL + 18), CELL - 12, CELL - 12 + 18);
}

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    if (!Files || (!FileCount && Cur < 0)) LoadCollection();
    GdiFillRect(s, c, RGB(32, 32, 36));
    /* the command bar */
    GdiFillRect(s, MakeRect(c.left, c.top, c.right - c.left, BAR_H), RGB(43, 43, 48));
    GdiFillRect(s, MakeRect(c.left, c.top + BAR_H - 1, c.right - c.left, 1), RGB(60, 60, 66));
    RECT st = Stage(c), clip = s->Clip, sc;
    if (Cur < 0) {
        FontDraw(s, Apxw.FontDisplay, c.left + 16, c.top + 31, "Collection", RGB(240, 240, 245));
        CHAR t[64];
        _snprintf(t, sizeof(t), "%u pictures in Pictures and the Sample Pictures", FileCount);
        FontDraw(s, Apxw.FontUi, c.left + 170, c.top + 28, t, RGB(160, 165, 175));
        if (IntersectRect(&sc, &clip, &st)) {
            GdiSetClip(s, &sc);
            for (ULONG i = 0; i < FileCount; i++) {
                RECT r = ThumbRect(c, (int)i);
                if (r.bottom < st.top || r.top > st.bottom) continue;
                BOOLEAN hot = w->Hot == PH_THUMB + (int)i;
                if (hot) GdiRoundRect(s, InflateRectR(r, 4), 6, ARGB(40, 255, 255, 255), ARGB(40, 255, 255, 255));
                RECT box = MakeRect(r.left, r.top, r.right - r.left, r.right - r.left);
                GdiFillRect(s, box, RGB(24, 24, 28));
                PSURFACE th = Files[i].Thumb;
                if (th) GdiBlit(s, box.left + (box.right - box.left - th->Width) / 2, box.top + (box.bottom - box.top - th->Height) / 2, th);
                else GdiDrawImageScaled(s, ShIcons.Picture, MakeRect(box.left + 46, box.top + 46, 48, 48), Files[i].Tried ? 120 : 200);
                CHAR n[120];
                PCWSTR leaf = ShLeafName(Files[i].Path);
                ShUtf16ToUtf8(n, sizeof(n), leaf, (ULONG)wcslen(leaf));
                FontDrawFit(s, Apxw.FontSmall, r.left + 2, r.bottom - 3, n, RGB(200, 205, 215), r.right - r.left - 4);
            }
            if (!FileCount) FontDraw(s, Apxw.FontUi, st.left + 24, st.top + 40, "No pictures yet. Put some in your Pictures folder.", RGB(170, 175, 185));
            GdiSetClip(s, &clip);
        }
        return;
    }
    BarButton(s, BtnRect(c, PH_BACK), "Collection", w->Hot == PH_BACK);
    BarButton(s, BtnRect(c, PH_ZOOMOUT), "-", w->Hot == PH_ZOOMOUT);
    CHAR zt[16];
    _snprintf(zt, sizeof(zt), Zoom ? "%d%%" : "Fit", Zoom);
    BarButton(s, BtnRect(c, PH_FIT), zt, w->Hot == PH_FIT);
    BarButton(s, BtnRect(c, PH_ZOOMIN), "+", w->Hot == PH_ZOOMIN);
    BarButton(s, BtnRect(c, PH_ROTATE), "Rotate", w->Hot == PH_ROTATE);
    BarButton(s, BtnRect(c, PH_SLIDE), Slideshow ? "Stop show" : "Slideshow", w->Hot == PH_SLIDE);
    BarButton(s, BtnRect(c, PH_EDIT), "Edit", w->Hot == PH_EDIT);
    BarButton(s, BtnRect(c, PH_DELETE), "Delete", w->Hot == PH_DELETE);
    if (IntersectRect(&sc, &clip, &st)) {
        GdiSetClip(s, &sc);
        if (Loaded) {
            EnsureView(c);
            if (View) {
                LONG x = (st.left + st.right - ViewW) / 2 + PanX, y = (st.top + st.bottom - ViewH) / 2 + PanY;
                GdiFillRect(s, MakeRect(x + 4, y + 6, ViewW, ViewH), ARGB(80, 0, 0, 0));
                GdiBlit(s, x, y, View);
            }
        } else {
            PCSTR t = LoadFailed ? "Photos can't open this picture. It reads PNG, JPEG, GIF and BMP." : "";
            FontDraw(s, Apxw.FontUi, (st.left + st.right - FontMeasure(Apxw.FontUi, t)) / 2, (st.top + st.bottom) / 2, t, RGB(200, 200, 210));
        }
        if (FileCount > 1 && !Slideshow) {
            Arrow(s, BtnRect(c, PH_PREV), FALSE, w->Hot == PH_PREV);
            Arrow(s, BtnRect(c, PH_NEXT), TRUE, w->Hot == PH_NEXT);
        }
        /* the details, bottom left */
        if (Loaded) {
            CHAR t[96];
            _snprintf(t, sizeof(t), "%d x %d%s   %d of %u", Img.Width, Img.Height, Img.Frames > 1 ? "   animated" : "", Cur + 1, FileCount);
            LONG tw = FontMeasure(Apxw.FontSmall, t);
            GdiRoundRect(s, MakeRect(st.left + 10, st.bottom - 30, tw + 16, 22), 4, ARGB(140, 0, 0, 0), ARGB(140, 0, 0, 0));
            FontDraw(s, Apxw.FontSmall, st.left + 18, st.bottom - 14, t, RGB(220, 222, 230));
        }
        GdiSetClip(s, &clip);
    }
}

/* ------------------------------------------------------------ input */
static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    RECT r;
    if (Cur < 0) {
        RECT st = Stage(c);
        if (!PtInRect(&st, x, y)) return 0;
        for (ULONG i = 0; i < FileCount; i++) { r = ThumbRect(c, (int)i); if (PtInRect(&r, x, y)) return PH_THUMB + (int)i; }
        return 0;
    }
    static const int ids[] = { PH_BACK, PH_ZOOMOUT, PH_FIT, PH_ZOOMIN, PH_ROTATE, PH_SLIDE, PH_EDIT, PH_DELETE };
    for (ULONG i = 0; i < ARRAYSIZE(ids); i++) { r = BtnRect(c, ids[i]); if (PtInRect(&r, x, y)) return ids[i]; }
    if (FileCount > 1 && !Slideshow) {
        r = BtnRect(c, PH_PREV); if (PtInRect(&r, x, y)) return PH_PREV;
        r = BtnRect(c, PH_NEXT); if (PtInRect(&r, x, y)) return PH_NEXT;
    }
    r = Stage(c);
    return PtInRect(&r, x, y) ? PH_IMAGE : 0;
}

static VOID Step(int d)
{
    if (!FileCount) return;
    Show((int)((Cur + d + (int)FileCount) % (int)FileCount));
}

static VOID SetZoom(LONG z)
{
    Zoom = CLAMP(z, 5, 800);
    if (Zoom == FitZoom(ShClientRect(&PhotosWindow)) && !PanX && !PanY) { }
    ShInvalidateWindow(&PhotosWindow);
}

static VOID Rotate(VOID)
{
    if (!Loaded) return;
    LONG w = Img.Width, h = Img.Height;
    SIZE_T n = (SIZE_T)w * h;
    unsigned int *out = ShCodecAlloc(n * Img.Frames * 4);
    if (!out) return;
    for (int f = 0; f < Img.Frames; f++) {
        const unsigned int *src = Img.Pixels + n * f;
        unsigned int *dst = out + n * f;
        for (LONG y = 0; y < h; y++)
            for (LONG x = 0; x < w; x++) dst[x * h + (h - 1 - y)] = src[y * w + x];      /* clockwise */
    }
    ShCodecFree(Img.Pixels);
    Img.Pixels = out;
    Img.Width = h; Img.Height = w;
    ViewZoom = -1;
    PanX = PanY = 0;
    ShInvalidateWindow(&PhotosWindow);
}

static VOID DeleteAnswer(PVOID Ctx, int Button)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (Button != 0 || Cur < 0) return;
    WCHAR p[260];
    wcscpy(p, Files[Cur].Path);
    PCWSTR one[1] = { p };
    BOOLEAN bin = ShCanRecycle(p);
    if (!ShFileOperation(bin ? FO_RECYCLE : FO_DELETE, one, 1, NULL)) return;
    /* drop it from the list and show the next one */
    int i = Cur;
    FreeCurrent();
    if (Files[i].Thumb) GdiFreeSurface(Files[i].Thumb);
    for (ULONG k = (ULONG)i; k + 1 < FileCount; k++) Files[k] = Files[k + 1];
    FileCount--;
    if (!FileCount) { Cur = -1; SetTitle(); ShInvalidateWindow(&PhotosWindow); return; }
    Show(MIN(i, (int)FileCount - 1));
}

static VOID AskDelete(VOID)
{
    if (Cur < 0) return;
    CHAR m[300], n[200];
    PCWSTR leaf = ShLeafName(Files[Cur].Path);
    ShUtf16ToUtf8(n, sizeof(n), leaf, (ULONG)wcslen(leaf));
    BOOLEAN bin = ShCanRecycle(Files[Cur].Path);
    _snprintf(m, sizeof(m), bin ? "Are you sure you want to move this picture to the Garbage Bin?\n\n%s"
                                : "Are you sure you want to permanently delete this picture?\n\n%s", n);
    static PCSTR const b[] = { "Yes", "No" };
    ShMessageBox(&PhotosWindow, "Delete File", m, MB_ICON_WARNING, b, 2, 0, 1, DeleteAnswer, NULL);
}

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y);
    RECT c = ShClientRect(w);
    switch (id) {
    case PH_PREV: Step(-1); break;
    case PH_NEXT: Step(1); break;
    case PH_ZOOMIN: SetZoom(EffZoom(c) * 5 / 4 + 1); break;
    case PH_ZOOMOUT: SetZoom(EffZoom(c) * 4 / 5); break;
    case PH_FIT: Zoom = Zoom ? 0 : 100; PanX = PanY = 0; break;
    case PH_ROTATE: Rotate(); break;
    case PH_SLIDE: Slideshow = !Slideshow; SlideAt = KeQueryTickCount() + 3000; break;
    case PH_EDIT: if (Cur >= 0) PaintOpenFile(Files[Cur].Path); return;
    case PH_DELETE: AskDelete(); return;
    case PH_BACK: Slideshow = FALSE; FreeCurrent(); Cur = -1; LoadCollection(); SetTitle(); break;
    case PH_IMAGE: if (Dbl) { Zoom = Zoom ? 0 : 100; PanX = PanY = 0; } break;
    default: if (id >= PH_THUMB) Show(id - PH_THUMB); break;
    }
    ShInvalidateWindow(w);
}

/* ------------------------------------------------------------ right-click menu */
enum { PM_WALLPAPER = 1, PM_EDIT, PM_ROTATE, PM_DELETE };
static int MenuTarget = -1;


static VOID SetWallpaper(PCWSTR Path)
{
    wcsncpy(ShAppearance.WallPath, Path, ARRAYSIZE(ShAppearance.WallPath) - 1);
    ShAppearance.WallPath[ARRAYSIZE(ShAppearance.WallPath) - 1] = 0;
    ShAppearance.WallSource = WS_FILE;
    ShAppearance.WallPos = WP_FILL;
    ShApplyAppearance(TRUE);
    ShSaveSettings();
}

static VOID ContextMenu(PSHWINDOW w, int id, LONG x, LONG y)
{
    if (id == PH_IMAGE && Cur >= 0) MenuTarget = Cur;
    else if (id >= PH_THUMB && Cur < 0) MenuTarget = id - PH_THUMB;
    else return;
    static SH_MENU_ITEM m[6];
    m[0] = (SH_MENU_ITEM){ "Set as desktop background", PM_WALLPAPER };
    m[1] = (SH_MENU_ITEM){ NULL, 0 };
    m[2] = (SH_MENU_ITEM){ "Edit with Apex Paint", PM_EDIT };
    m[3] = (SH_MENU_ITEM){ "Rotate", PM_ROTATE, Cur < 0 };
    m[4] = (SH_MENU_ITEM){ NULL, 0 };
    m[5] = (SH_MENU_ITEM){ "Delete", PM_DELETE };
    ShShowPopupMenu(w, m, ARRAYSIZE(m), x, y);
}

static VOID MenuCommand(PSHWINDOW w, int Cmd)
{
    if (MenuTarget < 0 || (ULONG)MenuTarget >= FileCount) return;
    switch (Cmd) {
    case PM_WALLPAPER: SetWallpaper(Files[MenuTarget].Path); break;
    case PM_EDIT: PaintOpenFile(Files[MenuTarget].Path); return;
    case PM_ROTATE: Rotate(); break;
    case PM_DELETE: if (Cur < 0) Show(MenuTarget); AskDelete(); return;
    }
    ShInvalidateWindow(w);
}

static VOID Drag(PSHWINDOW w, int id, LONG x, LONG y, DRAG_PHASE Phase)
{
    if (id != PH_IMAGE || !Loaded) return;
    if (Phase == DRAG_BEGIN) { DragX = x; DragY = y; DragPanX = PanX; DragPanY = PanY; return; }
    PanX = DragPanX + x - DragX;
    PanY = DragPanY + y - DragY;
    ShInvalidate(Stage(ShClientRect(w)));
}

static VOID Wheel(PSHWINDOW w, LONG Delta)
{
    RECT c = ShClientRect(w);
    if (Cur < 0) {
        RECT st = Stage(c);
        LONG cols = MAX(1, (st.right - st.left - 20) / CELL);
        LONG rows = ((LONG)FileCount + cols - 1) / cols, vis = (st.bottom - st.top) / (CELL + 18);
        GridScroll = CLAMP(GridScroll - Delta / 120, 0, MAX(0, rows - vis));
    } else SetZoom(Delta > 0 ? EffZoom(c) * 5 / 4 + 1 : EffZoom(c) * 4 / 5);
    ShInvalidateWindow(w);
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    RECT c = ShClientRect(w);
    if (k->E0 && (k->Code == 0x4B || k->Code == 0x4D) && Cur >= 0) Step(k->Code == 0x4D ? 1 : -1);
    else if (k->Ch == '+' || k->Ch == '=') SetZoom(EffZoom(c) * 5 / 4 + 1);
    else if (k->Ch == '-') SetZoom(EffZoom(c) * 4 / 5);
    else if (k->Ch == '0') { Zoom = 0; PanX = PanY = 0; }
    else if (k->Ctrl && k->Code == 0x13) Rotate();
    else if (k->Code == 0x3F && !k->E0 && Cur >= 0) { Slideshow = !Slideshow; SlideAt = KeQueryTickCount() + 3000; }   /* F5 */
    else if (k->E0 && k->Code == 0x53) AskDelete();
    else if (k->Code == 0x01 && !k->E0) {
        if (Slideshow) Slideshow = FALSE;
        else if (Cur >= 0) { FreeCurrent(); Cur = -1; LoadCollection(); SetTitle(); }
        else ShCloseWindow(w);
    }
    ShInvalidateWindow(w);
}

static VOID Tick(PSHWINDOW w)
{
    if (!w->Open || w->Minimized) return;
    ULONGLONG now = KeQueryTickCount();
    if (Cur < 0) {                                 /* one thumbnail at a time, so the window stays quick */
        for (ULONG i = 0; i < FileCount; i++) {
            if (Files[i].Tried) continue;
            Files[i].Tried = TRUE;
            Files[i].Thumb = MakeThumb(Files[i].Path);
            ShInvalidate(ThumbRect(ShClientRect(w), (int)i));
            break;
        }
        return;
    }
    if (Loaded && Img.Frames > 1 && now >= NextFrameAt) {
        Frame = (Frame + 1) % Img.Frames;
        LONG d = Img.Delays ? Img.Delays[Frame] : 100;
        NextFrameAt = now + (ULONG)(d >= 20 ? d : 100);
        ShInvalidate(Stage(ShClientRect(w)));
        ShWantFrames();
    }
    if (Slideshow && now >= SlideAt) { SlideAt = now + 3000; Step(1); }
}

/* open a picture, with the rest of its folder for next / previous */
VOID PhotosOpenFile(PCWSTR Path)
{
    ClearFiles();
    wcsncpy(Folder, Path, 259);
    SIZE_T n = wcslen(Folder);
    while (n && Folder[n - 1] != '\\') n--;
    if (n > 3) n--;                                 /* keep "C:\" */
    Folder[n] = 0;
    AddFolder(Folder);
    SortFiles();
    AddFile(Path);
    int i = 0;
    for (ULONG k = 0; k < FileCount; k++) if (!_wcsicmp(Files[k].Path, Path)) i = (int)k;
    ShOpenWindow(&PhotosWindow);
    Show(i);
}

static VOID Opened(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    if (Cur < 0) { LoadCollection(); GridScroll = 0; }
}

static BOOLEAN QueryClose(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    Slideshow = FALSE;
    FreeCurrent();
    Cur = -1;
    ClearFiles();
    SetTitle();
    return TRUE;
}

VOID PhotosInitialize(VOID)
{
    SHWINDOW *w = &PhotosWindow;
    strcpy(TitleBuf, "Photos");
    w->Title = TitleBuf;
    w->Icon = ShIcons.Photos16;
    w->Rect = MakeRect(120, 50, 800 + 2 * FRAME, 560 + TITLE_H + FRAME);
    w->MinW = 480;
    w->MinH = 320;
    w->Paint = Paint;
    w->NoDarkFilter = TRUE;              /* draws its own colours (dark mode leaves it, Milestone 27) */
    w->HitTest = HitTest;
    w->Click = Click;
    w->Drag = Drag;
    w->Wheel = Wheel;
    w->Key = Key;
    w->Tick = Tick;
    w->ContextMenu = ContextMenu;
    w->MenuCommand = MenuCommand;
    w->Opened = Opened;
    w->QueryClose = QueryClose;
}
