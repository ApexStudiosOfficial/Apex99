/*
 * ofcdoc.c - what every Apex Office program of documents does the same way: New (from a
 * template), Open, Save, Save As, the Recent list, and "Do you want to save the changes?";
 * and pictures inside documents (decoded, scaled for drawing, Base64 in the file).
 */
#include "ofc.h"

/* ============================================================ the document */
enum { AFTER_NOTHING, AFTER_CLOSE, AFTER_NEW, AFTER_OPEN, AFTER_OPENFILE };
static OFC_DOC *Asking;

VOID OfcDocTitle(OFC_DOC *D)
{
    D->Bar->DocName = D->Name;
    OfcTitle(D->Win, D->Bar, D->Title, sizeof(D->Title), D->Modified);
    ShInvalidateTaskbar();
}

VOID OfcDocChanged(OFC_DOC *D)
{
    if (!D->Modified) { D->Modified = TRUE; OfcDocTitle(D); }
    ShInvalidateWindow(D->Win);
}

VOID OfcDocInit(OFC_DOC *D)
{
    D->Path[0] = 0;
    D->Modified = FALSE;
    _snprintf(D->Name, sizeof(D->Name), "%s%lu", D->Noun ? D->Noun : "Document", ++D->Number);
    if (D->New) D->New(0);
    OfcDocTitle(D);
}

VOID OfcDocFileError(OFC_DOC *D, PCWSTR File, NTSTATUS St, BOOLEAN Saving)
{
    CHAR m[360], n[160], why[96];
    OfcLeafUtf8(File, n, sizeof(n));
    ShStatusText(St, why, sizeof(why));
    if (Saving) _snprintf(m, sizeof(m), "%s couldn't be saved.\n\n%s", n, why);
    else _snprintf(m, sizeof(m), "%s\n\n%s can't open this file. %s", n, D->Bar->App->Name, why);
    ShErrorBox(D->Win, D->Bar->App->Name, m);
}

static VOID SetPath(OFC_DOC *D, PCWSTR File)
{
    wcsncpy(D->Path, File, 259);
    D->Path[259] = 0;
    OfcLeafUtf8(File, D->Name, sizeof(D->Name));
    OfcAddRecent(D->Bar, File);
    D->Modified = FALSE;
    OfcDocTitle(D);
}

static VOID OpenDone(PVOID Ctx, PCWSTR File)
{
    OFC_DOC *D = Ctx;
    if (File && D->Load(File)) SetPath(D, File);
    ShInvalidateWindow(D->Win);
}

static VOID RunAfter(OFC_DOC *D)
{
    int a = D->After;
    D->After = AFTER_NOTHING;
    switch (a) {
    case AFTER_CLOSE:
        D->Modified = FALSE;
        ShCloseWindow(D->Win);
        D->Template = 0;
        /* a fresh one for next time */
        __attribute__((fallthrough));
    case AFTER_NEW:
        D->Path[0] = 0;
        D->Modified = FALSE;
        _snprintf(D->Name, sizeof(D->Name), "%s%lu", D->Noun ? D->Noun : "Document", ++D->Number);
        if (D->New) D->New(D->Template);
        if (D->Template > 0 && D->Bar->App->Templates) _snprintf(D->Name, sizeof(D->Name), "%s", D->Bar->App->Templates[D->Template]);
        D->Template = 0;
        OfcDocTitle(D);
        break;
    case AFTER_OPEN: {
        WCHAR f[260];
        OfcDocumentsFolder(f, ARRAYSIZE(f));
        if (D->Path[0]) { wcscpy(f, D->Path); PWCHAR s = wcsrchr(f, L'\\'); if (s) *s = 0; }
        ShFileDialogEx(D->Win, FALSE, "Open", f, NULL, D->Ext, D->Hint, OpenDone, D);
        break;
    }
    case AFTER_OPENFILE:
        if (D->Load(D->AfterFile)) SetPath(D, D->AfterFile);
        break;
    }
    ShInvalidateWindow(D->Win);
}

static BOOLEAN SaveTo(OFC_DOC *D, PCWSTR File)
{
    if (!D->Save(File)) return FALSE;
    SetPath(D, File);
    ShFilesChanged();
    return TRUE;
}

static VOID SaveAsDone(PVOID Ctx, PCWSTR File)
{
    OFC_DOC *D = Ctx;
    if (!File) { D->After = AFTER_NOTHING; return; }
    if (SaveTo(D, File)) RunAfter(D);
    ShInvalidateWindow(D->Win);
}

VOID OfcDocSaveAs(OFC_DOC *D)
{
    WCHAR f[260], name[160];
    OfcDocumentsFolder(f, ARRAYSIZE(f));
    if (D->Path[0]) { wcscpy(f, D->Path); PWCHAR s = wcsrchr(f, L'\\'); if (s) *s = 0; }
    OfcToWide(name, ARRAYSIZE(name), D->Name, (ULONG)strlen(D->Name));
    if (!OfcHasExt(name, D->Ext)) wcscat(name, D->Ext);
    ShFileDialogEx(D->Win, TRUE, "Save As", f, name, D->Ext, D->Hint, SaveAsDone, D);
}

VOID OfcDocSave(OFC_DOC *D)
{
    if (D->Path[0]) { if (SaveTo(D, D->Path)) RunAfter(D); ShInvalidateWindow(D->Win); }
    else OfcDocSaveAs(D);
}

static VOID AskDone(int Choice)
{
    OFC_DOC *D = Asking;
    if (!D) return;
    if (Choice == 0) OfcDocSave(D);
    else if (Choice == 1) RunAfter(D);
    else D->After = AFTER_NOTHING;
}

static VOID Then(OFC_DOC *D, int What)
{
    D->After = What;
    if (D->Modified) { Asking = D; OfcAskSave(D->Win, D->Bar->App->Name, D->Name, AskDone); }
    else RunAfter(D);
}

VOID OfcDocNew(OFC_DOC *D, LONG Template) { D->Template = Template; Then(D, AFTER_NEW); }
VOID OfcDocOpen(OFC_DOC *D, PCWSTR File)
{
    if (!File) { Then(D, AFTER_OPEN); return; }
    wcsncpy(D->AfterFile, File, 259);
    D->AfterFile[259] = 0;
    if (D->Win->Open) Then(D, AFTER_OPENFILE);
    else { D->After = AFTER_OPENFILE; RunAfter(D); }
}
BOOLEAN OfcDocQueryClose(OFC_DOC *D)
{
    if (D->Modified) { Then(D, AFTER_CLOSE); return FALSE; }
    D->After = AFTER_CLOSE;
    D->Modified = FALSE;
    D->Template = 0;
    D->Path[0] = 0;
    _snprintf(D->Name, sizeof(D->Name), "%s%lu", D->Noun ? D->Noun : "Document", ++D->Number);
    if (D->New) D->New(0);
    D->After = AFTER_NOTHING;
    OfcDocTitle(D);
    return TRUE;
}

BOOLEAN OfcDocCommand(OFC_DOC *D, OFC_COMMAND *c)
{
    switch (c->Kind) {
    case OFC_CMD_NEW: OfcDocNew(D, c->Index); return TRUE;
    case OFC_CMD_OPEN: OfcDocOpen(D, NULL); return TRUE;
    case OFC_CMD_SAVE: OfcDocSave(D); return TRUE;
    case OFC_CMD_SAVEAS: OfcDocSaveAs(D); return TRUE;
    case OFC_CMD_CLOSE: OfcDocNew(D, 0); return TRUE;
    case OFC_CMD_EXIT: ShRequestClose(D->Win); return TRUE;
    case OFC_CMD_RECENT: OfcDocOpen(D, c->Path); return TRUE;
    }
    return FALSE;
}

/* ============================================================ pictures */
VOID OfcPicFree(OFC_PICTURE *p)
{
    if (p->Data) ExFreePool(p->Data);
    if (p->Pixels) ShCodecFree(p->Pixels);
    if (p->Scaled) ExFreePool(p->Scaled);
    memset(p, 0, sizeof(*p));
}

BOOLEAN OfcPicSet(OFC_PICTURE *p, const VOID *Data, ULONG Len)
{
    OfcPicFree(p);
    p->Data = ExAllocatePoolWithTag(NonPagedPool, Len ? Len : 1, 'ciPO');
    if (!p->Data) return FALSE;
    memcpy(p->Data, Data, Len);
    p->Len = Len;
    ApxImageInfo info;
    memset(&info, 0, sizeof(info));
    ShFpuEnable();
    if (!ShDecodePictureData(p->Data, p->Len, &info)) return FALSE;
    p->Pixels = info.Pixels;
    p->W = info.Width;
    p->H = info.Height;
    if (info.Delays) ShCodecFree(info.Delays);
    return TRUE;
}

BOOLEAN OfcPicLoadFile(OFC_PICTURE *p, PCWSTR Path)
{
    PVOID d;
    ULONG n;
    if (!NT_SUCCESS(IoReadWholeFile(Path, &d, &n))) return FALSE;
    BOOLEAN ok = OfcPicSet(p, d, n);
    ExFreePool(d);
    return ok;
}

VOID OfcPicDraw(OFC_PICTURE *p, PSURFACE s, RECT r)
{
    LONG w = r.right - r.left, h = r.bottom - r.top;
    if (!p->Pixels || w <= 0 || h <= 0 || w > 4000 || h > 4000) {
        GdiFillRect(s, r, RGB(226, 230, 236));
        OfcGlyph(s, r, G_PICTURE, RGB(120, 120, 120));
        return;
    }
    if (!p->Scaled || p->Scaled->Width != w || p->Scaled->Height != h) {
        if (p->Scaled) ExFreePool(p->Scaled);
        p->Scaled = ExAllocatePoolWithTag(NonPagedPool, sizeof(APXIMAGE) + (SIZE_T)w * h * 4, 'csPO');
        if (!p->Scaled) return;
        p->Scaled->Width = w; p->Scaled->Height = h; p->Scaled->HotX = p->Scaled->HotY = 0;
        p->Scaled->Bits = (PULONG)(p->Scaled + 1);
        for (LONG y = 0; y < h; y++) {
            LONG y0 = y * p->H / h, y1 = MAX(y0 + 1, (y + 1) * p->H / h), sy = MAX(1, (y1 - y0) / 3);
            for (LONG x = 0; x < w; x++) {
                LONG x0 = x * p->W / w, x1 = MAX(x0 + 1, (x + 1) * p->W / w), sx = MAX(1, (x1 - x0) / 3);
                ULONG a = 0, rr = 0, g = 0, b = 0, n = 0;
                for (LONG yy = y0; yy < y1; yy += sy) for (LONG xx = x0; xx < x1; xx += sx) {
                    ULONG c = p->Pixels[yy * p->W + xx], ca = c >> 24;
                    a += ca; rr += ((c >> 16) & 255) * ca / 255; g += ((c >> 8) & 255) * ca / 255; b += (c & 255) * ca / 255; n++;
                }
                p->Scaled->Bits[y * w + x] = ARGB(a / n, rr / n, g / n, b / n);
            }
        }
    }
    GdiDrawImage(s, p->Scaled, r.left, r.top, 255);
}

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
VOID OfcBase64(OFC_BUF *b, const UCHAR *d, ULONG n)
{
    CHAR q[4];
    for (ULONG i = 0; i < n; i += 3) {
        ULONG v = (ULONG)d[i] << 16 | (i + 1 < n ? (ULONG)d[i + 1] << 8 : 0) | (i + 2 < n ? d[i + 2] : 0);
        q[0] = B64[v >> 18]; q[1] = B64[(v >> 12) & 63];
        q[2] = i + 1 < n ? B64[(v >> 6) & 63] : '='; q[3] = i + 2 < n ? B64[v & 63] : '=';
        OfcPut(b, q, 4);
    }
}
ULONG OfcUnbase64(PCSTR s, PUCHAR o, ULONG max)
{
    ULONG n = 0, v = 0, bits = 0;
    for (; *s && *s != '\r' && *s != '\n'; s++) {
        PCSTR p = strchr(B64, *s);
        if (!p || *s == '=') continue;
        v = v << 6 | (ULONG)(p - B64);
        bits += 6;
        if (bits >= 8) { bits -= 8; if (n < max) o[n++] = (UCHAR)(v >> bits); }
    }
    return n;
}
