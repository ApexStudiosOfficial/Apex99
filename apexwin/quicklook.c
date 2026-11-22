/*
 * quicklook.c - Quick Look (Milestone 36, the Mac's): select a file in Computer and press Space to
 * see it without opening it. Pictures are shown fitted to the window, text files and code as text,
 * anything else as its icon, size and date. Space or Esc closes it; the arrow keys go through the
 * folder's files, the preview following; Enter (or "Open") opens the file.
 */
#include "shell.h"
#include "fp_codec.h"

SHWINDOW QuickLookWindow;

static WCHAR Path[260];
static CHAR Name[128], Info[128];
static PSHWINDOW Owner;
static PSURFACE Pic;
static PCHAR Text;
static ULONG TextLen;
static BOOLEAN IsDir;
enum { QL_OPEN = EL_FIRST };

static VOID FreeContent(VOID)
{
    if (Pic) { GdiFreeSurface(Pic); Pic = NULL; }
    if (Text) { ExFreePool(Text); Text = NULL; }
    TextLen = 0;
}

static RECT OpenRect(RECT c) { return MakeRect(c.right - 100, c.top + 8, 88, 26); }

static VOID Load(VOID)
{
    FreeContent();
    PCWSTR leaf = Path;
    for (PCWSTR p = Path; *p; p++) if (*p == '\\') leaf = p + 1;
    ULONG n = 0;
    for (PCWSTR p = leaf; *p && n + 1 < sizeof(Name); p++) Name[n++] = *p < 128 ? (CHAR)*p : '?';
    Name[n] = 0;
    if (n > 4 && !_stricmp(Name + n - 4, ".lnk")) Name[n - 4] = 0;     /* a shortcut: its name */
    QuickLookWindow.Title = Name;
    Info[0] = 0;
    IsDir = FALSE;
    HANDLE h;
    FILE_STANDARD_INFORMATION si;
    if (NT_SUCCESS(ZwOpenFile(&h, Path, 0))) {
        if (NT_SUCCESS(ZwQueryInformationFile(h, &si, sizeof(si), FileStandardInformation))) {
            IsDir = si.Directory;
            CHAR size[32];
            ShFormatSize(size, sizeof(size), (ULONGLONG)si.EndOfFile.QuadPart);
            if (!IsDir) _snprintf(Info, sizeof(Info), "%s", size);
        }
        ZwClose(h);
    }
    if (IsDir) { strcpy(Info, "Folder"); return; }
    RECT c = ShClientRect(&QuickLookWindow);
    LONG aw = c.right - c.left - 24, ah = c.bottom - c.top - 60;
    if (ShIsPictureFileName(leaf)) {
        PVOID d;
        ULONG sz;
        if (NT_SUCCESS(IoReadWholeFile(Path, &d, &sz))) {
            ApxImageInfo pic = { 0 };
            if (ShDecodePictureData(d, sz, &pic) && pic.Width > 0 && pic.Height > 0) {
                LONG pw = pic.Width, ph = pic.Height;
                ApxFreeImage(&pic);
                LONG fw = pw, fh = ph;
                if (fw > aw) { fh = (LONG)((LONGLONG)fh * aw / fw); fw = aw; }
                if (fh > ah) { fw = (LONG)((LONGLONG)fw * ah / fh); fh = ah; }
                Pic = ImgDecodeBitmapScaled(d, sz, MAX(fw, 1), MAX(fh, 1));
                ULONG l = (ULONG)strlen(Info);
                _snprintf(Info + l, sizeof(Info) - l, "  -  %u x %u pixels", pw, ph);
            }
            ExFreePool(d);
        }
    } else if (ShIsTextFileName(leaf)) {
        PVOID d;
        ULONG sz;
        if (NT_SUCCESS(IoReadWholeFile(Path, &d, &sz))) {
            TextLen = MIN(sz, 64u * 1024);
            Text = ExAllocatePoolWithTag(NonPagedPool, TextLen + 1, 'kLuQ');
            if (Text) { memcpy(Text, d, TextLen); Text[TextLen] = 0; }
            ExFreePool(d);
        }
    }
}

static PAPXIMAGE BigIcon(VOID)
{
    PCWSTR leaf = Path;
    for (PCWSTR p = Path; *p; p++) if (*p == '\\') leaf = p + 1;
    if (IsDir) return ShIcons.Folder;
    if (ShIsAudioFileName(leaf)) return ShIcons.Media;
    SIZE_T n = wcslen(leaf);
    if (n > 4 && !_wcsicmp(leaf + n - 4, L".exe")) return ShIcons.Setup;
    if (n > 4 && !_wcsicmp(leaf + n - 4, L".zip") && ShIcons.Zip) return ShIcons.Zip;
    if (n > 4 && !_wcsicmp(leaf + n - 4, L".lnk")) return ShShortcutIcon(Path, TRUE);
    return ShIcons.Doc;
}

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    BOOLEAN dk = ShDarkApps;
    ULONG bg = dk ? RGB(32, 33, 38) : RGB(246, 247, 249), fg = dk ? RGB(236, 238, 242) : RGB(24, 26, 30), dim = dk ? RGB(150, 156, 166) : RGB(100, 106, 118);
    GdiFillRect(s, c, bg);
    FontDrawFit(s, Apxw.FontSmall, c.left + 12, c.top + 26, Info, dim, c.right - c.left - 130);
    ShDrawButton(s, OpenRect(c), "Open", w->Hot == QL_OPEN, w->Pressed == QL_OPEN);
    RECT body = MakeRect(c.left + 12, c.top + 44, c.right - c.left - 24, c.bottom - c.top - 56);
    if (Pic) {
        LONG x = body.left + (body.right - body.left - Pic->Width) / 2, y = body.top + (body.bottom - body.top - Pic->Height) / 2;
        GdiBlit(s, x, y, Pic);
    } else if (Text) {
        GdiFillRect(s, body, dk ? RGB(24, 25, 29) : RGB(255, 255, 255));
        GdiRoundFrame(s, body, 0, dk ? RGB(60, 62, 70) : RGB(214, 218, 226));
        RECT old = s->Clip;
        IntersectRect(&s->Clip, &old, &body);
        PCSTR p = Text, end = Text + TextLen;
        LONG y = body.top + 16;
        while (p < end && y < body.bottom + 14) {
            CHAR line[256];
            ULONG n = 0;
            while (p < end && *p != '\n' && n + 5 < sizeof(line)) {
                if (*p == '\t') { do line[n++] = ' '; while (n % 4); }
                else if (*p != '\r') line[n++] = *p;
                p++;
            }
            while (p < end && *p != '\n') p++;
            if (p < end) p++;
            line[n] = 0;
            FontDraw(s, Apxw.FontMono, body.left + 8, y, line, fg);
            y += 16;
        }
        s->Clip = old;
    } else {
        PAPXIMAGE ic = BigIcon();
        LONG cx = (body.left + body.right) / 2, cy = (body.top + body.bottom) / 2 - 30;
        if (ic) GdiDrawImageScaled(s, ic, MakeRect(cx - 48, cy - 48, 96, 96), 255);
        LONG tw = FontMeasure(Apxw.FontUiBold, Name);
        FontDraw(s, Apxw.FontUiBold, cx - tw / 2, cy + 74, Name, fg);
        tw = FontMeasure(Apxw.FontUi, Info);
        FontDraw(s, Apxw.FontUi, cx - tw / 2, cy + 96, Info, dim);
    }
}

static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    RECT r = OpenRect(c);
    return PtInRect(&r, x, y) ? QL_OPEN : 0;
}

static VOID Close(VOID)
{
    ShCloseWindow(&QuickLookWindow);
    FreeContent();
    if (Owner && Owner->Open) ShBringToFront(Owner);
}

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(w); UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl);
    if (id == QL_OPEN) {
        WCHAR p[260];
        wcscpy(p, Path);
        Close();
        if (IsDir) ExplorerOpenFolder(p); else ShOpenPath(Owner, p);
    }
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    if ((k->Code == 0x39 || k->Code == 0x01) && !k->E0) { Close(); return; }
    if (k->Code == 0x1C) { Click(w, QL_OPEN, 0, 0, FALSE); return; }
    if (k->E0 && Owner && (k->Code == 0x48 || k->Code == 0x50 || k->Code == 0x4B || k->Code == 0x4D))
        ShSendKey(Owner, k->Code, TRUE, 0, FALSE, FALSE, FALSE);     /* Computer moves, and calls ShQuickLookFollow */
}

static VOID Closing(PSHWINDOW w) { UNREFERENCED_PARAMETER(w); }

BOOLEAN ShQuickLookOpen(VOID) { return QuickLookWindow.Open; }

/* Space in Computer */
VOID ShQuickLook(PSHWINDOW From, PCWSTR File)
{
    if (QuickLookWindow.Open && !_wcsicmp(Path, File)) { Close(); return; }
    Owner = From;
    wcsncpy(Path, File, 259);
    LONG W = Apxw.Width, H = Apxw.Height, ww = MIN(720, W - 80), wh = MIN(540, H - 120);
    if (!QuickLookWindow.Open) QuickLookWindow.Rect = MakeRect((W - ww) / 2, (H - wh) / 2 - 20, ww, wh);
    Load();
    ShOpenWindow(&QuickLookWindow);
    ShInvalidateWindow(&QuickLookWindow);
}

/* the selection moved while Quick Look was showing: show the new one */
VOID ShQuickLookFollow(PCWSTR File)
{
    if (!QuickLookWindow.Open || !_wcsicmp(Path, File)) return;
    wcsncpy(Path, File, 259);
    Load();
    ShInvalidateWindow(&QuickLookWindow);
}

VOID QuickLookInitialize(VOID)
{
    SHWINDOW *w = &QuickLookWindow;
    w->Title = "Quick Look";
    w->Icon = ShIcons.Doc16;
    w->Rect = MakeRect(200, 120, 720, 540);
    w->FixedSize = TRUE;
    w->NoDarkFilter = TRUE;
    w->Paint = Paint;
    w->HitTest = HitTest;
    w->Click = Click;
    w->Key = Key;
    UNREFERENCED_PARAMETER(Closing);
}
