/*
 * publish.c - Apex Publish, Apex Office's desktop publishing (like Publisher 2010).
 *
 * Pages of objects placed anywhere: text boxes, shapes (rectangles, rounded rectangles,
 * ovals, lines) and pictures, each with its own fill, outline and text. Pages are Letter,
 * either way round, or a postcard, a business card or a banner; the Page Navigation pane on
 * the left shows them all. Templates make flyers, newsletters, business cards, certificates,
 * signs and greeting cards. Publications are .apub files (pictures inside), and a page can
 * be saved as a PNG picture.
 */
#include "ofc.h"

static SHWINDOW Win;
static const PCSTR Templates[] = { "Blank 8.5 x 11\"", "Flyer", "Newsletter", "Business card", "Certificate", "Sign", "Greeting card" };
static const OFC_APP App = { "Apex Publish", RGB(7, 118, 110), RGB(4, 84, 78), OBS_DOCUMENT, Templates, ARRAYSIZE(Templates),
                             G_PUBLISHER, "Desktop publishing: flyers, newsletters, cards and signs" };

#define MAX_PAGES 40
#define MAX_OBJS  80
#define NAV_W     118
#define SCROLL_W  15

enum { PO_TEXT, PO_RECT, PO_ROUND, PO_ELLIPSE, PO_LINE, PO_PICTURE };
typedef struct _POBJ {
    UCHAR Kind, Family, Size, Align;
    BOOLEAN Bold, Italic;
    LONG X, Y, W, H;                    /* page units: pixels at 100% */
    ULONG Color, Fill, Line;            /* 0 = none (Color 0 = black) */
    OFC_TEXT T;
    OFC_PICTURE Pic;
} POBJ;
typedef struct _PPAGE { POBJ *Obj[MAX_OBJS]; ULONG Count; ULONG Back; } PPAGE;

static PPAGE *Pages[MAX_PAGES];
static ULONG PageCount, Cur;
static LONG PageW = 816, PageH = 1056;
static int Sel = -1;
static BOOLEAN Editing, CaretOn = TRUE, Boundaries = TRUE, Guides = TRUE;
static ULONGLONG CaretAt;
static int ZoomMode;                    /* 0 whole page, 1 page width, 2 100% */
static LONG ScrollY, NavScroll;
static CHAR Status[160];
static OFC_DOC Doc;
static OFC_BAR Bar;
static POBJ *ClipObj;
static ULONG Version = 1;               /* bumped by every change: the zoomed-out page cache's key */
static LONG DragX, DragY, OrigX, OrigY, OrigW, OrigH;
static int DragHandle;                  /* 0 move, 1..4 corners */
static BOOLEAN NoEditClick;             /* this press picked or moved an object: its release doesn't start typing */

enum { EL_PAGE = 50, EL_SCROLL, EL_NAV = 100 };
enum {
    ID_PASTE = OFC_FIRST, ID_CUT, ID_COPY, ID_FONT, ID_SIZE, ID_GROW, ID_SHRINK, ID_BOLD, ID_ITALIC, ID_COLOR, ID_ALEFT,
    ID_ACENTER, ID_ARIGHT, ID_BULLETS, ID_TEXTBOX, ID_PICTURE, ID_SHAPES, ID_FRONT, ID_BACK, ID_DELETE, ID_NEWPAGE,
    ID_DELPAGE, ID_ORIENT, ID_PAGESIZE, ID_BACKGROUND, ID_PNG, ID_BOUNDS, ID_GUIDES, ID_WHOLE, ID_WIDTH, ID_100,
    ID_FILL, ID_LINE, ID_SAVE, ID_UNDO, ID_DATE, ID_FONTDLG, ID_HEADING,
};
enum { M_SHAPE = 2000, M_ORIENT = 2100, M_SIZE = 2200 };

static const OFC_ITEM ClipItems[] = {
    { ID_PASTE, OB_BUTTON, G_PASTE, OF_LARGE, "Paste", 0, "Paste (Ctrl+V)\nPaste the object or text you copied." },
    { ID_CUT, OB_BUTTON, G_CUT, 0, "Cut", 0, "Cut (Ctrl+X)" },
    { ID_COPY, OB_BUTTON, G_COPY, OF_ROW, "Copy", 0, "Copy (Ctrl+C)" },
};
static const OFC_ITEM FontItems[] = {
    { ID_FONT, OB_DROP, 0, 0, "Apex Body", 132, "Font\nChange the font of the selected text box." },
    { ID_SIZE, OB_DROP, 0, 0, "11", 44, "Font Size" },
    { ID_GROW, OB_BUTTON, G_GROW, OF_NOLABEL, NULL, 0, "Grow Font" },
    { ID_SHRINK, OB_BUTTON, G_SHRINK, OF_NOLABEL, NULL, 0, "Shrink Font" },
    { ID_BOLD, OB_TOGGLE, G_BOLD, OF_NOLABEL | OF_ROW, NULL, 0, "Bold (Ctrl+B)" },
    { ID_ITALIC, OB_TOGGLE, G_ITALIC, OF_NOLABEL, NULL, 0, "Italic (Ctrl+I)" },
    { ID_COLOR, OB_COLOR, G_TEXTCOLOR, OF_NOLABEL, NULL, 0, "Font Color\nChange the text color." },
};
static const OFC_ITEM ParaItems[] = {
    { ID_ALEFT, OB_TOGGLE, G_ALEFT, OF_NOLABEL, NULL, 0, "Align Text Left" },
    { ID_ACENTER, OB_TOGGLE, G_ACENTER, OF_NOLABEL, NULL, 0, "Center" },
    { ID_ARIGHT, OB_TOGGLE, G_ARIGHT, OF_NOLABEL, NULL, 0, "Align Text Right" },
    { ID_BULLETS, OB_BUTTON, G_BULLETS, OF_NOLABEL | OF_ROW, NULL, 0, "Bullets\nStart a bulleted paragraph in the text box you're typing in." },
};
static const OFC_ITEM ObjItems[] = {
    { ID_TEXTBOX, OB_BUTTON, G_TEXTBOX, OF_LARGE, "Draw\nText Box", 0, "Draw Text Box\nPut a text box on the page; type in it right away." },
    { ID_PICTURE, OB_BUTTON, G_PICTURE, OF_LARGE, "Picture", 0, "Insert Picture from File" },
    { ID_SHAPES, OB_MENU, G_SHAPE, OF_LARGE, "Shapes", 0, "Shapes\nInsert a rectangle, rounded rectangle, oval or line." },
};
static const OFC_ITEM ArrangeItems[] = {
    { ID_FRONT, OB_BUTTON, G_FORWARDOBJ, 0, "Bring Forward", 0, "Bring to Front\nPut the selected object in front of the others." },
    { ID_BACK, OB_BUTTON, G_BACKOBJ, OF_ROW, "Send Backward", 0, "Send to Back\nPut the selected object behind the others." },
    { ID_DELETE, OB_BUTTON, G_DELETE, OF_ROW, "Delete", 0, "Delete (Del)\nRemove the selected object." },
};
static const OFC_ITEM ShapeStyleItems[] = {
    { ID_FILL, OB_COLOR, G_FILL, 0, "Shape Fill", 0, "Shape Fill\nFill the selected object with a color." },
    { ID_LINE, OB_COLOR, G_LINE, OF_ROW, "Shape Outline", 0, "Shape Outline\nThe color of the selected object's outline." },
};
static const OFC_GROUP HomeGroups[] = {
    OFC_GROUP_OF("Clipboard", ClipItems, 0), OFC_GROUP_OF("Font", FontItems, ID_FONTDLG), OFC_GROUP_OF("Paragraph", ParaItems, 0),
    OFC_GROUP_OF("Objects", ObjItems, 0), OFC_GROUP_OF("Shape Styles", ShapeStyleItems, 0), OFC_GROUP_OF("Arrange", ArrangeItems, 0),
};
static const OFC_ITEM PageItems[] = {
    { ID_NEWPAGE, OB_BUTTON, G_PAGE, OF_LARGE, "Page", 0, "Insert Page\nAdd a page after this one." },
    { ID_DELPAGE, OB_BUTTON, G_DELETE, OF_LARGE, "Delete\nPage", 0, "Delete Page\nRemove this page." },
};
static const OFC_ITEM IllusItems[] = {
    { ID_PICTURE, OB_BUTTON, G_PICTURE, OF_LARGE, "Picture", 0, "Insert Picture from File" },
    { ID_SHAPES, OB_MENU, G_SHAPE, OF_LARGE, "Shapes", 0, "Shapes" },
};
static const OFC_ITEM TextItems[] = {
    { ID_TEXTBOX, OB_BUTTON, G_TEXTBOX, OF_LARGE, "Draw\nText Box", 0, "Draw Text Box" },
    { ID_HEADING, OB_BUTTON, G_HEADING, OF_LARGE, "Heading", 0, "Heading\nA big, bold text box for a title." },
    { ID_DATE, OB_BUTTON, G_DATETIME, OF_LARGE, "Date &\nTime", 0, "Date and Time\nInsert today's date where you're typing." },
};
static const OFC_GROUP InsertGroups[] = { OFC_GROUP_OF("Pages", PageItems, 0), OFC_GROUP_OF("Illustrations", IllusItems, 0), OFC_GROUP_OF("Text", TextItems, 0) };
static const OFC_ITEM SetupItems[] = {
    { ID_ORIENT, OB_MENU, G_ORIENT, OF_LARGE, "Orientation", 0, "Orientation\nPortrait or landscape pages." },
    { ID_PAGESIZE, OB_MENU, G_PAGESIZE, OF_LARGE, "Size", 0, "Page Size\nLetter, postcard, business card or banner." },
};
static const OFC_ITEM BackItems[] = {
    { ID_BACKGROUND, OB_COLOR, G_FILL, OF_LARGE, "Background", 0, "Background\nColor the page behind everything on it." },
};
static const OFC_ITEM ExportItems[] = {
    { ID_PNG, OB_BUTTON, G_PICTURE, OF_LARGE, "Save as\nPicture", 0, "Save Page as Picture\nSave this page as a PNG picture." },
};
static const OFC_GROUP DesignGroups[] = { OFC_GROUP_OF("Page Setup", SetupItems, 0), OFC_GROUP_OF("Page Background", BackItems, 0), OFC_GROUP_OF("Export", ExportItems, 0) };
static const OFC_ITEM ShowItems[] = {
    { ID_BOUNDS, OB_CHECK, 0, 0, "Boundaries", 0, "Boundaries\nShow the edges of text boxes and pictures." },
    { ID_GUIDES, OB_CHECK, 0, OF_ROW, "Guides", 0, "Guides\nShow the page's margin guides." },
};
static const OFC_ITEM ZoomItems[] = {
    { ID_WHOLE, OB_BUTTON, G_PAGE, OF_LARGE, "Whole\nPage", 0, "Whole Page\nZoom so the whole page fits in the window." },
    { ID_WIDTH, OB_BUTTON, G_ZOOM, OF_LARGE, "Page\nWidth", 0, "Page Width\nZoom so the page is as wide as the window." },
    { ID_100, OB_BUTTON, G_ZOOM, OF_LARGE, "100%", 0, "100%\nZoom to the page's real size." },
};
static const OFC_GROUP ViewGroups[] = { OFC_GROUP_OF("Show", ShowItems, 0), OFC_GROUP_OF("Zoom", ZoomItems, 0) };
static const OFC_TAB Tabs[] = {
    OFC_TAB_OF("Home", HomeGroups), OFC_TAB_OF("Insert", InsertGroups), OFC_TAB_OF("Page Design", DesignGroups), OFC_TAB_OF("View", ViewGroups),
};
static const OFC_ITEM Qat[] = {
    { ID_SAVE, OB_BUTTON, G_SAVE, 0, "Save", 0, "Save (Ctrl+S)" },
    { ID_DELETE, OB_BUTTON, G_DELETE, 0, "Delete", 0, "Delete the selected object" },
};

/* ------------------------------------------------------------ objects and pages */
static PPAGE *Page(VOID) { return Pages[Cur]; }
static POBJ *SelObj(VOID) { return Sel >= 0 && Sel < (int)Page()->Count ? Page()->Obj[Sel] : NULL; }

static VOID FreeObj(POBJ *o) { if (!o) return; OfcTextFree(&o->T); OfcPicFree(&o->Pic); ExFreePool(o); }
static VOID FreePage(PPAGE *p) { if (!p) return; for (ULONG i = 0; i < p->Count; i++) FreeObj(p->Obj[i]); ExFreePool(p); }
static VOID FreeAll(VOID) { for (ULONG i = 0; i < PageCount; i++) FreePage(Pages[i]); PageCount = Cur = 0; Sel = -1; Editing = FALSE; }

static POBJ *NewObj(UCHAR Kind, LONG X, LONG Y, LONG W, LONG H)
{
    POBJ *o = OfcAlloc(sizeof(POBJ));
    if (!o) return NULL;
    o->Kind = Kind;
    o->X = X; o->Y = Y; o->W = W; o->H = H;
    o->Family = DF_BODY;
    o->Size = 14;
    o->Line = Kind == PO_TEXT ? 0 : RGB(56, 93, 138);
    o->Fill = Kind == PO_TEXT || Kind == PO_LINE || Kind == PO_PICTURE ? 0 : RGB(79, 129, 189);
    o->Color = Kind == PO_TEXT ? 0 : RGB(255, 255, 255);
    o->Align = Kind == PO_TEXT ? 0 : 1;
    OfcTextInit(&o->T, NULL);
    return o;
}
static POBJ *AddTo(PPAGE *p, POBJ *o) { if (!o || !p || p->Count >= MAX_OBJS) { FreeObj(o); return NULL; } p->Obj[p->Count++] = o; return o; }
static PPAGE *NewPage(VOID) { PPAGE *p = OfcAlloc(sizeof(PPAGE)); if (p) p->Back = RGB(255, 255, 255); return p; }
static VOID SetText(POBJ *o, PCSTR t) { OfcTextSet(&o->T, t, (ULONG)strlen(t)); }
static POBJ *Text(PPAGE *p, LONG x, LONG y, LONG w, LONG h, UCHAR fam, UCHAR size, BOOLEAN bold, UCHAR align, ULONG color, PCSTR t)
{
    POBJ *o = AddTo(p, NewObj(PO_TEXT, x, y, w, h));
    if (!o) return NULL;
    o->Family = fam; o->Size = size; o->Bold = bold; o->Align = align; o->Color = color;
    SetText(o, t);
    return o;
}
static POBJ *Shape(PPAGE *p, UCHAR kind, LONG x, LONG y, LONG w, LONG h, ULONG fill, ULONG line)
{
    POBJ *o = AddTo(p, NewObj(kind, x, y, w, h));
    if (o) { o->Fill = fill; o->Line = line; }
    return o;
}

/* ------------------------------------------------------------ geometry */
static RECT Stage(VOID) { RECT c = OfcContentRect(&Bar, ShClientRect(&Win)); c.left += NAV_W; c.right -= SCROLL_W; return c; }
static LONG Scale(VOID)                          /* screen pixels per 1024 page units */
{
    RECT st = Stage();
    LONG w = st.right - st.left - 40, h = st.bottom - st.top - 40;
    if (ZoomMode == 2) return 1024;
    if (ZoomMode == 1) return MAX(64, w * 1024 / PageW);
    return MAX(64, MIN(w * 1024 / PageW, h * 1024 / PageH));
}
static RECT PageRect(VOID)
{
    RECT st = Stage();
    LONG k = Scale(), w = PageW * k / 1024, h = PageH * k / 1024;
    LONG vh = st.bottom - st.top;
    ScrollY = CLAMP(ScrollY, 0, MAX(0, h + 40 - vh));
    LONG x = st.left + MAX(20, (st.right - st.left - w) / 2), y = h + 40 <= vh ? st.top + (vh - h) / 2 : st.top + 20 - ScrollY;
    return MakeRect(x, y, w, h);
}
static RECT ObjScreen(POBJ *o)
{
    RECT p = PageRect();
    LONG k = Scale();
    return (RECT){ p.left + o->X * k / 1024, p.top + o->Y * k / 1024, p.left + (o->X + o->W) * k / 1024, p.top + (o->Y + o->H) * k / 1024 };
}
static RECT TextRect(POBJ *o, RECT r)
{
    LONG m = MAX(2, 6 * Scale() / 1024);
    RECT t = InflateRectR(r, -m);
    if (o->Kind == PO_ELLIPSE) t = InflateRectR(t, -(r.right - r.left) / 8);
    return t;
}
static VOID SetFont(POBJ *o, LONG k)
{
    PAPXFONT f = OfcFontPx(o->Family, MAX(5, o->Size * 4 / 3 * k / 1024), o->Bold, o->Italic);
    if (o->T.Font != f) { o->T.Font = f; o->T.Dirty = TRUE; }
    o->T.Color = o->Color ? o->Color | 0xFF000000u : RGB(0, 0, 0);
    o->T.Align = o->Align;
}

/* ------------------------------------------------------------ drawing */
static VOID FillEllipse(PSURFACE s, RECT r, ULONG c)
{
    LONG w = r.right - r.left, h = r.bottom - r.top;
    if (w <= 0 || h <= 0) return;
    LONG cx2 = r.left * 2 + w, a = w, b = h;
    for (LONG y = 0; y < h; y++) {
        /* the half-width at this row: a/2 * sqrt(1 - ((2y+1-h)/h)^2) */
        LONG dy = 2 * y + 1 - h;
        LONG q = b * b - dy * dy;
        if (q <= 0) continue;
        LONG root = 0;
        while ((root + 1) * (root + 1) <= q) root++;
        LONG hw = a * root / b;                      /* full width at this row */
        GdiFillRect(s, MakeRect((cx2 - hw) / 2, r.top + y, hw, 1), c);
    }
}
static VOID FrameEllipse(PSURFACE s, RECT r, ULONG c)
{
    LONG w = r.right - r.left, h = r.bottom - r.top;
    LONG n = MIN(1024, MAX(64, (w + h) * 2));
    for (LONG i = 0; i < n; i++) {
        LONG a = i * 1024 / n;
        GdiFillRect(s, MakeRect(r.left + w / 2 + GdiCos(a) * (w / 2) / 4096, r.top + h / 2 + GdiSin(a) * (h / 2) / 4096, 2, 2), c);
    }
}
static VOID Dashed(PSURFACE s, RECT r, ULONG c)
{
    for (LONG d = r.left; d < r.right; d += 6) { GdiFillRect(s, MakeRect(d, r.top, 3, 1), c); GdiFillRect(s, MakeRect(d, r.bottom - 1, 3, 1), c); }
    for (LONG d = r.top; d < r.bottom; d += 6) { GdiFillRect(s, MakeRect(r.left, d, 1, 3), c); GdiFillRect(s, MakeRect(r.right - 1, d, 1, 3), c); }
}

static VOID DrawObj(PSURFACE s, POBJ *o, RECT r, LONG k, BOOLEAN Live, BOOLEAN Thumb)
{
    ULONG fill = o->Fill ? o->Fill | 0xFF000000u : 0, line = o->Line ? o->Line | 0xFF000000u : 0;
    LONG lw = MAX(1, 2 * k / 1024);
    switch (o->Kind) {
    case PO_TEXT: case PO_RECT:
        if (fill) GdiFillRect(s, r, fill);
        if (line) for (LONG i = 0; i < lw; i++) GdiRoundFrame(s, InflateRectR(r, -i), 0, line);
        break;
    case PO_ROUND: {
        LONG rad = MIN(r.right - r.left, r.bottom - r.top) / 6;
        if (fill) GdiRoundRect(s, r, rad, fill, fill);
        if (line) for (LONG i = 0; i < lw; i++) GdiRoundFrame(s, InflateRectR(r, -i), rad, line);
        break;
    }
    case PO_ELLIPSE: if (fill) FillEllipse(s, r, fill); if (line) FrameEllipse(s, r, line); break;
    case PO_LINE: for (LONG i = 0; i < lw + 1; i++) GdiLine(s, r.left, r.top + i, r.right, r.bottom + i, line ? line : RGB(0, 0, 0)); break;
    case PO_PICTURE:
        if (Thumb) GdiFillRect(s, r, RGB(200, 210, 222));
        else OfcPicDraw(&o->Pic, s, r);
        if (line) GdiRoundFrame(s, r, 0, line);
        break;
    }
    if (o->Kind != PO_LINE && o->Kind != PO_PICTURE && (o->T.Len || Live)) {
        SetFont(o, k);
        RECT t = TextRect(o, r);
        if (o->Kind != PO_TEXT) {                    /* text in a shape sits in its middle */
            LONG h = OfcTextHeight(&o->T, t.right - t.left);
            if (h < t.bottom - t.top) t.top += (t.bottom - t.top - h) / 2;
        }
        OfcTextPaint(&o->T, s, t, Live, CaretOn);
    }
}

static VOID DrawPage(PSURFACE s, PPAGE *p, RECT r, LONG k, BOOLEAN Thumb, int Skip)
{
    GdiFillRect(s, r, p->Back | 0xFF000000u);
    RECT clip = s->Clip, cc;
    if (!IntersectRect(&cc, &clip, &r)) return;
    GdiSetClip(s, &cc);
    for (ULONG i = 0; i < p->Count; i++) {
        if ((int)i == Skip) continue;
        POBJ *o = p->Obj[i];
        RECT orc = { r.left + o->X * k / 1024, r.top + o->Y * k / 1024, r.left + (o->X + o->W) * k / 1024, r.top + (o->Y + o->H) * k / 1024 };
        if (Thumb && o->Kind != PO_PICTURE && o->Kind != PO_LINE) {
            /* thumbnails: shapes, and grey lines for the text */
            if (o->Fill) GdiFillRect(s, orc, o->Fill | 0xFF000000u);
            if (o->T.Len) GdiFillRect(s, MakeRect(orc.left + 1, orc.top + 1, MAX(1, (orc.right - orc.left) * 2 / 3), MAX(1, MIN(o->Size / 6, (LONG)(orc.bottom - orc.top)))), o->Color ? o->Color | 0xFF000000u : RGB(110, 110, 110));
            continue;
        }
        DrawObj(s, o, orc, k, FALSE, Thumb);
    }
    GdiSetClip(s, &clip);
}

static RECT NavRect(ULONG i)
{
    RECT c = OfcContentRect(&Bar, ShClientRect(&Win));
    LONG tw = NAV_W - 40, th = tw * PageH / PageW;
    return MakeRect(c.left + 28, c.top + 12 + (LONG)(i - (ULONG)NavScroll) * (th + 24), tw, th);
}


/* Zoomed out, the page is drawn at full size and shrunk (each screen pixel the average of the page pixels under it),
   so text wraps and fits just as it does at 100% and prints; the fonts' smallest sizes would otherwise make it overflow. */
static PSURFACE Full, Small;
static ULONG CacheVersion, CachePage = ~0u;
static LONG CacheK;
static int CacheSkip = -2;
static VOID Shrink(PSURFACE Src, PSURFACE Dst)
{
    LONG sw = Src->Width, sh = Src->Height, dw = Dst->Width, dh = Dst->Height;
    for (LONG y = 0; y < dh; y++) {
        LONG y0 = y * sh / dh, y1 = MAX(y0 + 1, (y + 1) * sh / dh);
        for (LONG x = 0; x < dw; x++) {
            LONG x0 = x * sw / dw, x1 = MAX(x0 + 1, (x + 1) * sw / dw);
            ULONG r = 0, g = 0, b = 0, n = 0;
            for (LONG yy = y0; yy < y1; yy++) {
                PULONG row = Src->Bits + yy * Src->Stride;
                for (LONG xx = x0; xx < x1; xx++) { ULONG c = row[xx]; r += (c >> 16) & 0xFF; g += (c >> 8) & 0xFF; b += c & 0xFF; n++; }
            }
            Dst->Bits[y * Dst->Stride + x] = 0xFF000000u | (r / n) << 16 | (g / n) << 8 | (b / n);
        }
    }
}
static PSURFACE PageImage(LONG k, int Skip)
{
    LONG w = PageW * k / 1024, h = PageH * k / 1024;
    if (w < 1 || h < 1) return NULL;
    if (Small && CacheVersion == Version && CachePage == Cur && CacheK == k && CacheSkip == Skip) return Small;
    if (!Full || Full->Width != PageW || Full->Height != PageH) { if (Full) GdiFreeSurface(Full); Full = GdiCreateSurface(PageW, PageH); }
    if (!Small || Small->Width != w || Small->Height != h) { if (Small) GdiFreeSurface(Small); Small = GdiCreateSurface(w, h); }
    if (!Full || !Small) return NULL;
    GdiSetClip(Full, NULL);
    DrawPage(Full, Page(), MakeRect(0, 0, PageW, PageH), 1024, FALSE, Skip);
    Shrink(Full, Small);
    CacheVersion = Version; CachePage = Cur; CacheK = k; CacheSkip = Skip;
    return Small;
}

static VOID GetState(int Id, OFC_STATE *s);
static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    RECT cc = OfcContentRect(&Bar, c), clip = s->Clip, x;
    /* the Page Navigation pane */
    RECT nav = { cc.left, cc.top, cc.left + NAV_W, cc.bottom };
    if (IntersectRect(&x, &clip, &nav)) {
        GdiSetClip(s, &x);
        GdiGradientRect(s, nav, RGB(240, 243, 247), RGB(226, 231, 238));
        GdiFillRect(s, MakeRect(nav.right - 1, nav.top, 1, nav.bottom - nav.top), RGB(182, 189, 199));
        for (ULONG i = (ULONG)NavScroll; i < PageCount; i++) {
            RECT r = NavRect(i);
            if (r.top > nav.bottom) break;
            if (i == Cur) GdiRoundRect(s, InflateRectR(r, 5), 2, RGB(255, 226, 150), RGB(252, 200, 110));
            else if (w->Hot == EL_NAV + (int)i) GdiRoundRect(s, InflateRectR(r, 5), 2, RGB(255, 245, 204), RGB(255, 232, 166));
            DrawPage(s, Pages[i], r, (r.right - r.left) * 1024 / PageW, TRUE, -1);
            GdiRoundFrame(s, r, 0, RGB(140, 146, 156));
            CHAR n[8];
            _snprintf(n, sizeof(n), "%lu", i + 1);
            FontDraw(s, Apxw.FontSmall, r.left - 18, r.top + 14, n, RGB(60, 66, 76));
        }
        GdiSetClip(s, &clip);
    }
    /* the page */
    RECT st = Stage();
    if (IntersectRect(&x, &clip, &st)) {
        GdiSetClip(s, &x);
        GdiFillRect(s, st, RGB(171, 178, 190));
        RECT pr = PageRect();
        LONG k = Scale();
        GdiFillRect(s, MakeRect(pr.left + 4, pr.top + 5, pr.right - pr.left, pr.bottom - pr.top), ARGB(70, 0, 0, 0));
        int skip = Editing ? Sel : -1;
        PSURFACE img = k < 1024 ? PageImage(k, skip) : NULL;
        if (img) GdiBlit(s, pr.left, pr.top, img);
        else DrawPage(s, Page(), pr, k, FALSE, skip);
        if (Guides) {
            LONG m = 48 * k / 1024;                   /* half-inch margin guides */
            RECT g = InflateRectR(pr, -m);
            for (LONG d = g.left; d < g.right; d += 4) { GdiFillRect(s, MakeRect(d, g.top, 2, 1), RGB(80, 140, 230)); GdiFillRect(s, MakeRect(d, g.bottom, 2, 1), RGB(80, 140, 230)); }
            for (LONG d = g.top; d < g.bottom; d += 4) { GdiFillRect(s, MakeRect(g.left, d, 1, 2), RGB(80, 140, 230)); GdiFillRect(s, MakeRect(g.right, d, 1, 2), RGB(80, 140, 230)); }
        }
        RECT pc;
        IntersectRect(&pc, &x, &pr);
        GdiSetClip(s, &pc);
        for (ULONG i = 0; i < Page()->Count; i++) {
            POBJ *o = Page()->Obj[i];
            RECT r = ObjScreen(o);
            if ((int)i == Sel && Editing) DrawObj(s, o, r, k, TRUE, FALSE);
            if (Boundaries && o->Kind == PO_TEXT && !o->Line) Dashed(s, r, RGB(160, 166, 176));
        }
        GdiSetClip(s, &x);
        POBJ *o = SelObj();
        if (o) {
            RECT r = ObjScreen(o);
            GdiRoundFrame(s, InflateRectR(r, 1), 0, RGB(60, 120, 210));
            if (o->Kind != PO_LINE) GdiRoundFrame(s, InflateRectR(r, 2), 0, ARGB(120, 60, 120, 210));
            LONG hx[4] = { r.left, r.right, r.left, r.right }, hy[4] = { r.top, r.top, r.bottom, r.bottom };
            for (int h = 0; h < 4; h++) {
                RECT hr = MakeRect(hx[h] - 4, hy[h] - 4, 8, 8);
                GdiRoundRect(s, hr, 4, RGB(255, 255, 255), RGB(220, 230, 245));
                GdiRoundFrame(s, hr, 4, RGB(60, 100, 170));
            }
        }
        GdiSetClip(s, &clip);
    }
    /* the scroll bar */
    RECT sb = { st.right, st.top, st.right + SCROLL_W, st.bottom };
    GdiFillRect(s, sb, RGB(236, 238, 242));
    LONG ph = PageH * Scale() / 1024 + 40, vh = st.bottom - st.top;
    if (ph > vh) {
        LONG th = MAX(30, vh * vh / ph), ty = sb.top + (vh - th) * ScrollY / MAX(1, ph - vh);
        GdiRoundRect(s, MakeRect(sb.left + 3, ty, SCROLL_W - 6, th), 4, RGB(192, 196, 204), RGB(178, 182, 192));
    }
    CHAR left[120], right[40];
    _snprintf(left, sizeof(left), "Page: %lu of %lu     Objects: %lu", Cur + 1, PageCount, Page()->Count);
    _snprintf(right, sizeof(right), "%ld%%", Scale() * 100 / 1024);
    Bar.DocName = Doc.Name;
    OfcPaintChrome(w, s, c, &Bar, Status[0] ? Status : left, right);
    OfcOverlaysPaint(s, w->Hot);
}

/* ------------------------------------------------------------ files: APEXPUBLISH 1 */
static BOOLEAN Save(PCWSTR File)
{
    OFC_BUF b = { 0 };
    OfcPrintf(&b, "APEXPUBLISH 1\r\nsize %ld %ld\r\n", PageW, PageH);
    for (ULONG i = 0; i < PageCount; i++) {
        PPAGE *p = Pages[i];
        OfcPrintf(&b, "page %x\r\n", p->Back);
        for (ULONG k = 0; k < p->Count; k++) {
            POBJ *o = p->Obj[k];
            OfcPrintf(&b, "obj %u %ld %ld %ld %ld %u %u %u %u %u %x %x %x\t", o->Kind, o->X, o->Y, o->W, o->H, o->Family, o->Size, o->Bold, o->Italic, o->Align,
                      o->Color, o->Fill, o->Line);
            OfcPutEscaped(&b, o->T.Text, o->T.Len);
            OfcPuts(&b, "\t");
            if (o->Pic.Data) OfcBase64(&b, o->Pic.Data, o->Pic.Len);
            OfcPuts(&b, "\r\n");
        }
    }
    NTSTATUS st = b.Failed ? STATUS_INSUFFICIENT_RESOURCES : IoWriteWholeFile(File, b.Data, b.Len);
    OfcBufFree(&b);
    if (!NT_SUCCESS(st)) { OfcDocFileError(&Doc, File, st, TRUE); return FALSE; }
    _snprintf(Status, sizeof(Status), "Saved %s", Doc.Name);
    return TRUE;
}

static LONG Num(PCHAR *p) { LONG v = 0; BOOLEAN n = FALSE; while (**p == ' ') (*p)++; if (**p == '-') { n = TRUE; (*p)++; } while (isdigit_(**p)) v = v * 10 + (*(*p)++ - '0'); return n ? -v : v; }
static ULONG HexN(PCHAR *p) { ULONG v = 0; while (**p == ' ') (*p)++; for (;; (*p)++) { CHAR c = (CHAR)tolower_(**p); if (isdigit_(c)) v = v * 16 + (ULONG)(c - '0'); else if (c >= 'a' && c <= 'f') v = v * 16 + (ULONG)(c - 'a' + 10); else break; } return v; }

static BOOLEAN Load(PCWSTR File)
{
    OFC_LINES L;
    if (!OfcLinesOpen(&L, File)) { OfcDocFileError(&Doc, File, STATUS_OBJECT_NAME_NOT_FOUND, FALSE); return FALSE; }
    PCHAR line = OfcNextLine(&L);
    if (!line || strncmp(line, "APEXPUBLISH", 11)) { OfcLinesClose(&L); OfcDocFileError(&Doc, File, STATUS_INVALID_PARAMETER, FALSE); return FALSE; }
    FreeAll();
    PageW = 816; PageH = 1056;
    while ((line = OfcNextLine(&L)) != NULL) {
        PCHAR p = line;
        if (!strncmp(p, "size ", 5)) { p += 5; PageW = CLAMP(Num(&p), 100, 2000); PageH = CLAMP(Num(&p), 100, 2000); }
        else if (!strncmp(p, "page", 4) && PageCount < MAX_PAGES) { p += 4; PPAGE *pg = NewPage(); if (pg) { pg->Back = HexN(&p) | 0xFF000000u; Pages[PageCount++] = pg; } }
        else if (!strncmp(p, "obj ", 4) && PageCount) {
            p += 4;
            UCHAR kind = (UCHAR)Num(&p);
            LONG x = Num(&p), y = Num(&p), w = Num(&p), h = Num(&p);
            POBJ *o = AddTo(Pages[PageCount - 1], NewObj(kind, x, y, w, h));
            if (!o) continue;
            o->Family = (UCHAR)MIN(Num(&p), DF_COUNT - 1); o->Size = (UCHAR)CLAMP(Num(&p), 4, 200); o->Bold = Num(&p) != 0; o->Italic = Num(&p) != 0;
            o->Align = (UCHAR)MIN(Num(&p), 2); o->Color = HexN(&p); o->Fill = HexN(&p); o->Line = HexN(&p);
            PCHAR rest = strchr(p, '\t');
            if (rest) {
                rest++;
                PCHAR text = OfcField(&rest);
                SetText(o, text);
                if (rest && *rest) {
                    ULONG max = (ULONG)strlen(rest) * 3 / 4 + 4;
                    PUCHAR d = ExAllocatePoolWithTag(NonPagedPool, max, 'buPA');
                    if (d) { ULONG n = OfcUnbase64(rest, d, max); OfcPicSet(&o->Pic, d, n); ExFreePool(d); }
                }
            }
        }
    }
    OfcLinesClose(&L);
    if (!PageCount) { Pages[0] = NewPage(); PageCount = 1; }
    Cur = 0; Sel = -1; Editing = FALSE; ScrollY = 0; NavScroll = 0;
    Status[0] = 0;
    Version++;
    return TRUE;
}

/* ------------------------------------------------------------ templates */
static VOID NewPub(LONG T)
{
    FreeAll();
    PageW = 816; PageH = 1056;
    PPAGE *p = NewPage();
    Pages[0] = p;
    PageCount = p ? 1 : 0;
    if (!p) return;
    CHAR today[64];
    OfcDateLong(OfcToday(), today, sizeof(today));
    switch (T) {
    case 1:                                             /* flyer */
        Shape(p, PO_RECT, 0, 0, 816, 300, RGB(31, 73, 125), 0);
        Text(p, 60, 70, 696, 120, DF_HEADINGS, 54, TRUE, 1, RGB(255, 255, 255), "Grand Opening");
        Text(p, 60, 190, 696, 60, DF_BODY, 22, FALSE, 1, RGB(198, 217, 241), "Saturday, 10 a.m. to 4 p.m.");
        Shape(p, PO_ELLIPSE, 288, 340, 240, 240, RGB(247, 150, 70), RGB(228, 108, 10));
        Text(p, 298, 395, 220, 130, DF_GEOMETRIC, 28, TRUE, 1, RGB(255, 255, 255), "Free\nsamples!");
        Text(p, 96, 620, 624, 220, DF_BODY, 18, FALSE, 1, 0, "Come and see what's new. Music, food and fun for the whole family, with prizes every hour.\n\nBring a friend!");
        Shape(p, PO_RECT, 0, 900, 816, 156, RGB(79, 129, 189), 0);
        Text(p, 60, 935, 696, 90, DF_BODY, 16, FALSE, 1, RGB(255, 255, 255), "123 Main Street, Your Town  \xE2\x80\xA2  (555) 555-0100\nwww.example.com");
        break;
    case 2:                                             /* newsletter */
        Shape(p, PO_RECT, 48, 48, 720, 110, RGB(155, 187, 89), 0);
        Text(p, 64, 62, 690, 60, DF_HEADINGS, 36, TRUE, 0, RGB(255, 255, 255), "The Neighborhood News");
        Text(p, 64, 118, 690, 30, DF_BODY, 12, FALSE, 0, RGB(235, 241, 222), today);
        Text(p, 48, 180, 340, 40, DF_HEADINGS, 20, TRUE, 0, RGB(79, 98, 40), "Lead Story Headline");
        Text(p, 48, 225, 340, 380, DF_BODY, 11, FALSE, 0, 0,
             "This story can fit 175 to 225 words. The purpose of a newsletter is to give specialized information to a targeted audience. "
             "Newsletters can be a great way to market your product or service, and also to build credibility and your organization's identity among peers, members, employees or vendors.\n\n"
             "First, decide who your readers are. Then write about what they care about: news, events, tips, people.");
        Shape(p, PO_LINE, 408, 180, 0, 700, 0, RGB(155, 187, 89));
        Text(p, 428, 180, 340, 40, DF_HEADINGS, 20, TRUE, 0, RGB(79, 98, 40), "Secondary Story");
        Text(p, 428, 225, 340, 260, DF_BODY, 11, FALSE, 0, 0, "This story can fit 75 to 125 words. Your headline is an important part of the newsletter and should be considered carefully: in a few words, it should accurately represent the contents of the story and draw readers in.");
        Shape(p, PO_ROUND, 428, 520, 340, 200, RGB(235, 241, 222), RGB(155, 187, 89));
        Text(p, 444, 534, 310, 170, DF_BODY, 12, FALSE, 0, RGB(79, 98, 40), "Inside this issue\n\x03Lead story\n\x03Upcoming events\n\x03Meet our members\n\x03Tips of the month");
        Shape(p, PO_RECT, 48, 960, 720, 48, RGB(155, 187, 89), 0);
        Text(p, 64, 970, 690, 30, DF_BODY, 12, FALSE, 1, RGB(255, 255, 255), "Volume 1, Issue 1");
        break;
    case 3:                                             /* business card: 3.5 x 2 inches */
        PageW = 336; PageH = 192;
        Shape(p, PO_RECT, 0, 0, 12, 192, RGB(192, 80, 77), 0);
        Text(p, 28, 20, 290, 34, DF_HEADINGS, 16, TRUE, 0, RGB(31, 73, 125), "Your Name");
        Text(p, 28, 52, 290, 24, DF_BODY, 9, FALSE, 0, RGB(89, 89, 89), "Job Title");
        Text(p, 28, 98, 290, 80, DF_BODY, 8, FALSE, 0, 0, "Business Name\n123 Main Street, Your Town\nPhone: (555) 555-0100\nyou@example.com");
        break;
    case 4:                                             /* certificate */
        PageW = 1056; PageH = 816;
        Shape(p, PO_RECT, 30, 30, 996, 756, 0, RGB(191, 143, 0));
        Shape(p, PO_RECT, 44, 44, 968, 728, 0, RGB(191, 143, 0));
        Text(p, 80, 110, 896, 90, DF_OLDSTYLE, 48, TRUE, 1, RGB(127, 96, 0), "Certificate of Achievement");
        Text(p, 80, 240, 896, 40, DF_BODY, 18, FALSE, 1, 0, "This certifies that");
        Text(p, 80, 300, 896, 80, DF_HANDWRITING, 40, FALSE, 1, RGB(31, 73, 125), "Recipient Name");
        Text(p, 80, 410, 896, 80, DF_BODY, 16, FALSE, 1, 0, "has successfully completed the course and is recognized for outstanding work.");
        Text(p, 140, 600, 300, 60, DF_BODY, 12, FALSE, 1, 0, "______________________\nSignature");
        Text(p, 616, 600, 300, 60, DF_BODY, 12, FALSE, 1, 0, today);
        Shape(p, PO_ELLIPSE, 478, 540, 100, 100, RGB(255, 192, 0), RGB(191, 143, 0));
        break;
    case 5:                                             /* sign */
        PageW = 1056; PageH = 816;
        Shape(p, PO_RECT, 0, 0, 1056, 816, RGB(255, 192, 0), 0);
        Shape(p, PO_ROUND, 60, 60, 936, 696, RGB(255, 255, 255), RGB(0, 0, 0));
        Text(p, 100, 200, 856, 220, DF_CONDENSED, 140, TRUE, 1, RGB(192, 0, 0), "CLOSED");
        Text(p, 100, 480, 856, 120, DF_BODY, 36, FALSE, 1, 0, "Back at 2:00 p.m.");
        break;
    case 6:                                             /* greeting card, folded: the front and the inside */
        Shape(p, PO_RECT, 0, 0, 816, 1056, RGB(253, 234, 218), 0);
        Shape(p, PO_ELLIPSE, 208, 220, 400, 400, RGB(247, 150, 70), 0);
        Shape(p, PO_ELLIPSE, 268, 280, 280, 280, RGB(253, 234, 218), 0);
        Text(p, 60, 700, 696, 120, DF_HANDWRITING, 54, FALSE, 1, RGB(192, 80, 77), "Happy Birthday!");
        if (PageCount < MAX_PAGES && (Pages[1] = NewPage()) != NULL) {
            PageCount = 2;
            Text(Pages[1], 100, 380, 616, 300, DF_HANDWRITING, 32, FALSE, 1, RGB(31, 73, 125), "Wishing you a wonderful year ahead.\n\nWith love,\nYour Name");
        }
        break;
    }
    Cur = 0; Sel = -1; Editing = FALSE; ScrollY = 0; NavScroll = 0;
    Status[0] = 0;
    Version++;
}

/* ------------------------------------------------------------ editing */
static VOID Changed(VOID) { Version++; OfcDocChanged(&Doc); }
static VOID GoPage(ULONG i) { if (i < PageCount) { Cur = i; Sel = -1; Editing = FALSE; ScrollY = 0; ShInvalidateWindow(&Win); } }
static VOID PlaceNew(POBJ *o)
{
    if (!o) return;
    /* stagger new objects so they don't stack exactly */
    static LONG step;
    o->X = CLAMP(PageW / 2 - o->W / 2 + (step % 5) * 20, 0, MAX(0, PageW - o->W));
    o->Y = CLAMP(PageH / 3 + (step % 5) * 20, 0, MAX(0, PageH - o->H));
    step++;
    if (!AddTo(Page(), o)) return;
    Sel = (int)Page()->Count - 1;
    Changed();
}

/* Typing in a text box while zoomed far out zooms to 100% around it, as Publisher does, so the text is the size it prints */
static VOID ZoomToEdit(POBJ *o)
{
    if (!o || Scale() >= 700) return;
    ZoomMode = 2;
    ScrollY = MAX(0, o->Y - 40);
}
static VOID Insert(UCHAR Kind)
{
    POBJ *o = NewObj(Kind, 0, 0, Kind == PO_LINE ? 300 : Kind == PO_TEXT ? 360 : 220, Kind == PO_LINE ? 0 : Kind == PO_TEXT ? 120 : 160);
    PlaceNew(o);
    if (o && Kind == PO_TEXT) { Editing = TRUE; CaretOn = TRUE; CaretAt = ShTicks(); ZoomToEdit(o); }
}
static VOID PictureDone(PVOID Ctx, PCWSTR File)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (!File) return;
    POBJ *o = NewObj(PO_PICTURE, 0, 0, 300, 220);
    if (!o) return;
    if (!OfcPicLoadFile(&o->Pic, File)) { FreeObj(o); ShErrorBox(&Win, "Apex Publish", "That picture couldn't be read. Apex Publish takes PNG, JPEG, GIF and BMP pictures."); return; }
    if (o->Pic.W && o->Pic.H) { LONG w = MIN(o->Pic.W, PageW * 2 / 3); o->W = w; o->H = w * o->Pic.H / o->Pic.W; }
    PlaceNew(o);
}
static VOID DeleteSel(VOID)
{
    POBJ *o = SelObj();
    if (!o) return;
    PPAGE *p = Page();
    memmove(&p->Obj[Sel], &p->Obj[Sel + 1], sizeof(POBJ *) * (p->Count - Sel - 1));
    p->Count--;
    FreeObj(o);
    Sel = -1;
    Editing = FALSE;
    Changed();
}
static POBJ *Clone(POBJ *o)
{
    POBJ *n = NewObj(o->Kind, o->X, o->Y, o->W, o->H);
    if (!n) return NULL;
    OFC_TEXT keep = n->T;
    *n = *o;
    n->T = keep;
    OfcTextSet(&n->T, o->T.Text, o->T.Len);
    memset(&n->Pic, 0, sizeof(n->Pic));
    if (o->Pic.Data) OfcPicSet(&n->Pic, o->Pic.Data, o->Pic.Len);
    return n;
}
static VOID Arrange(BOOLEAN Front)
{
    POBJ *o = SelObj();
    if (!o) return;
    PPAGE *p = Page();
    memmove(&p->Obj[Sel], &p->Obj[Sel + 1], sizeof(POBJ *) * (p->Count - Sel - 1));
    if (Front) { p->Obj[p->Count - 1] = o; Sel = (int)p->Count - 1; }
    else { memmove(&p->Obj[1], &p->Obj[0], sizeof(POBJ *) * (p->Count - 1)); p->Obj[0] = o; Sel = 0; }
    Changed();
}
typedef VOID (*OBJ_FN)(POBJ *o, ULONG a);
static VOID ForSel(OBJ_FN Fn, ULONG a) { POBJ *o = SelObj(); if (!o) return; Fn(o, a); o->T.Dirty = TRUE; Changed(); }
static VOID FnFamily(POBJ *o, ULONG a) { o->Family = (UCHAR)a; o->T.Font = NULL; }
static VOID FnSize(POBJ *o, ULONG a) { o->Size = (UCHAR)a; o->T.Font = NULL; }
static VOID FnGrow(POBJ *o, ULONG a) { LONG s = o->Size + (a ? (o->Size >= 24 ? 4 : 2) : (o->Size > 24 ? -4 : -2)); o->Size = (UCHAR)CLAMP(s, 6, 160); o->T.Font = NULL; }
static VOID FnBold(POBJ *o, ULONG a) { UNREFERENCED_PARAMETER(a); o->Bold = !o->Bold; o->T.Font = NULL; }
static VOID FnItalic(POBJ *o, ULONG a) { UNREFERENCED_PARAMETER(a); o->Italic = !o->Italic; o->T.Font = NULL; }
static VOID FnAlign(POBJ *o, ULONG a) { o->Align = (UCHAR)a; }
static VOID FnColor(POBJ *o, ULONG a) { o->Color = a; }
static VOID FnFill(POBJ *o, ULONG a) { o->Fill = a; }
static VOID FnLine(POBJ *o, ULONG a) { o->Line = a; }

static VOID SetSize(LONG W, LONG H)
{
    LONG ow = PageW, oh = PageH;
    PageW = W; PageH = H;
    /* keep the objects on the page */
    for (ULONG i = 0; i < PageCount; i++) for (ULONG k = 0; k < Pages[i]->Count; k++) {
        POBJ *o = Pages[i]->Obj[k];
        o->X = o->X * W / MAX(ow, 1); o->Y = o->Y * H / MAX(oh, 1);
        o->W = MIN(o->W, W); o->H = MIN(o->H, H);
        o->T.Dirty = TRUE;
    }
    Changed();
}

static VOID PngDone(PVOID Ctx, PCWSTR File)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (!File) return;
    PSURFACE s = GdiCreateSurface(PageW, PageH);
    if (!s) return;
    GdiSetClip(s, NULL);
    DrawPage(s, Page(), MakeRect(0, 0, PageW, PageH), 1024, FALSE, -1);
    NTSTATUS st = ShSavePicture(File, s);
    GdiFreeSurface(s);
    if (!NT_SUCCESS(st)) OfcDocFileError(&Doc, File, st, TRUE);
    else { _snprintf(Status, sizeof(Status), "Saved page %lu as a picture", Cur + 1); ShFilesChanged(); }
    ShInvalidateWindow(&Win);
}

/* ------------------------------------------------------------ the Ribbon */
static CHAR SizeText[8];
static VOID GetState(int Id, OFC_STATE *s)
{
    POBJ *o = SelObj();
    BOOLEAN textish = o && o->Kind != PO_PICTURE && o->Kind != PO_LINE;
    switch (Id) {
    case ID_FONT: s->Text = OfcFamilies[o ? o->Family : DF_BODY].Name; s->Disabled = !textish; break;
    case ID_SIZE: _snprintf(SizeText, sizeof(SizeText), "%u", o ? o->Size : 14); s->Text = SizeText; s->Disabled = !textish; break;
    case ID_GROW: case ID_SHRINK: case ID_COLOR: case ID_ALEFT: case ID_ACENTER: case ID_ARIGHT: s->Disabled = !textish; break;
    case ID_BOLD: s->Checked = o && o->Bold; s->Disabled = !textish; break;
    case ID_ITALIC: s->Checked = o && o->Italic; s->Disabled = !textish; break;
    case ID_BULLETS: s->Disabled = !Editing; break;
    case ID_FRONT: case ID_BACK: case ID_DELETE: case ID_CUT: case ID_COPY: case ID_FILL: case ID_LINE: s->Disabled = !o; break;
    case ID_DELPAGE: s->Disabled = PageCount < 2; break;
    case ID_BOUNDS: s->Checked = Boundaries; break;
    case ID_GUIDES: s->Checked = Guides; break;
    case ID_DATE: s->Disabled = !Editing; break;
    case ID_BACKGROUND: s->Color = Page()->Back; break;
    }
    if (o && (Id == ID_ALEFT || Id == ID_ACENTER || Id == ID_ARIGHT)) s->Checked = o->Align == (UCHAR)(Id - ID_ALEFT);
    if (Id == ID_COLOR) s->Color = o && o->Color ? o->Color : RGB(0, 0, 0);
    if (Id == ID_FILL) s->Color = o && o->Fill ? o->Fill : RGB(79, 129, 189);
    if (Id == ID_LINE) s->Color = o && o->Line ? o->Line : RGB(56, 93, 138);
}
static CHAR InfoBuf[300];
static PCSTR Info(VOID)
{
    CHAR where[260] = "Not saved yet";
    if (Doc.Path[0]) ShUtf16ToUtf8(where, sizeof(where), Doc.Path, (ULONG)wcslen(Doc.Path));
    ULONG objs = 0;
    for (ULONG i = 0; i < PageCount; i++) objs += Pages[i]->Count;
    _snprintf(InfoBuf, sizeof(InfoBuf), "Location\t%s\nPages\t%lu\nPage size\t%ld.%ld x %ld.%ld in\nObjects\t%lu\nStatus\t%s", where, PageCount,
              PageW / 96, PageW % 96 * 10 / 96, PageH / 96, PageH % 96 * 10 / 96, objs, !Doc.Path[0] ? "Not saved yet" : Doc.Modified ? "Changed since it was last saved" : "Saved");
    return InfoBuf;
}
static OFC_BAR Bar = { &App, Tabs, ARRAYSIZE(Tabs), GetState, NULL, Qat, ARRAYSIZE(Qat), NULL, Info };

static VOID Execute(OFC_COMMAND *c)
{
    if (OfcDocCommand(&Doc, c)) return;
    RECT r = c->Anchor;
    POBJ *o = SelObj();
    Status[0] = 0;
    switch (c->Id) {
    case ID_PASTE:
        if (Editing && o) { ULONG n; PCSTR t = ShGetClipboardText(&n); if (t) { OfcTextInsert(&o->T, t, n); Changed(); } }
        else if (ClipObj) { POBJ *n = Clone(ClipObj); if (n) { n->X += 20; n->Y += 20; if (AddTo(Page(), n)) { Sel = (int)Page()->Count - 1; Changed(); } } }
        break;
    case ID_COPY: case ID_CUT:
        if (Editing && o) { OfcTextCopy(&o->T); if (c->Id == ID_CUT) { OfcTextInsert(&o->T, "", 0); Changed(); } }
        else if (o) { if (ClipObj) FreeObj(ClipObj); ClipObj = Clone(o); if (c->Id == ID_CUT) DeleteSel(); }
        break;
    case ID_FONT: case ID_FONTDLG: if (o) OfcFontList(&Win, OfcItemRect(&Bar, ShClientRect(&Win), ID_FONT), ID_FONT, o->Family); break;
    case ID_SIZE: if (o) OfcSizeList(&Win, r, ID_SIZE, o->Size); break;
    case ID_GROW: ForSel(FnGrow, 1); break;
    case ID_SHRINK: ForSel(FnGrow, 0); break;
    case ID_BOLD: ForSel(FnBold, 0); break;
    case ID_ITALIC: ForSel(FnItalic, 0); break;
    case ID_ALEFT: case ID_ACENTER: case ID_ARIGHT: ForSel(FnAlign, (ULONG)(c->Id - ID_ALEFT)); break;
    case ID_COLOR: if (c->Index == 1 || !o) OfcPaletteOpen(&Win, r, ID_COLOR, FALSE); else ForSel(FnColor, o->Color ? o->Color : RGB(192, 0, 0)); break;
    case ID_FILL: OfcPaletteOpen(&Win, r, ID_FILL, TRUE); break;
    case ID_LINE: OfcPaletteOpen(&Win, r, ID_LINE, TRUE); break;
    case ID_BACKGROUND: OfcPaletteOpen(&Win, r, ID_BACKGROUND, FALSE); break;
    case ID_BULLETS: if (Editing && o) { OfcTextToggleMark(&o->T, OFC_MARK_BULLET); Changed(); } break;
    case ID_TEXTBOX: Insert(PO_TEXT); break;
    case ID_HEADING: { POBJ *h = NewObj(PO_TEXT, 0, 0, PageW * 3 / 4, 90); if (h) { h->Family = DF_HEADINGS; h->Size = 36; h->Bold = TRUE; h->Color = RGB(31, 73, 125); SetText(h, "Heading"); PlaceNew(h); } break; }
    case ID_DATE: if (Editing && o) { CHAR t[64]; OfcDateLong(OfcToday(), t, sizeof(t)); OfcTextInsert(&o->T, t, (ULONG)strlen(t)); Changed(); } break;
    case ID_PICTURE: {
        WCHAR f[260];
        if (!ShGetUserFolder(L"Pictures", f, ARRAYSIZE(f), FALSE)) wcscpy(f, L"\\SystemRoot\\MEDIA\\PICTURES");
        ShFileDialogEx(&Win, FALSE, "Insert Picture", f, NULL, NULL, "PNG, JPEG, GIF or BMP pictures", PictureDone, NULL);
        break;
    }
    case ID_SHAPES: { static PCSTR const m[] = { "Rectangle", "Rounded Rectangle", "Oval", "Line" }; OfcMenu(&Win, r.left, r.bottom, m, 4, M_SHAPE, -1); break; }
    case ID_FRONT: Arrange(TRUE); break;
    case ID_BACK: Arrange(FALSE); break;
    case ID_DELETE: DeleteSel(); break;
    case ID_NEWPAGE:
        if (PageCount < MAX_PAGES) {
            PPAGE *p = NewPage();
            if (!p) break;
            memmove(&Pages[Cur + 2], &Pages[Cur + 1], sizeof(PPAGE *) * (PageCount - Cur - 1));
            Pages[Cur + 1] = p;
            PageCount++;
            GoPage(Cur + 1);
            Changed();
        }
        break;
    case ID_DELPAGE:
        if (PageCount > 1) {
            FreePage(Pages[Cur]);
            memmove(&Pages[Cur], &Pages[Cur + 1], sizeof(PPAGE *) * (PageCount - Cur - 1));
            PageCount--;
            GoPage(MIN(Cur, PageCount - 1));
            Changed();
        }
        break;
    case ID_ORIENT: { static PCSTR const m[] = { "Portrait", "Landscape" }; OfcMenu(&Win, r.left, r.bottom, m, 2, M_ORIENT, PageW > PageH); break; }
    case ID_PAGESIZE: { static PCSTR const m[] = { "Letter (8.5 x 11\")", "Postcard (5.5 x 4.25\")", "Business card (3.5 x 2\")", "Banner (11 x 4.25\")" }; OfcMenu(&Win, r.left, r.bottom, m, 4, M_SIZE, -1); break; }
    case ID_PNG: {
        WCHAR f[260], n[64];
        if (!ShGetUserFolder(L"Pictures", f, ARRAYSIZE(f), TRUE)) OfcDocumentsFolder(f, ARRAYSIZE(f));
        _snwprintf(n, ARRAYSIZE(n), L"Page %lu.png", Cur + 1);
        ShFileDialogEx(&Win, TRUE, "Save Page as Picture", f, n, L".png", "PNG picture", PngDone, NULL);
        break;
    }
    case ID_BOUNDS: Boundaries = !Boundaries; break;
    case ID_GUIDES: Guides = !Guides; break;
    case ID_WHOLE: ZoomMode = 0; break;
    case ID_WIDTH: ZoomMode = 1; break;
    case ID_100: ZoomMode = 2; break;
    case ID_SAVE: OfcDocSave(&Doc); break;
    }
    ShInvalidateWindow(&Win);
}

/* ------------------------------------------------------------ input */
static int ObjAt(LONG x, LONG y)
{
    for (int k = (int)Page()->Count - 1; k >= 0; k--) {
        POBJ *o = Page()->Obj[k];
        RECT r = InflateRectR(ObjScreen(o), 4);
        if (o->Kind == PO_LINE) { RECT a = ObjScreen(o); if (a.right < a.left) { LONG t = a.left; a.left = a.right; a.right = t; } r = InflateRectR(a, 6); }
        if (PtInRect(&r, x, y)) return k;
    }
    return -1;
}
static int HandleAt(LONG x, LONG y)
{
    POBJ *o = SelObj();
    if (!o) return 0;
    RECT r = ObjScreen(o);
    LONG hx[4] = { r.left, r.right, r.left, r.right }, hy[4] = { r.top, r.top, r.bottom, r.bottom };
    for (int h = 0; h < 4; h++) if (x >= hx[h] - 6 && x <= hx[h] + 6 && y >= hy[h] - 6 && y <= hy[h] + 6) return h + 1;
    return 0;
}

static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    int p = OfcOverlaysHit(x, y);
    if (p) return p;
    int t = OfcHitTest(&Bar, c, x, y);
    if (t > 0) return t;
    if (t < 0) return 0;
    RECT cc = OfcContentRect(&Bar, c);
    if (x < cc.left + NAV_W) { for (ULONG i = (ULONG)NavScroll; i < PageCount; i++) { RECT r = InflateRectR(NavRect(i), 5); if (PtInRect(&r, x, y)) return EL_NAV + (int)i; } return 0; }
    RECT st = Stage();
    if (PtInRect(&st, x, y)) return EL_PAGE;
    if (x >= st.right && x < st.right + SCROLL_W && y >= st.top && y < st.bottom) return EL_SCROLL;
    return 0;
}

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    RECT c = ShClientRect(w);
    if (id >= OFC_PALETTE && id <= OFC_PALETTE + 41) {
        if (id <= OFC_PALETTE + 40) {
            ULONG col;
            BOOLEAN has = OfcPaletteColor(id, &col);
            int f = OfcPaletteFor();
            OfcPaletteClose(w);
            ULONG v = has ? col | 0xFF000000u : 0;
            if (f == ID_BACKGROUND) { Page()->Back = v ? v : RGB(255, 255, 255); Changed(); }
            else ForSel(f == ID_COLOR ? FnColor : f == ID_FILL ? FnFill : FnLine, v);
        }
        return;
    }
    if (id >= OFC_LISTITEM - 1 && id < OFC_LISTITEM + 64 && OfcListIsOpen()) {
        if (id == OFC_LISTITEM - 1) return;
        LONG k = id - OFC_LISTITEM;
        int f = OfcListFor();
        OfcListClose(w);
        if (f == ID_FONT) ForSel(FnFamily, k == 1 ? DF_HEADINGS : k == 2 ? DF_BODY : (ULONG)(k - 4));
        else if (f == ID_SIZE && k < (LONG)OfcSizeCount) ForSel(FnSize, OfcSizes[k]);
        return;
    }
    if (OfcOverlayOpen()) { OfcOverlaysClose(w); if (id != EL_PAGE) return; }
    if (id >= EL_NAV && id < EL_NAV + MAX_PAGES) { GoPage((ULONG)(id - EL_NAV)); return; }
    if (id == EL_PAGE) {
        POBJ *o = SelObj();
        if (Editing && o) {
            RECT r = ObjScreen(o);
            if (PtInRect(&r, x, y)) {
                RECT t = TextRect(o, r);
                if (OfcTextMarkAt(&o->T, t, x, y)) Changed();
                else OfcTextClick(&o->T, t, x, y, (ShModifiers() & SH_MOD_SHIFT) != 0, Dbl);
                CaretOn = TRUE; CaretAt = ShTicks();
                ShInvalidateWindow(w);
                return;
            }
        }
        int hit = ObjAt(x, y);
        BOOLEAN picked = NoEditClick;
        NoEditClick = FALSE;
        if (picked) { ShInvalidateWindow(w); return; }
        if (hit >= 0 && hit == Sel && Page()->Obj[hit]->Kind != PO_PICTURE && Page()->Obj[hit]->Kind != PO_LINE && (Dbl || Page()->Obj[hit]->Kind == PO_TEXT)) {
            o = Page()->Obj[hit];
            Editing = TRUE;
            if (Scale() < 700) { ZoomToEdit(o); ShInvalidateWindow(w); return; }
            RECT t = TextRect(o, ObjScreen(o));
            OfcTextClick(&o->T, t, x, y, FALSE, FALSE);
            CaretOn = TRUE; CaretAt = ShTicks();
        } else if (hit != Sel) { Sel = hit; Editing = FALSE; }
        ShInvalidateWindow(w);
        return;
    }
    if (id == EL_SCROLL) { RECT st = Stage(); ScrollY += y < (st.top + st.bottom) / 2 ? -200 : 200; ShInvalidateWindow(w); return; }
    if (id > 0) {
        OFC_COMMAND cmd;
        if (OfcClick(&Bar, w, c, id, Dbl, &cmd)) Execute(&cmd);
    }
}

static VOID Drag(PSHWINDOW w, int id, LONG x, LONG y, DRAG_PHASE Phase)
{
    if (id != EL_PAGE || OfcOverlayOpen()) return;
    POBJ *o;
    if (Phase == DRAG_BEGIN) {
        NoEditClick = FALSE;
        o = SelObj();
        if (Editing && o) { RECT r = ObjScreen(o); if (PtInRect(&r, x, y)) { DragHandle = -1; return; } }
        DragHandle = HandleAt(x, y);
        if (!DragHandle) {
            int hit = ObjAt(x, y);
            if (hit < 0) { Sel = -1; Editing = FALSE; DragHandle = -2; ShInvalidateWindow(w); return; }
            if (hit != Sel) { Sel = hit; Editing = FALSE; NoEditClick = TRUE; }
        }
        o = SelObj();
        if (!o) return;
        DragX = x; DragY = y; OrigX = o->X; OrigY = o->Y; OrigW = o->W; OrigH = o->H;
        return;
    }
    o = SelObj();
    if (!o || DragHandle == -2) return;
    if (DragHandle == -1) { if (Editing) { RECT t = TextRect(o, ObjScreen(o)); OfcTextDrag(&o->T, t, x, y); ShInvalidateWindow(w); } return; }
    LONG k = Scale(), dx = (x - DragX) * 1024 / k, dy = (y - DragY) * 1024 / k;
    if (!dx && !dy && Phase != DRAG_END) return;
    switch (DragHandle) {
    case 0: o->X = OrigX + dx; o->Y = OrigY + dy; break;
    case 1: o->X = OrigX + dx; o->Y = OrigY + dy; o->W = OrigW - dx; o->H = OrigH - dy; break;
    case 2: o->Y = OrigY + dy; o->W = OrigW + dx; o->H = OrigH - dy; break;
    case 3: o->X = OrigX + dx; o->W = OrigW - dx; o->H = OrigH + dy; break;
    case 4: o->W = OrigW + dx; o->H = OrigH + dy; break;
    }
    if (o->Kind != PO_LINE) {
        if (o->W < 12) { if (DragHandle == 1 || DragHandle == 3) o->X -= 12 - o->W; o->W = 12; }
        if (o->H < 12) { if (DragHandle == 1 || DragHandle == 2) o->Y -= 12 - o->H; o->H = 12; }
    }
    o->T.Dirty = TRUE;
    if (dx || dy) { Changed(); NoEditClick = TRUE; }
    ShInvalidateWindow(w);
}

static VOID Wheel(PSHWINDOW w, LONG Delta)
{
    if (OfcListWheel(w, Delta)) return;
    RECT cc = OfcContentRect(&Bar, ShClientRect(w));
    if (ShMouseX < cc.left + NAV_W) NavScroll = CLAMP(NavScroll - Delta, 0, (LONG)PageCount - 1);
    else ScrollY -= Delta * 60;
    ShInvalidateWindow(w);
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Up) return;
    if (OfcKey(&Bar, w, k)) return;
    if (OfcOverlayOpen()) { OfcOverlaysClose(w); if (k->Code == 0x01) return; }
    Status[0] = 0;
    POBJ *o = SelObj();
    if (k->Ctrl && k->Code == 0x1F) { OfcDocSave(&Doc); return; }
    if (k->Ctrl && k->Code == 0x18) { OfcDocOpen(&Doc, NULL); return; }
    if (k->Ctrl && k->Code == 0x31) { OfcDocNew(&Doc, 0); return; }
    if (Editing && o) {
        if (k->Code == 0x01) { Editing = FALSE; ShInvalidateWindow(w); return; }
        if (k->Ctrl && k->Code == 0x30) { FnBold(o, 0); Changed(); return; }
        if (k->Ctrl && k->Code == 0x17) { FnItalic(o, 0); Changed(); return; }
        if (OfcTextKey(&o->T, k)) { CaretOn = TRUE; CaretAt = ShTicks(); if (OfcTextChanged(&o->T)) Changed(); ShInvalidateWindow(w); }
        return;
    }
    if (k->Ctrl) {
        OFC_COMMAND cmd = { OFC_CMD_ITEM, 0, -1 };
        switch (k->Code) {
        case 0x2E: cmd.Id = ID_COPY; break;
        case 0x2D: cmd.Id = ID_CUT; break;
        case 0x2F: cmd.Id = ID_PASTE; break;
        case 0x30: if (o) ForSel(FnBold, 0); return;
        case 0x17: if (o) ForSel(FnItalic, 0); return;
        default: return;
        }
        Execute(&cmd);
        return;
    }
    switch (k->Code) {
    case 0x49: if (Cur) GoPage(Cur - 1); return;
    case 0x51: GoPage(Cur + 1); return;
    case 0x53: if (o) DeleteSel(); return;
    case 0x01: Sel = -1; ShInvalidateWindow(w); return;
    case 0x48: case 0x50: case 0x4B: case 0x4D:
        if (!o) return;
        if (k->Code == 0x48) o->Y -= 4; else if (k->Code == 0x50) o->Y += 4; else if (k->Code == 0x4B) o->X -= 4; else o->X += 4;
        Changed();
        return;
    }
    /* typing with a text box or shape picked edits its text */
    if (o && o->Kind != PO_PICTURE && o->Kind != PO_LINE && ((UCHAR)k->Ch >= 32 || k->Ch == '\n')) {
        Editing = TRUE;
        ZoomToEdit(o);
        o->T.Caret = o->T.Anchor = o->T.Len;
        OfcTextKey(&o->T, k);
        Changed();
    }
}

static VOID MenuCommand(PSHWINDOW w, int Cmd)
{
    if (Cmd >= M_SHAPE && Cmd < M_SHAPE + 4) Insert((UCHAR)(PO_RECT + Cmd - M_SHAPE));
    else if (Cmd == M_ORIENT && PageW > PageH) SetSize(PageH, PageW);
    else if (Cmd == M_ORIENT + 1 && PageW < PageH) SetSize(PageH, PageW);
    else if (Cmd >= M_SIZE && Cmd < M_SIZE + 4) {
        static const LONG sz[4][2] = { { 816, 1056 }, { 528, 408 }, { 336, 192 }, { 1056, 408 } };
        SetSize(sz[Cmd - M_SIZE][0], sz[Cmd - M_SIZE][1]);
    }
    ShInvalidateWindow(w);
}

static VOID Tick(PSHWINDOW w)
{
    OfcTick(&Bar, w);
    if (Editing && ShIsActive(w) && ShTicks() - CaretAt > 530) { CaretAt = ShTicks(); CaretOn = !CaretOn; ShInvalidate(Stage()); }
}

static BOOLEAN QueryClose(PSHWINDOW w) { UNREFERENCED_PARAMETER(w); return OfcDocQueryClose(&Doc); }

NTSTATUS ProgramMain(PAPEX_PROGRAM_ARGS Args)
{
    if (Args->FirstRun) {
        OfcInit(&Bar, Args);
        Doc = (OFC_DOC){ &Win, &Bar, L".apub", "Apex Publish publications (.apub)", "Publication", NewPub, Load, Save };
        Win.Icon = ShIcons.Doc16;
        WCHAR ip[260];
        ShJoinPath(ip, ARRAYSIZE(ip), Args->Folder, L"PUBLIS16.AIM");
        PAPXIMAGE ic = ShLoadImageFile(ip);
        if (ic) Win.Icon = ic;
        RECT wa = ShWorkArea();
        LONG ww = MIN(1000, wa.right - wa.left - 20), wh = MIN(740, wa.bottom - wa.top - 20);
        Win.Rect = MakeRect(wa.left + (wa.right - wa.left - ww) / 2, wa.top + 10, ww, wh);
        Win.MinW = 620;
        Win.MinH = 420;
        Win.Paint = Paint;
        Win.HitTest = HitTest;
        Win.Click = Click;
        Win.Drag = Drag;
        Win.Wheel = Wheel;
        Win.Key = Key;
        Win.Tick = Tick;
        Win.MenuCommand = MenuCommand;
        Win.QueryClose = QueryClose;
        OfcDocInit(&Doc);
        ShRegisterWindow(&Win);
    }
    if (Args->Document) OfcDocOpen(&Doc, Args->Document);
    OfcOpen(&Bar, &Win, Args);                  /* the splash first, the first time (Milestone 29) */
    return STATUS_SUCCESS;
}
