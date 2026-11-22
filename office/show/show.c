/*
 * show.c - Apex Show, Apex Office's presentations.
 *
 * 16:9 slides with layouts (Title, Title and Content, Section, Two
 * Content, Title Only, Blank), six themes, text boxes with bullets, shapes,
 * pictures, and a full-screen slide show with fades between slides. Slides
 * are saved as .ashow files (pictures inside them), and any slide can be
 * saved as a PNG picture.
 */
#include "ofc.h"

static SHWINDOW Win;
static const PCSTR Templates[] = { "Blank presentation", "Apex Blue", "Midnight", "Sunrise", "Forest", "Paper", "Slate", "Office" };
static const OFC_APP App = { "Apex Show", RGB(196, 75, 35), RGB(150, 52, 22), OBS_DOCUMENT, Templates, ARRAYSIZE(Templates),
                             G_SHOW, "Presentations: slides, themes and slide shows" };

#define SW 960                          /* a slide, in slide units */
#define SH 540
#define MAX_SLIDES 100
#define MAX_OBJS 40
#define THUMBS_W 172
#define SCROLL_W 0

enum { OBJ_TEXT, OBJ_RECT, OBJ_ROUND, OBJ_ELLIPSE, OBJ_PICTURE };
enum { ROLE_NONE, ROLE_TITLE, ROLE_SUBTITLE, ROLE_BODY };
enum { LAY_TITLE, LAY_CONTENT, LAY_SECTION, LAY_TWO, LAY_TITLEONLY, LAY_BLANK, LAY_COUNT };

typedef struct _SOBJ {
    UCHAR Kind, Role, Align, Family;
    BOOLEAN Bold, Italic, Bullets;
    UCHAR Size;                         /* points */
    LONG X, Y, W, H;
    ULONG Color, Fill, Line;            /* 0 = the theme's / none */
    PCHAR Text;
    ULONG TextLen, TextCap;
    PUCHAR Data;                        /* a picture's file */
    ULONG DataLen;
    PULONG Pixels;                      /* decoded */
    LONG PicW, PicH;
    PAPXIMAGE Scaled;                   /* drawn at its last size */
} SOBJ;

typedef struct _SLIDE {
    SOBJ *Obj[MAX_OBJS];
    ULONG Count;
    UCHAR Layout;
    PSURFACE Thumb;
} SLIDE;

typedef struct { PCSTR Name; ULONG Top, Bottom, Title, Text, Accent; UCHAR TitleFamily, BodyFamily; BOOLEAN Band; } THEME;
enum { DF_OLDSTYLE_ = 8, DF_GEOMETRIC_, DF_BOOK_, DF_GOTHIC_, DF_MODERN_ = 14, DF_CONDENSED_ };   /* OfcFamilies' numbers */
static const THEME Themes[] = {
    { "Apex Blue", RGB(255, 255, 255), RGB(242, 246, 252), RGB(31, 78, 140), RGB(40, 44, 52), RGB(43, 120, 220), DF_SANS, DF_SANS, TRUE },
    { "Midnight", RGB(22, 30, 56), RGB(8, 12, 26), RGB(255, 255, 255), RGB(210, 220, 240), RGB(90, 170, 255), DF_GEOMETRIC_, DF_SANS, FALSE },
    { "Sunrise", RGB(255, 196, 120), RGB(232, 96, 70), RGB(255, 255, 255), RGB(255, 248, 240), RGB(120, 30, 20), DF_MODERN_, DF_SANS, FALSE },
    { "Forest", RGB(236, 244, 232), RGB(214, 230, 206), RGB(34, 90, 52), RGB(36, 52, 40), RGB(70, 140, 80), DF_OLDSTYLE_, DF_GOTHIC_, TRUE },
    { "Paper", RGB(252, 249, 240), RGB(244, 238, 222), RGB(70, 50, 30), RGB(60, 50, 40), RGB(170, 110, 50), DF_BOOK_, DF_BOOK_, FALSE },
    { "Slate", RGB(58, 64, 74), RGB(40, 44, 52), RGB(255, 196, 64), RGB(230, 232, 236), RGB(255, 196, 64), DF_CONDENSED_, DF_SANS, FALSE },
    { "Office", RGB(255, 255, 255), RGB(255, 255, 255), RGB(31, 73, 125), RGB(0, 0, 0), RGB(79, 129, 189), DF_HEADINGS, DF_BODY, FALSE },
};
#define THEME_COUNT ((int)ARRAYSIZE(Themes))

static SLIDE *Slides[MAX_SLIDES];
static ULONG SlideCount, Cur;
static int Theme;
static int Sel = -1;                    /* the selected object */
static BOOLEAN EditingText;
static ULONG TCaret;
static BOOLEAN Modified;
static WCHAR Path[260];
static CHAR DocName[128] = "Presentation1";
static OFC_BAR Bar;
static VOID Execute(OFC_COMMAND *c);
static LONG NewTemplate = -1;
static CHAR TitleBuf[200], Status[160];
static BOOLEAN CaretOn = TRUE;
static ULONGLONG CaretAt;
static LONG DragX, DragY, OrigX, OrigY, OrigW, OrigH;
static int DragHandle;                  /* 0 move, 1..4 corners */
static int ThumbScroll;
/* the slide show */
static BOOLEAN Showing;
static ULONG ShowSlide;
static BOOLEAN ShowEnd;
static PSURFACE FadeFrom, FadeTo, FadeOut;
static ULONGLONG FadeStart;

enum { EL_SLIDE = 50, EL_THUMB = 100, EL_SHOW = 300 };
enum {
    ID_NEWSLIDE = OFC_FIRST, ID_DELSLIDE, ID_TEXTBOX, ID_SHAPE, ID_PICTURE, ID_SIZE, ID_GROW, ID_SHRINK, ID_BOLD, ID_ITALIC,
    ID_COLOR, ID_ALEFT, ID_ACENTER, ID_ARIGHT, ID_BULLETS, ID_FILL, ID_THEME, ID_UP, ID_DOWN, ID_UNDO, ID_REDO, ID_PLAY,
    ID_FONT, ID_SAVE, ID_PLAYHERE, ID_FRONT, ID_BACK, ID_PNG, ID_THEMES, ID_FONTDLG, ID_HASOBJ, ID_RECT, ID_ROUND, ID_OVAL,
};
enum { M_FILE = 2000, M_LAYOUT = 2100, M_SHAPE = 2200, M_THEME = 2300, M_SIZE = 2400, M_OBJ = 2500 };
enum { F_NEW, F_OPEN, F_SAVE, F_SAVEAS, F_PNG, F_SEP, F_CLOSE };

static const OFC_ITEM SlideItems[] = {
    { ID_NEWSLIDE, OB_MENU, G_NEWSLIDE, OF_LARGE, "New\nSlide", 0, "New Slide (Ctrl+M)\nAdd a slide to the presentation, with the layout you pick." },
    { ID_DELSLIDE, OB_BUTTON, G_DELETE, 0, "Delete", 0, "Delete Slide\nRemove the current slide." },
    { ID_UP, OB_BUTTON, G_UP, OF_ROW, "Move Up", 0, "Move Slide Up\nMove the slide earlier in the show." },
    { ID_DOWN, OB_BUTTON, G_DOWN, OF_ROW, "Move Down", 0, "Move Slide Down\nMove the slide later in the show." },
};
static const OFC_ITEM FontItems[] = {
    { ID_FONT, OB_DROP, 0, 0, "Apex Body", 132, "Font\nChange the font face of the selected text box." },
    { ID_SIZE, OB_DROP, 0, 0, "24", 44, "Font Size\nChange the font size." },
    { ID_GROW, OB_BUTTON, G_GROW, OF_NOLABEL, NULL, 0, "Increase Font Size (Ctrl+Shift+>)" },
    { ID_SHRINK, OB_BUTTON, G_SHRINK, OF_NOLABEL, NULL, 0, "Decrease Font Size (Ctrl+Shift+<)" },
    { ID_BOLD, OB_TOGGLE, G_BOLD, OF_NOLABEL | OF_ROW, NULL, 0, "Bold (Ctrl+B)\nMake the text bold." },
    { ID_ITALIC, OB_TOGGLE, G_ITALIC, OF_NOLABEL, NULL, 0, "Italic (Ctrl+I)\nItalicize the text." },
    { ID_COLOR, OB_COLOR, G_TEXTCOLOR, OF_NOLABEL, NULL, 0, "Font Color\nChange the text color." },
};
static const OFC_ITEM ParaItems[] = {
    { ID_BULLETS, OB_TOGGLE, G_BULLETS, OF_NOLABEL, NULL, 0, "Bullets\nTurn bullets on or off." },
    { ID_ALEFT, OB_TOGGLE, G_ALEFT, OF_NOLABEL | OF_ROW, NULL, 0, "Align Text Left (Ctrl+L)" },
    { ID_ACENTER, OB_TOGGLE, G_ACENTER, OF_NOLABEL, NULL, 0, "Center (Ctrl+E)" },
    { ID_ARIGHT, OB_TOGGLE, G_ARIGHT, OF_NOLABEL, NULL, 0, "Align Text Right (Ctrl+R)" },
};
static const OFC_ITEM DrawItems[] = {
    { ID_SHAPE, OB_MENU, G_SHAPE, OF_LARGE, "Shapes", 0, "Shapes\nInsert a rectangle, rounded rectangle or oval." },
    { ID_FILL, OB_COLOR, G_FILL, 0, "Shape Fill", 0, "Shape Fill\nFill the selected shape or text box with a color." },
    { ID_FRONT, OB_BUTTON, G_FORWARDOBJ, OF_ROW, "Bring to Front", 0, "Bring to Front\nPut the selected object in front of the others." },
    { ID_BACK, OB_BUTTON, G_BACKOBJ, OF_ROW, "Send to Back", 0, "Send to Back\nPut the selected object behind the others." },
};
static const OFC_GROUP HomeGroups[] = {
    OFC_GROUP_OF("Slides", SlideItems, 0), OFC_GROUP_OF("Font", FontItems, ID_FONTDLG), OFC_GROUP_OF("Paragraph", ParaItems, 0),
    OFC_GROUP_OF("Drawing", DrawItems, 0),
};
static const OFC_ITEM ImageItems[] = {
    { ID_PICTURE, OB_BUTTON, G_PICTURE, OF_LARGE, "Picture", 0, "Insert Picture from File\nInsert a PNG, JPEG, GIF or BMP picture." },
};
static const OFC_ITEM IllusItems[] = {
    { ID_RECT, OB_BUTTON, G_SHAPE, OF_LARGE, "Rectangle", 0, "Rectangle\nInsert a rectangle." },
    { ID_ROUND, OB_BUTTON, G_SHAPE, OF_LARGE, "Rounded\nRectangle", 0, "Rounded Rectangle\nInsert a rectangle with rounded corners." },
    { ID_OVAL, OB_BUTTON, G_ELLIPSE, OF_LARGE, "Oval", 0, "Oval\nInsert an oval." },
};
static const OFC_ITEM TextItems[] = {
    { ID_TEXTBOX, OB_BUTTON, G_TEXTBOX, OF_LARGE, "Text\nBox", 0, "Text Box\nInsert a text box you can put anywhere on the slide." },
};
static const OFC_GROUP InsertGroups[] = { OFC_GROUP_OF("Images", ImageItems, 0), OFC_GROUP_OF("Illustrations", IllusItems, 0), OFC_GROUP_OF("Text", TextItems, 0) };
static const OFC_ITEM ThemeItems[] = {
    { ID_THEMES, OB_GALLERY, 0, 0, NULL, 420, "Themes\nChange the look of every slide: its colors, fonts and background." },
};
static const OFC_GROUP DesignGroups[] = { OFC_GROUP_OF("Themes", ThemeItems, 0) };
static const OFC_ITEM StartItems[] = {
    { ID_PLAY, OB_BUTTON, G_PLAY, OF_LARGE, "From\nBeginning", 0, "From Beginning (F5)\nStart the slide show from the first slide." },
    { ID_PLAYHERE, OB_BUTTON, G_NEWSLIDE, OF_LARGE, "From Current\nSlide", 0, "From Current Slide (Shift+F5)\nStart the slide show from this slide." },
};
static const OFC_ITEM ExportItems[] = {
    { ID_PNG, OB_BUTTON, G_PICTURE, OF_LARGE, "Save as\nPicture", 0, "Save Slide as Picture\nSave the current slide as a PNG picture, 960 x 540." },
};
static const OFC_GROUP ShowGroups[] = { OFC_GROUP_OF("Start Slide Show", StartItems, 0), OFC_GROUP_OF("Export", ExportItems, 0) };
static const OFC_TAB Tabs[] = {
    OFC_TAB_OF("Home", HomeGroups), OFC_TAB_OF("Insert", InsertGroups), OFC_TAB_OF("Design", DesignGroups), OFC_TAB_OF("Slide Show", ShowGroups),
};
static const OFC_ITEM Qat[] = {
    { ID_SAVE, OB_BUTTON, G_SAVE, 0, "Save", 0, "Save (Ctrl+S)" },
    { ID_UNDO, OB_BUTTON, G_UNDO, 0, "Undo", 0, "Undo (Ctrl+Z)" },
    { ID_REDO, OB_BUTTON, G_REDO, 0, "Redo", 0, "Redo (Ctrl+Y)" },
    { ID_PLAY, OB_BUTTON, G_PLAY, 0, "Slide Show", 0, "Start From Beginning (F5)" },
};
static const PCSTR LayoutNames[LAY_COUNT] = { "Title Slide", "Title and Content", "Section Header", "Two Content", "Title Only", "Blank" };

/* ------------------------------------------------------------ objects */
static VOID FreeObj(SOBJ *o)
{
    if (!o) return;
    if (o->Text) ExFreePool(o->Text);
    if (o->Data) ExFreePool(o->Data);
    if (o->Pixels) ShCodecFree(o->Pixels);
    if (o->Scaled) ExFreePool(o->Scaled);
    ExFreePool(o);
}

static BOOLEAN SetText(SOBJ *o, PCSTR t, ULONG n)
{
    if (n + 1 > o->TextCap) {
        ULONG cap = MAX(n + 64, o->TextCap * 2);
        PCHAR b = ExAllocatePoolWithTag(NonPagedPool, cap, 'jbOS');
        if (!b) return FALSE;
        if (o->Text) ExFreePool(o->Text);
        o->Text = b;
        o->TextCap = cap;
    }
    memcpy(o->Text, t, n);
    o->Text[n] = 0;
    o->TextLen = n;
    return TRUE;
}

static SOBJ *NewObj(SLIDE *s, UCHAR Kind, UCHAR Role, LONG X, LONG Y, LONG W, LONG H)
{
    if (s->Count >= MAX_OBJS) return NULL;
    SOBJ *o = ExAllocatePoolZero(NonPagedPool, sizeof(SOBJ), 'jbOS');
    if (!o) return NULL;
    o->Kind = Kind; o->Role = Role;
    o->X = X; o->Y = Y; o->W = W; o->H = H;
    o->Size = Role == ROLE_TITLE ? 40 : Role == ROLE_SUBTITLE ? 22 : 24;
    o->Family = Role == ROLE_TITLE ? Themes[Theme].TitleFamily : Themes[Theme].BodyFamily;
    o->Bullets = Role == ROLE_BODY;
    o->Align = Role == ROLE_SUBTITLE ? 1 : 0;
    SetText(o, "", 0);
    s->Obj[s->Count++] = o;
    return o;
}

static VOID InvalidateThumb(SLIDE *s) { if (s && s->Thumb) { GdiFreeSurface(s->Thumb); s->Thumb = NULL; } }

static SLIDE *NewSlide(UCHAR Layout)
{
    SLIDE *s = ExAllocatePoolZero(NonPagedPool, sizeof(SLIDE), 'dlSS');
    if (!s) return NULL;
    s->Layout = Layout;
    SOBJ *o;
    switch (Layout) {
    case LAY_TITLE:
        if ((o = NewObj(s, OBJ_TEXT, ROLE_TITLE, 80, 150, 800, 140))) { o->Size = 48; o->Align = 1; }
        NewObj(s, OBJ_TEXT, ROLE_SUBTITLE, 140, 310, 680, 70);
        break;
    case LAY_CONTENT:
        NewObj(s, OBJ_TEXT, ROLE_TITLE, 60, 40, 840, 90);
        NewObj(s, OBJ_TEXT, ROLE_BODY, 60, 150, 840, 340);
        break;
    case LAY_SECTION:
        if ((o = NewObj(s, OBJ_TEXT, ROLE_TITLE, 80, 180, 800, 110))) o->Size = 44;
        if ((o = NewObj(s, OBJ_TEXT, ROLE_SUBTITLE, 80, 300, 800, 60))) o->Align = 0;
        break;
    case LAY_TWO:
        NewObj(s, OBJ_TEXT, ROLE_TITLE, 60, 40, 840, 90);
        NewObj(s, OBJ_TEXT, ROLE_BODY, 60, 150, 405, 340);
        NewObj(s, OBJ_TEXT, ROLE_BODY, 495, 150, 405, 340);
        break;
    case LAY_TITLEONLY:
        NewObj(s, OBJ_TEXT, ROLE_TITLE, 60, 40, 840, 90);
        break;
    }
    return s;
}

static VOID FreeSlide(SLIDE *s)
{
    if (!s) return;
    for (ULONG i = 0; i < s->Count; i++) FreeObj(s->Obj[i]);
    InvalidateThumb(s);
    ExFreePool(s);
}

static VOID FreeAll(VOID)
{
    for (ULONG i = 0; i < SlideCount; i++) FreeSlide(Slides[i]);
    SlideCount = 0;
    Cur = 0;
    Sel = -1;
    EditingText = FALSE;
}

static BOOLEAN LoadPicture(SOBJ *o)
{
    if (!o->Data) return FALSE;
    ApxImageInfo info;
    memset(&info, 0, sizeof(info));
    if (!ShDecodePictureData(o->Data, o->DataLen, &info)) return FALSE;
    o->Pixels = info.Pixels;
    o->PicW = info.Width;
    o->PicH = info.Height;
    if (info.Delays) ShCodecFree(info.Delays);
    return TRUE;
}

/* ------------------------------------------------------------ drawing a slide */
typedef struct { RECT Dst; LONG Scale; } VIEWX;        /* Scale: screen pixels per 1024 slide units */
static LONG Sx(VIEWX *v, LONG x) { return v->Dst.left + x * v->Scale / 1024; }
static LONG Sy(VIEWX *v, LONG y) { return v->Dst.top + y * v->Scale / 1024; }
static LONG Sl(VIEWX *v, LONG l) { return l * v->Scale / 1024; }

static PAPXFONT ObjFont(SOBJ *o, VIEWX *v)
{
    /* points to slide units (a slide is 960 units, like 960 pixels at 96 dpi), then scaled */
    LONG px = (o->Size * 4 / 3) * v->Scale / 1024;
    return OfcFontPx(o->Family, MAX(px, 6), o->Bold, o->Italic);
}

static ULONG TextColor(SOBJ *o) { return o->Color ? o->Color | 0xFF000000u : o->Role == ROLE_TITLE ? Themes[Theme].Title : Themes[Theme].Text; }

typedef struct { ULONG Start, End; BOOLEAN ParaStart; } TLINE;

/* break an object's text into lines that fit its width */
static ULONG WrapText(SOBJ *o, PAPXFONT f, LONG Width, TLINE *Out, ULONG Max)
{
    ULONG n = 0, i = 0, len = o->TextLen;
    PCSTR t = o->Text;
    for (;;) {
        ULONG pe = i;
        while (pe < len && t[pe] != '\n') pe++;
        BOOLEAN first = TRUE;
        ULONG ls = i;
        do {
            ULONG k = ls, lastSpace = 0;
            while (k < pe) {
                ULONG nx = OfcNextChar(t, k, pe);
                if (FontMeasureN(f, t + ls, nx - ls) > Width && k > ls) break;
                if (t[k] == ' ') lastSpace = k + 1;
                k = nx;
            }
            ULONG le = k < pe && lastSpace > ls ? lastSpace : k;
            if (n < Max) Out[n++] = (TLINE){ ls, le, first };
            first = FALSE;
            ls = le;
        } while (ls < pe);
        if (pe >= len) break;
        i = pe + 1;
    }
    return n;
}

static VOID DrawPicture(PSURFACE s, SOBJ *o, RECT r)
{
    LONG w = r.right - r.left, h = r.bottom - r.top;
    if (!o->Pixels || w <= 0 || h <= 0 || w > 4000 || h > 4000) { GdiFillRect(s, r, RGB(220, 220, 220)); return; }
    if (!o->Scaled || o->Scaled->Width != w || o->Scaled->Height != h) {
        if (o->Scaled) ExFreePool(o->Scaled);
        o->Scaled = ExAllocatePoolWithTag(NonPagedPool, sizeof(APXIMAGE) + (SIZE_T)w * h * 4, 'cPhS');
        if (!o->Scaled) return;
        o->Scaled->Width = w; o->Scaled->Height = h; o->Scaled->HotX = o->Scaled->HotY = 0;
        o->Scaled->Bits = (PULONG)(o->Scaled + 1);
        for (LONG y = 0; y < h; y++) {
            LONG y0 = y * o->PicH / h, y1 = MAX(y0 + 1, (y + 1) * o->PicH / h), sy = MAX(1, (y1 - y0) / 3);
            for (LONG x = 0; x < w; x++) {
                LONG x0 = x * o->PicW / w, x1 = MAX(x0 + 1, (x + 1) * o->PicW / w), sx = MAX(1, (x1 - x0) / 3);
                ULONG a = 0, rr = 0, g = 0, b = 0, n = 0;
                for (LONG yy = y0; yy < y1; yy += sy) for (LONG xx = x0; xx < x1; xx += sx) {
                    ULONG c = o->Pixels[yy * o->PicW + xx], ca = GetA(c);
                    a += ca; rr += GetR(c) * ca / 255; g += GetG(c) * ca / 255; b += GetB(c) * ca / 255; n++;
                }
                o->Scaled->Bits[y * w + x] = ARGB(a / n, rr / n, g / n, b / n);
            }
        }
    }
    GdiDrawImage(s, o->Scaled, r.left, r.top, 255);
}

static ULONG ISqrt(ULONG v)
{
    ULONG r = 0, b = 1u << 30;
    while (b > v) b >>= 2;
    while (b) { if (v >= r + b) { v -= r + b; r = (r >> 1) + b; } else r >>= 1; b >>= 2; }
    return r;
}

static VOID DrawObj(PSURFACE s, SOBJ *o, VIEWX *v, BOOLEAN Edit, BOOLEAN Placeholders)
{
    RECT r = { Sx(v, o->X), Sy(v, o->Y), Sx(v, o->X + o->W), Sy(v, o->Y + o->H) };
    ULONG fill = o->Fill ? o->Fill | 0xFF000000u : 0;
    switch (o->Kind) {
    case OBJ_RECT: GdiFillRect(s, r, fill ? fill : Themes[Theme].Accent); break;
    case OBJ_ROUND: { ULONG c = fill ? fill : Themes[Theme].Accent; GdiRoundRect(s, r, Sl(v, 18), c, c); break; }
    case OBJ_ELLIPSE: {
        ULONG c = fill ? fill : Themes[Theme].Accent;
        LONG cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2, rx = (r.right - r.left) / 2, ry = (r.bottom - r.top) / 2;
        for (LONG y = -ry; y <= ry && ry > 0; y++) {
            /* x extent of the ellipse at this row: rx * sqrt(1 - y^2/ry^2), integer square root */
            ULONG r0 = ISqrt((ULONG)(ry * ry - y * y) * 256);
            LONG sq = (LONG)((ULONG)rx * r0 / ((ULONG)ry * 16));
            GdiFillRect(s, MakeRect(cx - sq, cy + y, 2 * sq + 1, 1), c);
        }
        break;
    }
    case OBJ_PICTURE: DrawPicture(s, o, r); break;
    case OBJ_TEXT: if (fill) GdiFillRect(s, r, fill); break;
    }
    /* text: in text boxes, and on shapes too */
    if (o->Kind == OBJ_PICTURE) return;
    PAPXFONT f = ObjFont(o, v);
    BOOLEAN empty = !o->TextLen;
    if (empty && !(Edit || !Placeholders || o->Kind != OBJ_TEXT || o->Role == ROLE_NONE)) {
        PCSTR ph = o->Role == ROLE_TITLE ? "Click to add title" : o->Role == ROLE_SUBTITLE ? "Click to add subtitle" : "Click to add text";
        LONG tw = FontMeasure(f, ph);
        LONG tx = o->Align == 1 || o->Role != ROLE_BODY ? (r.left + r.right - tw) / 2 : r.left + Sl(v, 12);
        LONG ty = o->Role == ROLE_BODY ? r.top + Sl(v, 10) + f->Ascent : (r.top + r.bottom + f->Ascent - f->Descent) / 2;
        FontDraw(s, f, tx, ty, ph, ARGB(150, GetR(TextColor(o)), GetG(TextColor(o)), GetB(TextColor(o))));
        return;
    }
    static TLINE lines[128];
    LONG bulletW = o->Bullets ? Sl(v, 34) : 0, pad = Sl(v, 12);
    LONG width = r.right - r.left - 2 * pad - bulletW;
    ULONG n = WrapText(o, f, MAX(width, 10), lines, ARRAYSIZE(lines));
    LONG lh = f->LineHeight * 115 / 100, paraGap = o->Bullets ? lh / 3 : 0;
    LONG total = (LONG)n * lh;
    for (ULONG k = 1; k < n; k++) if (lines[k].ParaStart) total += paraGap;
    /* titles and shape text sit in the middle; bodies start at the top */
    LONG y = o->Role == ROLE_BODY || (o->Kind == OBJ_TEXT && o->Role == ROLE_NONE) ? r.top + pad : (r.top + r.bottom - total) / 2;
    ULONG col = TextColor(o);
    if (o->Kind != OBJ_TEXT && !o->Color) col = RGB(255, 255, 255);
    RECT clip = s->Clip;
    for (ULONG k = 0; k < n; k++) {
        if (k && lines[k].ParaStart) y += paraGap;
        LONG lw = FontMeasureN(f, o->Text + lines[k].Start, lines[k].End - lines[k].Start);
        LONG x = r.left + pad + bulletW;
        if (o->Align == 1) x += (width - lw) / 2;
        else if (o->Align == 2) x += width - lw;
        LONG base = y + f->Ascent + (lh - f->LineHeight) / 2;
        if (o->Bullets && lines[k].ParaStart && lines[k].End > lines[k].Start) {
            LONG d = MAX(3, f->Ascent / 4);
            GdiRoundRect(s, MakeRect(r.left + pad + Sl(v, 8), base - f->Ascent / 2 - d / 2 + 1, d, d), d / 2, Themes[Theme].Accent, Themes[Theme].Accent);
        }
        FontDrawN(s, f, x, base, o->Text + lines[k].Start, lines[k].End - lines[k].Start, col);
        /* the caret */
        if (Edit && CaretOn && TCaret >= lines[k].Start && (TCaret < lines[k].End || (TCaret == lines[k].End && (k + 1 == n || lines[k + 1].ParaStart)))) {
            LONG cx = x + FontMeasureN(f, o->Text + lines[k].Start, TCaret - lines[k].Start);
            GdiFillRect(s, MakeRect(cx, base - f->Ascent, 2, f->Ascent + f->Descent), col);
        }
        y += lh;
    }
    if (Edit && CaretOn && !n) {
        LONG x = o->Align == 1 ? (r.left + r.right) / 2 : r.left + pad + bulletW;
        GdiFillRect(s, MakeRect(x, (o->Role == ROLE_BODY ? r.top + pad : (r.top + r.bottom - lh) / 2), 2, lh), col);
    }
    GdiSetClip(s, &clip);
}

static VOID DrawSlide(PSURFACE s, SLIDE *sl, RECT Dst, BOOLEAN Editing, BOOLEAN Placeholders)
{
    VIEWX v = { Dst, (Dst.right - Dst.left) * 1024 / SW };
    RECT clip = s->Clip, c;
    if (!IntersectRect(&c, &clip, &Dst)) return;
    GdiSetClip(s, &c);
    const THEME *t = &Themes[Theme];
    GdiGradientRect(s, Dst, t->Top, t->Bottom);
    if (t->Band) {
        GdiFillRect(s, MakeRect(Dst.left, Dst.bottom - Sl(&v, 14), Dst.right - Dst.left, Sl(&v, 14)), t->Accent);
        if (sl->Layout != LAY_TITLE && sl->Layout != LAY_SECTION && sl->Layout != LAY_BLANK)
            GdiFillRect(s, MakeRect(Sx(&v, 60), Sy(&v, 134), Sl(&v, 120), MAX(2, Sl(&v, 4))), t->Accent);
    } else if (sl->Layout == LAY_TITLE || sl->Layout == LAY_SECTION) {
        GdiFillRect(s, MakeRect(Sx(&v, 380), Sy(&v, 296), Sl(&v, 200), MAX(2, Sl(&v, 4))), t->Accent);
    }
    for (ULONG i = 0; i < sl->Count; i++) DrawObj(s, sl->Obj[i], &v, Editing && (int)i == Sel && EditingText, Placeholders);
    GdiSetClip(s, &clip);
}

/* ------------------------------------------------------------ geometry of the editing view */
static RECT Stage(VOID) { RECT c = OfcContentRect(&Bar, ShClientRect(&Win)); c.left += THUMBS_W; return c; }
static RECT SlideRect(VOID)
{
    RECT st = Stage();
    LONG aw = st.right - st.left - 48, ah = st.bottom - st.top - 48;
    LONG w = aw, h = aw * SH / SW;
    if (h > ah) { h = ah; w = ah * SW / SH; }
    return MakeRect(st.left + (st.right - st.left - w) / 2, st.top + (st.bottom - st.top - h) / 2, w, h);
}
static VIEWX EditView(VOID) { RECT r = SlideRect(); VIEWX v = { r, (r.right - r.left) * 1024 / SW }; return v; }
#define THUMB_W 136
#define THUMB_H 77
static RECT ThumbRect(ULONG i)
{
    RECT c = OfcContentRect(&Bar, ShClientRect(&Win));
    return MakeRect(c.left + 26, c.top + 10 + ((LONG)i - ThumbScroll) * (THUMB_H + 16), THUMB_W, THUMB_H);
}

static RECT ObjScreen(SOBJ *o) { VIEWX v = EditView(); return (RECT){ Sx(&v, o->X), Sy(&v, o->Y), Sx(&v, o->X + o->W), Sy(&v, o->Y + o->H) }; }

/* ------------------------------------------------------------ saving and loading */
static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static VOID Base64(OFC_BUF *b, PUCHAR d, ULONG n)
{
    CHAR q[4];
    for (ULONG i = 0; i < n; i += 3) {
        ULONG v = (ULONG)d[i] << 16 | (i + 1 < n ? (ULONG)d[i + 1] << 8 : 0) | (i + 2 < n ? d[i + 2] : 0);
        q[0] = B64[v >> 18]; q[1] = B64[(v >> 12) & 63];
        q[2] = i + 1 < n ? B64[(v >> 6) & 63] : '='; q[3] = i + 2 < n ? B64[v & 63] : '=';
        OfcPut(b, q, 4);
    }
}

static ULONG Unbase64(PCSTR s, PUCHAR o, ULONG max)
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

static VOID Escape(OFC_BUF *B, PCSTR s, ULONG n)
{
    for (ULONG i = 0; i < n; i++) {
        if (s[i] == '\\') OfcPuts(B, "\\\\");
        else if (s[i] == '\n') OfcPuts(B, "\\n");
        else if (s[i] == '\t') OfcPuts(B, "\\t");
        else if (s[i] != '\r') OfcPut(B, s + i, 1);
    }
}

static VOID Serialize(OFC_BUF *B, BOOLEAN WithPictures)
{
    OfcPrintf(B, "APEXSHOW 1\r\ntheme %d\r\n", Theme);
    for (ULONG i = 0; i < SlideCount; i++) {
        SLIDE *sl = Slides[i];
        OfcPrintf(B, "slide %u\r\n", sl->Layout);
        for (ULONG k = 0; k < sl->Count; k++) {
            SOBJ *o = sl->Obj[k];
            OfcPrintf(B, "obj %u %u %ld %ld %ld %ld %u %u %u %u %u %u %x %x %x", o->Kind, o->Role, o->X, o->Y, o->W, o->H, o->Size,
                      o->Bold, o->Italic, o->Bullets, o->Align, o->Family, o->Color, o->Fill, o->Line);
            if (o->Kind == OBJ_PICTURE) {
                OfcPrintf(B, " %u\t", WithPictures ? o->DataLen : 0);
                if (WithPictures && o->Data) Base64(B, o->Data, o->DataLen);
                else if (o->Data) OfcPrintf(B, "@%p", o);     /* undo keeps the picture in memory */
            } else {
                OfcPuts(B, " 0\t");
                Escape(B, o->Text, o->TextLen);
            }
            OfcPuts(B, "\r\n");
        }
    }
}

static LONG Num(PCSTR *s) { LONG v = 0; BOOLEAN neg = FALSE; while (**s == ' ') (*s)++; if (**s == '-') { neg = TRUE; (*s)++; } while (isdigit_(**s)) v = v * 10 + (*(*s)++ - '0'); return neg ? -v : v; }
static LONG Clamped(LONG v, LONG lo, LONG hi) { return v < lo ? lo : v > hi ? hi : v; }
static ULONG HexNum(PCSTR *s) { ULONG v = 0; while (**s == ' ') (*s)++; while (isdigit_(**s) || ((**s | 32) >= 'a' && (**s | 32) <= 'f')) { v = v * 16 + (ULONG)(isdigit_(**s) ? **s - '0' : (**s | 32) - 'a' + 10); (*s)++; } return v; }

/* pictures that undo kept in memory, found again by address */
static SOBJ *KeptPics[256];
static ULONG KeptCount;

static BOOLEAN Deserialize(PCHAR t)
{
    if (strncmp(t, "APEXSHOW", 8)) return FALSE;
    FreeAll();
    SLIDE *sl = NULL;
    for (PCHAR line = t; line && *line;) {
        PCHAR next = strchr(line, '\n');
        if (next) *next++ = 0;
        PCSTR p = line;
        if (!strncmp(p, "theme ", 6)) { p += 6; Theme = (int)Clamped(Num(&p), 0, THEME_COUNT - 1); }
        else if (!strncmp(p, "slide ", 6) && SlideCount < MAX_SLIDES) {
            p += 6;
            sl = ExAllocatePoolZero(NonPagedPool, sizeof(SLIDE), 'dlSS');
            if (sl) { sl->Layout = (UCHAR)Clamped(Num(&p), 0, LAY_COUNT - 1); Slides[SlideCount++] = sl; }
        } else if (!strncmp(p, "obj ", 4) && sl && sl->Count < MAX_OBJS) {
            p += 4;
            SOBJ *o = ExAllocatePoolZero(NonPagedPool, sizeof(SOBJ), 'jbOS');
            if (!o) break;
            o->Kind = (UCHAR)Num(&p); o->Role = (UCHAR)Num(&p);
            o->X = Num(&p); o->Y = Num(&p); o->W = Clamped(Num(&p), 8, 4000); o->H = Clamped(Num(&p), 8, 4000);
            o->Size = (UCHAR)Clamped(Num(&p), 6, 96); o->Bold = (BOOLEAN)Num(&p); o->Italic = (BOOLEAN)Num(&p); o->Bullets = (BOOLEAN)Num(&p);
            o->Align = (UCHAR)Num(&p); o->Family = (UCHAR)Num(&p); o->Color = HexNum(&p); o->Fill = HexNum(&p); o->Line = HexNum(&p);
            ULONG dataLen = (ULONG)Num(&p);
            PCSTR tab = strchr(p, '\t');
            PCSTR v = tab ? tab + 1 : "";
            if (o->Kind == OBJ_PICTURE) {
                if (v[0] == '@') {
                    /* from undo: share the picture of the object that had it */
                    ULONG_PTR addr = 0;
                    for (PCSTR q = v + 1; isdigit_(*q) || ((*q | 32) >= 'a' && (*q | 32) <= 'f'); q++)
                        addr = addr * 16 + (ULONG_PTR)(isdigit_(*q) ? *q - '0' : (*q | 32) - 'a' + 10);
                    for (ULONG k = 0; k < KeptCount; k++) if ((ULONG_PTR)KeptPics[k] == addr && KeptPics[k]->Data) {
                        o->Data = ExAllocatePoolWithTag(NonPagedPool, KeptPics[k]->DataLen, 'cPhS');
                        if (o->Data) { memcpy(o->Data, KeptPics[k]->Data, KeptPics[k]->DataLen); o->DataLen = KeptPics[k]->DataLen; }
                    }
                } else if (dataLen && dataLen < (16u << 20)) {
                    o->Data = ExAllocatePoolWithTag(NonPagedPool, dataLen, 'cPhS');
                    if (o->Data) o->DataLen = Unbase64(v, o->Data, dataLen);
                }
                LoadPicture(o);
                SetText(o, "", 0);
            } else {
                CHAR buf[4096];
                ULONG n = 0;
                for (PCSTR q = v; *q && *q != '\r' && n < sizeof(buf) - 1; q++) {
                    if (*q == '\\' && q[1]) { q++; buf[n++] = *q == 'n' ? '\n' : *q == 't' ? '\t' : *q; }
                    else buf[n++] = *q;
                }
                SetText(o, buf, n);
            }
            sl->Obj[sl->Count++] = o;
        }
        line = next;
    }
    if (!SlideCount) { Slides[0] = NewSlide(LAY_TITLE); SlideCount = 1; }
    return TRUE;
}

/* ------------------------------------------------------------ undo (snapshots without the picture data) */
#define UNDOS 30
static PCHAR Undo[UNDOS], Redo[UNDOS];
static ULONG UndoCount, RedoCount;
static SOBJ *Graveyard[256];                /* deleted pictures stay here so undo can bring them back */
static ULONG GraveCount;

static VOID KeepPictures(VOID)
{
    KeptCount = 0;
    for (ULONG i = 0; i < SlideCount; i++)
        for (ULONG k = 0; k < Slides[i]->Count; k++)
            if (Slides[i]->Obj[k]->Kind == OBJ_PICTURE && KeptCount < ARRAYSIZE(KeptPics)) KeptPics[KeptCount++] = Slides[i]->Obj[k];
    for (ULONG g = 0; g < GraveCount && KeptCount < ARRAYSIZE(KeptPics); g++) KeptPics[KeptCount++] = Graveyard[g];
}

static PCHAR Snapshot(VOID)
{
    OFC_BUF b = { 0 };
    Serialize(&b, FALSE);
    if (b.Failed) { OfcBufFree(&b); return NULL; }
    return b.Data;
}

static VOID PushUndo(VOID)
{
    PCHAR s = Snapshot();
    if (!s) return;
    if (UndoCount == UNDOS) { ExFreePool(Undo[0]); memmove(&Undo[0], &Undo[1], sizeof(PCHAR) * (UNDOS - 1)); UndoCount--; }
    Undo[UndoCount++] = s;
    while (RedoCount) ExFreePool(Redo[--RedoCount]);
}

/* the old objects (and their pictures) must outlive the restore, so they're freed after it */
static VOID RestoreFrom(PCHAR s)
{
    SLIDE *old[MAX_SLIDES];
    ULONG oldCount = SlideCount;
    memcpy(old, Slides, sizeof(SLIDE *) * oldCount);
    KeepPictures();
    SlideCount = 0;
    ULONG keepCur = Cur;
    Deserialize(s);
    for (ULONG i = 0; i < oldCount; i++) {
        /* pictures may be wanted by a later undo: park them */
        for (ULONG k = 0; k < old[i]->Count; k++) {
            SOBJ *o = old[i]->Obj[k];
            if (o->Kind == OBJ_PICTURE && GraveCount < ARRAYSIZE(Graveyard)) { Graveyard[GraveCount++] = o; old[i]->Obj[k] = NULL; }
        }
        for (ULONG k = 0; k < old[i]->Count; k++) if (old[i]->Obj[k]) FreeObj(old[i]->Obj[k]);
        InvalidateThumb(old[i]);
        ExFreePool(old[i]);
    }
    Cur = MIN(keepCur, SlideCount - 1);
    Sel = -1;
    EditingText = FALSE;
}

static VOID DoUndo(BOOLEAN IsRedo)
{
    PCHAR *from = IsRedo ? Redo : Undo, *to = IsRedo ? Undo : Redo;
    ULONG *fc = IsRedo ? &RedoCount : &UndoCount, *tc = IsRedo ? &UndoCount : &RedoCount;
    if (!*fc) return;
    PCHAR now = Snapshot();
    if (now) { if (*tc == UNDOS) ExFreePool(now); else to[(*tc)++] = now; }
    PCHAR s = from[--*fc];
    RestoreFrom(s);
    ExFreePool(s);
    Modified = TRUE;
}

static VOID ClearUndo(VOID)
{
    while (UndoCount) ExFreePool(Undo[--UndoCount]);
    while (RedoCount) ExFreePool(Redo[--RedoCount]);
    for (ULONG g = 0; g < GraveCount; g++) FreeObj(Graveyard[g]);
    GraveCount = 0;
}

/* ------------------------------------------------------------ editing */
static SLIDE *CurSlide(VOID) { return Slides[Cur]; }
static SOBJ *SelObj(VOID) { return Sel >= 0 && (ULONG)Sel < CurSlide()->Count ? CurSlide()->Obj[Sel] : NULL; }

static VOID Changed(VOID)
{
    Modified = TRUE;
    InvalidateThumb(CurSlide());
    ShInvalidateWindow(&Win);
}

static VOID GoSlide(ULONG i)
{
    if (i >= SlideCount) return;
    Cur = i;
    Sel = -1;
    EditingText = FALSE;
    RECT c = OfcContentRect(&Bar, ShClientRect(&Win));
    LONG visible = (c.bottom - c.top - 10) / (THUMB_H + 16);
    if ((LONG)Cur < ThumbScroll) ThumbScroll = (int)Cur;
    if ((LONG)Cur >= ThumbScroll + visible) ThumbScroll = (int)Cur - (int)visible + 1;
    ShInvalidateWindow(&Win);
}

static VOID InsertSlide(UCHAR Layout)
{
    if (SlideCount >= MAX_SLIDES) return;
    PushUndo();
    SLIDE *s = NewSlide(Layout);
    if (!s) return;
    ULONG at = SlideCount ? Cur + 1 : 0;
    memmove(&Slides[at + 1], &Slides[at], sizeof(SLIDE *) * (SlideCount - at));
    Slides[at] = s;
    SlideCount++;
    GoSlide(at);
    Modified = TRUE;
}

static VOID DeleteSlide(VOID)
{
    PushUndo();
    if (SlideCount == 1) { FreeSlide(Slides[0]); Slides[0] = NewSlide(LAY_TITLE); }
    else {
        FreeSlide(Slides[Cur]);
        memmove(&Slides[Cur], &Slides[Cur + 1], sizeof(SLIDE *) * (SlideCount - Cur - 1));
        SlideCount--;
    }
    GoSlide(MIN(Cur, SlideCount - 1));
    Modified = TRUE;
}

static VOID MoveSlide(int d)
{
    LONG to = (LONG)Cur + d;
    if (to < 0 || to >= (LONG)SlideCount) return;
    PushUndo();
    SLIDE *t = Slides[Cur]; Slides[Cur] = Slides[to]; Slides[to] = t;
    GoSlide((ULONG)to);
    Modified = TRUE;
}

static VOID AddObject(UCHAR Kind)
{
    PushUndo();
    SOBJ *o = NULL;
    if (Kind == OBJ_TEXT) { o = NewObj(CurSlide(), OBJ_TEXT, ROLE_NONE, 300, 220, 360, 90); if (o) { o->Bullets = FALSE; o->Size = 24; } }
    else o = NewObj(CurSlide(), Kind, ROLE_NONE, 380, 190, 200, 160);
    if (!o) return;
    Sel = (int)CurSlide()->Count - 1;
    EditingText = Kind == OBJ_TEXT;
    TCaret = 0;
    if (Kind != OBJ_TEXT) { o->Size = 20; o->Align = 1; o->Bullets = FALSE; }
    Changed();
}

static VOID PictureDone(PVOID Ctx, PCWSTR File)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (!File) return;
    PVOID d;
    ULONG n;
    if (!NT_SUCCESS(IoReadWholeFile(File, &d, &n))) { ShErrorBox(&Win, "Apex Show", "The picture can't be read."); return; }
    PushUndo();
    SOBJ *o = NewObj(CurSlide(), OBJ_PICTURE, ROLE_NONE, 0, 0, 10, 10);
    if (!o) { ExFreePool(d); return; }
    o->Data = d;
    o->DataLen = n;
    if (!LoadPicture(o)) {
        CurSlide()->Count--;
        FreeObj(o);
        ShErrorBox(&Win, "Apex Show", "Apex Show can't read that picture. It reads PNG, JPEG, GIF and BMP.");
        return;
    }
    /* fit it on the slide */
    LONG w = o->PicW, h = o->PicH;
    if (w > 720) { h = h * 720 / w; w = 720; }
    if (h > 420) { w = w * 420 / h; h = 420; }
    o->W = MAX(w, 16); o->H = MAX(h, 16);
    o->X = (SW - o->W) / 2; o->Y = (SH - o->H) / 2 + 30;
    Sel = (int)CurSlide()->Count - 1;
    EditingText = FALSE;
    Changed();
}

static VOID DeleteObject(VOID)
{
    SOBJ *o = SelObj();
    if (!o) return;
    PushUndo();
    SLIDE *s = CurSlide();
    if (o->Kind == OBJ_PICTURE && GraveCount < ARRAYSIZE(Graveyard)) Graveyard[GraveCount++] = o; else FreeObj(o);
    memmove(&s->Obj[Sel], &s->Obj[Sel + 1], sizeof(SOBJ *) * (s->Count - Sel - 1));
    s->Count--;
    Sel = -1;
    EditingText = FALSE;
    Changed();
}

static VOID TextInsert(PCSTR t, ULONG n)
{
    SOBJ *o = SelObj();
    if (!o || o->Kind == OBJ_PICTURE) return;
    CHAR buf[4096];
    if (o->TextLen + n >= sizeof(buf)) return;
    memcpy(buf, o->Text, TCaret);
    memcpy(buf + TCaret, t, n);
    memcpy(buf + TCaret + n, o->Text + TCaret, o->TextLen - TCaret);
    SetText(o, buf, o->TextLen + n);
    TCaret += n;
    Changed();
}

static VOID TextDelete(ULONG s, ULONG e)
{
    SOBJ *o = SelObj();
    if (!o || e <= s || e > o->TextLen) return;
    memmove(o->Text + s, o->Text + e, o->TextLen - e + 1);
    o->TextLen -= e - s;
    TCaret = s;
    Changed();
}

/* formatting the selected object (all of its text) */
typedef VOID (*OBJ_FN)(SOBJ *o, ULONG a);
static VOID ForObj(OBJ_FN Fn, ULONG a)
{
    SOBJ *o = SelObj();
    if (!o) { strcpy(Status, "Select a text box or shape first."); ShInvalidateWindow(&Win); return; }
    PushUndo();
    Fn(o, a);
    Changed();
}
static VOID FnBold(SOBJ *o, ULONG a) { UNREFERENCED_PARAMETER(a); o->Bold = !o->Bold; }
static VOID FnItalic(SOBJ *o, ULONG a) { UNREFERENCED_PARAMETER(a); o->Italic = !o->Italic; }
static VOID FnAlign(SOBJ *o, ULONG a) { o->Align = (UCHAR)a; }
static VOID FnBullets(SOBJ *o, ULONG a) { UNREFERENCED_PARAMETER(a); o->Bullets = !o->Bullets; }
static VOID FnColor(SOBJ *o, ULONG a) { o->Color = a; }
static VOID FnFill(SOBJ *o, ULONG a) { o->Fill = a; }
static VOID FnSize(SOBJ *o, ULONG a) { o->Size = (UCHAR)a; }
static VOID FnFamily(SOBJ *o, ULONG a) { o->Family = (UCHAR)a; }
static VOID FnGrow(SOBJ *o, ULONG a)
{
    static const UCHAR sizes[] = { 10, 12, 14, 16, 18, 20, 24, 28, 32, 36, 40, 48, 54, 60, 72 };
    ULONG i = 0;
    while (i < ARRAYSIZE(sizes) && sizes[i] < o->Size) i++;
    if (a) { if (i < ARRAYSIZE(sizes) && sizes[i] == o->Size) i++; o->Size = sizes[MIN(i, ARRAYSIZE(sizes) - 1)]; }
    else o->Size = sizes[i ? i - 1 : 0];
}

static VOID SetTheme(int t)
{
    PushUndo();
    Theme = t;
    for (ULONG i = 0; i < SlideCount; i++) {
        for (ULONG k = 0; k < Slides[i]->Count; k++) {
            SOBJ *o = Slides[i]->Obj[k];
            if (o->Kind == OBJ_TEXT && o->Role != ROLE_NONE) o->Family = o->Role == ROLE_TITLE ? Themes[t].TitleFamily : Themes[t].BodyFamily;
        }
        InvalidateThumb(Slides[i]);
    }
    Modified = TRUE;
    ShInvalidateWindow(&Win);
}

/* ------------------------------------------------------------ files */
static VOID SetTitle(VOID)
{
    OfcTitle(&Win, &Bar, TitleBuf, sizeof(TitleBuf), Modified);
    ShInvalidateTaskbar();
}

static VOID NewPresentation(VOID)
{
    FreeAll();
    ClearUndo();
    Theme = 0;
    Slides[0] = NewSlide(LAY_TITLE);
    SlideCount = Slides[0] ? 1 : 0;
    Modified = FALSE;
    Path[0] = 0;
    static ULONG presNo;
    _snprintf(DocName, sizeof(DocName), "Presentation%lu", ++presNo);
    ThumbScroll = 0;
    SetTitle();
}

static BOOLEAN LoadFile(PCWSTR File)
{
    PVOID data;
    ULONG size;
    NTSTATUS st = IoReadWholeFile(File, &data, &size);
    PCHAR t = NT_SUCCESS(st) ? ExAllocatePoolWithTag(NonPagedPool, size + 1, 'eliF') : NULL;
    BOOLEAN ok = FALSE;
    if (t) {
        memcpy(t, data, size);
        t[size] = 0;
        ClearUndo();
        KeptCount = 0;
        ok = Deserialize(t);
        ExFreePool(t);
    }
    if (NT_SUCCESS(st)) ExFreePool(data);
    if (!ok) {
        CHAR m[300], n[160];
        OfcLeafUtf8(File, n, sizeof(n));
        _snprintf(m, sizeof(m), "%s\n\nApex Show can't open this file. It opens Apex Show presentations (.ashow).", n);
        ShErrorBox(&Win, "Apex Show", m);
        if (!SlideCount) NewPresentation();
        return FALSE;
    }
    wcsncpy(Path, File, 259);
    OfcLeafUtf8(File, DocName, sizeof(DocName));
    OfcAddRecent(&Bar, File);
    Cur = 0;
    ThumbScroll = 0;
    Modified = FALSE;
    SetTitle();
    ShInvalidateWindow(&Win);
    return TRUE;
}

static BOOLEAN SaveTo(PCWSTR File)
{
    OFC_BUF b = { 0 };
    Serialize(&b, TRUE);
    NTSTATUS st = b.Failed ? STATUS_INSUFFICIENT_RESOURCES : IoWriteWholeFile(File, b.Data, b.Len);
    OfcBufFree(&b);
    if (!NT_SUCCESS(st)) {
        CHAR m[300], why[96];
        ShStatusText(st, why, sizeof(why));
        _snprintf(m, sizeof(m), "The presentation couldn't be saved.\n\n%s", why);
        ShErrorBox(&Win, "Apex Show", m);
        return FALSE;
    }
    wcsncpy(Path, File, 259);
    OfcLeafUtf8(File, DocName, sizeof(DocName));
    OfcAddRecent(&Bar, File);
    Modified = FALSE;
    SetTitle();
    ShFilesChanged();
    _snprintf(Status, sizeof(Status), "Saved %s", DocName);
    return TRUE;
}

static VOID PngDone(PVOID Ctx, PCWSTR File)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (!File) return;
    PSURFACE s = GdiCreateSurface(SW, SH);
    if (!s) return;
    GdiSetClip(s, NULL);
    DrawSlide(s, CurSlide(), MakeRect(0, 0, SW, SH), FALSE, FALSE);
    NTSTATUS st = ShSavePicture(File, s);
    GdiFreeSurface(s);
    if (NT_SUCCESS(st)) { _snprintf(Status, sizeof(Status), "Saved slide %u as a picture", Cur + 1); ShFilesChanged(); }
    else ShErrorBox(&Win, "Apex Show", "The picture couldn't be saved.");
    ShInvalidateWindow(&Win);
}

enum { AFTER_NOTHING, AFTER_CLOSE, AFTER_NEW, AFTER_OPEN, AFTER_OPENFILE };
static int After;
static WCHAR AfterFile[260];
static VOID OpenDone(PVOID Ctx, PCWSTR File) { UNREFERENCED_PARAMETER(Ctx); if (File) LoadFile(File); }
static VOID RunAfter(VOID)
{
    int a = After;
    After = AFTER_NOTHING;
    switch (a) {
    case AFTER_CLOSE: Modified = FALSE; ShCloseWindow(&Win); NewPresentation(); break;
    case AFTER_NEW:
        NewPresentation();
        if (NewTemplate > 0) {
            /* a theme's starter: title, then a content slide */
            SetTheme((int)NewTemplate - 1);
            InsertSlide(LAY_CONTENT);
            GoSlide(0);
            _snprintf(DocName, sizeof(DocName), "%s", Templates[NewTemplate]);
            Modified = FALSE;
            SetTitle();
        }
        NewTemplate = -1;
        ShInvalidateWindow(&Win);
        break;
    case AFTER_OPEN: { WCHAR f[260]; OfcDocumentsFolder(f, ARRAYSIZE(f)); ShFileDialogEx(&Win, FALSE, "Open", f, NULL, L".ashow", "Apex Show presentations (.ashow)", OpenDone, NULL); break; }
    case AFTER_OPENFILE: LoadFile(AfterFile); break;
    }
}
static VOID SaveAsDone(PVOID Ctx, PCWSTR File) { UNREFERENCED_PARAMETER(Ctx); if (!File) { After = AFTER_NOTHING; return; } if (SaveTo(File)) RunAfter(); ShInvalidateWindow(&Win); }
static VOID SaveAs(VOID)
{
    WCHAR f[260], name[140];
    OfcDocumentsFolder(f, ARRAYSIZE(f));
    if (Path[0]) { wcscpy(f, Path); PWCHAR s = wcsrchr(f, L'\\'); if (s) *s = 0; }
    RtlAnsiToUnicode(name, ARRAYSIZE(name), DocName);
    if (!OfcHasExt(name, L".ashow")) wcscat(name, L".ashow");
    ShFileDialogEx(&Win, TRUE, "Save As", f, name, L".ashow", "Apex Show presentation (.ashow), pictures included", SaveAsDone, NULL);
}
static VOID Save(VOID) { if (Path[0]) { if (SaveTo(Path)) RunAfter(); ShInvalidateWindow(&Win); } else SaveAs(); }
static VOID AskDone(int Choice) { if (Choice == 0) Save(); else if (Choice == 1) RunAfter(); else After = AFTER_NOTHING; }
static VOID Then(int What) { After = What; if (Modified) OfcAskSave(&Win, "Apex Show", DocName, AskDone); else RunAfter(); }

/* ------------------------------------------------------------ the slide show */
static PSURFACE RenderFull(ULONG i)
{
    LONG W = Apxw.Width, H = Apxw.Height;
    PSURFACE s = GdiCreateSurface(W, H);
    if (!s) return NULL;
    GdiSetClip(s, NULL);
    GdiFillRect(s, MakeRect(0, 0, W, H), RGB(0, 0, 0));
    LONG w = W, h = W * SH / SW;
    if (h > H) { h = H; w = H * SW / SH; }
    RECT d = MakeRect((W - w) / 2, (H - h) / 2, w, h);
    if (i < SlideCount) DrawSlide(s, Slides[i], d, FALSE, FALSE);
    else {
        PCSTR t = "End of slide show. Click to exit.";
        FontDraw(s, Apxw.FontUi, (W - FontMeasure(Apxw.FontUi, t)) / 2, 40, t, RGB(200, 200, 200));
    }
    return s;
}

static VOID FreeShow(VOID)
{
    if (FadeFrom) { GdiFreeSurface(FadeFrom); FadeFrom = NULL; }
    if (FadeTo) { GdiFreeSurface(FadeTo); FadeTo = NULL; }
    if (FadeOut) { GdiFreeSurface(FadeOut); FadeOut = NULL; }
}

static VOID ShowGo(LONG i)
{
    if (i < 0) return;
    if ((ULONG)i > SlideCount) return;
    PSURFACE next = RenderFull((ULONG)i);
    if (!next) return;
    if (FadeFrom) GdiFreeSurface(FadeFrom);
    FadeFrom = FadeTo;
    FadeTo = next;
    ShowSlide = (ULONG)i;
    ShowEnd = (ULONG)i >= SlideCount;
    FadeStart = ShTicks();
    if (!FadeOut) FadeOut = GdiCreateSurface(Apxw.Width, Apxw.Height);
    ShWantFrames();
    ShInvalidate(MakeRect(0, 0, Apxw.Width, Apxw.Height));
}

static VOID StartShow(ULONG From)
{
    EditingText = FALSE;
    Showing = TRUE;
    FreeShow();
    ShSetFullScreen(&Win, TRUE);
    ShowGo((LONG)From);
}

static VOID StopShow(VOID)
{
    Showing = FALSE;
    ShSetFullScreen(&Win, FALSE);
    FreeShow();
    if (ShowSlide < SlideCount) GoSlide(ShowSlide);
    ShInvalidateWindow(&Win);
}

static VOID PaintShow(PSURFACE s)
{
    if (!FadeTo) return;
    ULONG t = (ULONG)MIN(ShTicks() - FadeStart, 400ULL);
    if (FadeFrom && t < 400 && FadeOut) {
        GdiCrossfade(FadeOut, FadeFrom, FadeTo, t * 256 / 400);
        GdiBlit(s, 0, 0, FadeOut);
    } else GdiBlit(s, 0, 0, FadeTo);
}

/* ------------------------------------------------------------ toolbar */
static CHAR SizeText[8];
static VOID GetState(int Id, OFC_STATE *s)
{
    SOBJ *o = SelObj();
    switch (Id) {
    case ID_BOLD: s->Checked = o && o->Bold; s->Disabled = !o; break;
    case ID_ITALIC: s->Checked = o && o->Italic; s->Disabled = !o; break;
    case ID_ALEFT: s->Checked = o && o->Align == 0; s->Disabled = !o; break;
    case ID_ACENTER: s->Checked = o && o->Align == 1; s->Disabled = !o; break;
    case ID_ARIGHT: s->Checked = o && o->Align == 2; s->Disabled = !o; break;
    case ID_BULLETS: s->Checked = o && o->Bullets; s->Disabled = !o; break;
    case ID_SIZE: _snprintf(SizeText, sizeof(SizeText), "%u", o ? o->Size : 24); s->Text = SizeText; s->Disabled = !o; break;
    case ID_GROW: case ID_SHRINK: s->Disabled = !o; break;
    case ID_COLOR: s->Color = o ? TextColor(o) : Themes[Theme].Text; s->Disabled = !o; break;
    case ID_FILL: s->Color = o && o->Fill ? o->Fill : Themes[Theme].Accent; s->Disabled = !o; break;
    case ID_UNDO: s->Disabled = !UndoCount; break;
    case ID_REDO: s->Disabled = !RedoCount; break;
    case ID_UP: s->Disabled = !Cur; break;
    case ID_DOWN: s->Disabled = Cur + 1 >= SlideCount; break;
    case ID_FONT: s->Text = o ? OfcFamilies[MIN(o->Family, DF_COUNT - 1)].Name : OfcFamilies[Themes[Theme].BodyFamily].Name; s->Disabled = !o; break;
    case ID_FRONT: case ID_BACK: s->Disabled = !o; break;
    case ID_THEMES: s->Count = THEME_COUNT; s->Selected = Theme; s->TileW = 70; s->TileH = 60; break;
    }
}
static VOID DrawTile(int Id, LONG Index, PSURFACE s, RECT r, BOOLEAN Hot)
{
    UNREFERENCED_PARAMETER(Id); UNREFERENCED_PARAMETER(Hot);
    if (Index < 0 || Index >= THEME_COUNT) return;
    const THEME *t = &Themes[Index];
    RECT sl = MakeRect(r.left + 1, r.top + 2, r.right - r.left - 2, (r.right - r.left - 2) * 9 / 16);
    GdiGradientRect(s, sl, t->Top | 0xFF000000u, t->Bottom | 0xFF000000u);
    if (t->Band) GdiFillRect(s, MakeRect(sl.left, sl.top, sl.right - sl.left, 4), t->Accent | 0xFF000000u);
    FontDraw(s, OfcFontPx(t->TitleFamily, 15, FALSE, FALSE), sl.left + 5, sl.top + 22, "Aa", t->Title | 0xFF000000u);
    GdiFillRect(s, MakeRect(sl.left + 30, sl.top + 14, 22, 3), t->Accent | 0xFF000000u);
    GdiFillRect(s, MakeRect(sl.left + 30, sl.top + 20, 16, 2), t->Text | 0xFF000000u);
    GdiRoundFrame(s, sl, 0, RGB(160, 166, 176));
    FontDrawFit(s, Apxw.FontSmall, r.left + 2, r.bottom - 2, t->Name, RGB(60, 60, 60), r.right - r.left - 4);
}
static CHAR InfoBuf[300];
static PCSTR Info(VOID)
{
    CHAR where[260] = "Not saved yet";
    if (Path[0]) ShUtf16ToUtf8(where, sizeof(where), Path, (ULONG)wcslen(Path));
    _snprintf(InfoBuf, sizeof(InfoBuf), "Location\t%s\nSlides\t%lu\nTheme\t%s\nSize\tWidescreen (16:9)\nStatus\t%s", where, SlideCount, Themes[Theme].Name,
              !Path[0] ? "Not saved yet" : Modified ? "Changed since it was last saved" : "Saved");
    return InfoBuf;
}
static OFC_BAR Bar = { &App, Tabs, ARRAYSIZE(Tabs), GetState, DrawTile, Qat, ARRAYSIZE(Qat), DocName, Info };

/* ------------------------------------------------------------ painting */
/* thumbnails are drawn full size and shrunk, so text keeps its proportions */
static PSURFACE MakeThumb(SLIDE *sl)
{
    PSURFACE t = GdiCreateSurface(THUMB_W, THUMB_H), big = GdiCreateSurface(SW, SH);
    if (!t || !big) { if (big) GdiFreeSurface(big); if (t) { GdiSetClip(t, NULL); DrawSlide(t, sl, MakeRect(0, 0, THUMB_W, THUMB_H), FALSE, FALSE); } return t; }
    GdiSetClip(big, NULL);
    DrawSlide(big, sl, MakeRect(0, 0, SW, SH), FALSE, FALSE);
    for (LONG y = 0; y < THUMB_H; y++) {
        LONG y0 = y * SH / THUMB_H, y1 = (y + 1) * SH / THUMB_H;
        for (LONG x = 0; x < THUMB_W; x++) {
            LONG x0 = x * SW / THUMB_W, x1 = (x + 1) * SW / THUMB_W;
            ULONG r = 0, g = 0, b = 0, n = 0;
            for (LONG yy = y0; yy < y1; yy++) {
                PULONG p = big->Bits + yy * big->Stride;
                for (LONG xx = x0; xx < x1; xx++) { r += GetR(p[xx]); g += GetG(p[xx]); b += GetB(p[xx]); n++; }
            }
            t->Bits[y * t->Stride + x] = RGB(r / n, g / n, b / n);
        }
    }
    GdiFreeSurface(big);
    return t;
}

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    if (Showing) { PaintShow(s); return; }
    RECT clip = s->Clip, cc = OfcContentRect(&Bar, c), x;
    /* the thumbnails */
    RECT tp = { cc.left, cc.top, cc.left + THUMBS_W, cc.bottom };
    if (IntersectRect(&x, &clip, &tp)) {
        GdiSetClip(s, &x);
        GdiFillRect(s, tp, RGB(236, 237, 240));
        GdiFillRect(s, MakeRect(tp.right - 1, tp.top, 1, tp.bottom - tp.top), RGB(210, 212, 218));
        for (ULONG i = 0; i < SlideCount; i++) {
            RECT r = ThumbRect(i);
            if (r.bottom < tp.top || r.top > tp.bottom) continue;
            CHAR n[8];
            _snprintf(n, sizeof(n), "%u", i + 1);
            FontDraw(s, Apxw.FontSmall, r.left - 18, r.top + 14, n, RGB(90, 90, 90));
            if (i == Cur) GdiRoundRect(s, InflateRectR(r, 4), 3, App.Accent, App.Accent);
            else if (w->Hot == EL_THUMB + (int)i) GdiRoundRect(s, InflateRectR(r, 3), 3, RGB(240, 180, 150), RGB(240, 180, 150));
            SLIDE *sl = Slides[i];
            if (!sl->Thumb) {
                sl->Thumb = MakeThumb(sl);
            }
            if (sl->Thumb) GdiBlit(s, r.left, r.top, sl->Thumb);
            GdiRoundFrame(s, r, 0, RGB(180, 182, 190));
        }
        GdiSetClip(s, &clip);
    }
    /* the slide being edited */
    RECT st = Stage();
    if (IntersectRect(&x, &clip, &st)) {
        GdiSetClip(s, &x);
        GdiFillRect(s, st, RGB(214, 217, 223));
        RECT sr = SlideRect();
        GdiFillRect(s, MakeRect(sr.left + 4, sr.top + 5, sr.right - sr.left, sr.bottom - sr.top), ARGB(60, 0, 0, 0));
        DrawSlide(s, CurSlide(), sr, ShIsActive(w), TRUE);
        /* the selection, with its handles */
        SOBJ *o = SelObj();
        if (o) {
            RECT r = ObjScreen(o);
            GdiRoundFrame(s, InflateRectR(r, 2), 0, EditingText ? RGB(120, 120, 120) : RGB(196, 75, 35));
            if (!EditingText) for (int k = 0; k < 4; k++) {
                LONG hx = k % 2 ? r.right : r.left, hy = k / 2 ? r.bottom : r.top;
                GdiFillRect(s, MakeRect(hx - 4, hy - 4, 9, 9), RGB(255, 255, 255));
                GdiRoundFrame(s, MakeRect(hx - 4, hy - 4, 9, 9), 0, RGB(196, 75, 35));
            }
        } else {
            /* empty placeholders show a dashed outline while editing */
            for (ULONG k = 0; k < CurSlide()->Count; k++) {
                SOBJ *p = CurSlide()->Obj[k];
                if (p->Kind != OBJ_TEXT || p->TextLen || p->Role == ROLE_NONE) continue;
                RECT r = ObjScreen(p);
                for (LONG d = r.left; d < r.right; d += 8) { GdiFillRect(s, MakeRect(d, r.top, 4, 1), RGB(150, 150, 150)); GdiFillRect(s, MakeRect(d, r.bottom, 4, 1), RGB(150, 150, 150)); }
                for (LONG d = r.top; d < r.bottom; d += 8) { GdiFillRect(s, MakeRect(r.left, d, 1, 4), RGB(150, 150, 150)); GdiFillRect(s, MakeRect(r.right, d, 1, 4), RGB(150, 150, 150)); }
            }
        }
        GdiSetClip(s, &clip);
    }
    CHAR left[96];
    _snprintf(left, sizeof(left), "Slide %u of %u     \"%s\"     English (U.S.)", Cur + 1, SlideCount, Themes[Theme].Name);
    Bar.DocName = DocName;
    OfcPaintChrome(w, s, c, &Bar, Status[0] ? Status : left, "100%");
    OfcOverlaysPaint(s, w->Hot);
}

/* ------------------------------------------------------------ input */
static int ObjAt(LONG x, LONG y)
{
    for (int k = (int)CurSlide()->Count - 1; k >= 0; k--) {
        RECT r = InflateRectR(ObjScreen(CurSlide()->Obj[k]), 4);
        if (PtInRect(&r, x, y)) return k;
    }
    return -1;
}

static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    if (Showing) return EL_SHOW;
    int p = OfcOverlaysHit(x, y);
    if (p) return p;
    int t = OfcHitTest(&Bar, c, x, y);
    if (t > 0) return t;
    if (t < 0) return 0;
    for (ULONG i = 0; i < SlideCount; i++) { RECT r = InflateRectR(ThumbRect(i), 4); RECT cc = OfcContentRect(&Bar, c); if (PtInRect(&r, x, y) && y >= cc.top && y < cc.bottom) return EL_THUMB + (int)i; }
    RECT st = Stage();
    if (PtInRect(&st, x, y)) return EL_SLIDE;
    return 0;
}

/* the caret from a click inside a text box */
static ULONG CaretAtPoint(SOBJ *o, LONG x, LONG y)
{
    VIEWX v = EditView();
    PAPXFONT f = ObjFont(o, &v);
    RECT r = ObjScreen(o);
    static TLINE lines[128];
    LONG bulletW = o->Bullets ? Sl(&v, 34) : 0, pad = Sl(&v, 12), width = r.right - r.left - 2 * pad - bulletW;
    ULONG n = WrapText(o, f, MAX(width, 10), lines, ARRAYSIZE(lines));
    if (!n) return 0;
    LONG lh = f->LineHeight * 115 / 100, paraGap = o->Bullets ? lh / 3 : 0, total = (LONG)n * lh;
    for (ULONG k = 1; k < n; k++) if (lines[k].ParaStart) total += paraGap;
    LONG ly = o->Role == ROLE_BODY || (o->Kind == OBJ_TEXT && o->Role == ROLE_NONE) ? r.top + pad : (r.top + r.bottom - total) / 2;
    ULONG k = 0;
    for (; k + 1 < n; k++) { LONG next = ly + lh + (lines[k + 1].ParaStart ? paraGap : 0); if (y < next) break; ly = next; }
    LONG lw = FontMeasureN(f, o->Text + lines[k].Start, lines[k].End - lines[k].Start);
    LONG lx = r.left + pad + bulletW + (o->Align == 1 ? (width - lw) / 2 : o->Align == 2 ? width - lw : 0);
    ULONG i = lines[k].Start;
    while (i < lines[k].End) {
        ULONG nx = OfcNextChar(o->Text, i, lines[k].End);
        if (x < lx + (FontMeasureN(f, o->Text + lines[k].Start, i - lines[k].Start) + FontMeasureN(f, o->Text + lines[k].Start, nx - lines[k].Start)) / 2) break;
        i = nx;
    }
    return i;
}

static VOID Drag(PSHWINDOW w, int id, LONG x, LONG y, DRAG_PHASE Phase)
{
    if (id != EL_SLIDE || OfcPaletteIsOpen()) return;
    VIEWX v = EditView();
    if (Phase == DRAG_BEGIN) {
        SOBJ *o = SelObj();
        DragHandle = 0;
        if (o && !EditingText) {
            RECT r = ObjScreen(o);
            for (int k = 0; k < 4; k++) {
                LONG hx = k % 2 ? r.right : r.left, hy = k / 2 ? r.bottom : r.top;
                if (x >= hx - 6 && x <= hx + 6 && y >= hy - 6 && y <= hy + 6) DragHandle = k + 1;
            }
        }
        if (!DragHandle) {
            int hit = ObjAt(x, y);
            if (hit != Sel) { Sel = hit; EditingText = FALSE; }
            else if (EditingText && SelObj()) { TCaret = CaretAtPoint(SelObj(), x, y); CaretOn = TRUE; CaretAt = ShTicks(); }
        }
        o = SelObj();
        if (o) { DragX = x; DragY = y; OrigX = o->X; OrigY = o->Y; OrigW = o->W; OrigH = o->H; }
        if (o && !EditingText) PushUndo();
        ShInvalidateWindow(w);
        return;
    }
    SOBJ *o = SelObj();
    if (!o || EditingText || Phase != DRAG_MOVE) return;
    LONG dx = (x - DragX) * 1024 / MAX(v.Scale, 1), dy = (y - DragY) * 1024 / MAX(v.Scale, 1);
    if (!dx && !dy) return;
    if (!DragHandle) { o->X = OrigX + dx; o->Y = OrigY + dy; }
    else {
        BOOLEAN right = DragHandle == 2 || DragHandle == 4, bottom = DragHandle >= 3;
        LONG nx = OrigX, ny = OrigY, nw = OrigW, nh = OrigH;
        if (right) nw = OrigW + dx; else { nx = OrigX + dx; nw = OrigW - dx; }
        if (bottom) nh = OrigH + dy; else { ny = OrigY + dy; nh = OrigH - dy; }
        /* pictures keep their shape */
        if (o->Kind == OBJ_PICTURE && o->PicW && o->PicH) {
            nh = nw * o->PicH / o->PicW;
            if (!bottom) ny = OrigY + OrigH - nh;
        }
        if (nw >= 20 && nh >= 16) { o->X = nx; o->Y = ny; o->W = nw; o->H = nh; }
    }
    Modified = TRUE;
    InvalidateThumb(CurSlide());
    ShInvalidateWindow(w);
}

static VOID Command(int Id, RECT c);
static VOID MenuCommand(PSHWINDOW w, int Cmd);

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    if (Showing) {
        if (ShowEnd) StopShow(); else ShowGo((LONG)ShowSlide + 1);
        return;
    }
    RECT c = ShClientRect(w);
    if (id >= OFC_PALETTE && id <= OFC_PALETTE + 41) {
        if (id <= OFC_PALETTE + 40) {
            ULONG col;
            BOOLEAN has = OfcPaletteColor(id, &col);
            int f = OfcPaletteFor();
            OfcPaletteClose(w);
            ForObj(f == ID_COLOR ? FnColor : FnFill, has ? col | 0xFF000000u : 0);
        }
        return;
    }
    if (id >= OFC_LISTITEM - 1 && id < OFC_LISTITEM + 64 && OfcListIsOpen()) {
        if (id == OFC_LISTITEM - 1) return;
        LONG k = id - OFC_LISTITEM;
        int f = OfcListFor();
        OfcListClose(w);
        if (f == ID_FONT) ForObj(FnFamily, k == 1 ? DF_HEADINGS : k == 2 ? DF_BODY : (ULONG)(k - 4));
        else if (f == ID_SIZE && k < (LONG)OfcSizeCount) ForObj(FnSize, OfcSizes[k]);
        return;
    }
    if (OfcOverlayOpen()) { OfcOverlaysClose(w); return; }
    if (id > 0 && id != EL_SLIDE && !(id >= EL_THUMB && id < EL_THUMB + MAX_SLIDES) && id != EL_SHOW) {
        OFC_COMMAND cmd;
        if (OfcClick(&Bar, w, c, id, Dbl, &cmd)) Execute(&cmd);
        return;
    }
    if (id >= EL_THUMB && id < EL_THUMB + MAX_SLIDES) { GoSlide((ULONG)(id - EL_THUMB)); if (Dbl) StartShow(Cur); return; }
    if (id == EL_SLIDE) {
        SOBJ *o = SelObj();
        /* a click on a text box (or shape) that's already picked edits its text */
        if (o && o->Kind != OBJ_PICTURE && (Dbl || (o->Kind == OBJ_TEXT && !EditingText && ObjAt(x, y) == Sel))) {
            if (!EditingText) { EditingText = TRUE; TCaret = CaretAtPoint(o, x, y); }
            CaretOn = TRUE;
            CaretAt = ShTicks();
        }
        ShInvalidateWindow(w);
    }
}

static VOID ContextMenu(PSHWINDOW w, int id, LONG x, LONG y)
{
    if (Showing) return;
    if (id == EL_SLIDE) {
        int hit = ObjAt(x, y);
        if (hit >= 0) { Sel = hit; EditingText = FALSE; }
        static SH_MENU_ITEM m[6];
        m[0] = (SH_MENU_ITEM){ "Bring to front", M_OBJ + 0, hit < 0 };
        m[1] = (SH_MENU_ITEM){ "Send to back", M_OBJ + 1, hit < 0 };
        m[2] = (SH_MENU_ITEM){ NULL, 0 };
        m[3] = (SH_MENU_ITEM){ "Delete", M_OBJ + 2, hit < 0 };
        m[4] = (SH_MENU_ITEM){ NULL, 0 };
        m[5] = (SH_MENU_ITEM){ "New slide", ID_NEWSLIDE };
        ShShowPopupMenu(w, m, 6, x, y);
        ShInvalidateWindow(w);
    } else if (id >= EL_THUMB && id < EL_THUMB + MAX_SLIDES) {
        GoSlide((ULONG)(id - EL_THUMB));
        static SH_MENU_ITEM m[4];
        m[0] = (SH_MENU_ITEM){ "New slide", ID_NEWSLIDE };
        m[1] = (SH_MENU_ITEM){ "Delete slide", ID_DELSLIDE };
        m[2] = (SH_MENU_ITEM){ NULL, 0 };
        m[3] = (SH_MENU_ITEM){ "Start the show here", ID_PLAY + 100 };
        ShShowPopupMenu(w, m, 4, x, y);
    }
}

static VOID Command(int Id, RECT c)
{
    RECT r = OfcItemRect(&Bar, c, Id);
    Status[0] = 0;
    switch (Id) {
    case ID_NEWSLIDE: OfcMenu(&Win, r.left, r.bottom, LayoutNames, LAY_COUNT, M_LAYOUT, -1); break;
    case ID_DELSLIDE: DeleteSlide(); break;
    case ID_UP: MoveSlide(-1); break;
    case ID_DOWN: MoveSlide(1); break;
    case ID_TEXTBOX: AddObject(OBJ_TEXT); break;
    case ID_SHAPE: { static PCSTR const m[] = { "Rectangle", "Rounded rectangle", "Oval" }; OfcMenu(&Win, r.left, r.bottom, m, 3, M_SHAPE, -1); break; }
    case ID_PICTURE: {
        WCHAR f[260];
        if (!ShGetUserFolder(L"Pictures", f, ARRAYSIZE(f), FALSE)) wcscpy(f, L"\\SystemRoot\\MEDIA\\PICTURES");
        ShFileDialogEx(&Win, FALSE, "Insert Picture", f, NULL, NULL, "PNG, JPEG, GIF or BMP pictures", PictureDone, NULL);
        break;
    }
    case ID_SIZE: { SOBJ *o = SelObj(); if (o) OfcSizeList(&Win, r, ID_SIZE, o->Size); break; }
    case ID_FONT: case ID_FONTDLG: { SOBJ *o = SelObj(); if (o) OfcFontList(&Win, OfcItemRect(&Bar, c, ID_FONT), ID_FONT, o->Family); break; }
    case ID_SAVE: Save(); break;
    case ID_PLAYHERE: StartShow(Cur); break;
    case ID_RECT: AddObject(OBJ_RECT); break;
    case ID_ROUND: AddObject(OBJ_ROUND); break;
    case ID_OVAL: AddObject(OBJ_ELLIPSE); break;
    case ID_FRONT: MenuCommand(&Win, M_OBJ + 0); break;
    case ID_BACK: MenuCommand(&Win, M_OBJ + 1); break;
    case ID_PNG: MenuCommand(&Win, M_FILE + F_PNG); break;
    case ID_GROW: ForObj(FnGrow, 1); break;
    case ID_SHRINK: ForObj(FnGrow, 0); break;
    case ID_BOLD: ForObj(FnBold, 0); break;
    case ID_ITALIC: ForObj(FnItalic, 0); break;
    case ID_ALEFT: ForObj(FnAlign, 0); break;
    case ID_ACENTER: ForObj(FnAlign, 1); break;
    case ID_ARIGHT: ForObj(FnAlign, 2); break;
    case ID_BULLETS: ForObj(FnBullets, 0); break;
    case ID_COLOR: OfcPaletteOpen(&Win, r, ID_COLOR, TRUE); break;
    case ID_FILL: OfcPaletteOpen(&Win, r, ID_FILL, TRUE); break;
    case ID_THEME: {
        static PCSTR list[THEME_COUNT];
        for (int i = 0; i < THEME_COUNT; i++) list[i] = Themes[i].Name;
        OfcMenu(&Win, r.left, r.bottom, list, THEME_COUNT, M_THEME, Theme);
        break;
    }
    case ID_UNDO: DoUndo(FALSE); break;
    case ID_REDO: DoUndo(TRUE); break;
    case ID_PLAY: StartShow(0); break;
    case ID_PLAY + 100: StartShow(Cur); break;
    }
    ShInvalidateWindow(&Win);
}

static VOID Execute(OFC_COMMAND *c)
{
    switch (c->Kind) {
    case OFC_CMD_NEW: NewTemplate = c->Index; Then(AFTER_NEW); return;
    case OFC_CMD_OPEN: Then(AFTER_OPEN); return;
    case OFC_CMD_SAVE: Save(); return;
    case OFC_CMD_SAVEAS: SaveAs(); return;
    case OFC_CMD_CLOSE: Then(AFTER_NEW); return;
    case OFC_CMD_EXIT: ShRequestClose(&Win); return;
    case OFC_CMD_RECENT: wcsncpy(AfterFile, c->Path, 259); Then(AFTER_OPENFILE); return;
    }
    if (c->Id == ID_THEMES) { if (c->Index >= 0) SetTheme(c->Index); ShInvalidateWindow(&Win); return; }
    Command(c->Id, ShClientRect(&Win));
}

static VOID MenuCommand(PSHWINDOW w, int Cmd)
{
    static const UCHAR sizes[] = { 12, 14, 16, 18, 20, 24, 28, 32, 36, 40, 48, 54, 60, 72 };
    if (Cmd >= M_FILE && Cmd < M_FILE + 10) {
        switch (Cmd - M_FILE) {
        case F_NEW: Then(AFTER_NEW); break;
        case F_OPEN: Then(AFTER_OPEN); break;
        case F_SAVE: Save(); break;
        case F_SAVEAS: SaveAs(); break;
        case F_PNG: {
            WCHAR f[260], n[64];
            if (!ShGetUserFolder(L"Pictures", f, ARRAYSIZE(f), TRUE)) OfcDocumentsFolder(f, ARRAYSIZE(f));
            _snwprintf(n, ARRAYSIZE(n), L"Slide %u.png", Cur + 1);
            ShFileDialogEx(&Win, TRUE, "Save Slide as Picture", f, n, L".png", "PNG picture, 960 x 540", PngDone, NULL);
            break;
        }
        case F_CLOSE: ShRequestClose(w); break;
        }
    } else if (Cmd >= M_LAYOUT && Cmd < M_LAYOUT + LAY_COUNT) InsertSlide((UCHAR)(Cmd - M_LAYOUT));
    else if (Cmd >= M_SHAPE && Cmd < M_SHAPE + 3) AddObject((UCHAR)(OBJ_RECT + Cmd - M_SHAPE));
    else if (Cmd >= M_THEME && Cmd < M_THEME + THEME_COUNT) SetTheme(Cmd - M_THEME);
    else if (Cmd >= M_SIZE && Cmd < M_SIZE + 14) ForObj(FnSize, sizes[Cmd - M_SIZE]);
    else if (Cmd >= M_OBJ && Cmd < M_OBJ + 3 && SelObj()) {
        SLIDE *s = CurSlide();
        if (Cmd == M_OBJ + 2) DeleteObject();
        else {
            PushUndo();
            SOBJ *o = s->Obj[Sel];
            memmove(&s->Obj[Sel], &s->Obj[Sel + 1], sizeof(SOBJ *) * (s->Count - Sel - 1));
            if (Cmd == M_OBJ) { s->Obj[s->Count - 1] = o; Sel = (int)s->Count - 1; }
            else { memmove(&s->Obj[1], &s->Obj[0], sizeof(SOBJ *) * (s->Count - 1)); s->Obj[0] = o; Sel = 0; }
            Changed();
        }
    } else Command(Cmd, ShClientRect(w));
    ShInvalidateWindow(w);
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Up) return;
    if (Showing) {
        switch (k->Code) {
        case 0x01: StopShow(); return;
        case 0x4D: case 0x50: case 0x51: case 0x39: case 0x1C: if (ShowEnd) StopShow(); else ShowGo((LONG)ShowSlide + 1); return;
        case 0x4B: case 0x48: case 0x49: case 0x0E: ShowGo((LONG)ShowSlide - 1); return;
        case 0x47: ShowGo(0); return;
        case 0x4F: ShowGo((LONG)SlideCount - 1); return;
        }
        return;
    }
    if (OfcKey(&Bar, w, k)) return;
    if (OfcOverlayOpen()) { OfcOverlaysClose(w); if (k->Code == 0x01) return; }
    Status[0] = 0;
    if (k->Code == 0x3F) { StartShow(k->Shift ? Cur : 0); return; }              /* F5 */
    if (k->Ctrl) {
        switch (k->Code) {
        case 0x32: InsertSlide(SlideCount > 1 || Cur ? LAY_CONTENT : LAY_CONTENT); return;   /* Ctrl+M */
        case 0x2C: DoUndo(FALSE); ShInvalidateWindow(w); return;
        case 0x15: DoUndo(TRUE); ShInvalidateWindow(w); return;
        case 0x1F: Save(); ShInvalidateWindow(w); return;
        case 0x18: Then(AFTER_OPEN); return;
        case 0x31: Then(AFTER_NEW); return;
        case 0x30: ForObj(FnBold, 0); return;
        case 0x17: ForObj(FnItalic, 0); return;
        case 0x2F: if (EditingText) { ULONG n; PCSTR t = ShGetClipboardText(&n); if (t) { CHAR b[1024]; ULONG o = 0; for (ULONG i = 0; i < n && o < sizeof(b); i++) if (t[i] != '\r') b[o++] = t[i]; PushUndo(); TextInsert(b, o); } } return;
        case 0x2E: { SOBJ *o = SelObj(); if (o && o->TextLen) ShSetClipboardText(o->Text, o->TextLen); return; }
        }
        return;
    }
    SOBJ *o = SelObj();
    if (EditingText && o) {
        CaretOn = TRUE;
        CaretAt = ShTicks();
        switch (k->Code) {
        case 0x01: EditingText = FALSE; ShInvalidateWindow(w); return;
        case 0x4B: TCaret = OfcPrevChar(o->Text, TCaret); ShInvalidateWindow(w); return;
        case 0x4D: TCaret = OfcNextChar(o->Text, TCaret, o->TextLen); ShInvalidateWindow(w); return;
        case 0x47: while (TCaret && o->Text[TCaret - 1] != '\n') TCaret--; ShInvalidateWindow(w); return;
        case 0x4F: while (TCaret < o->TextLen && o->Text[TCaret] != '\n') TCaret++; ShInvalidateWindow(w); return;
        case 0x48: { ULONG s = TCaret; while (s && o->Text[s - 1] != '\n') s--; ULONG col = TCaret - s; if (!s) { TCaret = 0; } else { ULONG p = s - 1; while (p && o->Text[p - 1] != '\n') p--; TCaret = MIN(p + col, s - 1); } ShInvalidateWindow(w); return; }
        case 0x50: { ULONG s = TCaret; while (s && o->Text[s - 1] != '\n') s--; ULONG col = TCaret - s, e = TCaret; while (e < o->TextLen && o->Text[e] != '\n') e++; if (e >= o->TextLen) TCaret = o->TextLen; else { ULONG n2 = e + 1, e2 = n2; while (e2 < o->TextLen && o->Text[e2] != '\n') e2++; TCaret = MIN(n2 + col, e2); } ShInvalidateWindow(w); return; }
        case 0x53: if (TCaret < o->TextLen) { PushUndo(); TextDelete(TCaret, OfcNextChar(o->Text, TCaret, o->TextLen)); } return;
        }
        if (k->Ch == '\b') { if (TCaret) { PushUndo(); TextDelete(OfcPrevChar(o->Text, TCaret), TCaret); } return; }
        if (k->Ch == '\n') { PushUndo(); TextInsert("\n", 1); return; }
        if ((UCHAR)k->Ch >= 32 || k->Ch == '\t') {
            static ULONGLONG lastType;
            if (ShTicks() - lastType > 1500) PushUndo();             /* a pause starts a new undo step */
            lastType = ShTicks();
            CHAR ch = k->Ch == '\t' ? ' ' : k->Ch;
            TextInsert(&ch, 1);
        }
        return;
    }
    switch (k->Code) {
    case 0x49: if (Cur) GoSlide(Cur - 1); return;
    case 0x51: GoSlide(Cur + 1); return;
    case 0x48: case 0x4B: if (!o) { if (Cur) GoSlide(Cur - 1); return; } PushUndo(); if (k->Code == 0x48) o->Y -= 4; else o->X -= 4; Changed(); return;
    case 0x50: case 0x4D: if (!o) { GoSlide(Cur + 1); return; } PushUndo(); if (k->Code == 0x50) o->Y += 4; else o->X += 4; Changed(); return;
    case 0x53: if (o) DeleteObject(); else DeleteSlide(); return;
    case 0x01: Sel = -1; ShInvalidateWindow(w); return;
    }
    /* typing with a text box picked starts editing it */
    if (o && o->Kind != OBJ_PICTURE && (UCHAR)k->Ch >= 32) {
        EditingText = TRUE;
        TCaret = o->TextLen;
        PushUndo();
        CHAR ch = k->Ch;
        TextInsert(&ch, 1);
    }
}

static VOID Wheel(PSHWINDOW w, LONG Delta)
{
    if (Showing) { ShowGo((LONG)ShowSlide + (Delta < 0 ? 1 : -1)); return; }
    if (OfcListWheel(w, Delta)) return;
    RECT tp = OfcContentRect(&Bar, ShClientRect(w));
    tp.right = tp.left + THUMBS_W;
    if (PtInRect(&tp, ShMouseX, ShMouseY)) ThumbScroll = CLAMP(ThumbScroll - Delta, 0, (int)SlideCount - 1);
    else { LONG to = (LONG)Cur - Delta; GoSlide((ULONG)CLAMP(to, 0, (LONG)SlideCount - 1)); }
    ShInvalidateWindow(w);
}

static VOID Tick(PSHWINDOW w)
{
    if (Showing) {
        if (FadeFrom && ShTicks() - FadeStart < 450) { ShWantFrames(); ShInvalidate(MakeRect(0, 0, Apxw.Width, Apxw.Height)); }
        return;
    }
    OfcTick(&Bar, w);
    if (EditingText && ShIsActive(w) && ShTicks() - CaretAt > 530) {
        CaretAt = ShTicks();
        CaretOn = !CaretOn;
        ShInvalidate(SlideRect());
    }
    static BOOLEAN wasModified;
    if (wasModified != Modified) { wasModified = Modified; SetTitle(); }
}

static BOOLEAN QueryClose(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    if (Showing) StopShow();
    if (Modified) { Then(AFTER_CLOSE); return FALSE; }
    NewPresentation();
    return TRUE;
}

NTSTATUS ProgramMain(PAPEX_PROGRAM_ARGS Args)
{
    if (Args->FirstRun) {
        OfcInit(&Bar, Args);
        Win.Icon = ShIcons.Doc16;
        WCHAR ip[260];
        ShJoinPath(ip, ARRAYSIZE(ip), Args->Folder, L"SHOW16.AIM");
        PAPXIMAGE ic = ShLoadImageFile(ip);
        if (ic) Win.Icon = ic;
        RECT wa = ShWorkArea();
        LONG ww = MIN(980, wa.right - wa.left - 20), wh = MIN(700, wa.bottom - wa.top - 20);
        Win.Rect = MakeRect(wa.left + (wa.right - wa.left - ww) / 2 + 10, wa.top + 15, ww, wh);
        Win.MinW = 640;
        Win.MinH = 420;
        Win.Paint = Paint;
        Win.HitTest = HitTest;
        Win.Click = Click;
        Win.Drag = Drag;
        Win.Wheel = Wheel;
        Win.Key = Key;
        Win.Tick = Tick;
        Win.ContextMenu = ContextMenu;
        Win.MenuCommand = MenuCommand;
        Win.QueryClose = QueryClose;
        NewPresentation();
        ShRegisterWindow(&Win);
    }
    if (Args->Document) {
        if (Modified && Win.Open) { wcsncpy(AfterFile, Args->Document, 259); Then(AFTER_OPENFILE); }
        else LoadFile(Args->Document);
    }
    OfcOpen(&Bar, &Win, Args);                  /* the splash first, the first time (Milestone 29) */
    return STATUS_SUCCESS;
}
