/*
 * slides.c - Apex Live Slideshow (SLIDES.EXE, Apex Live), Milestone 32: your photos, organised,
 * fixed up and shown - in the spirit of the photo galleries of 2011.
 *
 *   the gallery    every photo in Pictures, Downloads and the Sample Pictures, newest first in
 *                  months; on the left, folders, months, tags and ratings to narrow it down, and a
 *                  search box; on the right, the picked photos' details: rating, tags, caption
 *   the viewer     one photo, large, with a film strip; the Edit tab fixes it: Auto Adjust,
 *                  exposure and colour, effects (black and white, sepia...), cropping and turning.
 *                  The original is kept (Documents\Apex Live\Slideshow\Originals) for Revert.
 *   slide shows    full screen, with crossfades, pan and zoom, slides or fades through black,
 *                  in colour, black and white or sepia
 *
 * Ratings, tags, captions and turns live in Documents\Apex Live\Slideshow\library.txt.
 * "Make a Movie" hands the picked photos to Apex Film Editor.
 */
#include "lv.h"

static int Atoi(PCSTR s) { int v = 0, n = *s == '-'; if (n) s++; while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0'); return n ? -v : v; }

static SHWINDOW Win, ShowWin;
static const OFC_APP App = { "Apex Live Slideshow", RGB(0, 122, 160), RGB(0, 90, 122), OBS_HELP | OBS_EXIT, NULL, 0,
                             G_PICTURE, "Organise, tag and fix up your photos, and show them" };

/* ================================================================ the library */
typedef struct {
    WCHAR Path[260];
    CHAR Name[80];
    int Folder;
    LONG Day, Minute;             /* when it was taken (or written) */
    ULONG Size;
    LONG W, H;
    UCHAR Rating, Turn;           /* Turn: quarter turns clockwise */
    CHAR Tags[100], Caption[140];
    PSURFACE Thumb;               /* turned already */
    BOOLEAN Tried, Failed, Selected, Dated;
} PHOTO;
#define MAX_PHOTOS 1500
#define MAX_FOLDERS 64
static PHOTO *Ph;
static ULONG PhCount;
typedef struct { WCHAR Path[260]; CHAR Name[64]; } FOLDER;
static FOLDER Folders[MAX_FOLDERS];
static ULONG FolderCount;
static WCHAR DataDir[260], OrigDir[260];

static BOOLEAN IsPicture(PCWSTR n)
{
    static const PCWSTR ext[] = { L".jpg", L".jpeg", L".png", L".gif", L".bmp", L".webp" };
    for (ULONG i = 0; i < ARRAYSIZE(ext); i++) if (OfcHasExt(n, ext[i])) return TRUE;
    return FALSE;
}

typedef struct { PCWSTR Dir; int Folder; WCHAR Subs[16][64]; ULONG SubCount; } SCAN;
static VOID EachFile(PVOID Ctx, PCWSTR Name, BOOLEAN IsDir, ULONGLONG Size, LONGLONG Written)
{
    SCAN *sc = Ctx;
    if (Name[0] == L'.') return;
    if (IsDir) { if (sc->SubCount < 16) wcsncpy(sc->Subs[sc->SubCount++], Name, 63); return; }
    if (!IsPicture(Name) || PhCount >= MAX_PHOTOS) return;
    PHOTO *p = &Ph[PhCount];
    memset(p, 0, sizeof(*p));
    _snwprintf(p->Path, 260, L"%s\\%s", sc->Dir, Name);
    ShUtf16ToUtf8(p->Name, sizeof(p->Name), Name, (ULONG)wcslen(Name));
    p->Folder = sc->Folder;
    p->Size = (ULONG)Size;
    LARGE_INTEGER t;
    t.QuadPart = Written;
    TIME_FIELDS f;
    RtlTimeToTimeFields(&t, &f);
    p->Day = OfcDateMake(f.Year, f.Month, f.Day);
    if (!p->Day) p->Day = OfcToday();
    p->Minute = f.Hour * 60 + f.Minute;
    PhCount++;
}

static VOID ScanDir(PCWSTR Dir, PCSTR Name, int Depth)
{
    if (FolderCount >= MAX_FOLDERS) return;
    SCAN *sc = OfcAlloc(sizeof(SCAN));
    if (!sc) return;
    int fi = (int)FolderCount;
    FOLDER *fo = &Folders[FolderCount++];
    wcsncpy(fo->Path, Dir, 259);
    strncpy(fo->Name, Name, sizeof(fo->Name) - 1);
    sc->Dir = fo->Path;
    sc->Folder = fi;
    ULONG before = PhCount;
    OfcListFolder(Dir, EachFile, sc);
    if (Depth < 3)
        for (ULONG i = 0; i < sc->SubCount; i++) {
            WCHAR sub[260];
            CHAR n[64];
            _snwprintf(sub, 260, L"%s\\%s", Dir, sc->Subs[i]);
            ShUtf16ToUtf8(n, sizeof(n), sc->Subs[i], (ULONG)wcslen(sc->Subs[i]));
            ScanDir(sub, n, Depth + 1);
        }
    /* a folder with no photos (here or under it) leaves the list */
    if (PhCount == before && fi == (int)FolderCount - 1) FolderCount--;
    ExFreePool(sc);
}

/* ratings, tags, captions, turns */
static VOID SaveLibrary(VOID)
{
    OFC_BUF b = { 0 };
    for (ULONG i = 0; i < PhCount; i++) {
        PHOTO *p = &Ph[i];
        if (!p->Rating && !p->Turn && !p->Tags[0] && !p->Caption[0]) continue;
        CHAR path[400];
        ShUtf16ToUtf8(path, sizeof(path), p->Path, (ULONG)wcslen(p->Path));
        OfcPutEscaped(&b, path, (ULONG)strlen(path));
        OfcPrintf(&b, "\t%u\t%u\t", p->Rating, p->Turn);
        OfcPutEscaped(&b, p->Tags, (ULONG)strlen(p->Tags));
        OfcPuts(&b, "\t");
        OfcPutEscaped(&b, p->Caption, (ULONG)strlen(p->Caption));
        OfcPuts(&b, "\n");
    }
    WCHAR f[300];
    _snwprintf(f, ARRAYSIZE(f), L"%s\\library.txt", DataDir);
    LvWriteFile(f, &b);
    OfcBufFree(&b);
}

static VOID LoadLibrary(VOID)
{
    WCHAR f[300];
    _snwprintf(f, ARRAYSIZE(f), L"%s\\library.txt", DataDir);
    OFC_LINES L;
    if (!OfcLinesOpen(&L, f)) return;
    PCHAR l;
    while ((l = OfcNextLine(&L))) {
        PCHAR path = OfcField(&l), r = OfcField(&l), t = OfcField(&l), tags = OfcField(&l), cap = OfcField(&l);
        if (!path || !r || !t) continue;
        WCHAR w[260];
        OfcToWide(w, 260, path, (ULONG)strlen(path));
        for (ULONG i = 0; i < PhCount; i++)
            if (!_wcsicmp(Ph[i].Path, w)) {
                Ph[i].Rating = (UCHAR)CLAMP(Atoi(r), 0, 5);
                Ph[i].Turn = (UCHAR)(Atoi(t) & 3);
                if (tags) strncpy(Ph[i].Tags, tags, sizeof(Ph[i].Tags) - 1);
                if (cap) strncpy(Ph[i].Caption, cap, sizeof(Ph[i].Caption) - 1);
                break;
            }
    }
    OfcLinesClose(&L);
}

/* the date a camera wrote into a JPEG ("2024:06:01 14:22:10"), if there is one */
static BOOLEAN ExifDate(PUCHAR d, ULONG n, PLONG Day, PLONG Minute)
{
    if (n < 4 || d[0] != 0xFF || d[1] != 0xD8) return FALSE;
    ULONG lim = MIN(n, 65536u);
    for (ULONG i = 0; i + 19 <= lim; i++) {
        PUCHAR s = d + i;
        if (s[4] != ':' || s[7] != ':' || s[10] != ' ' || s[13] != ':' || s[16] != ':') continue;
        BOOLEAN ok = TRUE;
        static const int dig[] = { 0, 1, 2, 3, 5, 6, 8, 9, 11, 12, 14, 15 };
        for (int k = 0; k < 12 && ok; k++) if (s[dig[k]] < '0' || s[dig[k]] > '9') ok = FALSE;
        if (!ok) continue;
        LONG y = (s[0] - '0') * 1000 + (s[1] - '0') * 100 + (s[2] - '0') * 10 + (s[3] - '0');
        LONG m = (s[5] - '0') * 10 + (s[6] - '0'), dd = (s[8] - '0') * 10 + (s[9] - '0');
        LONG day = OfcDateMake(y, m, dd);
        if (!day) continue;
        *Day = day;
        *Minute = ((s[11] - '0') * 10 + (s[12] - '0')) * 60 + (s[14] - '0') * 10 + (s[15] - '0');
        return TRUE;
    }
    return FALSE;
}

/* ================================================================ pictures */
typedef struct { PULONG Px; LONG W, H; } PIX;      /* straight ARGB */

static BOOLEAN DecodeFile(PCWSTR Path, PIX *Out, PHOTO *Date)
{
    PVOID d;
    ULONG n;
    memset(Out, 0, sizeof(*Out));
    if (!NT_SUCCESS(IoReadWholeFile(Path, &d, &n))) return FALSE;
    if (Date && !Date->Dated) { Date->Dated = TRUE; ExifDate(d, n, &Date->Day, &Date->Minute); }
    ApxImageInfo info;
    memset(&info, 0, sizeof(info));
    ShFpuEnable();
    BOOLEAN ok = ShDecodePictureData(d, n, &info) && info.Pixels && info.Width > 0 && info.Height > 0;
    ExFreePool(d);
    if (!ok) { if (info.Pixels) ShCodecFree(info.Pixels); return FALSE; }
    if (info.Delays) ShCodecFree(info.Delays);
    Out->Px = (PULONG)info.Pixels;
    Out->W = info.Width;
    Out->H = info.Height;                                    /* (an animated GIF: its first frame) */
    return TRUE;
}
static VOID FreePix(PIX *p) { if (p->Px) ShCodecFree(p->Px); memset(p, 0, sizeof(*p)); }

/* turned a quarter Turn times clockwise, cropped to Crop (in the turned picture's pixels; empty: all),
   and scaled into a new surface W x H (box-filtered) */
static PSURFACE Render(PIX *s, UCHAR Turn, RECT Crop, LONG W, LONG H)
{
    if (!s->Px || W <= 0 || H <= 0) return NULL;
    PSURFACE o = GdiCreateSurface(W, H);
    if (!o) return NULL;
    LONG tw = Turn & 1 ? s->H : s->W, th = Turn & 1 ? s->W : s->H;
    if (RectEmpty(&Crop)) Crop = (RECT){ 0, 0, tw, th };
    LONG cw = Crop.right - Crop.left, ch = Crop.bottom - Crop.top;
    for (LONG y = 0; y < H; y++) {
        LONG y0 = Crop.top + y * ch / H, y1 = MAX(y0 + 1, Crop.top + (y + 1) * ch / H), sy = MAX(1, (y1 - y0) / 3);
        for (LONG x = 0; x < W; x++) {
            LONG x0 = Crop.left + x * cw / W, x1 = MAX(x0 + 1, Crop.left + (x + 1) * cw / W), sx = MAX(1, (x1 - x0) / 3);
            ULONG r = 0, g = 0, b = 0, n = 0;
            for (LONG yy = y0; yy < y1; yy += sy)
                for (LONG xx = x0; xx < x1; xx += sx) {
                    LONG px, py;                                  /* the turned point, in the source */
                    switch (Turn & 3) {
                    case 1: px = yy; py = s->H - 1 - xx; break;
                    case 2: px = s->W - 1 - xx; py = s->H - 1 - yy; break;
                    case 3: px = s->W - 1 - yy; py = xx; break;
                    default: px = xx; py = yy; break;
                    }
                    if (px < 0 || py < 0 || px >= s->W || py >= s->H) continue;
                    ULONG c = s->Px[py * s->W + px], a = c >> 24;
                    /* over white, for pictures with see-through parts */
                    r += (((c >> 16) & 255) * a + 255 * (255 - a)) / 255;
                    g += (((c >> 8) & 255) * a + 255 * (255 - a)) / 255;
                    b += ((c & 255) * a + 255 * (255 - a)) / 255;
                    n++;
                }
            o->Bits[y * o->Stride + x] = n ? RGB(r / n, g / n, b / n) : RGB(0, 0, 0);
        }
    }
    return o;
}

static VOID FitIn(LONG W, LONG H, LONG BoxW, LONG BoxH, PLONG Ow, PLONG Oh, BOOLEAN Grow)
{
    if (W <= 0 || H <= 0) { *Ow = BoxW; *Oh = BoxH; return; }
    LONG w = BoxW, h = (LONG)((LONGLONG)H * BoxW / W);
    if (h > BoxH) { h = BoxH; w = (LONG)((LONGLONG)W * BoxH / H); }
    if (!Grow && w > W) { w = W; h = H; }
    *Ow = MAX(w, 1);
    *Oh = MAX(h, 1);
}

static VOID MakeThumb(PHOTO *p)
{
    p->Tried = TRUE;
    PIX px;
    if (!DecodeFile(p->Path, &px, p)) { p->Failed = TRUE; return; }
    p->W = px.W;
    p->H = px.H;
    LONG tw = p->Turn & 1 ? px.H : px.W, th = p->Turn & 1 ? px.W : px.H, w, h;
    FitIn(tw, th, 240, 240, &w, &h, FALSE);
    if (p->Thumb) GdiFreeSurface(p->Thumb);
    p->Thumb = Render(&px, p->Turn, (RECT){ 0 }, w, h);
    FreePix(&px);
}

/* ================================================================ fixing a photo */
typedef struct { LONG Bright, Contrast, Temp, Tint, Sat; int Effect; RECT Crop; } FIX;
enum { FX_NONE, FX_BW, FX_SEPIA, FX_COOL, FX_WARM, FX_VINTAGE, FX_COUNT };
static PCSTR const EffectNames[FX_COUNT] = { "None", "Black and White", "Sepia", "Cool", "Warm", "Vintage" };

static ULONG FixPixel(ULONG c, const FIX *f)
{
    LONG r = (c >> 16) & 255, g = (c >> 8) & 255, b = c & 255;
    r += f->Bright * 2; g += f->Bright * 2; b += f->Bright * 2;
    r = (r - 128) * (100 + f->Contrast) / 100 + 128;
    g = (g - 128) * (100 + f->Contrast) / 100 + 128;
    b = (b - 128) * (100 + f->Contrast) / 100 + 128;
    r += f->Temp; b -= f->Temp;
    g -= f->Tint;
    LONG y = (r * 77 + g * 150 + b * 29) >> 8;
    r = y + (r - y) * (100 + f->Sat) / 100;
    g = y + (g - y) * (100 + f->Sat) / 100;
    b = y + (b - y) * (100 + f->Sat) / 100;
    y = (CLAMP(r, 0, 255) * 77 + CLAMP(g, 0, 255) * 150 + CLAMP(b, 0, 255) * 29) >> 8;
    switch (f->Effect) {
    case FX_BW: r = g = b = y; break;
    case FX_SEPIA: r = y * 240 / 255 + 40; g = y * 200 / 255 + 28; b = y * 150 / 255 + 14; break;
    case FX_COOL: r -= 14; b += 18; break;
    case FX_WARM: r += 18; g += 6; b -= 16; break;
    case FX_VINTAGE: r = (r * 3 + y) / 4 + 18; g = (g * 3 + y) / 4 + 8; b = (b * 3 + y) / 4 - 12; r = r * 9 / 10 + 20; g = g * 9 / 10 + 16; b = b * 9 / 10 + 14; break;
    }
    return RGB(CLAMP(r, 0, 255), CLAMP(g, 0, 255), CLAMP(b, 0, 255));
}

static VOID ApplyFix(PSURFACE s, const FIX *f)
{
    if (!s) return;
    if (!f->Bright && !f->Contrast && !f->Temp && !f->Tint && !f->Sat && f->Effect == FX_NONE) return;
    for (LONG y = 0; y < s->Height; y++) {
        PULONG row = s->Bits + y * s->Stride;
        for (LONG x = 0; x < s->Width; x++) row[x] = FixPixel(row[x], f);
    }
}

/* Auto Adjust: stretch the brightness to fill the range, and lift a dull photo's colour a little */
static VOID AutoAdjust(PSURFACE s, FIX *f)
{
    if (!s) return;
    ULONG hist[256] = { 0 }, n = 0;
    LONGLONG sat = 0;
    for (LONG y = 0; y < s->Height; y += 2)
        for (LONG x = 0; x < s->Width; x += 2) {
            ULONG c = s->Bits[y * s->Stride + x];
            LONG r = (c >> 16) & 255, g = (c >> 8) & 255, b = c & 255;
            hist[(r * 77 + g * 150 + b * 29) >> 8]++;
            sat += MAX(r, MAX(g, b)) - MIN(r, MIN(g, b));
            n++;
        }
    if (!n) return;
    ULONG acc = 0;
    LONG lo = 0, hi = 255;
    for (int i = 0; i < 256; i++) { acc += hist[i]; if (acc > n / 100) { lo = i; break; } }
    acc = 0;
    for (int i = 255; i >= 0; i--) { acc += hist[i]; if (acc > n / 100) { hi = i; break; } }
    LONG span = MAX(hi - lo, 32);
    f->Contrast = CLAMP(255 * 100 / span - 100, -20, 60);
    LONG mid = (lo + hi) / 2;
    f->Bright = CLAMP((128 - mid) / 3, -25, 25);
    f->Sat = sat / n < 50 ? 18 : 0;
}

/* ================================================================ what's shown */
enum { NAV_ALL, NAV_FOLDER, NAV_MONTH, NAV_TAG, NAV_UNTAGGED, NAV_RATING };
static int NavKind = NAV_ALL, NavIndex;
static CHAR SearchText[64];
static ULONG *View;                 /* indexes into Ph, newest first */
static ULONG ViewCount;
static LONG Months[120];            /* year * 12 + month - 1, newest first */
static ULONG MonthCount;
#define MAX_TAGS 60
static CHAR Tags[MAX_TAGS][32];
static ULONG TagCount;

static LONG MonthOf(LONG Day) { LONG y, m, d; OfcDateParts(Day, &y, &m, &d); return y * 12 + m - 1; }
static VOID MonthName(LONG Mo, PCHAR Out, ULONG Size)
{
    static PCSTR const mn[12] = { "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December" };
    _snprintf(Out, Size, "%s %ld", mn[Mo % 12], Mo / 12);
}

/* does Tags (comma-separated) have Tag? */
static BOOLEAN HasTag(PCSTR List, PCSTR Tag)
{
    ULONG n = (ULONG)strlen(Tag);
    for (PCSTR p = List; *p; ) {
        while (*p == ' ' || *p == ',') p++;
        PCSTR e = p;
        while (*e && *e != ',') e++;
        PCSTR z = e;
        while (z > p && z[-1] == ' ') z--;
        if ((ULONG)(z - p) == n && !_strnicmp(p, Tag, n)) return TRUE;
        p = e;
    }
    return FALSE;
}

static VOID CollectTags(VOID)
{
    TagCount = 0;
    for (ULONG i = 0; i < PhCount; i++)
        for (PCSTR p = Ph[i].Tags; *p; ) {
            while (*p == ' ' || *p == ',') p++;
            PCSTR e = p;
            while (*e && *e != ',') e++;
            PCSTR z = e;
            while (z > p && z[-1] == ' ') z--;
            if (z > p && TagCount < MAX_TAGS) {
                CHAR t[32];
                ULONG n = MIN((ULONG)(z - p), 31u);
                memcpy(t, p, n);
                t[n] = 0;
                BOOLEAN have = FALSE;
                for (ULONG k = 0; k < TagCount; k++) if (!_stricmp(Tags[k], t)) have = TRUE;
                if (!have) strcpy(Tags[TagCount++], t);
            }
            p = e;
        }
}

static BOOLEAN Newer(PHOTO *a, PHOTO *b) { return a->Day != b->Day ? a->Day > b->Day : a->Minute != b->Minute ? a->Minute > b->Minute : _stricmp(a->Name, b->Name) < 0; }

static VOID BuildView(VOID)
{
    ViewCount = 0;
    MonthCount = 0;
    for (ULONG i = 0; i < PhCount; i++) {
        PHOTO *p = &Ph[i];
        LONG mo = MonthOf(p->Day);
        BOOLEAN seen = FALSE;
        for (ULONG k = 0; k < MonthCount; k++) if (Months[k] == mo) seen = TRUE;
        if (!seen && MonthCount < ARRAYSIZE(Months)) Months[MonthCount++] = mo;
        BOOLEAN in = TRUE;
        switch (NavKind) {
        case NAV_FOLDER: in = p->Folder == NavIndex; break;
        case NAV_MONTH: in = mo == Months[NavIndex]; break;
        case NAV_TAG: in = (ULONG)NavIndex < TagCount && HasTag(p->Tags, Tags[NavIndex]); break;
        case NAV_UNTAGGED: in = !p->Tags[0]; break;
        case NAV_RATING: in = NavIndex ? p->Rating >= NavIndex : !p->Rating; break;
        }
        if (in && SearchText[0] && !OfcStrIStr(p->Name, SearchText) && !OfcStrIStr(p->Tags, SearchText) && !OfcStrIStr(p->Caption, SearchText)) in = FALSE;
        if (in) View[ViewCount++] = i;
    }
    for (ULONG i = 1; i < MonthCount; i++)                                  /* months, newest first */
        for (ULONG k = i; k && Months[k] > Months[k - 1]; k--) { LONG t = Months[k]; Months[k] = Months[k - 1]; Months[k - 1] = t; }
    for (ULONG i = 1; i < ViewCount; i++)                                   /* photos, newest first */
        for (ULONG k = i; k && Newer(&Ph[View[k]], &Ph[View[k - 1]]); k--) { ULONG t = View[k]; View[k] = View[k - 1]; View[k - 1] = t; }
}

/* ================================================================ the window's state */
static int Mode;                    /* 0 the gallery, 1 a photo */
static ULONG Cur;                   /* the photo shown (an index into View) */
static LONG Scroll;
static LONG ThumbSize = 150;
static ULONG Anchor;                /* Shift+click selects from here */
static SH_EDIT ETag, ECaption, ESearch;
static int EditFocus;               /* 0 none, 1 tag, 2 caption, 3 search */
static BOOLEAN CaretOn = TRUE;
static ULONGLONG CaretAt;
static CHAR Status[160];

/* the photo open in the viewer */
static PIX Open;
static ULONG OpenPhoto = (ULONG)-1;
static FIX Fix;
static BOOLEAN FixPane, Cropping, Fixed;
static PSURFACE Preview;            /* turned, cropped, fitted, fixed */
static LONG PreviewBoxW, PreviewBoxH;
static BOOLEAN PreviewDirty = TRUE;
static RECT CropDraft;              /* the crop being dragged, in the turned photo's pixels */
static UCHAR OpenTurn;              /* the turn the viewer edits (saved with Save) */

static ULONG Picked(VOID) { ULONG n = 0; for (ULONG i = 0; i < ViewCount; i++) if (Ph[View[i]].Selected) n++; return n; }
static PHOTO *First(VOID) { for (ULONG i = 0; i < ViewCount; i++) if (Ph[View[i]].Selected) return &Ph[View[i]]; return NULL; }

/* ================================================================ the Ribbon */
enum { EL_NAV = 50, EL_GRID, EL_SCROLL, EL_INFO_STARS, EL_INFO_TAG, EL_INFO_CAPTION, EL_SEARCH, EL_PHOTO, EL_STRIP, EL_PREV, EL_NEXT,
       EL_SLIDER = 70, EL_FIXAPPLY = 80, EL_FIXRESET, EL_INFO_TAGX = 100, EL_NAVITEM = 300 };
enum {
    ID_SHOW = OFC_FIRST, ID_ROTL, ID_ROTR, ID_DELETE, ID_RATE, ID_TAG, ID_CAPTION, ID_BACKGROUND, ID_MOVIE, ID_OPENFOLDER,
    ID_SMALL, ID_MEDIUM, ID_LARGE, ID_SELALL, ID_REFRESH, ID_VIEWING,
    ID_AUTO, ID_CROP, ID_FINETUNE, ID_EFFECTS, ID_REVERT, ID_SAVE, ID_SAVECOPY, ID_CLOSEPHOTO, ID_EROTL, ID_EROTR,
};
enum { M_RATE = 2000 };

static const OFC_ITEM OrgItems[] = {
    { ID_ROTL, OB_BUTTON, G_ROTATE, 0, "Rotate Left", 0, "Rotate Left (Ctrl+,)" },
    { ID_ROTR, OB_BUTTON, G_ROTATE, OF_ROW, "Rotate Right", 0, "Rotate Right (Ctrl+.)" },
    { ID_DELETE, OB_BUTTON, G_DELETE, OF_ROW, "Delete", 0, "Delete\nMove the picked photos to the Garbage Bin." },
};
static const OFC_ITEM ManItems[] = {
    { ID_RATE, OB_MENU, G_STAR, OF_LARGE, "Rate", 0, "Rate\nGive the picked photos one to five stars (Ctrl+1 to Ctrl+5)." },
    { ID_TAG, OB_BUTTON, G_TAG, OF_LARGE, "Tag", 0, "Tag (Ctrl+T)\nWords to find the photos by: people, places, events." },
    { ID_CAPTION, OB_BUTTON, G_TEXTBOX, OF_LARGE, "Caption", 0, "Caption\nA line about the photo; slide shows show it." },
};
static const OFC_ITEM ShareItems[] = {
    { ID_SHOW, OB_BUTTON, G_PLAY, OF_LARGE, "Slide\nShow", 0, "Slide Show (F12)\nShow the photos full screen." },
    { ID_MOVIE, OB_BUTTON, G_TRANSITION, OF_LARGE, "Make a\nMovie", 0, "Make a Movie\nOpen the picked photos in Apex Film Editor." },
    { ID_BACKGROUND, OB_BUTTON, G_THEME, 0, "Set as Background", 0, "Set as Desktop Background" },
    { ID_OPENFOLDER, OB_BUTTON, G_FOLDER, OF_ROW, "Open Folder", 0, "Open the photo's folder" },
};
static const OFC_ITEM ViewItems[] = {
    { ID_SMALL, OB_TOGGLE, G_NONE, 0, "Small", 0, "Small thumbnails" },
    { ID_MEDIUM, OB_TOGGLE, G_NONE, OF_ROW, "Medium", 0, "Medium thumbnails" },
    { ID_LARGE, OB_TOGGLE, G_NONE, OF_ROW, "Large", 0, "Large thumbnails" },
    { ID_SELALL, OB_BUTTON, G_SELECT, OF_COL, "Select All", 0, "Select All (Ctrl+A)" },
    { ID_REFRESH, OB_BUTTON, G_REFRESH, OF_ROW, "Refresh", 0, "Look for new photos (F5)" },
};
static const OFC_GROUP HomeGroups[] = {
    OFC_GROUP_OF("Organize", OrgItems, 0), OFC_GROUP_OF("Manage", ManItems, 0), OFC_GROUP_OF("Share", ShareItems, 0), OFC_GROUP_OF("View", ViewItems, 0),
};
static const OFC_ITEM AdjItems[] = {
    { ID_AUTO, OB_BUTTON, G_SPELL, OF_LARGE, "Auto\nAdjust", 0, "Auto Adjust\nFix the brightness and colour for you." },
    { ID_CROP, OB_TOGGLE, G_SELECT, OF_LARGE, "Crop", 0, "Crop\nDrag across the photo to keep only part of it." },
    { ID_FINETUNE, OB_TOGGLE, G_FILL, OF_LARGE, "Fine\nTune", 0, "Fine Tune\nExposure and colour, by hand." },
    { ID_EROTL, OB_BUTTON, G_ROTATE, 0, "Rotate Left", 0, "Rotate Left" },
    { ID_EROTR, OB_BUTTON, G_ROTATE, OF_ROW, "Rotate Right", 0, "Rotate Right" },
};
static const OFC_ITEM FxItems[] = {
    { ID_EFFECTS, OB_GALLERY, G_NONE, 0, "Effects", 330, "Effects\nBlack and white, sepia and other looks." },
};
static const OFC_ITEM SaveItems[] = {
    { ID_SAVE, OB_BUTTON, G_SAVE, OF_LARGE, "Save", 0, "Save (Ctrl+S)\nKeep the changes. The original is kept, for Revert." },
    { ID_SAVECOPY, OB_BUTTON, G_SAVEAS, 0, "Save a Copy", 0, "Save a Copy\nA new file with the changes; this one stays as it is." },
    { ID_REVERT, OB_BUTTON, G_UNDO, OF_ROW, "Revert", 0, "Revert to Original\nUndo every change ever saved to this photo." },
    { ID_CLOSEPHOTO, OB_BUTTON, G_CLOSE, OF_ROW, "Close", 0, "Back to the gallery (Esc)" },
};
static const OFC_GROUP EditGroups[] = { OFC_GROUP_OF("Adjustments", AdjItems, 0), OFC_GROUP_OF("Effects", FxItems, 0), OFC_GROUP_OF("Save", SaveItems, 0) };
static const OFC_TAB Tabs[] = {
    OFC_TAB_OF("Home", HomeGroups),
    { "Edit", EditGroups, ARRAYSIZE(EditGroups), ID_VIEWING, "Photo Tools", RGB(0, 150, 190) },
};

static VOID GetState(int Id, OFC_STATE *s)
{
    ULONG n = Mode == 1 ? 1 : Picked();
    switch (Id) {
    case ID_VIEWING: s->Checked = Mode == 1; break;
    case ID_ROTL: case ID_ROTR: case ID_DELETE: case ID_RATE: case ID_TAG: case ID_CAPTION: case ID_MOVIE: s->Disabled = !n; break;
    case ID_BACKGROUND: case ID_OPENFOLDER: s->Disabled = n != 1; break;
    case ID_SHOW: s->Disabled = !ViewCount; break;
    case ID_SMALL: s->Checked = ThumbSize < 130; break;
    case ID_MEDIUM: s->Checked = ThumbSize >= 130 && ThumbSize < 190; break;
    case ID_LARGE: s->Checked = ThumbSize >= 190; break;
    case ID_CROP: s->Checked = Cropping; break;
    case ID_FINETUNE: s->Checked = FixPane; break;
    case ID_EFFECTS: s->Count = FX_COUNT; s->Selected = Fix.Effect; s->TileW = 52; s->TileH = 56; break;
    case ID_SAVE: s->Disabled = !Fixed; break;
    }
}

static VOID DrawTile(int Id, LONG Index, PSURFACE s, RECT r, BOOLEAN Hot)
{
    UNREFERENCED_PARAMETER(Id); UNREFERENCED_PARAMETER(Hot);
    /* the photo's thumbnail with the effect */
    PHOTO *p = OpenPhoto < PhCount ? &Ph[OpenPhoto] : NULL;
    RECT pic = MakeRect(r.left + 4, r.top + 3, r.right - r.left - 8, r.bottom - r.top - 20);
    if (p && p->Thumb) {
        PSURFACE t = GdiCreateSurface(pic.right - pic.left, pic.bottom - pic.top);
        if (t) {
            GdiSetClip(t, NULL);
            GdiStretchSurface(t, MakeRect(0, 0, t->Width, t->Height), p->Thumb, MakeRect(0, 0, p->Thumb->Width, p->Thumb->Height), 0);
            FIX f = { 0 };
            f.Effect = (int)Index;
            ApplyFix(t, &f);
            GdiBlit(s, pic.left, pic.top, t);
            GdiFreeSurface(t);
        }
    } else GdiFillRect(s, pic, RGB(200, 204, 210));
    FontDrawFit(s, Apxw.FontSmall, r.left + 3, r.bottom - 5, Index == FX_BW ? "B & W" : EffectNames[Index], RGB(40, 44, 52), r.right - r.left - 6);
}

static OFC_BAR Bar = { &App, Tabs, ARRAYSIZE(Tabs), GetState, DrawTile, NULL, 0, NULL, NULL };

/* ================================================================ layout */
#define NAV_W 196
#define INFO_W 236
#define STRIP_H 76
static RECT Content(RECT c) { return OfcContentRect(&Bar, c); }
static RECT NavRect(RECT c) { RECT cc = Content(c); return (RECT){ cc.left, cc.top, cc.left + NAV_W, cc.bottom }; }
static RECT InfoRect(RECT c) { RECT cc = Content(c); return (RECT){ cc.right - INFO_W, cc.top, cc.right, cc.bottom }; }
static RECT GridRect(RECT c) { RECT cc = Content(c); return (RECT){ cc.left + NAV_W, cc.top + 40, cc.right - INFO_W, cc.bottom }; }
static RECT SearchRect(RECT c) { RECT g = GridRect(c); return MakeRect(g.right - 230, g.top - 34, 220, 26); }
static RECT StageRect(RECT c) { RECT cc = Content(c); return (RECT){ cc.left, cc.top, cc.right - (FixPane ? INFO_W : 0), cc.bottom - STRIP_H }; }
static RECT StripRect(RECT c) { RECT cc = Content(c); return (RECT){ cc.left, cc.bottom - STRIP_H, cc.right - (FixPane ? INFO_W : 0), cc.bottom }; }

/* the grid: rows of cells, with a header above each month */
#define HEAD_H 36
#define GAP 10
typedef struct { LONG Y; ULONG Index; BOOLEAN Head; LONG Month; } GRIDITEM;
static LONG CellW(VOID) { return ThumbSize + 2 * GAP; }
static LONG CellH(VOID) { return ThumbSize + 2 * GAP; }
static LONG Columns(RECT g) { return MAX(1, (g.right - g.left - 15 - 12) / CellW()); }

/* where photo k of the view is (x, y from the grid's top-left, before scrolling); and the total height */
static LONG Place(RECT g, ULONG k, PLONG X, PLONG Y)
{
    LONG cols = Columns(g), y = 0, col = 0;
    LONG prevMo = -1;
    for (ULONG i = 0; i < ViewCount; i++) {
        LONG mo = MonthOf(Ph[View[i]].Day);
        if (mo != prevMo) { if (col) y += CellH(); col = 0; y += HEAD_H; prevMo = mo; }
        if (i == k) { *X = 12 + col * CellW(); *Y = y; }
        if (++col == cols) { col = 0; y += CellH(); }
    }
    if (col) y += CellH();
    return y + 20;
}

static LONG GridHeight(RECT g) { LONG x, y; return Place(g, (ULONG)-1, &x, &y); }

static int PhotoAt(RECT g, LONG x, LONG y)
{
    LONG cols = Columns(g), yy = 0, col = 0, prevMo = -1;
    x -= g.left;
    y = y - g.top + Scroll;
    for (ULONG i = 0; i < ViewCount; i++) {
        LONG mo = MonthOf(Ph[View[i]].Day);
        if (mo != prevMo) { if (col) yy += CellH(); col = 0; yy += HEAD_H; prevMo = mo; }
        LONG cx = 12 + col * CellW();
        if (x >= cx && x < cx + CellW() && y >= yy && y < yy + CellH()) return (int)i;
        if (++col == cols) { col = 0; yy += CellH(); }
        if (yy > y + CellH()) break;
    }
    return -1;
}

/* ================================================================ the left: what to show */
typedef struct { int Kind, Index; CHAR Text[64]; BOOLEAN Head; } NAVROW;
static NAVROW NavRows[200];
static ULONG NavCount;
static VOID BuildNav(VOID)
{
    NavCount = 0;
    #define ROW(k, i, h, ...) do { if (NavCount < ARRAYSIZE(NavRows)) { NavRow_ = &NavRows[NavCount++]; NavRow_->Kind = k; NavRow_->Index = i; NavRow_->Head = h; _snprintf(NavRow_->Text, 64, __VA_ARGS__); } } while (0)
    NAVROW *NavRow_;
    ROW(NAV_ALL, 0, FALSE, "All photos (%lu)", PhCount);
    ROW(-1, 0, TRUE, "Folders");
    for (ULONG i = 0; i < FolderCount; i++) ROW(NAV_FOLDER, (int)i, FALSE, "%s", Folders[i].Name);
    ROW(-1, 0, TRUE, "Date taken");
    for (ULONG i = 0; i < MonthCount && i < 24; i++) { CHAR m[32]; MonthName(Months[i], m, sizeof(m)); ROW(NAV_MONTH, (int)i, FALSE, "%s", m); }
    ROW(-1, 0, TRUE, "Tags");
    for (ULONG i = 0; i < TagCount; i++) ROW(NAV_TAG, (int)i, FALSE, "%s", Tags[i]);
    ROW(NAV_UNTAGGED, 0, FALSE, "Not tagged");
    ROW(-1, 0, TRUE, "Ratings");
    for (int r = 5; r >= 1; r--) ROW(NAV_RATING, r, FALSE, r == 5 ? "5 stars" : "%d stars or more", r);
    ROW(NAV_RATING, 0, FALSE, "Not rated");
    #undef ROW
}
static LONG NavScroll;
#define NAV_ROW 22

/* ================================================================ painting */
static VOID Stars(PSURFACE s, LONG x, LONG y, int n, ULONG On)
{
    static const char *const star[9] = { "....#....", "...###...", "...###...", "#########", ".#######.", "..#####..", "..##.##..", ".##...##.", ".#.....#." };
    for (int i = 0; i < n; i++)
        for (int r = 0; r < 9; r++)
            for (int k = 0; k < 9; k++)
                if (star[r][k] == '#') GdiFillRect(s, MakeRect(x + i * 11 + k, y + r, 1, 1), On);
}

static VOID PaintGallery(PSHWINDOW w, PSURFACE s, RECT c)
{
    RECT clip = s->Clip, x;
    /* the left */
    RECT nav = NavRect(c);
    if (IntersectRect(&x, &clip, &nav)) {
        GdiSetClip(s, &x);
        GdiGradientRect(s, nav, RGB(244, 247, 250), RGB(232, 238, 244));
        GdiFillRect(s, MakeRect(nav.right - 1, nav.top, 1, nav.bottom - nav.top), RGB(196, 204, 214));
        LONG y = nav.top + 8 - NavScroll;
        for (ULONG i = 0; i < NavCount; i++) {
            NAVROW *r = &NavRows[i];
            RECT rr = MakeRect(nav.left + 6, y, NAV_W - 12, NAV_ROW);
            if (r->Head) { y += 6; FontDraw(s, Apxw.FontSmall, rr.left + 6, y + 15, r->Text, RGB(90, 104, 124)); y += NAV_ROW; continue; }
            BOOLEAN on = r->Kind == NavKind && (r->Kind == NAV_ALL || r->Kind == NAV_UNTAGGED || r->Index == NavIndex);
            if (on) GdiRoundRect(s, rr, 3, RGB(204, 228, 247), RGB(204, 228, 247));
            else if (w->Hot == EL_NAVITEM + (int)i) GdiRoundRect(s, rr, 3, RGB(229, 241, 251), RGB(229, 241, 251));
            if (r->Kind == NAV_RATING && r->Index) { Stars(s, rr.left + 14, rr.top + 7, r->Index, RGB(240, 170, 20)); if (r->Index < 5) FontDraw(s, Apxw.FontSmall, rr.left + 20 + r->Index * 11, rr.top + 15, "or more", RGB(60, 70, 84)); }
            else FontDrawFit(s, Apxw.FontUi, rr.left + 14, rr.top + 16, r->Text, RGB(24, 34, 48), rr.right - rr.left - 18);
            y += NAV_ROW;
        }
        GdiSetClip(s, &clip);
    }
    /* above the grid: what it is, and the search box */
    RECT g = GridRect(c);
    RECT top = { g.left, g.top - 40, g.right, g.top };
    GdiFillRect(s, top, RGB(255, 255, 255));
    CHAR t[96];
    if (NavKind == NAV_ALL) strcpy(t, "All photos");
    else { for (ULONG i = 0; i < NavCount; i++) if (NavRows[i].Kind == NavKind && NavRows[i].Index == NavIndex) strncpy(t, NavRows[i].Text, sizeof(t) - 1); }
    if (NavKind == NAV_RATING) _snprintf(t, sizeof(t), NavIndex ? "Rated %d star%s or more" : "Not rated", NavIndex, NavIndex == 1 ? "" : "s");
    FontDrawFit(s, Apxw.FontDisplay, top.left + 14, top.top + 28, t, RGB(20, 40, 70), top.right - top.left - 260);
    RECT sr = SearchRect(c);
    ShEditPaint(s, sr, &ESearch, EditFocus == 3, CaretOn);
    if (!ESearch.Text[0] && EditFocus != 3) FontDraw(s, Apxw.FontUi, sr.left + 6, sr.top + 17, "Search names, tags, captions", RGB(150, 156, 168));
    /* the grid */
    if (IntersectRect(&x, &clip, &g)) {
        GdiSetClip(s, &x);
        GdiFillRect(s, g, RGB(255, 255, 255));
        LONG cols = Columns(g), yy = 0, col = 0, prevMo = -1;
        for (ULONG i = 0; i < ViewCount; i++) {
            PHOTO *p = &Ph[View[i]];
            LONG mo = MonthOf(p->Day);
            if (mo != prevMo) {
                if (col) yy += CellH();
                col = 0;
                LONG hy = g.top + yy - Scroll;
                if (hy + HEAD_H > g.top && hy < g.bottom) {
                    CHAR m[48], n2[64];
                    MonthName(mo, m, sizeof(m));
                    ULONG count = 0;
                    for (ULONG k = 0; k < ViewCount; k++) if (MonthOf(Ph[View[k]].Day) == mo) count++;
                    _snprintf(n2, sizeof(n2), "%s  (%lu)", m, count);
                    FontDraw(s, Apxw.FontUiBold, g.left + 16, hy + 24, n2, RGB(30, 60, 100));
                    GdiFillRect(s, MakeRect(g.left + 16 + FontMeasure(Apxw.FontUiBold, n2) + 10, hy + 19, g.right - g.left - 60 - FontMeasure(Apxw.FontUiBold, n2), 1), RGB(214, 222, 232));
                }
                yy += HEAD_H;
                prevMo = mo;
            }
            LONG cx = g.left + 12 + col * CellW(), cy = g.top + yy - Scroll;
            if (cy + CellH() > g.top && cy < g.bottom) {
                RECT cell = MakeRect(cx + 2, cy + 2, CellW() - 4, CellH() - 4);
                if (p->Selected) { GdiRoundRect(s, cell, 4, RGB(204, 228, 247), RGB(204, 228, 247)); GdiRoundFrame(s, cell, 4, RGB(132, 172, 221)); }
                else if (w->Hot == EL_GRID && PhotoAt(g, ShMouseX - ShClientRect(w).left + c.left, ShMouseY - ShClientRect(w).top + c.top) == (int)i) GdiRoundRect(s, cell, 4, RGB(229, 241, 251), RGB(229, 241, 251));
                if (p->Thumb) {
                    LONG tw, th;
                    FitIn(p->Thumb->Width, p->Thumb->Height, ThumbSize, ThumbSize, &tw, &th, TRUE);
                    RECT d = MakeRect(cx + GAP + (ThumbSize - tw) / 2, cy + GAP + (ThumbSize - th) / 2, tw, th);
                    GdiFillRect(s, MakeRect(d.left + 2, d.top + 2, tw, th), ARGB(50, 0, 0, 0));
                    GdiStretchSurface(s, d, p->Thumb, MakeRect(0, 0, p->Thumb->Width, p->Thumb->Height), 0);
                    GdiRoundFrame(s, d, 0, RGB(220, 224, 230));
                } else {
                    RECT d = MakeRect(cx + GAP + ThumbSize / 6, cy + GAP + ThumbSize / 6, ThumbSize * 2 / 3, ThumbSize * 2 / 3);
                    GdiFillRect(s, d, RGB(238, 241, 245));
                    OfcGlyph(s, d, G_PICTURE, p->Failed ? RGB(200, 90, 80) : RGB(170, 178, 190));
                }
                if (p->Rating) Stars(s, cx + GAP + 2, cy + CellH() - 14, p->Rating, RGB(240, 170, 20));
            }
            if (++col == cols) { col = 0; yy += CellH(); }
            if (g.top + yy - Scroll > g.bottom) break;
        }
        if (!ViewCount) {
            FontDraw(s, Apxw.FontUi, g.left + 24, g.top + 40, PhCount ? "No photos here." : "No photos yet. Put photos in your Pictures folder and they show up here.", RGB(110, 118, 130));
        }
        GdiSetClip(s, &clip);
        LvScrollPaint(s, MakeRect(g.right - 15, g.top, 15, g.bottom - g.top), Scroll, g.bottom - g.top, GridHeight(g), w->Hot == EL_SCROLL);
    }
}

static VOID PaintInfo(PSHWINDOW w, PSURFACE s, RECT c)
{
    RECT r = InfoRect(c), clip = s->Clip, x;
    if (!IntersectRect(&x, &clip, &r)) return;
    GdiSetClip(s, &x);
    GdiGradientRect(s, r, RGB(246, 248, 251), RGB(234, 239, 245));
    GdiFillRect(s, MakeRect(r.left, r.top, 1, r.bottom - r.top), RGB(196, 204, 214));
    LONG y = r.top + 14, lx = r.left + 14, w2 = INFO_W - 28;
    ULONG n = Mode == 1 ? 1 : Picked();
    PHOTO *p = Mode == 1 && OpenPhoto < PhCount ? &Ph[OpenPhoto] : First();
    if (!n || !p) {
        FontDraw(s, Apxw.FontUiBold, lx, y + 14, "Info", RGB(30, 50, 80));
        CHAR t[96];
        _snprintf(t, sizeof(t), "%lu photos", ViewCount);
        FontDraw(s, Apxw.FontUi, lx, y + 40, t, RGB(60, 70, 84));
        ShDrawWrapped(s, Apxw.FontSmall, lx, y + 66, w2, "Pick a photo to see its details, rate it and tag it. Double-click one to view and fix it.", RGB(110, 118, 130), 6);
        GdiSetClip(s, &clip);
        return;
    }
    if (n > 1) {
        CHAR t[64];
        _snprintf(t, sizeof(t), "%lu photos picked", n);
        FontDraw(s, Apxw.FontUiBold, lx, y + 14, t, RGB(30, 50, 80));
        y += 30;
    } else {
        FontDrawFit(s, Apxw.FontUiBold, lx, y + 14, p->Name, RGB(30, 50, 80), w2);
        y += 26;
        CHAR d[64], line[96];
        OfcDateLong(p->Day, d, sizeof(d));
        FontDrawFit(s, Apxw.FontSmall, lx, y + 12, d, RGB(70, 80, 96), w2);
        y += 18;
        LONG mm = p->Minute;
        _snprintf(line, sizeof(line), "%ld:%02ld %s", mm / 60 % 12 ? mm / 60 % 12 : 12, mm % 60, mm < 720 ? "AM" : "PM");
        FontDraw(s, Apxw.FontSmall, lx, y + 12, line, RGB(70, 80, 96));
        y += 18;
        if (p->W) { _snprintf(line, sizeof(line), "%ld x %ld pixels, %lu KB", p->Turn & 1 ? p->H : p->W, p->Turn & 1 ? p->W : p->H, (p->Size + 1023) / 1024); FontDraw(s, Apxw.FontSmall, lx, y + 12, line, RGB(70, 80, 96)); y += 18; }
        FontDrawFit(s, Apxw.FontSmall, lx, y + 12, Folders[p->Folder].Name, RGB(70, 80, 96), w2);
        y += 22;
    }
    /* rating */
    y += 6;
    FontDraw(s, Apxw.FontSmall, lx, y + 12, "RATING", RGB(90, 104, 124));
    y += 18;
    int hot = w->Hot == EL_INFO_STARS ? LvStarAt(lx, y, ShMouseX - ShClientRect(w).left + c.left, ShMouseY - ShClientRect(w).top + c.top) : -1;
    LvStars(s, lx, y, p->Rating, hot > 0 ? hot - 1 : -1);
    y += 28;
    /* tags */
    FontDraw(s, Apxw.FontSmall, lx, y + 12, "TAGS", RGB(90, 104, 124));
    y += 18;
    LONG tx = lx;
    int k = 0;
    for (PCSTR q = p->Tags; *q; ) {
        while (*q == ' ' || *q == ',') q++;
        PCSTR e = q;
        while (*e && *e != ',') e++;
        PCSTR z = e;
        while (z > q && z[-1] == ' ') z--;
        if (z > q) {
            CHAR t[32];
            ULONG len = MIN((ULONG)(z - q), 31u);
            memcpy(t, q, len);
            t[len] = 0;
            LONG cw = FontMeasure(Apxw.FontSmall, t) + 28;
            if (tx + cw > lx + w2) { tx = lx; y += 24; }
            RECT chip = MakeRect(tx, y, cw, 20);
            GdiRoundRect(s, chip, 10, RGB(220, 234, 248), RGB(208, 226, 244));
            FontDraw(s, Apxw.FontSmall, tx + 9, y + 14, t, RGB(20, 50, 90));
            ULONG xc = w->Hot == EL_INFO_TAGX + k ? RGB(200, 40, 40) : RGB(90, 110, 140);
            GdiLine(s, chip.right - 13, y + 7, chip.right - 8, y + 12, xc);
            GdiLine(s, chip.right - 8, y + 7, chip.right - 13, y + 12, xc);
            tx += cw + 4;
            k++;
        }
        q = e;
    }
    if (k) y += 26;
    RECT te = MakeRect(lx, y, w2, 24);
    ShEditPaint(s, te, &ETag, EditFocus == 1, CaretOn);
    if (!ETag.Text[0] && EditFocus != 1) FontDraw(s, Apxw.FontUi, te.left + 6, te.top + 17, "Add tags", RGB(150, 156, 168));
    y += 34;
    if (n == 1) {
        FontDraw(s, Apxw.FontSmall, lx, y + 12, "CAPTION", RGB(90, 104, 124));
        y += 18;
        RECT ce = MakeRect(lx, y, w2, 24);
        ShEditPaint(s, ce, &ECaption, EditFocus == 2, CaretOn);
        if (!ECaption.Text[0] && EditFocus != 2) FontDraw(s, Apxw.FontUi, ce.left + 6, ce.top + 17, "Add a caption", RGB(150, 156, 168));
    }
    GdiSetClip(s, &clip);
}

/* where the info pane's parts are (for clicks): computed the way PaintInfo lays them out */
static VOID InfoLayout(RECT c, PLONG StarsY, PRECT TagEdit, PRECT CapEdit, RECT *Chips, int *ChipCount)
{
    RECT r = InfoRect(c);
    LONG y = r.top + 14, lx = r.left + 14, w2 = INFO_W - 28;
    ULONG n = Mode == 1 ? 1 : Picked();
    PHOTO *p = Mode == 1 && OpenPhoto < PhCount ? &Ph[OpenPhoto] : First();
    *ChipCount = 0;
    *StarsY = -1000;
    *TagEdit = *CapEdit = (RECT){ 0 };
    if (!n || !p) return;
    if (n > 1) y += 30;
    else { y += 26 + 18 + 18 + (p->W ? 18 : 0) + 22; }
    y += 6 + 18;
    *StarsY = y;
    y += 28 + 18;
    LONG tx = lx;
    for (PCSTR q = p->Tags; *q; ) {
        while (*q == ' ' || *q == ',') q++;
        PCSTR e = q;
        while (*e && *e != ',') e++;
        PCSTR z = e;
        while (z > q && z[-1] == ' ') z--;
        if (z > q) {
            CHAR t[32];
            ULONG len = MIN((ULONG)(z - q), 31u);
            memcpy(t, q, len);
            t[len] = 0;
            LONG cw = FontMeasure(Apxw.FontSmall, t) + 28;
            if (tx + cw > lx + w2) { tx = lx; y += 24; }
            if (*ChipCount < 20) Chips[(*ChipCount)++] = MakeRect(tx + cw - 18, y, 16, 20);
            tx += cw + 4;
        }
        q = e;
    }
    if (*ChipCount) y += 26;
    *TagEdit = MakeRect(lx, y, w2, 24);
    y += 34 + 18;
    if (n == 1) *CapEdit = MakeRect(lx, y, w2, 24);
}

/* ---------------------------------------------------------------- the viewer */
static VOID LoadOpen(VOID)
{
    FreePix(&Open);
    OpenPhoto = Cur < ViewCount ? View[Cur] : (ULONG)-1;
    memset(&Fix, 0, sizeof(Fix));
    Cropping = Fixed = FALSE;
    CropDraft = (RECT){ 0 };
    if (OpenPhoto < PhCount) {
        PHOTO *p = &Ph[OpenPhoto];
        OpenTurn = p->Turn;
        if (!DecodeFile(p->Path, &Open, p)) p->Failed = TRUE;
        else { p->W = Open.W; p->H = Open.H; if (!p->Thumb) MakeThumb(p); }
    }
    PreviewDirty = TRUE;
}

static VOID OpenSize(PLONG W, PLONG H)
{
    LONG tw = OpenTurn & 1 ? Open.H : Open.W, th = OpenTurn & 1 ? Open.W : Open.H;
    *W = tw; *H = th;
}

/* the photo's place on the stage, and its scale (stage pixels per photo pixel, in 1/1024) */
static RECT PhotoRect(RECT c, PLONG Scale)
{
    RECT st = StageRect(c);
    LONG pw, ph, w, h;
    OpenSize(&pw, &ph);
    RECT crop = Fix.Crop;
    if (!Cropping && !RectEmpty(&crop)) { pw = crop.right - crop.left; ph = crop.bottom - crop.top; }
    FitIn(pw, ph, st.right - st.left - 40, st.bottom - st.top - 40, &w, &h, FALSE);
    if (Scale) *Scale = pw ? (LONG)((LONGLONG)w * 1024 / pw) : 1024;
    return MakeRect(st.left + (st.right - st.left - w) / 2, st.top + (st.bottom - st.top - h) / 2, w, h);
}

static VOID BuildPreview(RECT c)
{
    if (Preview) { GdiFreeSurface(Preview); Preview = NULL; }
    PreviewDirty = FALSE;
    if (!Open.Px) return;
    RECT pr = PhotoRect(c, NULL);
    Preview = Render(&Open, OpenTurn, Cropping ? (RECT){ 0 } : Fix.Crop, pr.right - pr.left, pr.bottom - pr.top);
    ApplyFix(Preview, &Fix);
    RECT st = StageRect(c);
    PreviewBoxW = st.right - st.left;
    PreviewBoxH = st.bottom - st.top;
}

static PCSTR const FixNames[5] = { "Brightness", "Contrast", "Temperature", "Tint", "Saturation" };
static PLONG FixValue(int i) { return i == 0 ? &Fix.Bright : i == 1 ? &Fix.Contrast : i == 2 ? &Fix.Temp : i == 3 ? &Fix.Tint : &Fix.Sat; }
static RECT SliderRect(RECT c, int i) { RECT r = InfoRect(c); return MakeRect(r.left + 16, r.top + 70 + i * 56, INFO_W - 32, 22); }

static VOID PaintViewer(PSHWINDOW w, PSURFACE s, RECT c)
{
    RECT st = StageRect(c), clip = s->Clip, x;
    if (PreviewDirty || st.right - st.left != PreviewBoxW || st.bottom - st.top != PreviewBoxH) BuildPreview(c);
    if (IntersectRect(&x, &clip, &st)) {
        GdiSetClip(s, &x);
        GdiGradientRect(s, st, RGB(38, 42, 50), RGB(22, 24, 30));
        RECT pr = PhotoRect(c, NULL);
        if (Preview) {
            GdiFillRect(s, MakeRect(pr.left + 4, pr.top + 5, pr.right - pr.left, pr.bottom - pr.top), ARGB(90, 0, 0, 0));
            GdiBlit(s, pr.left, pr.top, Preview);
        } else FontDraw(s, Apxw.FontUi, st.left + 30, st.top + 40, "This photo can't be shown.", RGB(220, 220, 220));
        if (Cropping && Preview) {
            LONG k;
            PhotoRect(c, &k);
            RECT cr = CropDraft;
            if (!RectEmpty(&cr)) {
                RECT sc = { pr.left + cr.left * k / 1024, pr.top + cr.top * k / 1024, pr.left + cr.right * k / 1024, pr.top + cr.bottom * k / 1024 };
                /* darken outside the crop */
                GdiFillRect(s, (RECT){ pr.left, pr.top, pr.right, sc.top }, ARGB(140, 0, 0, 0));
                GdiFillRect(s, (RECT){ pr.left, sc.bottom, pr.right, pr.bottom }, ARGB(140, 0, 0, 0));
                GdiFillRect(s, (RECT){ pr.left, sc.top, sc.left, sc.bottom }, ARGB(140, 0, 0, 0));
                GdiFillRect(s, (RECT){ sc.right, sc.top, pr.right, sc.bottom }, ARGB(140, 0, 0, 0));
                GdiRoundFrame(s, sc, 0, RGB(255, 255, 255));
                for (int t = 1; t < 3; t++) {               /* thirds */
                    GdiFillRect(s, MakeRect(sc.left + (sc.right - sc.left) * t / 3, sc.top, 1, sc.bottom - sc.top), ARGB(110, 255, 255, 255));
                    GdiFillRect(s, MakeRect(sc.left, sc.top + (sc.bottom - sc.top) * t / 3, sc.right - sc.left, 1), ARGB(110, 255, 255, 255));
                }
            }
            RECT tip = MakeRect(st.left + 16, st.top + 12, 420, 26);
            GdiRoundRect(s, tip, 13, ARGB(200, 0, 0, 0), ARGB(200, 0, 0, 0));
            FontDraw(s, Apxw.FontUi, tip.left + 12, tip.top + 18, "Drag across the photo, then click Crop again to keep that part.", RGB(255, 255, 255));
        }
        /* previous / next */
        for (int k = 0; k < 2; k++) {
            RECT b = MakeRect(k ? st.right - 52 : st.left + 12, (st.top + st.bottom) / 2 - 24, 40, 48);
            BOOLEAN en = k ? Cur + 1 < ViewCount : Cur > 0;
            if (!en) continue;
            BOOLEAN hot = w->Hot == (k ? EL_NEXT : EL_PREV);
            GdiRoundRect(s, b, 6, ARGB(hot ? 170 : 90, 0, 0, 0), ARGB(hot ? 170 : 90, 0, 0, 0));
            LONG cx = (b.left + b.right) / 2, cy = (b.top + b.bottom) / 2, d = k ? 1 : -1;
            for (int t = 0; t < 2; t++) { GdiLine(s, cx - 4 * d + t, cy - 10, cx + 5 * d + t, cy, RGB(255, 255, 255)); GdiLine(s, cx + 5 * d + t, cy, cx - 4 * d + t, cy + 10, RGB(255, 255, 255)); }
        }
        GdiSetClip(s, &clip);
    }
    /* the film strip */
    RECT sr = StripRect(c);
    if (IntersectRect(&x, &clip, &sr)) {
        GdiSetClip(s, &x);
        GdiFillRect(s, sr, RGB(28, 30, 36));
        LONG tw = 64, gap = 6, mid = (sr.left + sr.right) / 2;
        for (ULONG i = 0; i < ViewCount; i++) {
            LONG off = (LONG)i - (LONG)Cur;
            LONG tx = mid - tw / 2 + off * (tw + gap);
            if (tx + tw < sr.left || tx > sr.right) continue;
            PHOTO *p = &Ph[View[i]];
            RECT cell = MakeRect(tx, sr.top + 8, tw, STRIP_H - 16);
            if (i == Cur) GdiRoundRect(s, InflateRectR(cell, 3), 3, RGB(0, 150, 210), RGB(0, 150, 210));
            if (p->Thumb) {
                LONG w3, h3;
                FitIn(p->Thumb->Width, p->Thumb->Height, tw, STRIP_H - 16, &w3, &h3, TRUE);
                GdiStretchSurface(s, MakeRect(tx + (tw - w3) / 2, cell.top + (STRIP_H - 16 - h3) / 2, w3, h3), p->Thumb, MakeRect(0, 0, p->Thumb->Width, p->Thumb->Height), 0);
            } else GdiFillRect(s, cell, RGB(60, 64, 72));
        }
        GdiSetClip(s, &clip);
    }
    /* Fine Tune */
    if (FixPane) {
        RECT r = InfoRect(c);
        if (IntersectRect(&x, &clip, &r)) {
            GdiSetClip(s, &x);
            GdiGradientRect(s, r, RGB(246, 248, 251), RGB(234, 239, 245));
            GdiFillRect(s, MakeRect(r.left, r.top, 1, r.bottom - r.top), RGB(196, 204, 214));
            FontDraw(s, Apxw.FontUiBold, r.left + 16, r.top + 26, "Fine Tune", RGB(30, 50, 80));
            FontDraw(s, Apxw.FontSmall, r.left + 16, r.top + 46, "Changes show as you go.", RGB(100, 110, 124));
            for (int i = 0; i < 5; i++) {
                RECT sl = SliderRect(c, i);
                CHAR v[40];
                _snprintf(v, sizeof(v), "%s  %s%ld", FixNames[i], *FixValue(i) > 0 ? "+" : "", *FixValue(i));
                FontDraw(s, Apxw.FontUi, sl.left, sl.top - 6, v, RGB(30, 40, 54));
                LvSlider(s, sl, *FixValue(i), -50, 50, w->Hot == EL_SLIDER + i, RGB(0, 122, 160));
            }
            RECT b1 = MakeRect(r.left + 16, r.top + 70 + 5 * 56 + 4, 96, 28), b2 = MakeRect(r.left + 120, r.top + 70 + 5 * 56 + 4, 96, 28);
            ShDrawButton(s, b1, "Reset", w->Hot == EL_FIXRESET, FALSE);
            ShDrawButton(s, b2, "Done", w->Hot == EL_FIXAPPLY, FALSE);
            GdiSetClip(s, &clip);
        }
    }
}

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    CHAR st[200], right[64];
    if (Status[0]) strcpy(st, Status);
    else if (Mode == 1 && OpenPhoto < PhCount) _snprintf(st, sizeof(st), "%lu of %lu  -  %s%s", Cur + 1, ViewCount, Ph[OpenPhoto].Name, Fixed ? "  (changed)" : "");
    else { ULONG n = Picked(); if (n) _snprintf(st, sizeof(st), "%lu of %lu picked", n, ViewCount); else _snprintf(st, sizeof(st), "%lu photos", ViewCount); }
    ULONG pending = 0;
    for (ULONG i = 0; i < PhCount; i++) if (!Ph[i].Tried) pending++;
    if (pending) _snprintf(right, sizeof(right), "Looking at photos... %lu to go", pending); else right[0] = 0;
    OfcPaintChrome(w, s, c, &Bar, st, right);
    if (Mode == 1) PaintViewer(w, s, c);
    else { PaintGallery(w, s, c); PaintInfo(w, s, c); }
    OfcOverlaysPaint(s, w->Hot);
}

/* ================================================================ doing things */
static VOID Refresh(VOID)
{
    for (ULONG i = 0; i < PhCount; i++) if (Ph[i].Thumb) GdiFreeSurface(Ph[i].Thumb);
    PhCount = 0;
    FolderCount = 0;
    WCHAR f[260];
    if (ShGetUserFolder(L"Pictures", f, ARRAYSIZE(f), FALSE)) ScanDir(f, "Pictures", 0);
    if (ShGetUserFolder(L"Downloads", f, ARRAYSIZE(f), FALSE)) ScanDir(f, "Downloads", 1);
    if (ShGetUserFolder(L"Desktop", f, ARRAYSIZE(f), FALSE)) ScanDir(f, "Desktop", 2);
    ScanDir(L"\\SystemRoot\\MEDIA\\PICTURES", "Sample Pictures", 0);
    LoadLibrary();
    CollectTags();
    if (NavKind == NAV_FOLDER && (ULONG)NavIndex >= FolderCount) NavKind = NAV_ALL;
    BuildView();
    BuildNav();
    Cur = 0;
}

static VOID Changed(VOID) { SaveLibrary(); CollectTags(); BuildNav(); ShInvalidateWindow(&Win); }

static VOID ForPicked(VOID (*Fn)(PHOTO *, LONG), LONG Arg)
{
    if (Mode == 1) { if (OpenPhoto < PhCount) Fn(&Ph[OpenPhoto], Arg); }
    else for (ULONG i = 0; i < ViewCount; i++) if (Ph[View[i]].Selected) Fn(&Ph[View[i]], Arg);
    Changed();
}
static VOID FnRate(PHOTO *p, LONG r) { p->Rating = (UCHAR)r; }
static VOID FnTurn(PHOTO *p, LONG d)
{
    p->Turn = (UCHAR)((p->Turn + d) & 3);
    if (p->Thumb) {                                                     /* the thumbnail turns too */
        PSURFACE t = p->Thumb, n = GdiCreateSurface(t->Height, t->Width);
        if (n) {
            for (LONG y = 0; y < t->Height; y++)
                for (LONG x = 0; x < t->Width; x++) {
                    ULONG c = t->Bits[y * t->Stride + x];
                    if (d == 1) n->Bits[x * n->Stride + (t->Height - 1 - y)] = c;
                    else n->Bits[(t->Width - 1 - x) * n->Stride + y] = c;
                }
            GdiFreeSurface(t);
            p->Thumb = n;
        }
    }
}
static VOID FnAddTags(PHOTO *p, LONG Arg)
{
    PCSTR add = (PCSTR)(ULONG_PTR)Arg;
    for (PCSTR q = add; *q; ) {
        while (*q == ' ' || *q == ',') q++;
        PCSTR e = q;
        while (*e && *e != ',') e++;
        PCSTR z = e;
        while (z > q && z[-1] == ' ') z--;
        if (z > q) {
            CHAR t[32];
            ULONG n = MIN((ULONG)(z - q), 31u);
            memcpy(t, q, n);
            t[n] = 0;
            ULONG have = (ULONG)strlen(p->Tags);
            if (!HasTag(p->Tags, t) && have + n + 3 < sizeof(p->Tags)) _snprintf(p->Tags + have, sizeof(p->Tags) - have, "%s%s", have ? ", " : "", t);
        }
        q = e;
    }
}
static VOID RemoveTag(PHOTO *p, int k)
{
    CHAR out[100] = "";
    int i = 0;
    for (PCSTR q = p->Tags; *q; ) {
        while (*q == ' ' || *q == ',') q++;
        PCSTR e = q;
        while (*e && *e != ',') e++;
        PCSTR z = e;
        while (z > q && z[-1] == ' ') z--;
        if (z > q) {
            if (i != k) {
                ULONG have = (ULONG)strlen(out);
                _snprintf(out + have, sizeof(out) - have, "%s%.*s", have ? ", " : "", (int)(z - q), q);
            }
            i++;
        }
        q = e;
    }
    strcpy(p->Tags, out);
}

static VOID SyncEdits(VOID)
{
    PHOTO *p = Mode == 1 && OpenPhoto < PhCount ? &Ph[OpenPhoto] : First();
    ShEditSet(&ECaption, p && Picked() <= 1 ? p->Caption : "", FALSE);
    ShEditSet(&ETag, "", FALSE);
}

static VOID GoPhoto(ULONG k)
{
    if (k >= ViewCount) return;
    Cur = k;
    LoadOpen();
    SyncEdits();
    ShInvalidateWindow(&Win);
}

static VOID ViewPhoto(ULONG k)
{
    Mode = 1;
    GoPhoto(k);
    OfcShowTab(&Bar, &Win, "Edit");
}

static VOID CloseViewer(VOID)
{
    Mode = 0;
    FreePix(&Open);
    if (Preview) { GdiFreeSurface(Preview); Preview = NULL; }
    OpenPhoto = (ULONG)-1;
    Cropping = FixPane = FALSE;
    OfcShowTab(&Bar, &Win, "Home");
    /* the photo stays picked, in view */
    for (ULONG i = 0; i < ViewCount; i++) Ph[View[i]].Selected = i == Cur;
    RECT g = GridRect(ShClientRect(&Win));
    LONG x, y;
    Place(g, Cur, &x, &y);
    if (y < Scroll || y + CellH() > Scroll + (g.bottom - g.top)) Scroll = MAX(0, y - 40);
    ShInvalidateWindow(&Win);
}

/* ---------------------------------------------------------------- saving fixes */
static BOOLEAN BackUp(PHOTO *p, PWCHAR Out)
{
    /* Originals\<a number from the path>-<name>: kept the first time only */
    ULONG h = 2166136261u;
    for (PCWSTR q = p->Path; *q; q++) { h ^= (ULONG)(*q | 32); h *= 16777619u; }
    WCHAR n[100];
    OfcToWide(n, ARRAYSIZE(n), p->Name, (ULONG)strlen(p->Name));
    _snwprintf(Out, 300, L"%s\\%08lx-%s", OrigDir, h, n);
    HANDLE f;
    if (NT_SUCCESS(ZwOpenFile(&f, Out, 0))) { ZwClose(f); return TRUE; }
    return NT_SUCCESS(OfcCopyFile(p->Path, Out));
}

static BOOLEAN WriteFixed(PCWSTR To)
{
    LONG w, h;
    OpenSize(&w, &h);
    RECT crop = Fix.Crop;
    if (!RectEmpty(&crop)) { w = crop.right - crop.left; h = crop.bottom - crop.top; }
    PSURFACE s = Render(&Open, OpenTurn, crop, w, h);
    if (!s) return FALSE;
    ApplyFix(s, &Fix);
    NTSTATUS st = ShSavePicture(To, s);
    GdiFreeSurface(s);
    return NT_SUCCESS(st);
}

static BOOLEAN Savable(PCWSTR Path) { return OfcHasExt(Path, L".jpg") || OfcHasExt(Path, L".jpeg") || OfcHasExt(Path, L".png") || OfcHasExt(Path, L".bmp"); }

static VOID SaveFix(VOID)
{
    if (OpenPhoto >= PhCount || !Open.Px) return;
    PHOTO *p = &Ph[OpenPhoto];
    if (!Savable(p->Path)) { ShErrorBox(&Win, "Save", "Changes to this kind of picture can't be saved over it. Use Save a Copy."); return; }
    WCHAR orig[300];
    if (!BackUp(p, orig)) { ShErrorBox(&Win, "Save", "The original couldn't be kept in Documents\\Apex Live\\Slideshow\\Originals, so nothing was changed."); return; }
    if (!WriteFixed(p->Path)) { ShErrorBox(&Win, "Save", "The photo couldn't be saved."); return; }
    p->Turn = 0;                                                     /* the turn is in the pixels now */
    p->Dated = TRUE;
    MakeThumb(p);
    SaveLibrary();
    LoadOpen();
    strcpy(Status, "Saved. Revert brings the original back.");
    ShFilesChanged();
}

static VOID CopyDone(PVOID Ctx, PCWSTR File)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (!File) return;
    if (!WriteFixed(File)) ShErrorBox(&Win, "Save a Copy", "The copy couldn't be saved.");
    else { strcpy(Status, "Copy saved."); ShFilesChanged(); }
}

static VOID Revert(VOID)
{
    if (OpenPhoto >= PhCount) return;
    PHOTO *p = &Ph[OpenPhoto];
    WCHAR orig[300];
    ULONG h = 2166136261u;
    for (PCWSTR q = p->Path; *q; q++) { h ^= (ULONG)(*q | 32); h *= 16777619u; }
    WCHAR n[100];
    OfcToWide(n, ARRAYSIZE(n), p->Name, (ULONG)strlen(p->Name));
    _snwprintf(orig, 300, L"%s\\%08lx-%s", OrigDir, h, n);
    HANDLE f;
    if (!NT_SUCCESS(ZwOpenFile(&f, orig, 0))) {
        if (Fixed) { memset(&Fix, 0, sizeof(Fix)); OpenTurn = p->Turn; Fixed = FALSE; PreviewDirty = TRUE; strcpy(Status, "Changes undone."); }
        else OfcMessage(&Win, "Revert", "This photo hasn't been changed.");
        return;
    }
    ZwClose(f);
    if (!NT_SUCCESS(OfcCopyFile(orig, p->Path))) { ShErrorBox(&Win, "Revert", "The original couldn't be put back."); return; }
    OfcDeleteFile(orig);
    MakeThumb(p);
    LoadOpen();
    strcpy(Status, "Back to the original.");
    ShFilesChanged();
}

/* ---------------------------------------------------------------- the slide show */
enum { TR_FADE, TR_PANZOOM, TR_SLIDE, TR_BLACK, TR_NONE, TR_COUNT };
static PCSTR const TransNames[TR_COUNT] = { "Crossfade", "Pan and Zoom", "Slide", "Fade Through Black", "No Transition" };
static PCSTR const ShowLooks[3] = { "Colour", "Black and White", "Sepia" };
static int ShowTrans, ShowLook, ShowSecs = 5;
static ULONG ShowList[MAX_PHOTOS], ShowCount, ShowAt;
static PSURFACE ShowA, ShowB;       /* the photo going, the one coming: each filling the screen */
static ULONGLONG ShowStart, ShowMoved;
static BOOLEAN ShowPaused, ShowShuffle;
static LONG ShowMouseX, ShowMouseY;
static int ShowTransNow;            /* chosen for this change (Pan and Zoom fades) */
static PSURFACE ShowFrame;
static LV_SETTINGS Set;

static PSURFACE ShowPicture(ULONG k, LONG W, LONG H)
{
    PSURFACE s = GdiCreateSurface(W, H);
    if (!s) return NULL;
    GdiSetClip(s, NULL);
    GdiFillRect(s, MakeRect(0, 0, W, H), RGB(0, 0, 0));
    if (k >= ShowCount) return s;
    PHOTO *p = &Ph[ShowList[k]];
    PIX px;
    if (DecodeFile(p->Path, &px, p)) {
        LONG tw = p->Turn & 1 ? px.H : px.W, th = p->Turn & 1 ? px.W : px.H, w, h;
        /* Pan and Zoom needs room to move: fill the screen; the others fit it */
        if (ShowTrans == TR_PANZOOM) {
            LONG fw = W * 112 / 100, fh = H * 112 / 100;
            if ((LONGLONG)tw * fh > (LONGLONG)th * fw) { h = fh; w = (LONG)((LONGLONG)tw * fh / th); } else { w = fw; h = (LONG)((LONGLONG)th * fw / tw); }
            /* too far from the screen's shape: fit instead */
            if (w > W * 2 || h > H * 2) FitIn(tw, th, W, H, &w, &h, TRUE);
        } else FitIn(tw, th, W, H, &w, &h, TRUE);
        PSURFACE pic = Render(&px, p->Turn, (RECT){ 0 }, w, h);
        FreePix(&px);
        if (pic) {
            FIX f = { 0 };
            f.Effect = ShowLook == 1 ? FX_BW : ShowLook == 2 ? FX_SEPIA : FX_NONE;
            ApplyFix(pic, &f);
            if (ShowTrans == TR_PANZOOM && (w > W || h > H)) { GdiFreeSurface(s); return pic; }   /* kept bigger: Paint moves across it */
            GdiBlit(s, (W - w) / 2, (H - h) / 2, pic);
            GdiFreeSurface(pic);
        }
    }
    if (p->Caption[0]) {
        LONG cw = FontMeasure(Apxw.FontDisplay, p->Caption) + 40;
        RECT r = MakeRect((W - cw) / 2, H - 90, cw, 44);
        GdiRoundRect(s, r, 8, ARGB(150, 0, 0, 0), ARGB(150, 0, 0, 0));
        FontDraw(s, Apxw.FontDisplay, r.left + 20, r.top + 31, p->Caption, RGB(255, 255, 255));
    }
    return s;
}

static VOID ShowLoad(VOID)
{
    RECT c = ShClientRect(&ShowWin);
    LONG W = c.right - c.left, H = c.bottom - c.top;
    if (ShowA) GdiFreeSurface(ShowA);
    ShowA = ShowB;
    ShowB = ShowPicture(ShowAt, W, H);
    ShowStart = ShTicks();
    ShowTransNow = ShowTrans;
}

static VOID StartShow(VOID)
{
    ShowCount = 0;
    ULONG picked = Picked();
    for (ULONG i = 0; i < ViewCount; i++) if (picked <= 1 || Ph[View[i]].Selected) ShowList[ShowCount++] = View[i];
    if (!ShowCount) return;
    if (ShowShuffle) for (ULONG i = ShowCount - 1; i > 0; i--) { ULONG j = (ULONG)(ShTicks() * 2654435761u + i * 40503u) % (i + 1); ULONG t = ShowList[i]; ShowList[i] = ShowList[j]; ShowList[j] = t; }
    ShowAt = 0;
    if (picked == 1 && Mode == 0) for (ULONG i = 0; i < ShowCount; i++) if (Ph[ShowList[i]].Selected) ShowAt = i;
    if (Mode == 1) for (ULONG i = 0; i < ShowCount; i++) if (ShowList[i] == OpenPhoto) ShowAt = i;
    ShowPaused = FALSE;
    ShOpenWindow(&ShowWin);
    ShSetFullScreen(&ShowWin, TRUE);
    ShBringToFront(&ShowWin);
    if (ShowA) { GdiFreeSurface(ShowA); ShowA = NULL; }
    if (ShowB) { GdiFreeSurface(ShowB); ShowB = NULL; }
    ShowLoad();
    ShowMoved = ShTicks();
}

static VOID EndShow(VOID)
{
    ShSetFullScreen(&ShowWin, FALSE);
    ShCloseWindow(&ShowWin);
    if (ShowA) { GdiFreeSurface(ShowA); ShowA = NULL; }
    if (ShowB) { GdiFreeSurface(ShowB); ShowB = NULL; }
    if (ShowFrame) { GdiFreeSurface(ShowFrame); ShowFrame = NULL; }
    ShBringToFront(&Win);
}

static VOID ShowStep(int d)
{
    if (!ShowCount) return;
    ShowAt = (ShowAt + ShowCount + d) % ShowCount;
    ShowLoad();
    ShInvalidateWindow(&ShowWin);
}

/* the controls along the bottom (when the mouse moves) */
enum { SB_PREV = 10, SB_PLAY, SB_NEXT, SB_TRANS, SB_LOOK, SB_SPEED, SB_SHUFFLE, SB_EXIT };
static RECT ShowButton(RECT c, int k)
{
    LONG W = MIN(120, (c.right - c.left - 120) / 8 - 6), total = 8 * W + 7 * 6, x0 = (c.left + c.right - total) / 2;
    return MakeRect(x0 + k * (W + 6), c.bottom - 56, W, 40);
}
static BOOLEAN ShowControls(VOID) { return ShTicks() - ShowMoved < 2500 || ShowPaused; }

static VOID ShowPaint(PSHWINDOW w, PSURFACE s, RECT c)
{
    LONG W = c.right - c.left, H = c.bottom - c.top;
    ULONGLONG t = ShTicks() - ShowStart;
    LONG tt = 900;                                          /* the transition's length, ms */
    ULONG k = t >= (ULONGLONG)tt ? 256 : (ULONG)(t * 256 / tt);
    GdiFillRect(s, c, RGB(0, 0, 0));
    PSURFACE b = ShowB;
    /* Pan and Zoom: the picture drifts across its larger self over the whole time it's up */
    RECT srcB = { 0 };
    if (b && (b->Width > W || b->Height > H)) {
        ULONGLONG life = (ULONGLONG)ShowSecs * 1000 + tt;
        LONG p = (LONG)MIN(t * 1024 / life, 1024ULL);
        BOOLEAN odd = ShowAt & 1;
        LONG mx = b->Width - W, my = b->Height - H;
        LONG ox = odd ? mx * p / 1024 : mx - mx * p / 1024, oy = (ShowAt % 3 == 0) ? my * p / 1024 : my / 2;
        srcB = MakeRect(ox, oy, W, H);
    }
    if (!ShowFrame || ShowFrame->Width != W || ShowFrame->Height != H) { if (ShowFrame) GdiFreeSurface(ShowFrame); ShowFrame = GdiCreateSurface(W, H); }
    PSURFACE fb = ShowFrame;
    if (fb && b) {
        GdiSetClip(fb, NULL);
        if (srcB.right) { for (LONG y = 0; y < H; y++) memcpy(fb->Bits + y * fb->Stride, b->Bits + (y + srcB.top) * b->Stride + srcB.left, W * 4); }
        else GdiBlit(fb, 0, 0, b);
    }
    PSURFACE a = ShowA;
    BOOLEAN aBig = a && (a->Width > W || a->Height > H);
    if (k < 256 && a && fb && !aBig && ShowTransNow != TR_NONE) {
        switch (ShowTransNow) {
        case TR_FADE: case TR_PANZOOM: GdiCrossfade(s, a, fb, k); break;
        case TR_SLIDE: {
            LONG e = (LONG)(256 - (256 - k) * (256 - k) / 256);          /* eased */
            LONG off = W * e / 256;
            GdiBlit(s, -off, 0, a);
            GdiBlit(s, W - off, 0, fb);
            break;
        }
        case TR_BLACK:
            if (k < 128) { GdiBlit(s, 0, 0, a); GdiFillRect(s, c, ARGB(k * 2, 0, 0, 0)); }
            else { GdiBlit(s, 0, 0, fb); GdiFillRect(s, c, ARGB(255 - (k - 128) * 2, 0, 0, 0)); }
            break;
        }
    } else if (fb) GdiBlit(s, 0, 0, fb);
    if (ShowControls()) {
        RECT bar = MakeRect(c.left, c.bottom - 110, W, 110);
        GdiGradientRect(s, bar, ARGB(0, 0, 0, 0), ARGB(200, 0, 0, 0));
        CHAR sp[32], tr[40];
        _snprintf(sp, sizeof(sp), "%d seconds", ShowSecs);
        _snprintf(tr, sizeof(tr), "%s", TransNames[ShowTrans]);
        PCSTR lab[8] = { "Previous", ShowPaused ? "Play" : "Pause", "Next", tr, ShowLooks[ShowLook], sp, ShowShuffle ? "Shuffle: on" : "Shuffle: off", "Exit" };
        for (int i = 0; i < 8; i++) {
            RECT r = ShowButton(c, i);
            BOOLEAN hot = w->Hot == SB_PREV + i;
            GdiRoundRect(s, r, 6, hot ? ARGB(230, 60, 70, 86) : ARGB(170, 30, 34, 42), hot ? ARGB(230, 60, 70, 86) : ARGB(170, 30, 34, 42));
            GdiRoundFrame(s, r, 6, ARGB(120, 255, 255, 255));
            LONG tw = FontMeasure(Apxw.FontUi, lab[i]);
            FontDrawFit(s, Apxw.FontUi, r.left + MAX(6, (r.right - r.left - tw) / 2), r.top + 25, lab[i], RGB(255, 255, 255), r.right - r.left - 12);
        }
        CHAR n[32];
        _snprintf(n, sizeof(n), "%lu of %lu", ShowAt + 1, ShowCount);
        FontDraw(s, Apxw.FontUi, ShowButton(c, 0).left, c.bottom - 68, n, RGB(230, 230, 230));
    }
}

static int ShowHit(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    if (x != ShowMouseX || y != ShowMouseY) { ShowMouseX = x; ShowMouseY = y; ShowMoved = ShTicks(); }
    if (!ShowControls()) return 1;
    for (int i = 0; i < 8; i++) { RECT r = ShowButton(c, i); if (PtInRect(&r, x, y)) return SB_PREV + i; }
    return 1;
}

static VOID ShowSave(VOID)
{
    LvSetInt(&Set, "Transition", ShowTrans);
    LvSetInt(&Set, "Look", ShowLook);
    LvSetInt(&Set, "Seconds", ShowSecs);
    LvSetInt(&Set, "Shuffle", ShowShuffle);
    LvSettingsSave(&Set);
}

static VOID ShowClick(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl);
    ShowMoved = ShTicks();
    switch (id) {
    case SB_PREV: ShowStep(-1); break;
    case SB_PLAY: ShowPaused = !ShowPaused; ShowStart = ShTicks() - 900; break;
    case SB_NEXT: ShowStep(1); break;
    case SB_TRANS: ShowTrans = (ShowTrans + 1) % TR_COUNT; ShowSave(); break;
    case SB_LOOK: ShowLook = (ShowLook + 1) % 3; ShowSave(); ShowLoad(); break;
    case SB_SPEED: ShowSecs = ShowSecs == 3 ? 5 : ShowSecs == 5 ? 8 : ShowSecs == 8 ? 12 : 3; ShowSave(); break;
    case SB_SHUFFLE: ShowShuffle = !ShowShuffle; ShowSave(); break;
    case SB_EXIT: EndShow(); return;
    default: ShowStep(1); break;                                     /* a click on the photo: the next one */
    }
    ShInvalidateWindow(w);
}

static VOID ShowKey(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Up) return;
    switch (k->Code) {
    case 0x01: EndShow(); return;                                     /* Esc */
    case 0x4B: case 0x49: ShowStep(-1); return;
    case 0x4D: case 0x51: ShowStep(1); return;
    case 0x39: ShowPaused = !ShowPaused; ShowMoved = ShTicks(); ShInvalidateWindow(w); return;
    }
}

static VOID ShowTick(PSHWINDOW w)
{
    ULONGLONG t = ShTicks() - ShowStart;
    if (!ShowPaused && t > (ULONGLONG)ShowSecs * 1000 + 900) { ShowStep(1); return; }
    /* moving: every frame while a transition runs or the picture pans; the controls fading */
    BOOLEAN moving = t < 950 || (ShowB && (ShowB->Width > Apxw.Width || ShowB->Height > Apxw.Height));
    static BOOLEAN shown;
    BOOLEAN ctl = ShowControls();
    if (moving || ctl != shown) ShInvalidateWindow(w);
    shown = ctl;
}

static BOOLEAN ShowQueryClose(PSHWINDOW w) { UNREFERENCED_PARAMETER(w); EndShow(); return FALSE; }

/* ---------------------------------------------------------------- the commands */
static VOID TagDone(VOID)
{
    if (!ETag.Text[0]) return;
    ForPicked(FnAddTags, (LONG)(ULONG_PTR)ETag.Text);
    ShEditSet(&ETag, "", FALSE);
    strcpy(Status, "Tagged.");
}

static VOID CaptionDone(VOID)
{
    PHOTO *p = Mode == 1 && OpenPhoto < PhCount ? &Ph[OpenPhoto] : First();
    if (!p || strcmp(p->Caption, ECaption.Text) == 0) return;
    strncpy(p->Caption, ECaption.Text, sizeof(p->Caption) - 1);
    Changed();
}

static VOID SetFocus_(int F)
{
    if (EditFocus == 1 && F != 1) TagDone();
    if (EditFocus == 2 && F != 2) CaptionDone();
    EditFocus = F;
}

static VOID Execute(OFC_COMMAND *c)
{
    if (c->Kind == OFC_CMD_EXIT || c->Kind == OFC_CMD_CLOSE) { ShCloseWindow(&Win); return; }
    if (c->Kind != OFC_CMD_ITEM) return;
    RECT r = c->Anchor;
    Status[0] = 0;
    switch (c->Id) {
    case ID_SHOW: StartShow(); return;
    case ID_ROTL: case ID_EROTL:
        if (Mode == 1) { OpenTurn = (UCHAR)((OpenTurn + 3) & 3); Fix.Crop = (RECT){ 0 }; Fixed = TRUE; PreviewDirty = TRUE; }
        else ForPicked(FnTurn, 3);
        break;
    case ID_ROTR: case ID_EROTR:
        if (Mode == 1) { OpenTurn = (UCHAR)((OpenTurn + 1) & 3); Fix.Crop = (RECT){ 0 }; Fixed = TRUE; PreviewDirty = TRUE; }
        else ForPicked(FnTurn, 1);
        break;
    case ID_DELETE: {
        PCWSTR paths[64];
        ULONG n = 0;
        if (Mode == 1 && OpenPhoto < PhCount) paths[n++] = Ph[OpenPhoto].Path;
        else for (ULONG i = 0; i < ViewCount && n < 64; i++) if (Ph[View[i]].Selected) paths[n++] = Ph[View[i]].Path;
        if (n) ShConfirmDeleteEx(&Win, paths, n, FALSE);
        break;
    }
    case ID_RATE: { static PCSTR const m[] = { "\xe2\x98\x85 (1 star)", "\xe2\x98\x85\xe2\x98\x85 (2 stars)", "\xe2\x98\x85\xe2\x98\x85\xe2\x98\x85 (3 stars)", "\xe2\x98\x85\xe2\x98\x85\xe2\x98\x85\xe2\x98\x85 (4 stars)", "\xe2\x98\x85\xe2\x98\x85\xe2\x98\x85\xe2\x98\x85\xe2\x98\x85 (5 stars)", "Not rated" }; OfcMenu(&Win, r.left, r.bottom, m, 6, M_RATE, -1); break; }
    case ID_TAG: SetFocus_(1); break;
    case ID_CAPTION: if (Picked() == 1 || Mode == 1) SetFocus_(2); break;
    case ID_BACKGROUND: {
        PHOTO *p = Mode == 1 && OpenPhoto < PhCount ? &Ph[OpenPhoto] : First();
        if (!p) break;
        wcsncpy(ShAppearance.WallPath, p->Path, ARRAYSIZE(ShAppearance.WallPath) - 1);
        ShAppearance.WallSource = WS_FILE;
        ShAppearance.WallPos = WP_FILL;
        ShApplyAppearance(TRUE);
        ShSaveSettings();
        strcpy(Status, "It's your desktop background now.");
        break;
    }
    case ID_OPENFOLDER: {
        PHOTO *p = Mode == 1 && OpenPhoto < PhCount ? &Ph[OpenPhoto] : First();
        if (p) ExplorerOpenFolder(Folders[p->Folder].Path);
        break;
    }
    case ID_MOVIE: {
        /* the photos for Apex Film Editor: one path a line */
        OFC_BUF b = { 0 };
        OfcPuts(&b, "APEXPHOTOLIST\n");
        for (ULONG i = 0; i < ViewCount; i++) {
            PHOTO *p = &Ph[View[i]];
            if (!(Mode == 1 ? View[i] == OpenPhoto : p->Selected)) continue;
            CHAR u[400];
            ShUtf16ToUtf8(u, sizeof(u), p->Path, (ULONG)wcslen(p->Path));
            OfcPuts(&b, u);
            OfcPuts(&b, "\n");
        }
        WCHAR list[300];
        _snwprintf(list, ARRAYSIZE(list), L"%s\\movie photos.txt", DataDir);
        LvWriteFile(list, &b);
        OfcBufFree(&b);
        if (!NT_SUCCESS(ShRunProgramFile(SH_LIVE_FOLDER L"\\FILMEDIT.EXE", list, FALSE)))
            OfcMessage(&Win, "Make a Movie", "Apex Film Editor isn't installed. Apex Live Setup (on the Apex Live disc) can add it.");
        break;
    }
    case ID_SMALL: ThumbSize = 110; break;
    case ID_MEDIUM: ThumbSize = 150; break;
    case ID_LARGE: ThumbSize = 220; break;
    case ID_SELALL: for (ULONG i = 0; i < ViewCount; i++) Ph[View[i]].Selected = TRUE; SyncEdits(); break;
    case ID_REFRESH: Refresh(); break;
    case ID_AUTO: {
        RECT cc = ShClientRect(&Win);
        LONG keepE = Fix.Effect;
        RECT keepC = Fix.Crop;
        memset(&Fix, 0, sizeof(Fix));
        PSURFACE plain = Render(&Open, OpenTurn, keepC, 320, 240);
        AutoAdjust(plain, &Fix);
        if (plain) GdiFreeSurface(plain);
        Fix.Effect = (int)keepE;
        Fix.Crop = keepC;
        Fixed = TRUE;
        PreviewDirty = TRUE;
        UNREFERENCED_PARAMETER(cc);
        strcpy(Status, "Auto Adjust fixed the brightness and colour. Fine Tune changes it further.");
        break;
    }
    case ID_CROP:
        if (!Cropping) { Cropping = TRUE; CropDraft = Fix.Crop; }
        else {
            Cropping = FALSE;
            if (!RectEmpty(&CropDraft) && CropDraft.right - CropDraft.left > 8 && CropDraft.bottom - CropDraft.top > 8) { Fix.Crop = CropDraft; Fixed = TRUE; }
        }
        PreviewDirty = TRUE;
        break;
    case ID_FINETUNE: FixPane = !FixPane; PreviewDirty = TRUE; break;
    case ID_EFFECTS: if (c->Index >= 0 && c->Index < FX_COUNT) { Fix.Effect = c->Index; Fixed = TRUE; PreviewDirty = TRUE; } break;
    case ID_SAVE: SaveFix(); break;
    case ID_SAVECOPY: {
        if (OpenPhoto >= PhCount) break;
        WCHAR f[260], n[120];
        wcsncpy(f, Folders[Ph[OpenPhoto].Folder].Path, 259);
        if (f[0] == L'\\' && f[1] == L'S' && !ShGetUserFolder(L"Pictures", f, ARRAYSIZE(f), TRUE)) OfcDocumentsFolder(f, ARRAYSIZE(f));
        CHAR base[90];
        strncpy(base, Ph[OpenPhoto].Name, sizeof(base) - 1);
        base[sizeof(base) - 1] = 0;
        PCHAR dot = strrchr(base, '.');
        if (dot) *dot = 0;
        _snwprintf(n, ARRAYSIZE(n), L"%S (fixed).jpg", base);
        CHAR nb[200];
        _snprintf(nb, sizeof(nb), "%s (fixed).jpg", base);
        OfcToWide(n, ARRAYSIZE(n), nb, (ULONG)strlen(nb));
        ShFileDialogEx(&Win, TRUE, "Save a Copy", f, n, L".jpg", "JPEG or PNG picture", CopyDone, NULL);
        break;
    }
    case ID_REVERT: Revert(); break;
    case ID_CLOSEPHOTO: CloseViewer(); return;
    }
    ShInvalidateWindow(&Win);
}

/* ================================================================ input */
static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    int o = OfcOverlaysHit(x, y);
    if (o) return o;
    int t = OfcHitTest(&Bar, c, x, y);
    if (t > 0) return t;
    if (t < 0) return 0;
    RECT r;
    if (Mode == 1) {
        if (FixPane) {
            RECT ir = InfoRect(c);
            if (PtInRect(&ir, x, y)) {
                for (int i = 0; i < 5; i++) { r = InflateRectR(SliderRect(c, i), 4); if (PtInRect(&r, x, y)) return EL_SLIDER + i; }
                r = MakeRect(ir.left + 16, ir.top + 70 + 5 * 56 + 4, 96, 28); if (PtInRect(&r, x, y)) return EL_FIXRESET;
                r = MakeRect(ir.left + 120, ir.top + 70 + 5 * 56 + 4, 96, 28); if (PtInRect(&r, x, y)) return EL_FIXAPPLY;
                return 0;
            }
        }
        RECT st = StageRect(c);
        r = MakeRect(st.left + 12, (st.top + st.bottom) / 2 - 24, 40, 48); if (Cur > 0 && PtInRect(&r, x, y)) return EL_PREV;
        r = MakeRect(st.right - 52, (st.top + st.bottom) / 2 - 24, 40, 48); if (Cur + 1 < ViewCount && PtInRect(&r, x, y)) return EL_NEXT;
        if (PtInRect(&st, x, y)) return EL_PHOTO;
        r = StripRect(c); if (PtInRect(&r, x, y)) return EL_STRIP;
        return 0;
    }
    RECT nav = NavRect(c);
    if (PtInRect(&nav, x, y)) {
        LONG yy = nav.top + 8 - NavScroll;
        for (ULONG i = 0; i < NavCount; i++) {
            if (NavRows[i].Head) { yy += 6 + NAV_ROW; continue; }
            if (y >= yy && y < yy + NAV_ROW) return EL_NAVITEM + (int)i;
            yy += NAV_ROW;
        }
        return 0;
    }
    r = SearchRect(c); if (PtInRect(&r, x, y)) return EL_SEARCH;
    RECT g = GridRect(c);
    if (x >= g.right - 15 && x < g.right && y >= g.top && y < g.bottom) return EL_SCROLL;
    if (PtInRect(&g, x, y)) return EL_GRID;
    RECT ir = InfoRect(c);
    if (PtInRect(&ir, x, y)) {
        LONG sy;
        RECT te, ce, chips[20];
        int nc;
        InfoLayout(c, &sy, &te, &ce, chips, &nc);
        for (int k = 0; k < nc; k++) if (PtInRect(&chips[k], x, y)) return EL_INFO_TAGX + k;
        if (y >= sy && y < sy + 18 && x >= ir.left + 14 && x < ir.left + 14 + 5 * 16) return EL_INFO_STARS;
        if (PtInRect(&te, x, y)) return EL_INFO_TAG;
        if (PtInRect(&ce, x, y)) return EL_INFO_CAPTION;
    }
    return 0;
}

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    RECT c = ShClientRect(w);
    if (id >= OFC_LISTITEM - 1 && id < OFC_LISTITEM + 64 && OfcListIsOpen()) { OfcListClose(w); return; }
    if (OfcOverlayOpen()) { OfcOverlaysClose(w); return; }
    OFC_COMMAND cmd;
    if (id >= OFC_TABID && OfcClick(&Bar, w, c, id, Dbl, &cmd)) { SetFocus_(0); Execute(&cmd); return; }
    Status[0] = 0;
    if (id != EL_INFO_TAG && id != EL_INFO_CAPTION && id != EL_SEARCH) SetFocus_(0);
    ULONG mods = ShModifiers();
    switch (id) {
    case EL_SEARCH: SetFocus_(3); ShEditClick(&ESearch, SearchRect(c), x); break;
    case EL_INFO_TAG: { LONG sy; RECT te, ce, ch[20]; int nc; InfoLayout(c, &sy, &te, &ce, ch, &nc); SetFocus_(1); ShEditClick(&ETag, te, x); break; }
    case EL_INFO_CAPTION: { LONG sy; RECT te, ce, ch[20]; int nc; InfoLayout(c, &sy, &te, &ce, ch, &nc); SetFocus_(2); ShEditClick(&ECaption, ce, x); break; }
    case EL_INFO_STARS: {
        LONG sy; RECT te, ce, ch[20]; int nc;
        InfoLayout(c, &sy, &te, &ce, ch, &nc);
        int s = LvStarAt(InfoRect(c).left + 14, sy, x, y);
        PHOTO *p = Mode == 1 && OpenPhoto < PhCount ? &Ph[OpenPhoto] : First();
        if (s > 0 && p) ForPicked(FnRate, p->Rating == s ? 0 : s);
        break;
    }
    case EL_GRID: {
        int k = PhotoAt(GridRect(c), x, y);
        if (k < 0) { if (!(mods & SH_MOD_CTRL)) for (ULONG i = 0; i < ViewCount; i++) Ph[View[i]].Selected = FALSE; SyncEdits(); break; }
        if (Dbl) { ViewPhoto((ULONG)k); return; }
        if (mods & SH_MOD_SHIFT) {
            ULONG a = MIN(Anchor, (ULONG)k), b = MAX(Anchor, (ULONG)k);
            for (ULONG i = 0; i < ViewCount; i++) Ph[View[i]].Selected = i >= a && i <= b;
        } else if (mods & SH_MOD_CTRL) { Ph[View[k]].Selected ^= 1; Anchor = (ULONG)k; }
        else { for (ULONG i = 0; i < ViewCount; i++) Ph[View[i]].Selected = i == (ULONG)k; Anchor = (ULONG)k; }
        Cur = (ULONG)k;
        SyncEdits();
        break;
    }
    case EL_PREV: GoPhoto(Cur - 1); return;
    case EL_NEXT: GoPhoto(Cur + 1); return;
    case EL_STRIP: {
        RECT sr = StripRect(c);
        LONG mid = (sr.left + sr.right) / 2, off = (x - (mid - 32) + 70 * 100) / 70 - 100;
        LONG k = (LONG)Cur + off;
        if (k >= 0 && k < (LONG)ViewCount) GoPhoto((ULONG)k);
        return;
    }
    case EL_PHOTO: if (Dbl && !Cropping) { CloseViewer(); return; } break;
    case EL_FIXRESET: { RECT keep = Fix.Crop; int e = Fix.Effect; memset(&Fix, 0, sizeof(Fix)); Fix.Crop = keep; Fix.Effect = e; PreviewDirty = TRUE; break; }
    case EL_FIXAPPLY: FixPane = FALSE; PreviewDirty = TRUE; break;
    default:
        if (id >= EL_NAVITEM && id < EL_NAVITEM + (int)NavCount) {
            NAVROW *r = &NavRows[id - EL_NAVITEM];
            NavKind = r->Kind;
            NavIndex = r->Index;
            Scroll = 0;
            BuildView();
            for (ULONG i = 0; i < PhCount; i++) Ph[i].Selected = FALSE;
            SyncEdits();
        } else if (id >= EL_INFO_TAGX && id < EL_INFO_TAGX + 20) {
            PHOTO *p = Mode == 1 && OpenPhoto < PhCount ? &Ph[OpenPhoto] : First();
            if (p) { RemoveTag(p, id - EL_INFO_TAGX); Changed(); }
        }
        break;
    }
    CaretOn = TRUE;
    CaretAt = ShTicks();
    ShInvalidateWindow(w);
}

static RECT CropStart;
static LONG DragGrab;
static VOID Drag(PSHWINDOW w, int id, LONG x, LONG y, DRAG_PHASE Phase)
{
    RECT c = ShClientRect(w);
    if (id == EL_SCROLL && Mode == 0) {
        RECT g = GridRect(c), bar = MakeRect(g.right - 15, g.top, 15, g.bottom - g.top);
        LONG total = GridHeight(g);
        if (Phase == DRAG_BEGIN) { RECT th = LvScrollPaint(NULL, bar, Scroll, g.bottom - g.top, total, FALSE); DragGrab = y >= th.top && y < th.bottom ? y - th.top : 12; }
        Scroll = LvScrollDrag(bar, g.bottom - g.top, total, DragGrab, y);
        ShInvalidateWindow(w);
        return;
    }
    if (id >= EL_SLIDER && id < EL_SLIDER + 5) {
        *FixValue(id - EL_SLIDER) = LvSliderValue(SliderRect(c, id - EL_SLIDER), -50, 50, x);
        Fixed = TRUE;
        PreviewDirty = TRUE;
        ShInvalidateWindow(w);
        return;
    }
    if (id == EL_PHOTO && Cropping) {
        LONG k;
        RECT pr = PhotoRect(c, &k);
        LONG pw, ph;
        OpenSize(&pw, &ph);
        LONG px = CLAMP((x - pr.left) * 1024 / MAX(k, 1), 0, pw), py = CLAMP((y - pr.top) * 1024 / MAX(k, 1), 0, ph);
        if (Phase == DRAG_BEGIN) CropStart = (RECT){ px, py, px, py };
        CropDraft = (RECT){ MIN(CropStart.left, px), MIN(CropStart.top, py), MAX(CropStart.left, px), MAX(CropStart.top, py) };
        ShInvalidateWindow(w);
    }
}

static VOID Wheel(PSHWINDOW w, LONG Delta)
{
    if (OfcListWheel(w, Delta)) return;
    RECT c = ShClientRect(w);
    if (Mode == 1) { if (Delta < 0) GoPhoto(Cur + 1); else if (Cur) GoPhoto(Cur - 1); return; }
    if (ShModifiers() & SH_MOD_CTRL) { ThumbSize = CLAMP(ThumbSize + (Delta > 0 ? 20 : -20), 90, 260); ShInvalidateWindow(w); return; }
    RECT nav = NavRect(c);
    if (ShMouseX - c.left < nav.right - nav.left) { NavScroll = MAX(0, NavScroll - Delta / 2); ShInvalidateWindow(w); return; }
    RECT g = GridRect(c);
    Scroll = LvClamp(Scroll - Delta * 3 * 40 / 120, 0, MAX(0, GridHeight(g) - (g.bottom - g.top)));
    ShInvalidateWindow(w);
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Up) return;
    if (OfcKey(&Bar, w, k)) return;
    if (OfcOverlayOpen()) { OfcOverlaysClose(w); if (k->Code == 0x01) return; }
    if (EditFocus) {
        PSH_EDIT e = EditFocus == 1 ? &ETag : EditFocus == 2 ? &ECaption : &ESearch;
        if (k->Ch == '\n' || k->Code == 0x01) { SetFocus_(0); ShInvalidateWindow(w); return; }
        if (ShEditKey(e, k)) {
            if (EditFocus == 3) { strncpy(SearchText, ESearch.Text, sizeof(SearchText) - 1); Scroll = 0; BuildView(); }
            CaretOn = TRUE; CaretAt = ShTicks();
            ShInvalidateWindow(w);
        }
        return;
    }
    Status[0] = 0;
    if (k->Code == 0x58) { StartShow(); return; }                                   /* F12 */
    if (k->Code == 0x3F) { Refresh(); ShInvalidateWindow(w); return; }              /* F5 */
    if (k->Ctrl) {
        if (k->Code >= 0x02 && k->Code <= 0x06) { ForPicked(FnRate, k->Code - 1); return; }   /* Ctrl+1..5 */
        if (k->Code == 0x0B) { ForPicked(FnRate, 0); return; }                        /* Ctrl+0 */
        if (k->Code == 0x14) { SetFocus_(1); ShInvalidateWindow(w); return; }         /* Ctrl+T */
        if (k->Code == 0x1E && Mode == 0) { for (ULONG i = 0; i < ViewCount; i++) Ph[View[i]].Selected = TRUE; SyncEdits(); ShInvalidateWindow(w); return; }
        if (k->Code == 0x33) { Execute(&(OFC_COMMAND){ OFC_CMD_ITEM, ID_ROTL, -1 }); return; }   /* Ctrl+, */
        if (k->Code == 0x34) { Execute(&(OFC_COMMAND){ OFC_CMD_ITEM, ID_ROTR, -1 }); return; }   /* Ctrl+. */
        if (k->Code == 0x1F && Mode == 1) { SaveFix(); ShInvalidateWindow(w); return; }
        if (k->Code == 0x12 || k->Code == 0x21) { SetFocus_(3); ShInvalidateWindow(w); return; }   /* Ctrl+E, Ctrl+F */
        return;
    }
    if (Mode == 1) {
        switch (k->Code) {
        case 0x01: if (Cropping) { Cropping = FALSE; PreviewDirty = TRUE; ShInvalidateWindow(w); } else CloseViewer(); return;
        case 0x4B: case 0x49: if (Cur) GoPhoto(Cur - 1); return;
        case 0x4D: case 0x51: case 0x39: GoPhoto(Cur + 1); return;
        case 0x47: GoPhoto(0); return;
        case 0x4F: GoPhoto(ViewCount - 1); return;
        case 0x53: Execute(&(OFC_COMMAND){ OFC_CMD_ITEM, ID_DELETE, -1 }); return;
        }
        return;
    }
    if (!ViewCount) return;
    LONG cols = Columns(GridRect(ShClientRect(w)));
    LONG to = (LONG)Cur;
    switch (k->Code) {
    case 0x4B: to--; break;
    case 0x4D: to++; break;
    case 0x48: to -= cols; break;
    case 0x50: to += cols; break;
    case 0x47: to = 0; break;
    case 0x4F: to = (LONG)ViewCount - 1; break;
    case 0x1C: case 0x00: if (k->Ch == '\n') { ViewPhoto(Cur); return; } break;
    case 0x53: Execute(&(OFC_COMMAND){ OFC_CMD_ITEM, ID_DELETE, -1 }); return;
    default: if (k->Ch == '\n') { ViewPhoto(Cur); return; } return;
    }
    to = CLAMP(to, 0, (LONG)ViewCount - 1);
    Cur = (ULONG)to;
    for (ULONG i = 0; i < ViewCount; i++) Ph[View[i]].Selected = i == Cur;
    Anchor = Cur;
    RECT g = GridRect(ShClientRect(w));
    LONG px, py;
    Place(g, Cur, &px, &py);
    if (py < Scroll) Scroll = MAX(0, py - HEAD_H);
    else if (py + CellH() > Scroll + (g.bottom - g.top)) Scroll = py + CellH() - (g.bottom - g.top);
    SyncEdits();
    ShInvalidateWindow(w);
}

static VOID MenuCommand(PSHWINDOW w, int Cmd)
{
    if (Cmd >= M_RATE && Cmd < M_RATE + 6) ForPicked(FnRate, Cmd - M_RATE == 5 ? 0 : Cmd - M_RATE + 1);
    ShInvalidateWindow(w);
}

/* thumbnails are made a few at a time, those on screen first */
static VOID Tick(PSHWINDOW w)
{
    OfcTick(&Bar, w);
    if (EditFocus && ShIsActive(w) && ShTicks() - CaretAt > 530) { CaretAt = ShTicks(); CaretOn = !CaretOn; ShInvalidateWindow(w); }
    ULONGLONG start = ShTicks();
    BOOLEAN made = FALSE;
    RECT g = GridRect(ShClientRect(w));
    for (int pass = 0; pass < 2 && ShTicks() - start < 60; pass++)
        for (ULONG i = 0; i < ViewCount && ShTicks() - start < 60; i++) {
            PHOTO *p = &Ph[View[i]];
            if (p->Tried) continue;
            if (pass == 0) {                                           /* on screen (or in the viewer's strip) first */
                LONG x, y;
                Place(g, i, &x, &y);
                BOOLEAN vis = Mode == 1 ? (LONG)i >= (LONG)Cur - 8 && i <= Cur + 8 : y + CellH() >= Scroll && y <= Scroll + (g.bottom - g.top);
                if (!vis) continue;
            }
            MakeThumb(p);
            made = TRUE;
        }
    if (!made) for (ULONG i = 0; i < PhCount && ShTicks() - start < 40; i++) if (!Ph[i].Tried) { MakeThumb(&Ph[i]); made = TRUE; }
    if (made) {
        /* dates from the cameras may have moved photos to other months */
        static ULONGLONG lastSort;
        if (ShTicks() - lastSort > 1500) {
            lastSort = ShTicks();
            ULONG keep = Mode == 1 && Cur < ViewCount ? View[Cur] : (ULONG)-1;
            BuildView();
            BuildNav();
            if (keep != (ULONG)-1) for (ULONG i = 0; i < ViewCount; i++) if (View[i] == keep) Cur = i;
        }
        ShInvalidateWindow(w);
    }
}

static BOOLEAN QueryClose(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    SetFocus_(0);
    if (ShowWin.Open) EndShow();
    return TRUE;
}

NTSTATUS ProgramMain(PAPEX_PROGRAM_ARGS Args)
{
    if (Args->FirstRun) {
        OfcInit(&Bar, Args);
        Ph = OfcAlloc(sizeof(PHOTO) * MAX_PHOTOS);
        View = OfcAlloc(sizeof(ULONG) * MAX_PHOTOS);
        if (!Ph || !View) return STATUS_NO_MEMORY;
        LvDataFolder(L"Slideshow", DataDir, ARRAYSIZE(DataDir));
        LvDataFolder(L"Slideshow\\Originals", OrigDir, ARRAYSIZE(OrigDir));
        LvSettingsLoad(&Set, L"Slideshow\\slideshow.ini");
        ShowTrans = (int)CLAMP(LvGetInt(&Set, "Transition", TR_FADE), 0, TR_COUNT - 1);
        ShowLook = (int)CLAMP(LvGetInt(&Set, "Look", 0), 0, 2);
        ShowSecs = (int)CLAMP(LvGetInt(&Set, "Seconds", 5), 3, 12);
        ShowShuffle = LvGetInt(&Set, "Shuffle", 0) != 0;
        Refresh();
        Win.Icon = ShIcons.Doc16;
        PAPXIMAGE ic = LvIcon(Args, L"SLIDES16.AIM");
        if (ic) Win.Icon = ic;
        RECT wa = ShWorkArea();
        LONG ww = MIN(1120, wa.right - wa.left - 20), wh = MIN(760, wa.bottom - wa.top - 20);
        Win.Rect = MakeRect(wa.left + (wa.right - wa.left - ww) / 2, wa.top + 10, ww, wh);
        Win.MinW = 760;
        Win.MinH = 480;
        Win.Title = "Apex Live Slideshow";
        Win.Paint = Paint;
        Win.HitTest = HitTest;
        Win.Click = Click;
        Win.Drag = Drag;
        Win.Wheel = Wheel;
        Win.Key = Key;
        Win.Tick = Tick;
        Win.MenuCommand = MenuCommand;
        Win.QueryClose = QueryClose;
        ShRegisterWindow(&Win);
        ShowWin.Title = "Slide Show";
        ShowWin.Icon = Win.Icon;
        ShowWin.Rect = MakeRect(0, 0, Apxw.Width, Apxw.Height);
        ShowWin.Paint = ShowPaint;
        ShowWin.HitTest = ShowHit;
        ShowWin.Click = ShowClick;
        ShowWin.Key = ShowKey;
        ShowWin.Tick = ShowTick;
        ShowWin.QueryClose = ShowQueryClose;
        ShRegisterWindow(&ShowWin);
    }
    OfcOpen(&Bar, &Win, Args);
    return STATUS_SUCCESS;
}
