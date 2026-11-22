/*
 * comctl.c - comctl32 for Windows programs: image lists, the progress bar, trackbar, up-down,
 * status bar, tooltips, window subclassing and the DPA/DSA helpers. The bigger controls
 * (list view, tree view, tab, toolbar, property sheets) are in comctl2.c.
 *
 * Every control is a Unicode window procedure; the A and W forms of messages that carry
 * strings inside structures are both handled here, since W32CallProc only converts the
 * messages user32 itself defines.
 */
#include "comctl.h"

/* ============================================================ shared */
HFONT CcFont(PW32_WND w) { return w && w->Font ? w->Font : GdiDefaultGuiFont(); }
RECT CcClient(PW32_WND w) { return (RECT){ 0, 0, w->Client.right - w->Client.left, w->Client.bottom - w->Client.top }; }
PVOID CcData(PW32_WND w, ULONG Size)
{
    if (!w->CtlData) w->CtlData = ExAllocatePoolZero(NonPagedPool, Size, 'cC23');
    return w->CtlData;
}
VOID CcFreeData(PW32_WND w) { if (w->CtlData) { ExFreePool(w->CtlData); w->CtlData = NULL; } }
VOID CcFill(HDC dc, RECT r, COLORREF c) { HBRUSH b = gdi32_CreateSolidBrush(c); user32_FillRect(dc, &r, b); gdi32_DeleteObject(b); }
VOID CcFrame(HDC dc, RECT r, COLORREF c) { HBRUSH b = gdi32_CreateSolidBrush(c); user32_FrameRect(dc, &r, b); gdi32_DeleteObject(b); }
VOID CcLine(HDC dc, LONG x0, LONG y0, LONG x1, LONG y1, COLORREF c)
{
    HPEN p = gdi32_CreatePen(PS_SOLID, 1, c);
    HGDIOBJ o = gdi32_SelectObject(dc, p);
    gdi32_MoveToEx(dc, x0, y0, NULL);
    gdi32_LineTo(dc, x1, y1);
    gdi32_SelectObject(dc, o);
    gdi32_DeleteObject(p);
}
VOID CcText(HDC dc, LPCWSTR s, RECT r, UINT Fmt) { if (s) W32DrawTextW(dc, s, wcslen(s), &r, Fmt | DT_NOPREFIX, NULL); }

/* the parent wants WM_NOTIFY with A or W structures: as its window procedure is */
BOOLEAN CcParentUnicode(PW32_WND w)
{
    PW32_WND p = w->Parent;
    if (!p) return TRUE;
    LRESULT f = W32SendMessage(p, 0x55 /* WM_NOTIFYFORMAT */, (WPARAM)w->Handle, 3 /* NF_QUERY */, TRUE);
    if (f == 1) return FALSE;
    if (f == 2) return TRUE;
    return p->Unicode;
}
LRESULT CcNotify(PW32_WND w, int Code, NMHDR *nm)
{
    PW32_WND p = w->Parent;
    if (!p) return 0;
    nm->hwndFrom = w->Handle;
    nm->idFrom = w->Id;
    nm->code = (UINT)Code;
    return W32SendMessage(p, WM_NOTIFY, w->Id, (LPARAM)nm, TRUE);
}
LRESULT CcNotifySimple(PW32_WND w, int Code)
{
    NMHDR nm;
    return CcNotify(w, Code, &nm);
}

PWCHAR CcDupW(LPCWSTR s)
{
    if (!s) return NULL;
    ULONG n = wcslen(s);
    PWCHAR d = ExAllocatePoolWithTag(NonPagedPool, (n + 1) * 2, 'sC23');
    if (d) memcpy(d, s, (n + 1) * 2);
    return d;
}
PWCHAR CcDupA(LPCSTR s)
{
    if (!s) return NULL;
    ULONG n = strlen(s);
    PWCHAR d = ExAllocatePoolWithTag(NonPagedPool, (n + 1) * 2, 'sC23');
    if (d) W32AtoW(d, n + 1, s, -1);
    return d;
}
/* a string field: a real string, LPSTR_TEXTCALLBACK (-1) or nothing */
PWCHAR CcDupText(PVOID s, BOOLEAN Ansi)
{
    if ((LONG_PTR)s == -1) return (PWCHAR)-1;
    if (!s) return NULL;
    return Ansi ? CcDupA(s) : CcDupW(s);
}
VOID CcFreeText(PWCHAR s) { if (s && (LONG_PTR)s != -1) ExFreePool(s); }
/* copy to a caller's buffer, A or W */
VOID CcGiveText(LPCWSTR s, PVOID Out, int Max, BOOLEAN Ansi)
{
    if (!Out || Max <= 0) return;
    if (!s || (LONG_PTR)s == -1) s = L"";
    if (Ansi) { W32WtoA(Out, Max, s, -1); ((PCHAR)Out)[Max - 1] = 0; }
    else { wcsncpy(Out, s, Max - 1); ((PWCHAR)Out)[Max - 1] = 0; }
}

LONG CcFontHeight(PW32_WND w)
{
    HDC dc = gdi32_CreateCompatibleDC(NULL);
    HGDIOBJ o = gdi32_SelectObject(dc, CcFont(w));
    TEXTMETRICW tm;
    gdi32_GetTextMetricsW(dc, &tm);
    gdi32_SelectObject(dc, o);
    gdi32_DeleteDC(dc);
    return tm.tmHeight;
}
LONG CcTextWidth(HDC dc, LPCWSTR s)
{
    SIZE sz = { 0, 0 };
    if (s && (LONG_PTR)s != -1) gdi32_GetTextExtentPoint32W(dc, s, wcslen(s), &sz);
    return sz.cx;
}

/* the arrows and glyphs drawn in controls */
VOID CcArrow(HDC dc, LONG cx, LONG cy, int Dir, LONG Size, COLORREF c)
{
    /* Dir: 0 up, 1 down, 2 left, 3 right */
    POINT p[3];
    LONG s = Size;
    if (Dir == 0) { p[0] = (POINT){ cx - s, cy + s / 2 }; p[1] = (POINT){ cx + s, cy + s / 2 }; p[2] = (POINT){ cx, cy - s / 2 - 1 }; }
    else if (Dir == 1) { p[0] = (POINT){ cx - s, cy - s / 2 }; p[1] = (POINT){ cx + s, cy - s / 2 }; p[2] = (POINT){ cx, cy + s / 2 + 1 }; }
    else if (Dir == 2) { p[0] = (POINT){ cx + s / 2, cy - s }; p[1] = (POINT){ cx + s / 2, cy + s }; p[2] = (POINT){ cx - s / 2 - 1, cy }; }
    else { p[0] = (POINT){ cx - s / 2, cy - s }; p[1] = (POINT){ cx - s / 2, cy + s }; p[2] = (POINT){ cx + s / 2 + 1, cy }; }
    HBRUSH b = gdi32_CreateSolidBrush(c);
    HPEN pen = gdi32_CreatePen(PS_SOLID, 1, c);
    HGDIOBJ ob = gdi32_SelectObject(dc, b), op = gdi32_SelectObject(dc, pen);
    gdi32_Polygon(dc, p, 3);
    gdi32_SelectObject(dc, ob);
    gdi32_SelectObject(dc, op);
    gdi32_DeleteObject(b);
    gdi32_DeleteObject(pen);
}

/* ============================================================ image lists */
#define IL_MAGIC 0x4C4D4948          /* "HIML" */
typedef struct _IMAGELIST {
    ULONG Magic;
    LONG Cx, Cy;
    int Count, Cap, Grow;
    UINT Flags;
    PULONG Bits;                     /* Cap images side by side: premultiplied ARGB, Cap*Cx wide */
    COLORREF Bk;
    int Overlay[16];
    ULONG Pid;
} IMAGELIST;
#define CLR_NONE 0xFFFFFFFFu
#define CLR_DEFAULT 0xFF000000u
#define ILC_MASK 0x1
#define ILD_TRANSPARENT 0x1
#define ILD_MASK 0x10
#define ILD_BLEND25 0x2
#define ILD_SELECTED 0x4
#define ILD_FOCUS 0x2

IMAGELIST *CcIml(HIMAGELIST h)
{
    IMAGELIST *l = (IMAGELIST *)h;
    if (!l || (ULONG_PTR)l < MM_USER_LIMIT || ((ULONG_PTR)l & 3) || l->Magic != IL_MAGIC) return NULL;
    return l;
}

static BOOLEAN ImlGrow(IMAGELIST *l, int Need)
{
    if (Need <= l->Cap) return TRUE;
    int cap = MAX(Need, l->Cap + MAX(l->Grow, 4));
    PULONG b = ExAllocatePoolZero(NonPagedPool, (ULONG)cap * l->Cx * l->Cy * 4 + 4, 'lI23');
    if (!b) return FALSE;
    /* rows are Cap*Cx wide: copy image by image */
    for (int i = 0; i < l->Count; i++)
        for (LONG y = 0; y < l->Cy; y++)
            memcpy(b + y * cap * l->Cx + i * l->Cx, l->Bits + y * l->Cap * l->Cx + i * l->Cx, l->Cx * 4);
    if (l->Bits) ExFreePool(l->Bits);
    l->Bits = b;
    l->Cap = cap;
    return TRUE;
}
static PULONG ImlPixel(IMAGELIST *l, int i, LONG x, LONG y) { return l->Bits + y * l->Cap * l->Cx + i * l->Cx + x; }

HIMAGELIST WINAPI comctl32_ImageList_Create(int cx, int cy, UINT Flags, int Initial, int Grow)
{
    if (cx <= 0 || cy <= 0 || cx > 256 || cy > 256) return NULL;
    IMAGELIST *l = ExAllocatePoolZero(NonPagedPool, sizeof(IMAGELIST), 'lI23');
    if (!l) return NULL;
    l->Magic = IL_MAGIC;
    l->Cx = cx;
    l->Cy = cy;
    l->Flags = Flags;
    l->Grow = MAX(Grow, 4);
    l->Bk = CLR_NONE;
    PW32_PROCESS P = W32CurrentProcess();
    l->Pid = P ? P->Pid : 0;
    for (int i = 0; i < 16; i++) l->Overlay[i] = -1;
    if (!ImlGrow(l, MAX(Initial, 4))) { ExFreePool(l); return NULL; }
    return (HIMAGELIST)l;
}
BOOL WINAPI comctl32_ImageList_Destroy(HIMAGELIST h)
{
    IMAGELIST *l = CcIml(h);
    if (!l) return FALSE;
    l->Magic = 0;
    if (l->Bits) ExFreePool(l->Bits);
    ExFreePool(l);
    return TRUE;
}
int WINAPI comctl32_ImageList_GetImageCount(HIMAGELIST h) { IMAGELIST *l = CcIml(h); return l ? l->Count : 0; }
BOOL WINAPI comctl32_ImageList_SetImageCount(HIMAGELIST h, UINT n)
{
    IMAGELIST *l = CcIml(h);
    if (!l || !ImlGrow(l, (int)n)) return FALSE;
    l->Count = (int)n;
    return TRUE;
}
BOOL WINAPI comctl32_ImageList_GetIconSize(HIMAGELIST h, int *cx, int *cy)
{
    IMAGELIST *l = CcIml(h);
    if (!l) return FALSE;
    if (cx) *cx = l->Cx;
    if (cy) *cy = l->Cy;
    return TRUE;
}
BOOL WINAPI comctl32_ImageList_SetIconSize(HIMAGELIST h, int cx, int cy)
{
    IMAGELIST *l = CcIml(h);
    if (!l || cx <= 0 || cy <= 0 || cx > 256 || cy > 256) return FALSE;
    if (l->Bits) ExFreePool(l->Bits);
    l->Bits = NULL;
    l->Cap = l->Count = 0;
    l->Cx = cx;
    l->Cy = cy;
    return ImlGrow(l, 4);
}
COLORREF WINAPI comctl32_ImageList_SetBkColor(HIMAGELIST h, COLORREF c) { IMAGELIST *l = CcIml(h); if (!l) return CLR_NONE; COLORREF o = l->Bk; l->Bk = c; return o; }
COLORREF WINAPI comctl32_ImageList_GetBkColor(HIMAGELIST h) { IMAGELIST *l = CcIml(h); return l ? l->Bk : CLR_NONE; }
BOOL WINAPI comctl32_ImageList_SetOverlayImage(HIMAGELIST h, int i, int o) { IMAGELIST *l = CcIml(h); if (!l || o < 1 || o > 15) return FALSE; l->Overlay[o] = i; return TRUE; }

/* a bitmap as 32-bit pixels (top-down), the caller frees */
static PULONG BitmapPixels(HBITMAP bm, LONG *W, LONG *H, BOOLEAN *HasAlpha)
{
    BITMAP b;
    if (!bm || !gdi32_GetObjectW(bm, sizeof(b), &b)) return NULL;
    *W = b.bmWidth;
    *H = b.bmHeight;
    PULONG px = ExAllocatePoolZero(NonPagedPool, b.bmWidth * b.bmHeight * 4 + 4, 'pI23');
    if (!px) return NULL;
    BITMAPINFO bi;
    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = b.bmWidth;
    bi.bmiHeader.biHeight = -b.bmHeight;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    HDC dc = gdi32_CreateCompatibleDC(NULL);
    gdi32_GetDIBits(dc, bm, 0, b.bmHeight, px, &bi, DIB_RGB_COLORS);
    gdi32_DeleteDC(dc);
    BOOLEAN alpha = FALSE;
    if (b.bmBitsPixel == 32) for (LONG k = 0; k < b.bmWidth * b.bmHeight && !alpha; k++) if (px[k] >> 24) alpha = TRUE;
    if (HasAlpha) *HasAlpha = alpha;
    return px;
}

/* adds the images in a strip; Mask: a mask bitmap, or MaskColor (CLR_NONE: opaque) */
static int ImlAddPixels(IMAGELIST *l, int At, const ULONG *Px, LONG W, LONG H, const ULONG *Mask, COLORREF Key, BOOLEAN Alpha)
{
    int n = MAX(1, W / l->Cx);
    if (At < 0) { if (!ImlGrow(l, l->Count + n)) return -1; At = l->Count; l->Count += n; }
    else if (At >= l->Count) return -1;
    else n = 1;
    ULONG key = Key == CLR_NONE ? 0xFFFFFFFFu : (ULONG)((GetRValue(Key) << 16) | (GetGValue(Key) << 8) | GetBValue(Key));
    for (int i = 0; i < n; i++)
        for (LONG y = 0; y < l->Cy; y++)
            for (LONG x = 0; x < l->Cx; x++) {
                ULONG c = 0;
                LONG sx = i * l->Cx + x;
                if (sx < W && y < H) {
                    ULONG s = Px[y * W + sx];
                    if (Alpha) {
                        ULONG a = s >> 24;
                        c = (a << 24) | ((((s >> 16) & 255) * a / 255) << 16) | ((((s >> 8) & 255) * a / 255) << 8) | ((s & 255) * a / 255);
                    } else {
                        BOOLEAN clear = (Mask && (Mask[y * W + sx] & 0xFFFFFF) != 0) || (key != 0xFFFFFFFFu && (s & 0xFFFFFF) == key);
                        c = clear ? 0 : (s | 0xFF000000u);
                    }
                }
                *ImlPixel(l, At + i, x, y) = c;
            }
    return At;
}

static int ImlAddBitmap(HIMAGELIST h, int At, HBITMAP bm, HBITMAP mask, COLORREF key)
{
    IMAGELIST *l = CcIml(h);
    if (!l) return -1;
    LONG w, hh, mw, mh;
    BOOLEAN alpha;
    PULONG px = BitmapPixels(bm, &w, &hh, &alpha);
    if (!px) return -1;
    PULONG mp = mask ? BitmapPixels(mask, &mw, &mh, NULL) : NULL;
    if (mp && (mw != w || mh != hh)) { ExFreePool(mp); mp = NULL; }
    int r = ImlAddPixels(l, At, px, w, hh, mp, key, alpha);
    ExFreePool(px);
    if (mp) ExFreePool(mp);
    return r;
}
int WINAPI comctl32_ImageList_Add(HIMAGELIST h, HBITMAP bm, HBITMAP mask) { return ImlAddBitmap(h, -1, bm, mask, CLR_NONE); }
int WINAPI comctl32_ImageList_AddMasked(HIMAGELIST h, HBITMAP bm, COLORREF key) { return ImlAddBitmap(h, -1, bm, NULL, key); }
BOOL WINAPI comctl32_ImageList_Replace(HIMAGELIST h, int i, HBITMAP bm, HBITMAP mask) { return ImlAddBitmap(h, i, bm, mask, CLR_NONE) >= 0; }

PULONG W32IconPixels(HICON Icon, LONG *W, LONG *H);   /* u32res.c: straight alpha ARGB */
int WINAPI comctl32_ImageList_ReplaceIcon(HIMAGELIST h, int i, HICON Icon)
{
    IMAGELIST *l = CcIml(h);
    LONG w, hh;
    PULONG src = W32IconPixels(Icon, &w, &hh);
    if (!l || !src) return -1;
    /* scaled to the list's size */
    PULONG px = ExAllocatePoolZero(NonPagedPool, l->Cx * l->Cy * 4, 'pI23');
    if (!px) return -1;
    for (LONG y = 0; y < l->Cy; y++) for (LONG x = 0; x < l->Cx; x++) px[y * l->Cx + x] = src[(y * hh / l->Cy) * w + x * w / l->Cx];
    int r = ImlAddPixels(l, i < 0 ? -1 : i, px, l->Cx, l->Cy, NULL, CLR_NONE, TRUE);
    ExFreePool(px);
    return r;
}
BOOL WINAPI comctl32_ImageList_Remove(HIMAGELIST h, int i)
{
    IMAGELIST *l = CcIml(h);
    if (!l) return FALSE;
    if (i < 0) { l->Count = 0; return TRUE; }
    if (i >= l->Count) return FALSE;
    for (int k = i; k < l->Count - 1; k++)
        for (LONG y = 0; y < l->Cy; y++) memcpy(ImlPixel(l, k, 0, y), ImlPixel(l, k + 1, 0, y), l->Cx * 4);
    l->Count--;
    return TRUE;
}
HICON WINAPI user32_CreateIconIndirect(PVOID ii);
HICON W32IconFromPixels(const ULONG *Argb, LONG W, LONG H);   /* u32res.c: premultiplied in */
HICON WINAPI comctl32_ImageList_GetIcon(HIMAGELIST h, int i, UINT Flags)
{
    UNREFERENCED_PARAMETER(Flags);
    IMAGELIST *l = CcIml(h);
    if (!l || i < 0 || i >= l->Count) return NULL;
    PULONG px = ExAllocatePoolZero(NonPagedPool, l->Cx * l->Cy * 4, 'pI23');
    if (!px) return NULL;
    for (LONG y = 0; y < l->Cy; y++) memcpy(px + y * l->Cx, ImlPixel(l, i, 0, y), l->Cx * 4);
    HICON r = W32IconFromPixels(px, l->Cx, l->Cy);
    ExFreePool(px);
    return r;
}
HIMAGELIST WINAPI comctl32_ImageList_Duplicate(HIMAGELIST h)
{
    IMAGELIST *l = CcIml(h);
    if (!l) return NULL;
    IMAGELIST *d = (IMAGELIST *)comctl32_ImageList_Create(l->Cx, l->Cy, l->Flags, l->Count, l->Grow);
    if (!d || !ImlGrow(d, l->Count)) return NULL;
    for (int i = 0; i < l->Count; i++) for (LONG y = 0; y < l->Cy; y++) memcpy(ImlPixel(d, i, 0, y), ImlPixel(l, i, 0, y), l->Cx * 4);
    d->Count = l->Count;
    d->Bk = l->Bk;
    return (HIMAGELIST)d;
}

/* drawn with AlphaBlend from a 32-bit DIB section made for the image */
BOOL WINAPI msimg32_AlphaBlend(HDC d, int x, int y, int w, int h, HDC s, int sx, int sy, int sw, int sh, DWORD Blend);
BOOL CcImlDraw(HIMAGELIST h, int i, HDC dc, int x, int y, int cx, int cy, COLORREF Bk, COLORREF Fg, UINT Style)
{
    IMAGELIST *l = CcIml(h);
    if (!l || i < 0 || i >= l->Count) return FALSE;
    if (!cx) cx = l->Cx;
    if (!cy) cy = l->Cy;
    cx = MIN(cx, l->Cx);
    cy = MIN(cy, l->Cy);
    BITMAPINFO bi;
    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = cx;
    bi.bmiHeader.biHeight = -cy;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    PULONG bits;
    HBITMAP dib = gdi32_CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, (PVOID *)&bits, NULL, 0);
    if (!dib) return FALSE;
    BOOLEAN sel = (Style & (ILD_SELECTED | ILD_BLEND25)) != 0;
    COLORREF tint = Fg == CLR_DEFAULT || Fg == CLR_NONE ? W32SysColor(COLOR_HIGHLIGHT) : Fg;
    for (LONG yy = 0; yy < cy; yy++)
        for (LONG xx = 0; xx < cx; xx++) {
            ULONG c = *ImlPixel(l, i, xx, yy);
            if (Style & ILD_MASK) c = (c >> 24) ? 0xFF000000u : 0;
            else if (sel && (c >> 24)) {
                /* half the highlight colour over it */
                ULONG a = c >> 24;
                ULONG r = (((c >> 16) & 255) + GetRValue(tint) * a / 255) / 2, g = (((c >> 8) & 255) + GetGValue(tint) * a / 255) / 2, b = ((c & 255) + GetBValue(tint) * a / 255) / 2;
                c = (a << 24) | (r << 16) | (g << 8) | b;
            }
            bits[yy * cx + xx] = c;
        }
    HDC mem = gdi32_CreateCompatibleDC(dc);
    HGDIOBJ o = gdi32_SelectObject(mem, dib);
    COLORREF bk = Bk == CLR_DEFAULT ? l->Bk : Bk;
    if (!(Style & ILD_TRANSPARENT) && bk != CLR_NONE && !(Style & ILD_MASK)) { RECT r = { x, y, x + cx, y + cy }; CcFill(dc, r, bk); }
    msimg32_AlphaBlend(dc, x, y, cx, cy, mem, 0, 0, cx, cy, 0x01FF0000 /* AC_SRC_OVER, 255, AC_SRC_ALPHA */);
    gdi32_SelectObject(mem, o);
    gdi32_DeleteDC(mem);
    gdi32_DeleteObject(dib);
    /* the overlay (INDEXTOOVERLAYMASK) */
    int ov = (Style >> 8) & 15;
    if (ov && l->Overlay[ov] >= 0 && l->Overlay[ov] != i) CcImlDraw(h, l->Overlay[ov], dc, x, y, cx, cy, CLR_NONE, CLR_NONE, ILD_TRANSPARENT);
    return TRUE;
}
BOOL WINAPI comctl32_ImageList_Draw(HIMAGELIST h, int i, HDC dc, int x, int y, UINT Style) { return CcImlDraw(h, i, dc, x, y, 0, 0, CLR_DEFAULT, CLR_DEFAULT, Style); }
BOOL WINAPI comctl32_ImageList_DrawEx(HIMAGELIST h, int i, HDC dc, int x, int y, int cx, int cy, COLORREF bk, COLORREF fg, UINT Style)
{
    return CcImlDraw(h, i, dc, x, y, cx, cy, bk, fg, Style);
}
typedef struct { DWORD cbSize; HIMAGELIST himl; int i; HDC hdcDst; int x, y, cx, cy, xBitmap, yBitmap; COLORREF rgbBk, rgbFg; UINT fStyle; DWORD dwRop; } IMAGELISTDRAWPARAMS;
BOOL WINAPI comctl32_ImageList_DrawIndirect(IMAGELISTDRAWPARAMS *p)
{
    return p ? CcImlDraw(p->himl, p->i, p->hdcDst, p->x, p->y, p->cx, p->cy, p->rgbBk, p->rgbFg, p->fStyle) : FALSE;
}
HANDLE WINAPI user32_LoadImageW(HINSTANCE i, LPCWSTR n, UINT t, int cx, int cy, UINT f);
HIMAGELIST WINAPI comctl32_ImageList_LoadImageW(HINSTANCE Inst, LPCWSTR Name, int cx, int Grow, COLORREF Mask, UINT Type, UINT Flags)
{
    HANDLE img = user32_LoadImageW(Inst, Name, Type, 0, 0, Flags);
    if (!img) return NULL;
    if (Type == 1 /* IMAGE_ICON */) {
        HIMAGELIST h = comctl32_ImageList_Create(cx ? cx : 32, cx ? cx : 32, ILC_MASK | 0x20, 1, Grow);
        comctl32_ImageList_ReplaceIcon(h, -1, img);
        return h;
    }
    BITMAP b;
    gdi32_GetObjectW(img, sizeof(b), &b);
    if (!cx) cx = b.bmHeight;
    HIMAGELIST h = comctl32_ImageList_Create(cx, b.bmHeight, ILC_MASK | 0x20, b.bmWidth / MAX(cx, 1), Grow);
    if (h) ImlAddBitmap(h, -1, img, NULL, Mask);
    gdi32_DeleteObject(img);
    return h;
}
HIMAGELIST WINAPI comctl32_ImageList_LoadImageA(HINSTANCE Inst, LPCSTR Name, int cx, int Grow, COLORREF Mask, UINT Type, UINT Flags)
{
    if (IS_INTRESOURCE(Name)) return comctl32_ImageList_LoadImageW(Inst, (LPCWSTR)Name, cx, Grow, Mask, Type, Flags);
    PWCHAR w = W32DupAtoW(Name);
    HIMAGELIST r = comctl32_ImageList_LoadImageW(Inst, w, cx, Grow, Mask, Type, Flags);
    W32Free(w);
    return r;
}
BOOL WINAPI comctl32_ImageList_Copy(HIMAGELIST d, int id, HIMAGELIST s, int is, UINT f)
{
    UNREFERENCED_PARAMETER(f);
    IMAGELIST *a = CcIml(d), *b = CcIml(s);
    if (!a || !b || id < 0 || id >= a->Count || is < 0 || is >= b->Count || a->Cx != b->Cx || a->Cy != b->Cy) return FALSE;
    for (LONG y = 0; y < a->Cy; y++) memcpy(ImlPixel(a, id, 0, y), ImlPixel(b, is, 0, y), a->Cx * 4);
    return TRUE;
}
BOOL WINAPI comctl32_ImageList_GetImageInfo(HIMAGELIST h, int i, PVOID Info)
{
    IMAGELIST *l = CcIml(h);
    if (!l || !Info || i < 0 || i >= l->Count) return FALSE;
    memset(Info, 0, 32);
    RECT *r = (RECT *)((PUCHAR)Info + 16);
    *r = (RECT){ 0, 0, l->Cx, l->Cy };
    return TRUE;
}
/* dragging images: the shell draws the pointer, so these only keep state */
BOOL WINAPI comctl32_ImageList_BeginDrag(HIMAGELIST h, int i, int x, int y) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); return TRUE; }
VOID WINAPI comctl32_ImageList_EndDrag(VOID) {}
BOOL WINAPI comctl32_ImageList_DragEnter(HWND h, int x, int y) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); return TRUE; }
BOOL WINAPI comctl32_ImageList_DragLeave(HWND h) { UNREFERENCED_PARAMETER(h); return TRUE; }
BOOL WINAPI comctl32_ImageList_DragMove(int x, int y) { UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); return TRUE; }
BOOL WINAPI comctl32_ImageList_DragShowNolock(BOOL s) { UNREFERENCED_PARAMETER(s); return TRUE; }
BOOL WINAPI comctl32_ImageList_SetDragCursorImage(HIMAGELIST h, int i, int x, int y) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); return TRUE; }
HIMAGELIST WINAPI comctl32_ImageList_Merge(HIMAGELIST a, int i, HIMAGELIST b, int j, int dx, int dy)
{
    UNREFERENCED_PARAMETER(b); UNREFERENCED_PARAMETER(j); UNREFERENCED_PARAMETER(dx); UNREFERENCED_PARAMETER(dy);
    IMAGELIST *l = CcIml(a);
    if (!l) return NULL;
    IMAGELIST *d = (IMAGELIST *)comctl32_ImageList_Create(l->Cx, l->Cy, l->Flags, 1, 1);
    if (d && i >= 0 && i < l->Count) { for (LONG y = 0; y < l->Cy; y++) memcpy(ImlPixel(d, 0, 0, y), ImlPixel(l, i, 0, y), l->Cx * 4); d->Count = 1; }
    return (HIMAGELIST)d;
}

/* ============================================================ progress bar */
#define PBM_SETRANGE 0x401
#define PBM_SETPOS 0x402
#define PBM_DELTAPOS 0x403
#define PBM_SETSTEP 0x404
#define PBM_STEPIT 0x405
#define PBM_SETRANGE32 0x406
#define PBM_GETRANGE 0x407
#define PBM_GETPOS 0x408
#define PBM_SETBARCOLOR 0x409
#define PBM_SETMARQUEE 0x40A
#define PBM_SETBKCOLOR 0x2001
#define PBM_SETSTATE 0x410
#define PBS_SMOOTH 1
#define PBS_VERTICAL 4
#define PBS_MARQUEE 8

typedef struct { int Lo, Hi, Pos, Step; COLORREF Bar, Bk; BOOLEAN Marquee; int MarqueePos; UINT State; } PROGRESS;

static VOID ProgressPaint(PW32_WND w, PROGRESS *p, HDC dc)
{
    RECT r = CcClient(w);
    BOOLEAN vert = (w->Style & PBS_VERTICAL) != 0;
    CcFill(dc, r, p->Bk == CLR_DEFAULT ? W32RGB(0xE6, 0xE6, 0xE6) : p->Bk);
    CcFrame(dc, r, W32RGB(0xBC, 0xBC, 0xBC));
    RECT in = { r.left + 1, r.top + 1, r.right - 1, r.bottom - 1 };
    COLORREF bar = p->Bar == CLR_DEFAULT ? (p->State == 2 ? W32RGB(0xDA, 0x26, 0x26) : p->State == 3 ? W32RGB(0xDA, 0xCB, 0x26) : W32RGB(0x06, 0xB0, 0x25)) : p->Bar;
    LONG len = vert ? in.bottom - in.top : in.right - in.left;
    if (p->Marquee || (w->Style & PBS_MARQUEE)) {
        LONG seg = len / 4, at = (p->MarqueePos % (len + seg)) - seg;
        RECT b = vert ? (RECT){ in.left, in.bottom - at - seg, in.right, in.bottom - at } : (RECT){ in.left + at, in.top, in.left + at + seg, in.bottom };
        IntersectRect(&b, &b, &in);
        CcFill(dc, b, bar);
        return;
    }
    int range = p->Hi - p->Lo;
    LONG fill = range > 0 ? (LONG)((LONGLONG)(p->Pos - p->Lo) * len / range) : 0;
    fill = MAX(0, MIN(fill, len));
    RECT b = vert ? (RECT){ in.left, in.bottom - fill, in.right, in.bottom } : (RECT){ in.left, in.top, in.left + fill, in.bottom };
    CcFill(dc, b, bar);
}
static VOID Redraw(PW32_WND w) { W32InvalidateRect(w, NULL, FALSE); }

static LRESULT CALLBACK ProgressProc(HWND h, UINT Msg, WPARAM wp, LPARAM lp)
{
    PW32_WND w = W32WndNoErr(h);
    if (!w) return 0;
    PROGRESS *p = CcData(w, sizeof(PROGRESS));
    if (!p) return W32DefWindowProc(w, Msg, wp, lp, TRUE);
    if (!p->Hi && !p->Lo && !p->Step) { p->Hi = 100; p->Step = 10; p->Bar = p->Bk = CLR_DEFAULT; p->State = 1; }
    int old = p->Pos;
    switch (Msg) {
    case WM_NCDESTROY: CcFreeData(w); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: case WM_PRINTCLIENT: {
        PAINTSTRUCT ps;
        HDC dc = Msg == WM_PAINT ? user32_BeginPaint(h, &ps) : (HDC)wp;
        if (dc) ProgressPaint(w, p, dc);
        if (Msg == WM_PAINT) user32_EndPaint(h, &ps);
        return 0;
    }
    case PBM_SETRANGE: { LRESULT r = MAKELONG(p->Lo, p->Hi); p->Lo = LOWORD(lp); p->Hi = HIWORD(lp); Redraw(w); return r; }
    case PBM_SETRANGE32: { LRESULT r = MAKELONG(p->Lo, p->Hi); p->Lo = (int)wp; p->Hi = (int)lp; Redraw(w); return r; }
    case PBM_GETRANGE: { if (lp) { ((int *)lp)[0] = p->Lo; ((int *)lp)[1] = p->Hi; } return wp ? p->Lo : p->Hi; }
    case PBM_SETPOS: p->Pos = MAX(p->Lo, MIN((int)wp, p->Hi)); if (p->Pos != old) Redraw(w); return old;
    case PBM_DELTAPOS: p->Pos = MAX(p->Lo, MIN(p->Pos + (int)wp, p->Hi)); Redraw(w); return old;
    case PBM_SETSTEP: { int s = p->Step; p->Step = (int)wp; return s; }
    case PBM_STEPIT: p->Pos += p->Step; if (p->Pos > p->Hi) p->Pos = p->Lo + (p->Pos - p->Hi); Redraw(w); return old;
    case PBM_GETPOS: return p->Pos;
    case PBM_SETBARCOLOR: { COLORREF c = p->Bar; p->Bar = (COLORREF)lp; Redraw(w); return c; }
    case PBM_SETBKCOLOR: { COLORREF c = p->Bk; p->Bk = (COLORREF)lp; Redraw(w); return c; }
    case PBM_SETSTATE: { UINT s = p->State; p->State = (UINT)wp; Redraw(w); return s; }
    case 0x411: return p->State;   /* PBM_GETSTATE */
    case PBM_SETMARQUEE:
        p->Marquee = (BOOLEAN)wp;
        if (wp) user32_SetTimer(h, 1, lp ? (UINT)lp : 30, NULL); else user32_KillTimer(h, 1);
        return TRUE;
    case WM_TIMER: p->MarqueePos += 4; Redraw(w); return 0;
    }
    return W32DefWindowProc(w, Msg, wp, lp, TRUE);
}

/* ============================================================ trackbar */
#define TBM_GETPOS 0x400
#define TBM_GETRANGEMIN 0x401
#define TBM_GETRANGEMAX 0x402
#define TBM_GETTIC 0x403
#define TBM_SETTIC 0x404
#define TBM_SETPOS 0x405
#define TBM_SETRANGE 0x406
#define TBM_SETRANGEMIN 0x407
#define TBM_SETRANGEMAX 0x408
#define TBM_CLEARTICS 0x409
#define TBM_SETSEL 0x40A
#define TBM_SETSELSTART 0x40B
#define TBM_SETSELEND 0x40C
#define TBM_GETNUMTICS 0x410
#define TBM_GETSELSTART 0x411
#define TBM_GETSELEND 0x412
#define TBM_CLEARSEL 0x413
#define TBM_SETTICFREQ 0x414
#define TBM_SETPAGESIZE 0x415
#define TBM_GETPAGESIZE 0x416
#define TBM_SETLINESIZE 0x417
#define TBM_GETLINESIZE 0x418
#define TBM_GETTHUMBRECT 0x419
#define TBM_GETCHANNELRECT 0x41A
#define TBM_SETTHUMBLENGTH 0x41B
#define TBM_GETTHUMBLENGTH 0x41C
#define TBM_SETBUDDY 0x420
#define TBM_GETBUDDY 0x421
#define TBS_VERT 2
#define TBS_TOP 4
#define TBS_BOTH 8
#define TBS_NOTICKS 0x10
#define TBS_ENABLESELRANGE 0x20
#define TBS_NOTHUMB 0x80
#define TBS_REVERSED 0x200
#define TBS_DOWNISLEFT 0x400

typedef struct { int Lo, Hi, Pos, Page, Line, Freq, SelLo, SelHi; BOOLEAN Dragging, Focus, Hot; LONG DragOff; HWND Buddy[2]; } TRACKBAR;

static BOOLEAN TbVert(PW32_WND w) { return (w->Style & TBS_VERT) != 0; }
static RECT TbChannel(PW32_WND w)
{
    RECT r = CcClient(w);
    if (TbVert(w)) { LONG cx = (w->Style & TBS_BOTH) ? (r.left + r.right) / 2 : (w->Style & TBS_TOP) ? r.right - 12 : r.left + 12; return (RECT){ cx - 2, r.top + 8, cx + 2, r.bottom - 8 }; }
    LONG cy = (w->Style & TBS_BOTH) ? (r.top + r.bottom) / 2 : (w->Style & TBS_TOP) ? r.bottom - 12 : r.top + 12;
    return (RECT){ r.left + 8, cy - 2, r.right - 8, cy + 2 };
}
static LONG TbPosToPix(PW32_WND w, TRACKBAR *t, int Pos)
{
    RECT c = TbChannel(w);
    LONG len = TbVert(w) ? c.bottom - c.top : c.right - c.left;
    int range = t->Hi - t->Lo;
    LONG off = range > 0 ? (LONG)((LONGLONG)(Pos - t->Lo) * len / range) : 0;
    return (TbVert(w) ? c.top : c.left) + off;
}
static int TbPixToPos(PW32_WND w, TRACKBAR *t, LONG Pix)
{
    RECT c = TbChannel(w);
    LONG start = TbVert(w) ? c.top : c.left, len = TbVert(w) ? c.bottom - c.top : c.right - c.left;
    if (len <= 0) return t->Lo;
    int range = t->Hi - t->Lo;
    int p = t->Lo + (int)(((LONGLONG)(Pix - start) * range + len / 2) / len);
    return MAX(t->Lo, MIN(p, t->Hi));
}
static RECT TbThumb(PW32_WND w, TRACKBAR *t)
{
    RECT c = TbChannel(w);
    LONG p = TbPosToPix(w, t, t->Pos);
    if (TbVert(w)) return (RECT){ c.left - 8, p - 5, c.right + 8, p + 6 };
    return (RECT){ p - 5, c.top - 8, p + 6, c.bottom + 8 };
}
static VOID TbPaint(PW32_WND w, TRACKBAR *t, HDC dc)
{
    RECT r = CcClient(w);
    HBRUSH bg = (HBRUSH)(w->Parent ? W32SendMessage(w->Parent, WM_CTLCOLORSTATIC, (WPARAM)dc, (LPARAM)w->Handle, TRUE) : 0);
    if (bg) user32_FillRect(dc, &r, bg); else CcFill(dc, r, W32SysColor(COLOR_BTNFACE));
    RECT c = TbChannel(w);
    CcFill(dc, c, W32RGB(0xE7, 0xEA, 0xEA));
    CcFrame(dc, c, W32RGB(0xD6, 0xD6, 0xD6));
    if ((w->Style & TBS_ENABLESELRANGE) && t->SelHi > t->SelLo) {
        LONG a = TbPosToPix(w, t, t->SelLo), b = TbPosToPix(w, t, t->SelHi);
        RECT s = TbVert(w) ? (RECT){ c.left + 1, a, c.right - 1, b } : (RECT){ a, c.top + 1, b, c.bottom - 1 };
        CcFill(dc, s, W32RGB(0x00, 0x78, 0xD7));
    }
    if (!(w->Style & TBS_NOTICKS) && t->Freq > 0 && t->Hi > t->Lo && (t->Hi - t->Lo) / t->Freq < 200) {
        for (int v = t->Lo; v <= t->Hi; v += t->Freq) {
            LONG p = TbPosToPix(w, t, v);
            if (TbVert(w)) { if (!(w->Style & TBS_TOP) || (w->Style & TBS_BOTH)) CcLine(dc, c.right + 10, p, c.right + 14, p, W32RGB(0xC4, 0xC4, 0xC4)); }
            else if (!(w->Style & TBS_TOP) || (w->Style & TBS_BOTH)) CcLine(dc, p, c.bottom + 10, p, c.bottom + 14, W32RGB(0xC4, 0xC4, 0xC4));
            if (t->Freq <= 0) break;
        }
    }
    if (!(w->Style & TBS_NOTHUMB)) {
        RECT th = TbThumb(w, t);
        BOOLEAN dis = (w->Style & WS_DISABLED) != 0;
        CcFill(dc, th, dis ? W32RGB(0xCC, 0xCC, 0xCC) : t->Dragging ? W32RGB(0xCC, 0xCC, 0xCC) : t->Hot ? W32RGB(0x17, 0x17, 0x17) : W32RGB(0x00, 0x7A, 0xD9));
    }
    if (t->Focus) { RECT f = r; user32_DrawFocusRect(dc, &f); }
}
static VOID TbNotify(PW32_WND w, TRACKBAR *t, UINT Code)
{
    if (!w->Parent) return;
    W32SendMessage(w->Parent, TbVert(w) ? WM_VSCROLL : WM_HSCROLL, MAKEWPARAM(Code, (Code == 4 || Code == 5) ? t->Pos : 0), (LPARAM)w->Handle, TRUE);
}
static VOID TbSetPos(PW32_WND w, TRACKBAR *t, int p, UINT Code)
{
    p = MAX(t->Lo, MIN(p, t->Hi));
    if (p == t->Pos) return;
    t->Pos = p;
    Redraw(w);
    if (Code != 0xFFFF) TbNotify(w, t, Code);
}
static LRESULT CALLBACK TrackbarProc(HWND h, UINT Msg, WPARAM wp, LPARAM lp)
{
    PW32_WND w = W32WndNoErr(h);
    if (!w) return 0;
    TRACKBAR *t = CcData(w, sizeof(TRACKBAR));
    if (!t) return W32DefWindowProc(w, Msg, wp, lp, TRUE);
    if (!t->Hi && !t->Lo && !t->Line) { t->Hi = 100; t->Line = 1; t->Page = 20; t->Freq = 1; }
    LONG mx = (SHORT)LOWORD(lp), my = (SHORT)HIWORD(lp);
    switch (Msg) {
    case WM_NCDESTROY: CcFreeData(w); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_GETDLGCODE: return DLGC_WANTARROWS;
    case WM_PAINT: case WM_PRINTCLIENT: {
        PAINTSTRUCT ps;
        HDC dc = Msg == WM_PAINT ? user32_BeginPaint(h, &ps) : (HDC)wp;
        if (dc) TbPaint(w, t, dc);
        if (Msg == WM_PAINT) user32_EndPaint(h, &ps);
        return 0;
    }
    case WM_SETFOCUS: t->Focus = TRUE; Redraw(w); return 0;
    case WM_KILLFOCUS: t->Focus = FALSE; Redraw(w); return 0;
    case WM_ENABLE: Redraw(w); return 0;
    case TBM_GETPOS: return t->Pos;
    case TBM_GETRANGEMIN: return t->Lo;
    case TBM_GETRANGEMAX: return t->Hi;
    case TBM_SETPOS: t->Pos = MAX(t->Lo, MIN((int)lp, t->Hi)); if (wp) Redraw(w); return 0;
    case 0x422: /* TBM_SETPOSNOTIFY */ TbSetPos(w, t, (int)lp, 4); TbNotify(w, t, 8); return 0;
    case TBM_SETRANGE: t->Lo = (SHORT)LOWORD(lp); t->Hi = (SHORT)HIWORD(lp); t->Pos = MAX(t->Lo, MIN(t->Pos, t->Hi)); if (wp) Redraw(w); return 0;
    case TBM_SETRANGEMIN: t->Lo = (int)lp; t->Pos = MAX(t->Lo, t->Pos); if (wp) Redraw(w); return 0;
    case TBM_SETRANGEMAX: t->Hi = (int)lp; t->Pos = MIN(t->Hi, t->Pos); if (wp) Redraw(w); return 0;
    case TBM_SETTICFREQ: t->Freq = (int)wp; Redraw(w); return 0;
    case TBM_SETPAGESIZE: { int o = t->Page; t->Page = (int)lp; return o; }
    case TBM_GETPAGESIZE: return t->Page;
    case TBM_SETLINESIZE: { int o = t->Line; t->Line = (int)lp; return o; }
    case TBM_GETLINESIZE: return t->Line;
    case TBM_SETSEL: t->SelLo = LOWORD(lp); t->SelHi = HIWORD(lp); if (wp) Redraw(w); return 0;
    case TBM_SETSELSTART: t->SelLo = (int)lp; if (wp) Redraw(w); return 0;
    case TBM_SETSELEND: t->SelHi = (int)lp; if (wp) Redraw(w); return 0;
    case TBM_GETSELSTART: return t->SelLo;
    case TBM_GETSELEND: return t->SelHi;
    case TBM_CLEARSEL: t->SelLo = t->SelHi = 0; if (wp) Redraw(w); return 0;
    case TBM_CLEARTICS: case TBM_SETTIC: return TRUE;
    case TBM_GETNUMTICS: return t->Freq > 0 ? (t->Hi - t->Lo) / t->Freq + 1 : 2;
    case TBM_GETTHUMBRECT: if (lp) *(RECT *)lp = TbThumb(w, t); return 0;
    case TBM_GETCHANNELRECT: if (lp) *(RECT *)lp = TbChannel(w); return 0;
    case TBM_SETTHUMBLENGTH: return 0;
    case TBM_GETTHUMBLENGTH: return 20;
    case TBM_SETBUDDY: { HWND o = t->Buddy[wp ? 0 : 1]; t->Buddy[wp ? 0 : 1] = (HWND)lp; return (LRESULT)o; }
    case TBM_GETBUDDY: return (LRESULT)t->Buddy[wp ? 0 : 1];
    case WM_LBUTTONDOWN: {
        W32SetFocus(w);
        RECT th = TbThumb(w, t);
        LONG at = TbVert(w) ? my : mx;
        if (PtInRect(&th, mx, my)) {
            t->Dragging = TRUE;
            t->DragOff = at - TbPosToPix(w, t, t->Pos);
            W32SetCapture(w);
            Redraw(w);
        } else {
            /* a page towards the click; Windows-style "jump" feels better on a touch pad */
            int p = TbPixToPos(w, t, at);
            TbSetPos(w, t, p, p > t->Pos ? 3 : 2);
            TbNotify(w, t, 8);
        }
        return 0;
    }
    case WM_MOUSEMOVE:
        if (t->Dragging) TbSetPos(w, t, TbPixToPos(w, t, (TbVert(w) ? my : mx) - t->DragOff), 5);
        else { RECT th = TbThumb(w, t); BOOLEAN hot = PtInRect(&th, mx, my); if (hot != t->Hot) { t->Hot = hot; Redraw(w); } }
        return 0;
    case WM_LBUTTONUP:
        if (t->Dragging) {
            t->Dragging = FALSE;
            W32ReleaseCapture();
            TbNotify(w, t, 4);
            TbNotify(w, t, 8);
            Redraw(w);
        }
        return 0;
    case WM_CAPTURECHANGED: if (t->Dragging) { t->Dragging = FALSE; Redraw(w); } return 0;
    case WM_MOUSEWHEEL: TbSetPos(w, t, t->Pos - ((SHORT)HIWORD(wp) / 120) * t->Line, 0); TbNotify(w, t, 8); return 0;
    case WM_KEYDOWN: {
        int p = t->Pos;
        switch (wp) {
        case VK_LEFT: case VK_UP: p -= t->Line; break;
        case VK_RIGHT: case VK_DOWN: p += t->Line; break;
        case VK_PRIOR: p -= t->Page; break;
        case VK_NEXT: p += t->Page; break;
        case VK_HOME: p = t->Lo; break;
        case VK_END: p = t->Hi; break;
        default: return 0;
        }
        TbSetPos(w, t, p, wp == VK_HOME ? 6 : wp == VK_END ? 7 : (wp == VK_PRIOR ? 2 : wp == VK_NEXT ? 3 : (wp == VK_LEFT || wp == VK_UP) ? 0 : 1));
        TbNotify(w, t, 8);
        return 0;
    }
    }
    return W32DefWindowProc(w, Msg, wp, lp, TRUE);
}

/* ============================================================ up-down */
#define UDM_SETRANGE 0x465
#define UDM_GETRANGE 0x466
#define UDM_SETPOS 0x467
#define UDM_GETPOS 0x468
#define UDM_SETBUDDY 0x469
#define UDM_GETBUDDY 0x46A
#define UDM_SETACCEL 0x46B
#define UDM_GETACCEL 0x46C
#define UDM_SETBASE 0x46D
#define UDM_GETBASE 0x46E
#define UDM_SETRANGE32 0x46F
#define UDM_GETRANGE32 0x470
#define UDM_SETPOS32 0x471
#define UDM_GETPOS32 0x472
#define UDS_WRAP 1
#define UDS_SETBUDDYINT 2
#define UDS_ALIGNRIGHT 4
#define UDS_ALIGNLEFT 8
#define UDS_AUTOBUDDY 0x10
#define UDS_ARROWKEYS 0x20
#define UDS_HORZ 0x40
#define UDS_NOTHOUSANDS 0x80
#define UDN_DELTAPOS (-722)

typedef struct { int Lo, Hi, Pos, Base; HWND Buddy; int Pressed; BOOLEAN Init; } UPDOWN;
typedef struct { NMHDR hdr; int iPos, iDelta; } NMUPDOWN;

static VOID UdBuddyText(PW32_WND w, UPDOWN *u)
{
    PW32_WND b = W32WndNoErr(u->Buddy);
    if (!b || !(w->Style & UDS_SETBUDDYINT)) return;
    WCHAR t[32];
    if (u->Base == 16) W32Swprintf(t, 32, L"0x%X", u->Pos);
    else W32Swprintf(t, 32, L"%d", u->Pos);
    W32SendMessage(b, WM_SETTEXT, 0, (LPARAM)t, TRUE);
}
static VOID UdReadBuddy(PW32_WND w, UPDOWN *u)
{
    PW32_WND b = W32WndNoErr(u->Buddy);
    if (!b || !(w->Style & UDS_SETBUDDYINT)) return;
    WCHAR t[32];
    W32SendMessage(b, WM_GETTEXT, 32, (LPARAM)t, TRUE);
    int v = 0, neg = 0;
    PWCHAR p = t;
    if (*p == L'-') { neg = 1; p++; }
    for (; *p; p++) { if (*p == L',') continue; if (*p < L'0' || *p > L'9') break; v = v * 10 + (*p - L'0'); }
    u->Pos = neg ? -v : v;
}
static VOID UdAttach(PW32_WND w, UPDOWN *u)
{
    PW32_WND b = W32WndNoErr(u->Buddy);
    if (!b || !(w->Style & (UDS_ALIGNRIGHT | UDS_ALIGNLEFT))) return;
    /* the up-down sits against the buddy, which gives up the room */
    LONG uw = w->Rect.right - w->Rect.left;
    if (uw <= 0 || uw > 40) uw = 17;
    RECT br = b->Rect;
    RECT ur;
    if (w->Style & UDS_ALIGNRIGHT) { br.right -= uw; ur = (RECT){ br.right, br.top, br.right + uw, br.bottom }; }
    else { br.left += uw; ur = (RECT){ br.left - uw, br.top, br.left, br.bottom }; }
    W32SetWindowRect(b, br, TRUE);
    W32SetWindowRect(w, ur, TRUE);
}
static VOID UdStep(PW32_WND w, UPDOWN *u, int Dir)
{
    UdReadBuddy(w, u);
    BOOLEAN inv = u->Lo > u->Hi;
    int lo = MIN(u->Lo, u->Hi), hi = MAX(u->Lo, u->Hi);
    int d = inv ? -Dir : Dir;
    NMUPDOWN nm = { { 0 }, u->Pos, d };
    if (CcNotify(w, UDN_DELTAPOS, &nm.hdr)) return;
    d = nm.iDelta;
    int p = u->Pos + d;
    if (p > hi) p = (w->Style & UDS_WRAP) ? lo : hi;
    if (p < lo) p = (w->Style & UDS_WRAP) ? hi : lo;
    u->Pos = p;
    UdBuddyText(w, u);
    if (w->Parent) W32SendMessage(w->Parent, (w->Style & UDS_HORZ) ? WM_HSCROLL : WM_VSCROLL, MAKEWPARAM(4 /* SB_THUMBPOSITION */, p), (LPARAM)w->Handle, TRUE);
}
static LRESULT CALLBACK UpDownProc(HWND h, UINT Msg, WPARAM wp, LPARAM lp)
{
    PW32_WND w = W32WndNoErr(h);
    if (!w) return 0;
    UPDOWN *u = CcData(w, sizeof(UPDOWN));
    if (!u) return W32DefWindowProc(w, Msg, wp, lp, TRUE);
    if (!u->Init) { u->Init = TRUE; u->Lo = 100; u->Hi = 0; u->Base = 10; }
    BOOLEAN horz = (w->Style & UDS_HORZ) != 0;
    RECT r = CcClient(w);
    switch (Msg) {
    case WM_CREATE:
        if ((w->Style & UDS_AUTOBUDDY) && w->Parent) {
            /* the window before this one in the parent's order */
            PW32_WND prev = NULL;
            for (PW32_WND c = w->Parent->FirstChild; c && c != w; c = c->Next) prev = c;
            if (prev) { u->Buddy = prev->Handle; UdAttach(w, u); }
        }
        return 0;
    case WM_NCDESTROY: CcFreeData(w); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: case WM_PRINTCLIENT: {
        PAINTSTRUCT ps;
        HDC dc = Msg == WM_PAINT ? user32_BeginPaint(h, &ps) : (HDC)wp;
        if (dc) {
            RECT a = r, b = r;
            if (horz) { a.right = (r.left + r.right) / 2; b.left = a.right; }
            else { a.bottom = (r.top + r.bottom) / 2; b.top = a.bottom; }
            BOOLEAN dis = (w->Style & WS_DISABLED) != 0;
            for (int k = 0; k < 2; k++) {
                RECT q = k ? b : a;
                CcFill(dc, q, u->Pressed == k + 1 ? W32RGB(0xCC, 0xE4, 0xF7) : W32RGB(0xE1, 0xE1, 0xE1));
                CcFrame(dc, q, W32RGB(0xAD, 0xAD, 0xAD));
                CcArrow(dc, (q.left + q.right) / 2, (q.top + q.bottom) / 2, horz ? (k ? 3 : 2) : (k ? 1 : 0), 3, dis ? W32RGB(0xA0, 0xA0, 0xA0) : W32RGB(0x33, 0x33, 0x33));
            }
        }
        if (Msg == WM_PAINT) user32_EndPaint(h, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: {
        LONG mx = (SHORT)LOWORD(lp), my = (SHORT)HIWORD(lp);
        BOOLEAN first = horz ? mx < (r.left + r.right) / 2 : my < (r.top + r.bottom) / 2;
        u->Pressed = first ? 1 : 2;
        /* up is +1 (vertical: the top half; horizontal: the right half) */
        UdStep(w, u, horz ? (first ? -1 : 1) : (first ? 1 : -1));
        W32SetCapture(w);
        user32_SetTimer(h, 1, 400, NULL);
        Redraw(w);
        return 0;
    }
    case WM_TIMER:
        if (u->Pressed) { user32_SetTimer(h, 1, 80, NULL); UdStep(w, u, horz ? (u->Pressed == 1 ? -1 : 1) : (u->Pressed == 1 ? 1 : -1)); }
        return 0;
    case WM_LBUTTONUP: case WM_CAPTURECHANGED:
        if (u->Pressed) { u->Pressed = 0; user32_KillTimer(h, 1); if (Msg == WM_LBUTTONUP) W32ReleaseCapture(); Redraw(w); }
        return 0;
    case UDM_SETRANGE: u->Hi = (SHORT)LOWORD(lp); u->Lo = (SHORT)HIWORD(lp); return 0;
    case UDM_GETRANGE: return MAKELONG(u->Hi, u->Lo);
    case UDM_SETRANGE32: u->Lo = (int)wp; u->Hi = (int)lp; return 0;
    case UDM_GETRANGE32: if (wp) *(int *)wp = u->Lo; if (lp) *(int *)lp = u->Hi; return 0;
    case UDM_SETPOS: case UDM_SETPOS32: {
        int o = u->Pos;
        int v = Msg == UDM_SETPOS ? (SHORT)LOWORD(lp) : (int)lp;
        u->Pos = MAX(MIN(u->Lo, u->Hi), MIN(v, MAX(u->Lo, u->Hi)));
        UdBuddyText(w, u);
        return o;
    }
    case UDM_GETPOS: UdReadBuddy(w, u); return MAKELONG(u->Pos, 0);
    case UDM_GETPOS32: UdReadBuddy(w, u); if (lp) *(BOOL *)lp = FALSE; return u->Pos;
    case UDM_SETBUDDY: { HWND o = u->Buddy; u->Buddy = (HWND)wp; UdAttach(w, u); return (LRESULT)o; }
    case UDM_GETBUDDY: return (LRESULT)u->Buddy;
    case UDM_SETBASE: { int o = u->Base; if (wp == 10 || wp == 16) u->Base = (int)wp; return o; }
    case UDM_GETBASE: return u->Base;
    case UDM_SETACCEL: return TRUE;
    case UDM_GETACCEL: return 0;
    }
    return W32DefWindowProc(w, Msg, wp, lp, TRUE);
}
HWND WINAPI comctl32_CreateUpDownControl(DWORD Style, int x, int y, int cx, int cy, HWND Parent, int Id, HINSTANCE Inst, HWND Buddy, int Up, int Lo, int Pos)
{
    HWND h = user32_CreateWindowExW(0, L"msctls_updown32", NULL, Style, x, y, cx, cy, Parent, (HMENU)(ULONG_PTR)Id, Inst, NULL);
    if (!h) return NULL;
    user32_SendMessageW(h, UDM_SETRANGE32, Lo, Up);
    if (Buddy) user32_SendMessageW(h, UDM_SETBUDDY, (WPARAM)Buddy, 0);
    user32_SendMessageW(h, UDM_SETPOS32, 0, Pos);
    return h;
}

/* ============================================================ status bar */
#define SB_SETTEXTA 0x401
#define SB_GETTEXTA 0x402
#define SB_GETTEXTLENGTHA 0x403
#define SB_SETPARTS 0x404
#define SB_GETPARTS 0x406
#define SB_GETBORDERS 0x407
#define SB_SETMINHEIGHT 0x408
#define SB_SIMPLE 0x409
#define SB_GETRECT 0x40A
#define SB_SETTEXTW 0x40B
#define SB_GETTEXTLENGTHW 0x40C
#define SB_GETTEXTW 0x40D
#define SB_ISSIMPLE 0x40E
#define SB_SETICON 0x40F
#define SB_SETTIPTEXTA 0x410
#define SB_SETTIPTEXTW 0x411
#define SB_GETICON 0x414
#define SB_SETBKCOLOR 0x2001
#define SBARS_SIZEGRIP 0x100
#define CCS_TOP 1
#define CCS_NOPARENTALIGN 8
#define CCS_NORESIZE 4
#define SBT_OWNERDRAW 0x1000
#define SBT_NOBORDERS 0x100
#define SBT_POPOUT 0x200

#define SB_MAXPARTS 32
typedef struct {
    int Count;
    int Right[SB_MAXPARTS];
    PWCHAR Text[SB_MAXPARTS + 1];          /* [SB_MAXPARTS]: the simple mode text */
    UINT Flags[SB_MAXPARTS + 1];
    HICON Icon[SB_MAXPARTS + 1];
    BOOLEAN Simple;
    LONG MinH;
    COLORREF Bk;
} STATUSBAR;

static RECT SbPart(PW32_WND w, STATUSBAR *s, int i)
{
    RECT r = CcClient(w);
    if (s->Simple || i == SB_MAXPARTS) return r;
    LONG left = i ? s->Right[i - 1] : 0, right = s->Right[i];
    if (right < 0 || right > r.right) right = r.right;
    if (i && left < 0) left = r.right;
    return (RECT){ left, r.top + 2, right, r.bottom };
}
static VOID SbLayout(PW32_WND w, STATUSBAR *s)
{
    if ((w->Style & CCS_NORESIZE) || !w->Parent) return;
    LONG h = MAX(s->MinH, CcFontHeight(w) + 8);
    RECT pc = CcClient(w->Parent);
    RECT r = (w->Style & CCS_TOP) ? (RECT){ 0, 0, pc.right, h } : (RECT){ 0, pc.bottom - h, pc.right, pc.bottom };
    if (memcmp(&r, &w->Rect, sizeof(r))) W32SetWindowRect(w, r, TRUE);
}
static LRESULT SbSetText(PW32_WND w, STATUSBAR *s, WPARAM wp, LPARAM lp, BOOLEAN Ansi)
{
    int i = wp & 0xFF;
    if (i == 0xFF) i = SB_MAXPARTS;
    else if (i >= SB_MAXPARTS) return FALSE;
    if (s->Text[i] && (LONG_PTR)s->Text[i] != -1) ExFreePool(s->Text[i]);
    s->Flags[i] = (UINT)wp & 0xFF00;
    if (s->Flags[i] & SBT_OWNERDRAW) s->Text[i] = (PWCHAR)lp;
    else s->Text[i] = lp ? (Ansi ? CcDupA((LPCSTR)lp) : CcDupW((LPCWSTR)lp)) : NULL;
    RECT r = SbPart(w, s, i);
    W32InvalidateRect(w, &r, FALSE);
    return TRUE;
}
static LRESULT SbGetText(STATUSBAR *s, WPARAM wp, LPARAM lp, BOOLEAN Ansi)
{
    int i = wp & 0xFF;
    if (i >= SB_MAXPARTS) i = SB_MAXPARTS;
    if (s->Flags[i] & SBT_OWNERDRAW) return (LRESULT)s->Text[i];
    LPCWSTR t = s->Text[i] ? s->Text[i] : L"";
    ULONG n = wcslen(t);
    if (lp) { if (Ansi) W32WtoA((PCHAR)lp, n * 2 + 1, t, -1); else wcscpy((PWCHAR)lp, t); }
    return MAKELONG(n, s->Flags[i]);
}
static VOID SbPaint(PW32_WND w, STATUSBAR *s, HDC dc)
{
    RECT r = CcClient(w);
    CcFill(dc, r, s->Bk == CLR_DEFAULT || !s->Bk ? W32SysColor(COLOR_BTNFACE) : s->Bk);
    CcLine(dc, r.left, r.top, r.right, r.top, W32RGB(0xD7, 0xD7, 0xD7));
    HGDIOBJ of = gdi32_SelectObject(dc, CcFont(w));
    gdi32_SetBkMode(dc, TRANSPARENT);
    gdi32_SetTextColor(dc, W32SysColor(COLOR_BTNTEXT));
    int n = s->Simple ? 1 : MAX(s->Count, 1);
    for (int k = 0; k < n; k++) {
        int i = s->Simple ? SB_MAXPARTS : k;
        RECT p = SbPart(w, s, i);
        if (p.right <= p.left) continue;
        if (k < n - 1 && !(s->Flags[i] & SBT_NOBORDERS)) CcLine(dc, p.right - 1, p.top + 3, p.right - 1, p.bottom - 3, W32RGB(0xC8, 0xC8, 0xC8));
        if (s->Flags[i] & SBT_OWNERDRAW) {
            DRAWITEMSTRUCT di = { 0, (UINT)w->Id, (UINT)i, 1, 0, w->Handle, dc, p, (ULONG_PTR)s->Text[i] };
            if (w->Parent) W32SendMessage(w->Parent, WM_DRAWITEM, w->Id, (LPARAM)&di, TRUE);
            continue;
        }
        LONG x = p.left + 4;
        if (s->Icon[i]) { W32DrawIcon(dc, x, (p.top + p.bottom - 16) / 2, s->Icon[i], 16, 16); x += 20; }
        if (s->Text[i]) {
            /* tabs: \t centres what follows, \t\t right-aligns it */
            LPCWSTR t = s->Text[i];
            UINT fmt = DT_LEFT;
            if (t[0] == L'\t') { t++; fmt = DT_CENTER; if (t[0] == L'\t') { t++; fmt = DT_RIGHT; } }
            RECT tr = { x, p.top, p.right - 4, p.bottom };
            CcText(dc, t, tr, fmt | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        }
    }
    if ((w->Style & SBARS_SIZEGRIP) && w->Parent && !(w->Parent->Style & WS_MAXIMIZE)) {
        for (int k = 0; k < 3; k++)
            for (int j = 0; j <= k; j++) {
                RECT d = { r.right - 4 - j * 4, r.bottom - 4 - (k - j) * 4 - 2, r.right - 2 - j * 4, r.bottom - 2 - (k - j) * 4 - 2 };
                CcFill(dc, d, W32RGB(0xA0, 0xA0, 0xA0));
            }
    }
    gdi32_SelectObject(dc, of);
}
static LRESULT CALLBACK StatusProc(HWND h, UINT Msg, WPARAM wp, LPARAM lp)
{
    PW32_WND w = W32WndNoErr(h);
    if (!w) return 0;
    STATUSBAR *s = CcData(w, sizeof(STATUSBAR));
    if (!s) return W32DefWindowProc(w, Msg, wp, lp, TRUE);
    switch (Msg) {
    case WM_CREATE: {
        CREATESTRUCTW *cs = (CREATESTRUCTW *)lp;
        s->Count = 1;
        s->Right[0] = -1;
        s->Bk = CLR_DEFAULT;
        if (cs && cs->lpszName && !IS_INTRESOURCE(cs->lpszName)) s->Text[0] = CcDupW(cs->lpszName);
        SbLayout(w, s);
        return 0;
    }
    case WM_NCDESTROY:
        for (int i = 0; i <= SB_MAXPARTS; i++) if (!(s->Flags[i] & SBT_OWNERDRAW)) CcFreeText(s->Text[i]);
        CcFreeData(w);
        return 0;
    case WM_SIZE: SbLayout(w, s); Redraw(w); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: case WM_PRINTCLIENT: {
        PAINTSTRUCT ps;
        HDC dc = Msg == WM_PAINT ? user32_BeginPaint(h, &ps) : (HDC)wp;
        if (dc) SbPaint(w, s, dc);
        if (Msg == WM_PAINT) user32_EndPaint(h, &ps);
        return 0;
    }
    case WM_SETFONT: w->Font = (HFONT)wp; if (lp) Redraw(w); return 0;
    case WM_GETFONT: return (LRESULT)w->Font;
    case WM_SETTEXT: return SbSetText(w, s, 0, lp, FALSE);
    case WM_GETTEXT: { LPCWSTR t = s->Text[0] && (LONG_PTR)s->Text[0] != -1 ? s->Text[0] : L""; CcGiveText(t, (PVOID)lp, (int)wp, FALSE); return MIN((int)wcslen(t), (int)wp - 1); }
    case WM_GETTEXTLENGTH: return s->Text[0] && (LONG_PTR)s->Text[0] != -1 ? wcslen(s->Text[0]) : 0;
    case WM_NCHITTEST: {
        if (w->Style & SBARS_SIZEGRIP) {
            POINT p = { (SHORT)LOWORD(lp), (SHORT)HIWORD(lp) };
            user32_ScreenToClient(h, &p);
            RECT r = CcClient(w);
            if (p.x >= r.right - 14 && p.y >= r.bottom - 14) return HTTRANSPARENT;
        }
        break;
    }
    case WM_LBUTTONUP: CcNotifySimple(w, -2 /* NM_CLICK */); return 0;
    case WM_LBUTTONDBLCLK: CcNotifySimple(w, -3); return 0;
    case WM_RBUTTONUP: CcNotifySimple(w, -5); return 0;
    case SB_SETTEXTA: return SbSetText(w, s, wp, lp, TRUE);
    case SB_SETTEXTW: return SbSetText(w, s, wp, lp, FALSE);
    case SB_GETTEXTA: return SbGetText(s, wp, lp, TRUE);
    case SB_GETTEXTW: return SbGetText(s, wp, lp, FALSE);
    case SB_GETTEXTLENGTHA: case SB_GETTEXTLENGTHW: return SbGetText(s, wp, 0, FALSE);
    case SB_SETPARTS: {
        int n = MIN((int)wp, SB_MAXPARTS);
        if (n <= 0 || !lp) return FALSE;
        for (int i = 0; i < n; i++) s->Right[i] = ((int *)lp)[i];
        s->Count = n;
        Redraw(w);
        return TRUE;
    }
    case SB_GETPARTS: {
        if (lp) for (int i = 0; i < MIN((int)wp, s->Count); i++) ((int *)lp)[i] = s->Right[i];
        return s->Count;
    }
    case SB_GETBORDERS: if (lp) { ((int *)lp)[0] = 0; ((int *)lp)[1] = 2; ((int *)lp)[2] = 2; } return TRUE;
    case SB_SETMINHEIGHT: s->MinH = (LONG)wp; SbLayout(w, s); return 0;
    case SB_SIMPLE: s->Simple = (BOOLEAN)wp; Redraw(w); return 0;
    case SB_ISSIMPLE: return s->Simple;
    case SB_GETRECT: if (lp && (int)wp < s->Count) { *(RECT *)lp = SbPart(w, s, (int)wp); return TRUE; } return FALSE;
    case SB_SETICON: { int i = (int)wp == -1 ? SB_MAXPARTS : (int)wp; if (i > SB_MAXPARTS || i < 0) return FALSE; s->Icon[i] = (HICON)lp; Redraw(w); return TRUE; }
    case SB_GETICON: { int i = (int)wp == -1 ? SB_MAXPARTS : (int)wp; return i >= 0 && i <= SB_MAXPARTS ? (LRESULT)s->Icon[i] : 0; }
    case SB_SETBKCOLOR: { COLORREF o = s->Bk; s->Bk = (COLORREF)lp; Redraw(w); return o; }
    case SB_SETTIPTEXTA: case SB_SETTIPTEXTW: return 0;
    }
    return W32DefWindowProc(w, Msg, wp, lp, TRUE);
}
HWND WINAPI comctl32_CreateStatusWindowW(LONG Style, LPCWSTR Text, HWND Parent, UINT Id)
{
    return user32_CreateWindowExW(0, L"msctls_statusbar32", Text, (DWORD)Style, 0, 0, 0, 0, Parent, (HMENU)(ULONG_PTR)Id, NULL, NULL);
}
HWND WINAPI comctl32_CreateStatusWindowA(LONG Style, LPCSTR Text, HWND Parent, UINT Id)
{
    PWCHAR w = Text ? W32DupAtoW(Text) : NULL;
    HWND h = comctl32_CreateStatusWindowW(Style, w, Parent, Id);
    W32Free(w);
    return h;
}
HWND WINAPI comctl32_CreateStatusWindow(LONG Style, LPCSTR Text, HWND Parent, UINT Id) { return comctl32_CreateStatusWindowA(Style, Text, Parent, Id); }
VOID WINAPI comctl32_DrawStatusTextW(HDC dc, LPCRECT r, LPCWSTR t, UINT f)
{
    UNREFERENCED_PARAMETER(f);
    if (!dc || !r) return;
    CcFill(dc, *r, W32SysColor(COLOR_BTNFACE));
    RECT tr = { r->left + 4, r->top, r->right - 4, r->bottom };
    gdi32_SetBkMode(dc, TRANSPARENT);
    CcText(dc, t, tr, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
}
VOID WINAPI comctl32_DrawStatusTextA(HDC dc, LPCRECT r, LPCSTR t, UINT f) { PWCHAR w = t ? W32DupAtoW(t) : NULL; comctl32_DrawStatusTextW(dc, r, w, f); W32Free(w); }
VOID WINAPI comctl32_DrawStatusText(HDC dc, LPCRECT r, LPCSTR t, UINT f) { comctl32_DrawStatusTextA(dc, r, t, f); }
VOID WINAPI comctl32_MenuHelp(UINT m, WPARAM wp, LPARAM lp, HMENU mm, HINSTANCE i, HWND s, PUINT ids)
{
    UNREFERENCED_PARAMETER(m); UNREFERENCED_PARAMETER(wp); UNREFERENCED_PARAMETER(lp); UNREFERENCED_PARAMETER(mm);
    UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(s); UNREFERENCED_PARAMETER(ids);
}
VOID WINAPI comctl32_GetEffectiveClientRect(HWND h, LPRECT r, const INT *info)
{
    user32_GetClientRect(h, r);
    if (!info || !r) return;
    /* pairs of (menu id, control id) after a first pair; controls that are showing take their room */
    for (const INT *p = info + 2; p[0] || p[1]; p += 2) {
        HWND c = user32_GetDlgItem(h, p[1]);
        PW32_WND cw = W32WndNoErr(c);
        if (!cw || !cw->Visible) continue;
        RECT cr = cw->Rect;
        if (cr.top <= r->top && cr.bottom > r->top && cr.right - cr.left >= r->right - r->left - 4) r->top = cr.bottom;
        else if (cr.bottom >= r->bottom && cr.top < r->bottom) r->bottom = cr.top;
    }
}

/* ============================================================ tooltips: kept, not shown */
static LRESULT CALLBACK TooltipProc(HWND h, UINT Msg, WPARAM wp, LPARAM lp)
{
    PW32_WND w = W32WndNoErr(h);
    if (!w) return 0;
    switch (Msg) {
    case WM_CREATE: w->Style &= ~WS_VISIBLE; return 0;
    case WM_SHOWWINDOW: return 0;
    case 0x404: case 0x432:           /* TTM_ADDTOOLA/W */
    case 0x405: case 0x433:           /* TTM_DELTOOLA/W */
    case 0x406: case 0x434:           /* TTM_NEWTOOLRECT */
    case 0x40C: case 0x439:           /* TTM_UPDATETIPTEXT */
    case 0x408: case 0x435:           /* TTM_GETTOOLINFO */
    case 0x409: case 0x436:           /* TTM_SETTOOLINFO */
        return TRUE;
    case 0x401: case 0x402: case 0x403: case 0x407: case 0x411: case 0x412: case 0x413: case 0x414: case 0x418: case 0x41C: case 0x41D:
        return 0;
    case 0x40D: case 0x43C: return 0;  /* TTM_GETTOOLCOUNT, TTM_ENUMTOOLS */
    case 0x41A: return 0;             /* TTM_GETMAXTIPWIDTH... */
    }
    return W32DefWindowProc(w, Msg, wp, lp, TRUE);
}

/* ============================================================ hot key, IP address, date and time, animate, link: shown simply */
static LRESULT CALLBACK PlainProc(HWND h, UINT Msg, WPARAM wp, LPARAM lp)
{
    PW32_WND w = W32WndNoErr(h);
    if (!w) return 0;
    switch (Msg) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = user32_BeginPaint(h, &ps);
        if (dc) {
            RECT r = CcClient(w);
            HBRUSH bg = (HBRUSH)(w->Parent ? W32SendMessage(w->Parent, WM_CTLCOLORSTATIC, (WPARAM)dc, (LPARAM)h, TRUE) : 0);
            if (bg) user32_FillRect(dc, &r, bg); else CcFill(dc, r, W32SysColor(COLOR_BTNFACE));
            HGDIOBJ of = gdi32_SelectObject(dc, CcFont(w));
            gdi32_SetBkMode(dc, TRANSPARENT);
            if (w->Text && !_wcsicmp(w->Class->Name, L"SysLink")) {
                /* <a>links</a>: shown underlined in blue, without the tags */
                WCHAR t[512];
                ULONG n = 0;
                for (LPCWSTR p = w->Text; *p && n < 511;) {
                    if (*p == L'<') { while (*p && *p != L'>') p++; if (*p) p++; continue; }
                    t[n++] = *p++;
                }
                t[n] = 0;
                gdi32_SetTextColor(dc, W32RGB(0x00, 0x66, 0xCC));
                CcText(dc, t, r, DT_LEFT | DT_WORDBREAK);
            } else if (w->Text) {
                gdi32_SetTextColor(dc, W32SysColor(COLOR_BTNTEXT));
                CcText(dc, w->Text, r, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
            }
            gdi32_SelectObject(dc, of);
        }
        user32_EndPaint(h, &ps);
        return 0;
    }
    case WM_LBUTTONUP:
        if (!_wcsicmp(w->Class->Name, L"SysLink")) { NMHDR nm; CcNotify(w, -2 /* NM_CLICK */, &nm); }
        return 0;
    }
    return W32DefWindowProc(w, Msg, wp, lp, TRUE);
}

/* ============================================================ subclassing */
typedef LRESULT (CALLBACK *SUBCLASSPROC)(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
#define SUB_MAX 8
typedef struct { SUBCLASSPROC Proc; UINT_PTR Id; DWORD_PTR Data; } SUBENTRY;
typedef struct { WNDPROC Original; int Count; SUBENTRY E[SUB_MAX]; int Depth; } SUBCLASS;
static LPCWSTR SubProp = L"ApexSubclass";

static LRESULT CALLBACK SubclassRouter(HWND h, UINT Msg, WPARAM wp, LPARAM lp);
static SUBCLASS *SubOf(HWND h) { return (SUBCLASS *)user32_GetPropW(h, SubProp); }

BOOL WINAPI comctl32_SetWindowSubclass(HWND h, SUBCLASSPROC Proc, UINT_PTR Id, DWORD_PTR Data)
{
    PW32_WND w = W32WndNoErr(h);
    if (!w || !Proc) return FALSE;
    SUBCLASS *s = SubOf(h);
    if (!s) {
        s = ExAllocatePoolZero(NonPagedPool, sizeof(SUBCLASS), 'bS23');
        if (!s) return FALSE;
        s->Original = (WNDPROC)user32_SetWindowLongPtrW(h, GWL_WNDPROC, (LONG_PTR)SubclassRouter);
        user32_SetPropW(h, SubProp, s);
    }
    for (int i = 0; i < s->Count; i++) if (s->E[i].Proc == Proc && s->E[i].Id == Id) { s->E[i].Data = Data; return TRUE; }
    if (s->Count >= SUB_MAX) return FALSE;
    /* the newest runs first */
    memmove(&s->E[1], &s->E[0], s->Count * sizeof(SUBENTRY));
    s->E[0] = (SUBENTRY){ Proc, Id, Data };
    s->Count++;
    return TRUE;
}
BOOL WINAPI comctl32_GetWindowSubclass(HWND h, SUBCLASSPROC Proc, UINT_PTR Id, DWORD_PTR *Data)
{
    SUBCLASS *s = SubOf(h);
    if (s) for (int i = 0; i < s->Count; i++) if (s->E[i].Proc == Proc && s->E[i].Id == Id) { if (Data) *Data = s->E[i].Data; return TRUE; }
    if (Data) *Data = 0;
    return FALSE;
}
BOOL WINAPI comctl32_RemoveWindowSubclass(HWND h, SUBCLASSPROC Proc, UINT_PTR Id)
{
    SUBCLASS *s = SubOf(h);
    if (!s) return FALSE;
    for (int i = 0; i < s->Count; i++) {
        if (s->E[i].Proc != Proc || s->E[i].Id != Id) continue;
        memmove(&s->E[i], &s->E[i + 1], (s->Count - i - 1) * sizeof(SUBENTRY));
        s->Count--;
        if (!s->Count && !s->Depth) {
            user32_SetWindowLongPtrW(h, GWL_WNDPROC, (LONG_PTR)s->Original);
            user32_RemovePropW(h, SubProp);
            ExFreePool(s);
        }
        return TRUE;
    }
    return FALSE;
}
LRESULT WINAPI user32_CallWindowProcW(WNDPROC p, HWND h, UINT m, WPARAM wp, LPARAM lp);
/* the chain position travels with the call: DefSubclassProc goes on from where it was */
static LRESULT CallFrom(HWND h, SUBCLASS *s, int i, UINT Msg, WPARAM wp, LPARAM lp)
{
    s->Depth++;
    LRESULT r;
    PW32_THREAD t = W32CurrentThread();
    int save = t ? t->SubclassIndex : 0;
    if (i < s->Count) {
        if (t) t->SubclassIndex = i + 1;
        r = s->E[i].Proc(h, Msg, wp, lp, s->E[i].Id, s->E[i].Data);
    } else r = user32_CallWindowProcW(s->Original, h, Msg, wp, lp);
    if (t) t->SubclassIndex = save;
    s->Depth--;
    if (Msg == WM_NCDESTROY && !s->Depth) {
        user32_RemovePropW(h, SubProp);
        ExFreePool(s);
    }
    return r;
}
static LRESULT CALLBACK SubclassRouter(HWND h, UINT Msg, WPARAM wp, LPARAM lp)
{
    SUBCLASS *s = SubOf(h);
    if (!s) return user32_DefWindowProcW(h, Msg, wp, lp);
    return CallFrom(h, s, 0, Msg, wp, lp);
}
LRESULT WINAPI comctl32_DefSubclassProc(HWND h, UINT Msg, WPARAM wp, LPARAM lp)
{
    SUBCLASS *s = SubOf(h);
    if (!s) return user32_DefWindowProcW(h, Msg, wp, lp);
    PW32_THREAD t = W32CurrentThread();
    return CallFrom(h, s, t ? t->SubclassIndex : s->Count, Msg, wp, lp);
}

/* ============================================================ DPA and DSA (dynamic arrays), Str_SetPtr */
typedef struct { int Count; PVOID *Ptr; int Cap, Grow; } DPA;
DPA *WINAPI comctl32_DPA_Create(int Grow) { DPA *d = W32Alloc(sizeof(DPA)); if (d) d->Grow = MAX(Grow, 8); return d; }
DPA *WINAPI comctl32_DPA_CreateEx(int Grow, HANDLE heap) { UNREFERENCED_PARAMETER(heap); return comctl32_DPA_Create(Grow); }
BOOL WINAPI comctl32_DPA_Destroy(DPA *d) { if (!d) return FALSE; W32Free(d->Ptr); W32Free(d); return TRUE; }
int WINAPI comctl32_DPA_InsertPtr(DPA *d, int i, PVOID p)
{
    if (!d) return -1;
    if (d->Count == d->Cap) {
        int cap = d->Cap + d->Grow;
        PVOID *n = W32Alloc(cap * sizeof(PVOID));
        if (!n) return -1;
        if (d->Ptr) { memcpy(n, d->Ptr, d->Count * sizeof(PVOID)); W32Free(d->Ptr); }
        d->Ptr = n;
        d->Cap = cap;
    }
    if (i < 0 || i > d->Count) i = d->Count;
    memmove(&d->Ptr[i + 1], &d->Ptr[i], (d->Count - i) * sizeof(PVOID));
    d->Ptr[i] = p;
    d->Count++;
    return i;
}
PVOID WINAPI comctl32_DPA_GetPtr(DPA *d, INT_PTR i) { return d && i >= 0 && i < d->Count ? d->Ptr[i] : NULL; }
BOOL WINAPI comctl32_DPA_SetPtr(DPA *d, int i, PVOID p)
{
    if (!d || i < 0) return FALSE;
    while (i >= d->Count) if (comctl32_DPA_InsertPtr(d, d->Count, NULL) < 0) return FALSE;
    d->Ptr[i] = p;
    return TRUE;
}
PVOID WINAPI comctl32_DPA_DeletePtr(DPA *d, int i)
{
    if (!d || i < 0 || i >= d->Count) return NULL;
    PVOID p = d->Ptr[i];
    memmove(&d->Ptr[i], &d->Ptr[i + 1], (d->Count - i - 1) * sizeof(PVOID));
    d->Count--;
    return p;
}
BOOL WINAPI comctl32_DPA_DeleteAllPtrs(DPA *d) { if (!d) return FALSE; d->Count = 0; return TRUE; }
int WINAPI comctl32_DPA_GetPtrIndex(DPA *d, PVOID p) { if (d) for (int i = 0; i < d->Count; i++) if (d->Ptr[i] == p) return i; return -1; }
typedef int (CALLBACK *PFNDACOMPARE)(PVOID, PVOID, LPARAM);
typedef int (CALLBACK *PFNDAENUMCALLBACK)(PVOID, PVOID);
BOOL WINAPI comctl32_DPA_Sort(DPA *d, PFNDACOMPARE cmp, LPARAM lp)
{
    if (!d || !cmp) return FALSE;
    for (int i = 1; i < d->Count; i++) {
        PVOID x = d->Ptr[i];
        int j = i - 1;
        while (j >= 0 && cmp(d->Ptr[j], x, lp) > 0) { d->Ptr[j + 1] = d->Ptr[j]; j--; }
        d->Ptr[j + 1] = x;
    }
    return TRUE;
}
int WINAPI comctl32_DPA_Search(DPA *d, PVOID f, int start, PFNDACOMPARE cmp, LPARAM lp, UINT opts)
{
    UNREFERENCED_PARAMETER(opts);
    if (!d || !cmp) return -1;
    for (int i = MAX(start, 0); i < d->Count; i++) if (!cmp(f, d->Ptr[i], lp)) return i;
    return -1;
}
VOID WINAPI comctl32_DPA_EnumCallback(DPA *d, PFNDAENUMCALLBACK cb, PVOID data) { if (d && cb) for (int i = 0; i < d->Count; i++) if (!cb(d->Ptr[i], data)) break; }
VOID WINAPI comctl32_DPA_DestroyCallback(DPA *d, PFNDAENUMCALLBACK cb, PVOID data) { comctl32_DPA_EnumCallback(d, cb, data); comctl32_DPA_Destroy(d); }
DPA *WINAPI comctl32_DPA_Clone(DPA *s, DPA *n)
{
    if (!s) return NULL;
    if (!n) n = comctl32_DPA_Create(s->Grow);
    if (!n) return NULL;
    n->Count = 0;
    for (int i = 0; i < s->Count; i++) comctl32_DPA_InsertPtr(n, i, s->Ptr[i]);
    return n;
}

typedef struct { int Count; PUCHAR Items; int Size, Cap, Grow; } DSA;
DSA *WINAPI comctl32_DSA_Create(int Size, int Grow) { DSA *d = W32Alloc(sizeof(DSA)); if (d) { d->Size = Size; d->Grow = MAX(Grow, 8); } return d; }
BOOL WINAPI comctl32_DSA_Destroy(DSA *d) { if (!d) return FALSE; W32Free(d->Items); W32Free(d); return TRUE; }
int WINAPI comctl32_DSA_InsertItem(DSA *d, int i, const VOID *p)
{
    if (!d || !p) return -1;
    if (d->Count == d->Cap) {
        int cap = d->Cap + d->Grow;
        PUCHAR n = W32Alloc(cap * d->Size);
        if (!n) return -1;
        if (d->Items) { memcpy(n, d->Items, d->Count * d->Size); W32Free(d->Items); }
        d->Items = n;
        d->Cap = cap;
    }
    if (i < 0 || i > d->Count) i = d->Count;
    memmove(d->Items + (i + 1) * d->Size, d->Items + i * d->Size, (d->Count - i) * d->Size);
    memcpy(d->Items + i * d->Size, p, d->Size);
    d->Count++;
    return i;
}
PVOID WINAPI comctl32_DSA_GetItemPtr(DSA *d, int i) { return d && i >= 0 && i < d->Count ? d->Items + i * d->Size : NULL; }
BOOL WINAPI comctl32_DSA_GetItem(DSA *d, int i, PVOID out) { PVOID p = comctl32_DSA_GetItemPtr(d, i); if (!p || !out) return FALSE; memcpy(out, p, d->Size); return TRUE; }
BOOL WINAPI comctl32_DSA_SetItem(DSA *d, int i, const VOID *p)
{
    if (!d || i < 0) return FALSE;
    while (i >= d->Count) { UCHAR z[256] = { 0 }; if (d->Size > 256 || comctl32_DSA_InsertItem(d, d->Count, z) < 0) return FALSE; }
    memcpy(d->Items + i * d->Size, p, d->Size);
    return TRUE;
}
BOOL WINAPI comctl32_DSA_DeleteItem(DSA *d, int i)
{
    if (!d || i < 0 || i >= d->Count) return FALSE;
    memmove(d->Items + i * d->Size, d->Items + (i + 1) * d->Size, (d->Count - i - 1) * d->Size);
    d->Count--;
    return TRUE;
}
BOOL WINAPI comctl32_DSA_DeleteAllItems(DSA *d) { if (!d) return FALSE; d->Count = 0; return TRUE; }
VOID WINAPI comctl32_DSA_EnumCallback(DSA *d, PFNDAENUMCALLBACK cb, PVOID data) { if (d && cb) for (int i = 0; i < d->Count; i++) if (!cb(d->Items + i * d->Size, data)) break; }
VOID WINAPI comctl32_DSA_DestroyCallback(DSA *d, PFNDAENUMCALLBACK cb, PVOID data) { comctl32_DSA_EnumCallback(d, cb, data); comctl32_DSA_Destroy(d); }

BOOL WINAPI comctl32_Str_SetPtrW(LPWSTR *p, LPCWSTR s)
{
    if (!p) return FALSE;
    PWCHAR n = NULL;
    if (s) { n = W32Alloc((wcslen(s) + 1) * 2); if (!n) return FALSE; wcscpy(n, s); }
    W32Free(*p);
    *p = n;
    return TRUE;
}
PVOID WINAPI comctl32_Alloc(DWORD n) { return W32Alloc(n); }
PVOID WINAPI comctl32_ReAlloc(PVOID p, DWORD n)
{
    if (!p) return W32Alloc(n);
    PVOID q = W32Alloc(n);
    if (!q) return NULL;
    memcpy(q, p, MIN(n, W32HeapSize(W32CurrentProcess()->ProcessHeap, 0, p)));
    W32Free(p);
    return q;
}
BOOL WINAPI comctl32_Free(PVOID p) { W32Free(p); return TRUE; }
DWORD WINAPI comctl32_GetSize(PVOID p) { return p ? W32HeapSize(W32CurrentProcess()->ProcessHeap, 0, p) : 0; }

/* ============================================================ odds and ends */
VOID WINAPI comctl32_InitMUILanguage(LANGID l) { UNREFERENCED_PARAMETER(l); }
LANGID WINAPI comctl32_GetMUILanguage(VOID) { return 0x409; }
HRESULT WINAPI comctl32_LoadIconMetric(HINSTANCE i, LPCWSTR n, int m, HICON *o)
{
    if (!o) return 0x80070057;
    *o = W32LoadIcon(i, n, m ? 32 : 16, m ? 32 : 16, FALSE);
    return *o ? 0 : 0x80004005;
}
HRESULT WINAPI comctl32_LoadIconWithScaleDown(HINSTANCE i, LPCWSTR n, int cx, int cy, HICON *o)
{
    if (!o) return 0x80070057;
    *o = W32LoadIcon(i, n, cx, cy, FALSE);
    return *o ? 0 : 0x80004005;
}
typedef struct { DWORD cbSize; DWORD dwMajorVersion, dwMinorVersion, dwBuildNumber, dwPlatformID; } DLLVERSIONINFO;
HRESULT WINAPI comctl32_DllGetVersion(DLLVERSIONINFO *v)
{
    if (!v || v->cbSize < sizeof(DLLVERSIONINFO)) return 0x80070057;
    v->dwMajorVersion = 5;
    v->dwMinorVersion = 82;
    v->dwBuildNumber = 2900;
    v->dwPlatformID = 2;
    return 0;
}
int WINAPI user32_MessageBoxW(HWND h, LPCWSTR t, LPCWSTR c, UINT f);
HRESULT WINAPI comctl32_TaskDialog(HWND h, HINSTANCE i, LPCWSTR Title, LPCWSTR Main, LPCWSTR Content, int Buttons, LPCWSTR Icon, int *Pressed)
{
    UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(Icon);
    WCHAR m[1024];
    W32Swprintf(m, ARRAYSIZE(m), L"%s%s%s", Main && !IS_INTRESOURCE(Main) ? Main : L"", Main && Content ? L"\n\n" : L"", Content && !IS_INTRESOURCE(Content) ? Content : L"");
    /* TDCBF_: OK 1, YES 2, NO 4, CANCEL 8, RETRY 0x10, CLOSE 0x20 */
    UINT type = (Buttons & 6) == 6 ? ((Buttons & 8) ? 3 : 4) : (Buttons & 0x18) == 0x18 ? 5 : (Buttons & 9) == 9 ? 1 : 0;
    int r = user32_MessageBoxW(h, m, Title && !IS_INTRESOURCE(Title) ? Title : L"", type);
    if (Pressed) *Pressed = r;
    return 0;
}
VOID WINAPI comctl32_InitCommonControls(VOID) { W32RegisterCommonControls(); }
BOOL WINAPI comctl32_InitCommonControlsEx(const VOID *i) { UNREFERENCED_PARAMETER(i); W32RegisterCommonControls(); return TRUE; }

/* ============================================================ the classes */
LRESULT CALLBACK CcListViewProc(HWND h, UINT Msg, WPARAM wp, LPARAM lp);
LRESULT CALLBACK CcTreeViewProc(HWND h, UINT Msg, WPARAM wp, LPARAM lp);
LRESULT CALLBACK CcTabProc(HWND h, UINT Msg, WPARAM wp, LPARAM lp);
LRESULT CALLBACK CcToolbarProc(HWND h, UINT Msg, WPARAM wp, LPARAM lp);
LRESULT CALLBACK CcRebarProc(HWND h, UINT Msg, WPARAM wp, LPARAM lp);
LRESULT CALLBACK CcHeaderProc(HWND h, UINT Msg, WPARAM wp, LPARAM lp);

static VOID Reg(LPCWSTR Name, WNDPROC Proc, UINT Style)
{
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = Style | CS_GLOBALCLASS;
    wc.lpfnWndProc = Proc;
    wc.lpszClassName = Name;
    W32RegisterClass(&wc, TRUE, TRUE);
}

VOID W32RegisterCommonControls(VOID)
{
    static BOOLEAN done;
    if (done) return;
    done = TRUE;
    Reg(L"msctls_progress32", ProgressProc, CS_HREDRAW | CS_VREDRAW);
    Reg(L"msctls_trackbar32", TrackbarProc, CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS);
    Reg(L"msctls_updown32", UpDownProc, CS_HREDRAW | CS_VREDRAW);
    Reg(L"msctls_statusbar32", StatusProc, CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS);
    Reg(L"tooltips_class32", TooltipProc, 0);
    Reg(L"SysListView32", CcListViewProc, CS_DBLCLKS);
    Reg(L"SysTreeView32", CcTreeViewProc, CS_DBLCLKS);
    Reg(L"SysTabControl32", CcTabProc, CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS);
    Reg(L"ToolbarWindow32", CcToolbarProc, CS_DBLCLKS);
    Reg(L"ReBarWindow32", CcRebarProc, CS_HREDRAW | CS_VREDRAW);
    Reg(L"SysHeader32", CcHeaderProc, CS_DBLCLKS);
    Reg(L"msctls_hotkey32", PlainProc, 0);
    Reg(L"SysIPAddress32", PlainProc, 0);
    Reg(L"SysDateTimePick32", PlainProc, 0);
    Reg(L"SysMonthCal32", PlainProc, 0);
    Reg(L"SysAnimate32", PlainProc, 0);
    Reg(L"SysLink", PlainProc, 0);
    Reg(L"SysPager", PlainProc, 0);
    Reg(L"ComboBoxEx32", PlainProc, 0);
    Reg(L"NativeFontCtl", PlainProc, 0);
}
