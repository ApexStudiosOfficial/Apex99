/*
 * ofcglyph.c - the Ribbon's pictures, drawn rather than stored: each is designed on a
 * 16 x 16 grid and drawn at 16 (small buttons) or 32 pixels (large ones), in the colours
 * of Office 2010's icons - white paper with grey edges, blue, green, red, gold and brown.
 */
#include "ofc.h"

typedef struct { PSURFACE S; LONG X, Y, K; ULONG Ink; } GC;

#define PAPER   RGB(255, 255, 255)
#define EDGE    RGB(128, 134, 146)
#define BLUE    RGB(52, 108, 190)
#define LBLUE   RGB(150, 190, 240)
#define GREEN   RGB(56, 148, 64)
#define RED     RGB(206, 56, 46)
#define GOLD    RGB(244, 196, 58)
#define ORANGE  RGB(236, 132, 40)
#define BROWN   RGB(166, 118, 62)
#define PURPLE  RGB(124, 76, 168)
#define GREY    RGB(150, 156, 166)
#define TEAL    RGB(20, 140, 140)

static VOID R(GC *g, LONG x, LONG y, LONG w, LONG h, ULONG c) { GdiFillRect(g->S, MakeRect(g->X + x * g->K, g->Y + y * g->K, w * g->K, h * g->K), c); }
static VOID F(GC *g, LONG x, LONG y, LONG w, LONG h, ULONG c) { GdiRoundFrame(g->S, MakeRect(g->X + x * g->K, g->Y + y * g->K, w * g->K, h * g->K), 0, c); }
static VOID RR(GC *g, LONG x, LONG y, LONG w, LONG h, LONG r, ULONG t, ULONG b) { GdiRoundRect(g->S, MakeRect(g->X + x * g->K, g->Y + y * g->K, w * g->K, h * g->K), r * g->K, t, b); }
static VOID RF(GC *g, LONG x, LONG y, LONG w, LONG h, LONG r, ULONG c) { GdiRoundFrame(g->S, MakeRect(g->X + x * g->K, g->Y + y * g->K, w * g->K, h * g->K), r * g->K, c); }
static VOID L(GC *g, LONG x0, LONG y0, LONG x1, LONG y1, ULONG c)
{
    for (LONG k = 0; k < g->K; k++)
        GdiLine(g->S, g->X + x0 * g->K + k, g->Y + y0 * g->K, g->X + x1 * g->K + k, g->Y + y1 * g->K, c);
}
static VOID Paper(GC *g, LONG x, LONG y, LONG w, LONG h) { R(g, x, y, w, h, PAPER); F(g, x, y, w, h, EDGE); }
static VOID Lines(GC *g, LONG x, LONG y, LONG w, LONG n, LONG step, ULONG c) { for (LONG i = 0; i < n; i++) R(g, x, y + i * step, i == n - 1 ? w * 2 / 3 : w, 1, c); }
static VOID Text(GC *g, PCSTR t, LONG cx, LONG base, LONG size, BOOLEAN bold, BOOLEAN italic, BOOLEAN serif, ULONG c)
{
    PAPXFONT f = WebFont(serif ? APEX_FONT_SERIF : APEX_FONT_SANS, bold, italic, size * g->K);
    LONG w = FontMeasure(f, t);
    FontDraw(g->S, f, g->X + cx * g->K - w / 2, g->Y + base * g->K, t, c);
}
static VOID Arrow(GC *g, LONG x, LONG y, BOOLEAN Right, ULONG c)       /* a small filled arrow head */
{
    for (LONG i = 0; i < 4; i++) R(g, Right ? x + i : x + 3 - i, y - 3 + i, 1, 7 - 2 * i, c);
}
static VOID Disk(GC *g, LONG x, LONG y, LONG d, ULONG t, ULONG b) { RR(g, x, y, d, d, d / 2, t, b); }
static VOID Envelope(GC *g, LONG x, LONG y, LONG w, LONG h, ULONG Fill)
{
    R(g, x, y, w, h, Fill); F(g, x, y, w, h, RGB(150, 120, 60));
    L(g, x, y, x + w / 2, y + h / 2, RGB(150, 120, 60)); L(g, x + w - 1, y, x + w / 2, y + h / 2, RGB(150, 120, 60));
}
static VOID Grid(GC *g, LONG x, LONG y, LONG w, LONG h, LONG cols, LONG rows, ULONG head)
{
    R(g, x, y, w, h, PAPER);
    if (head) R(g, x, y, w, h / rows, head);
    for (LONG i = 1; i < cols; i++) R(g, x + i * w / cols, y, 1, h, GREY);
    for (LONG i = 1; i < rows; i++) R(g, x, y + i * h / rows, w, 1, GREY);
    F(g, x, y, w, h, EDGE);
}
static VOID Cylinder(GC *g, LONG x, LONG y, LONG w, LONG h, ULONG c)
{
    RR(g, x, y + 2, w, h - 4, 0, c, RGB(140, 40, 40));
    Disk(g, x, y + h - 5, w, RGB(140, 40, 40), RGB(110, 30, 30));
    RR(g, x, y, w, 5, 2, RGB(240, 150, 150), RGB(220, 110, 110));
}
static VOID Person(GC *g, LONG x, LONG y, ULONG c)
{
    Disk(g, x + 2, y, 5, RGB(250, 210, 170), RGB(230, 180, 140));
    RR(g, x, y + 5, 9, 6, 3, c, c);
}
static VOID Pencil(GC *g, LONG x, LONG y, ULONG c)
{
    for (LONG i = 0; i < 8; i++) R(g, x + i, y + 8 - i, 3, 2, c);
    R(g, x - 1, y + 9, 2, 2, RGB(60, 60, 60));
}
static VOID Check(GC *g, LONG x, LONG y, ULONG c)
{
    for (LONG i = 0; i < 3; i++) R(g, x + i, y + i, 2, 2, c);
    for (LONG i = 0; i < 5; i++) R(g, x + 3 + i, y + 2 - i, 2, 2, c);
}
static VOID Tile(GC *g, ULONG Top, ULONG Bottom) { RR(g, 0, 0, 16, 16, 3, Top, Bottom); }

static VOID Draw(GC *g, UCHAR gl)
{
    ULONG ink = g->Ink;
    switch (gl) {
    /* ------------------------------------------------ text */
    case G_BOLD: Text(g, "B", 8, 13, 15, TRUE, FALSE, FALSE, ink); break;
    case G_ITALIC: Text(g, "I", 8, 13, 15, FALSE, TRUE, TRUE, ink); break;
    case G_UNDERLINE: Text(g, "U", 8, 12, 14, FALSE, FALSE, FALSE, ink); R(g, 3, 14, 10, 1, ink); break;
    case G_STRIKE: Text(g, "abc", 8, 12, 11, FALSE, FALSE, FALSE, ink); R(g, 1, 8, 14, 1, RED); break;
    case G_SUBSCRIPT: Text(g, "x", 6, 11, 13, FALSE, FALSE, FALSE, ink); Text(g, "2", 12, 15, 8, FALSE, FALSE, FALSE, BLUE); break;
    case G_SUPERSCRIPT: Text(g, "x", 6, 14, 13, FALSE, FALSE, FALSE, ink); Text(g, "2", 12, 7, 8, FALSE, FALSE, FALSE, BLUE); break;
    case G_CASE: Text(g, "Aa", 8, 12, 12, FALSE, FALSE, FALSE, ink); break;
    case G_GROW: Text(g, "A", 6, 14, 14, FALSE, FALSE, FALSE, ink); Arrow(g, 12, 4, FALSE, BLUE); R(g, 11, 2, 1, 0, BLUE); break;
    case G_SHRINK: Text(g, "A", 6, 14, 11, FALSE, FALSE, FALSE, ink); for (LONG i = 0; i < 3; i++) R(g, 11 + i, 2 + i, 5 - 2 * i, 1, BLUE); break;
    case G_CLEARFMT: Text(g, "A", 6, 12, 13, FALSE, FALSE, FALSE, ink); RR(g, 8, 8, 8, 6, 1, RGB(250, 160, 190), RGB(230, 110, 150)); R(g, 8, 11, 8, 1, PAPER); break;
    case G_TEXTCOLOR: Text(g, "A", 8, 11, 13, FALSE, FALSE, FALSE, ink); break;
    case G_HIGHLIGHT:
        for (LONG i = 0; i < 7; i++) R(g, 4 + i, 9 - i, 3, 2, RGB(120, 120, 130));
        R(g, 3, 9, 3, 3, GOLD); R(g, 2, 11, 2, 1, ink);
        break;
    case G_ALEFT: case G_ACENTER: case G_ARIGHT: case G_AJUSTIFY:
        for (LONG i = 0; i < 5; i++) {
            LONG w = gl == G_AJUSTIFY ? 14 : i % 2 ? 9 : 14;
            LONG x = gl == G_ARIGHT ? 15 - w : gl == G_ACENTER ? 8 - w / 2 : 1;
            R(g, x, 2 + i * 3, w, 1, ink);
        }
        break;
    case G_BULLETS: for (LONG i = 0; i < 3; i++) { R(g, 1, 3 + i * 5, 3, 3, BLUE); R(g, 6, 4 + i * 5, 9, 1, ink); } break;
    case G_NUMBERS: for (LONG i = 0; i < 3; i++) { CHAR n[2] = { (CHAR)('1' + i), 0 }; Text(g, n, 3, 7 + i * 5, 6, TRUE, FALSE, FALSE, BLUE); R(g, 6, 4 + i * 5, 9, 1, ink); } break;
    case G_INDENT: case G_OUTDENT:
        for (LONG i = 0; i < 5; i++) R(g, i == 0 || i == 4 ? 1 : 7, 2 + i * 3, i == 0 || i == 4 ? 14 : 8, 1, ink);
        Arrow(g, 2, 8, gl == G_INDENT, BLUE);
        break;
    case G_STYLES: Paper(g, 1, 1, 14, 14); Text(g, "Aa", 8, 11, 9, FALSE, FALSE, FALSE, BLUE); break;
    /* ------------------------------------------------ clipboard and files */
    case G_PASTE:
        RR(g, 1, 2, 11, 13, 1, BROWN, RGB(140, 96, 48));
        R(g, 4, 1, 5, 3, GREY); F(g, 4, 1, 5, 3, RGB(90, 90, 90));
        Paper(g, 6, 5, 9, 10); Lines(g, 7, 8, 7, 3, 2, LBLUE);
        break;
    case G_CUT:
        RF(g, 1, 10, 5, 5, 2, ink); RF(g, 10, 10, 5, 5, 2, ink);
        L(g, 4, 10, 10, 1, GREY); L(g, 11, 10, 5, 1, GREY);
        break;
    case G_COPY: Paper(g, 1, 1, 9, 11); Paper(g, 5, 4, 10, 11); Lines(g, 7, 7, 6, 3, 2, LBLUE); break;
    case G_PAINTER:
        RR(g, 2, 1, 12, 5, 1, GOLD, ORANGE); R(g, 7, 6, 2, 3, GREY); R(g, 6, 9, 4, 6, BROWN);
        break;
    case G_SAVE:
        RR(g, 1, 1, 14, 14, 1, RGB(90, 120, 200), RGB(40, 70, 150));
        R(g, 4, 1, 8, 5, PAPER); R(g, 9, 2, 2, 3, RGB(40, 70, 150));
        R(g, 3, 9, 10, 6, RGB(220, 226, 236));
        break;
    case G_SAVEAS:
        RR(g, 1, 1, 12, 12, 1, RGB(90, 120, 200), RGB(40, 70, 150));
        R(g, 4, 1, 6, 4, PAPER); R(g, 3, 8, 8, 5, RGB(220, 226, 236));
        Pencil(g, 8, 6, GOLD);
        break;
    case G_OPEN:
        RR(g, 1, 3, 13, 11, 1, GOLD, RGB(220, 160, 40)); R(g, 1, 2, 6, 2, RGB(220, 160, 40));
        for (LONG i = 0; i < 6; i++) R(g, 3 - i / 3 + i / 2, 7 + i, 13 - i / 2, 1, RGB(255, 222, 120));
        break;
    case G_NEW: Paper(g, 3, 1, 11, 14); R(g, 10, 1, 4, 4, RGB(220, 224, 232)); Lines(g, 5, 6, 7, 4, 2, LBLUE); break;
    case G_CLOSE: Paper(g, 3, 1, 11, 14); for (LONG i = 0; i < 6; i++) { R(g, 5 + i, 5 + i, 2, 2, RED); R(g, 10 - i, 5 + i, 2, 2, RED); } break;
    case G_EXIT: RR(g, 2, 2, 12, 12, 2, RGB(240, 110, 90), RGB(200, 50, 40)); for (LONG i = 0; i < 6; i++) { R(g, 5 + i, 5 + i, 1, 1, PAPER); R(g, 10 - i, 5 + i, 1, 1, PAPER); } break;
    case G_PRINT:
        Paper(g, 4, 1, 8, 5); RR(g, 1, 5, 14, 7, 1, RGB(170, 176, 186), RGB(120, 126, 136));
        Paper(g, 4, 10, 8, 5); R(g, 12, 7, 2, 1, GREEN);
        break;
    case G_UNDO: case G_REDO: {
        BOOLEAN u = gl == G_UNDO;
        for (LONG i = 0; i < 9; i++) R(g, u ? 4 + i : 3 + 9 - i - 1, 6 + (i - 4) * (i - 4) / 3, 2, 2, BLUE);
        Arrow(g, u ? 1 : 12, 6, !u, BLUE);
        break;
    }
    case G_FIND: Disk(g, 1, 1, 10, LBLUE, RGB(220, 236, 255)); RF(g, 1, 1, 10, 10, 5, ink); for (LONG i = 0; i < 5; i++) R(g, 9 + i, 9 + i, 3, 2, BROWN); break;
    case G_REPLACE: Text(g, "a", 4, 7, 9, FALSE, FALSE, FALSE, BLUE); Text(g, "b", 12, 15, 9, FALSE, FALSE, FALSE, RED); L(g, 7, 9, 10, 6, GREY); Arrow(g, 9, 10, TRUE, GREY); break;
    case G_SELECT: for (LONG i = 0; i < 9; i++) R(g, 4, 2 + i, i / 2 + 1, 1, ink); R(g, 7, 10, 2, 5, ink); break;
    case G_ZOOM: Disk(g, 1, 1, 10, PAPER, RGB(230, 240, 255)); RF(g, 1, 1, 10, 10, 5, ink); R(g, 3, 6, 6, 1, BLUE); R(g, 6, 3, 1, 6, BLUE); for (LONG i = 0; i < 5; i++) R(g, 9 + i, 9 + i, 3, 2, ink); break;
    case G_SPELL: Text(g, "abc", 8, 8, 9, FALSE, FALSE, FALSE, ink); Check(g, 5, 10, GREEN); break;
    case G_WORDCOUNT: Text(g, "ABC", 8, 7, 7, TRUE, FALSE, FALSE, ink); Text(g, "123", 8, 15, 7, TRUE, FALSE, FALSE, BLUE); break;
    case G_INFO: Disk(g, 1, 1, 14, RGB(90, 150, 230), RGB(30, 90, 190)); Text(g, "i", 8, 12, 11, TRUE, FALSE, TRUE, PAPER); break;
    case G_HELP: Disk(g, 1, 1, 14, RGB(90, 150, 230), RGB(30, 90, 190)); Text(g, "?", 8, 12, 11, TRUE, FALSE, FALSE, PAPER); break;
    case G_RECENT: Disk(g, 1, 1, 14, PAPER, RGB(230, 236, 246)); RF(g, 1, 1, 14, 14, 7, EDGE); R(g, 7, 3, 1, 6, ink); R(g, 7, 8, 4, 1, ink); break;
    /* ------------------------------------------------ insert */
    case G_TABLE: Grid(g, 1, 2, 14, 12, 3, 4, RGB(120, 160, 220)); break;
    case G_PICTURE:
        R(g, 1, 2, 14, 12, RGB(170, 210, 245)); F(g, 1, 2, 14, 12, EDGE);
        Disk(g, 10, 4, 3, GOLD, GOLD);
        for (LONG i = 0; i < 5; i++) R(g, 3 + i, 12 - i, 9 - 2 * i > 0 ? 9 - 2 * i : 1, 1, GREEN);
        R(g, 2, 12, 12, 1, GREEN);
        break;
    case G_SHAPE: RR(g, 1, 1, 9, 9, 4, LBLUE, BLUE); RR(g, 6, 6, 9, 9, 1, RGB(255, 200, 120), ORANGE); break;
    case G_ELLIPSE: RR(g, 1, 3, 14, 10, 5, LBLUE, BLUE); break;
    case G_LINE: L(g, 2, 13, 13, 2, BLUE); break;
    case G_TEXTBOX: Paper(g, 1, 2, 14, 12); Text(g, "A", 6, 11, 9, FALSE, FALSE, FALSE, BLUE); Lines(g, 9, 6, 4, 3, 2, GREY); break;
    case G_CHART: R(g, 2, 8, 3, 6, BLUE); R(g, 6, 4, 3, 10, RED); R(g, 10, 6, 3, 8, GREEN); R(g, 1, 14, 14, 1, ink); break;
    case G_PAGEBREAK: Paper(g, 2, 0, 12, 6); Paper(g, 2, 10, 12, 6); for (LONG i = 0; i < 7; i++) R(g, 1 + i * 2, 8, 1, 1, BLUE); break;
    case G_DATETIME: Paper(g, 1, 2, 14, 13); R(g, 1, 2, 14, 4, RED); Text(g, "31", 8, 14, 7, TRUE, FALSE, FALSE, ink); break;
    case G_CALENDAR: Paper(g, 1, 2, 14, 13); R(g, 1, 2, 14, 4, BLUE); for (LONG i = 0; i < 3; i++) for (LONG j = 0; j < 4; j++) R(g, 3 + j * 3, 8 + i * 2, 2, 1, GREY); break;
    case G_SYMBOL: Text(g, "\xCE\xA9", 8, 13, 14, FALSE, FALSE, TRUE, ink); break;
    case G_LINK: RF(g, 1, 6, 8, 5, 2, BLUE); RF(g, 7, 5, 8, 5, 2, BLUE); R(g, 6, 8, 4, 1, BLUE); break;
    case G_HEADER: Paper(g, 2, 1, 12, 14); R(g, 3, 2, 10, 3, LBLUE); Lines(g, 4, 8, 8, 3, 2, GREY); break;
    case G_PAGENUM: Paper(g, 2, 1, 12, 14); Text(g, "#", 8, 15, 6, TRUE, FALSE, FALSE, BLUE); Lines(g, 4, 4, 8, 3, 2, GREY); break;
    case G_HRULE: Lines(g, 1, 3, 14, 1, 1, GREY); R(g, 1, 7, 14, 2, ink); Lines(g, 1, 12, 14, 1, 1, GREY); break;
    case G_SUM: Text(g, "\xCE\xA3", 8, 13, 14, TRUE, FALSE, FALSE, ink); break;
    case G_FX: Text(g, "fx", 8, 12, 11, FALSE, TRUE, TRUE, ink); break;
    case G_CURRENCY: Disk(g, 1, 3, 14, RGB(140, 200, 120), GREEN); Text(g, "$", 8, 13, 10, TRUE, FALSE, FALSE, PAPER); break;
    case G_PERCENT: Text(g, "%", 8, 13, 13, TRUE, FALSE, FALSE, ink); break;
    case G_COMMA: Text(g, ",000", 8, 12, 8, TRUE, FALSE, FALSE, ink); break;
    case G_DECINC: Text(g, ".0", 5, 8, 7, FALSE, FALSE, FALSE, ink); Text(g, ".00", 9, 15, 7, FALSE, FALSE, FALSE, BLUE); break;
    case G_DECDEC: Text(g, ".00", 7, 8, 7, FALSE, FALSE, FALSE, ink); Text(g, ".0", 10, 15, 7, FALSE, FALSE, FALSE, BLUE); break;
    case G_INSROW: Grid(g, 1, 1, 14, 14, 2, 3, 0); R(g, 1, 6, 14, 4, RGB(255, 230, 150)); F(g, 1, 6, 14, 4, ORANGE); break;
    case G_INSCOL: Grid(g, 1, 1, 14, 14, 3, 2, 0); R(g, 6, 1, 4, 14, RGB(255, 230, 150)); F(g, 6, 1, 4, 14, ORANGE); break;
    case G_FREEZE: Grid(g, 1, 1, 14, 14, 3, 3, 0); R(g, 1, 5, 14, 1, BLUE); R(g, 5, 1, 1, 14, BLUE); break;
    case G_BORDER: R(g, 1, 1, 14, 14, PAPER); for (LONG i = 1; i < 15; i += 2) { R(g, i, 8, 1, 1, GREY); R(g, 8, i, 1, 1, GREY); } F(g, 1, 1, 14, 14, ink); break;
    case G_MERGE: Grid(g, 1, 3, 14, 10, 1, 1, 0); Arrow(g, 2, 8, TRUE, BLUE); Arrow(g, 11, 8, FALSE, BLUE); break;
    case G_WRAP: Lines(g, 1, 3, 13, 1, 1, ink); R(g, 1, 7, 10, 1, ink); R(g, 11, 7, 2, 5, BLUE); Arrow(g, 7, 12, FALSE, BLUE); R(g, 9, 12, 3, 1, BLUE); break;
    case G_FILL: for (LONG i = 0; i < 6; i++) R(g, 3 + i, 3 + i, 8 - i, 1, PAPER); RF(g, 2, 2, 9, 9, 2, ink); Disk(g, 12, 6, 3, BLUE, BLUE); break;
    case G_SORTUP: case G_SORTDOWN:
        Text(g, gl == G_SORTUP ? "A" : "Z", 4, 7, 7, TRUE, FALSE, FALSE, BLUE);
        Text(g, gl == G_SORTUP ? "Z" : "A", 4, 15, 7, TRUE, FALSE, FALSE, ink);
        R(g, 11, 2, 1, 11, ink); for (LONG i = 0; i < 3; i++) R(g, 11 - i, 12 - i, 1 + 2 * i, 1, ink);
        break;
    case G_FILTER: for (LONG i = 0; i < 5; i++) R(g, 1 + i, 2 + i, 14 - 2 * i, 1, BLUE); R(g, 6, 7, 4, 7, BLUE); break;
    case G_DELETE: for (LONG i = 0; i < 10; i++) { R(g, 3 + i, 3 + i, 2, 2, RED); R(g, 12 - i, 3 + i, 2, 2, RED); } break;
    case G_THEME: RR(g, 1, 1, 6, 6, 1, RGB(79, 129, 189), RGB(79, 129, 189)); RR(g, 9, 1, 6, 6, 1, RGB(192, 80, 77), RGB(192, 80, 77)); RR(g, 1, 9, 6, 6, 1, RGB(155, 187, 89), RGB(155, 187, 89)); RR(g, 9, 9, 6, 6, 1, RGB(247, 150, 70), RGB(247, 150, 70)); break;
    case G_UP: case G_DOWN: for (LONG i = 0; i < 5; i++) R(g, 8 - i, gl == G_UP ? 5 + i : 10 - i, 1 + 2 * i, 1, ink); break;
    case G_PREV: Arrow(g, 5, 8, FALSE, BLUE); R(g, 8, 7, 5, 2, BLUE); break;
    case G_NEXT: Arrow(g, 9, 8, TRUE, BLUE); R(g, 3, 7, 6, 2, BLUE); break;
    case G_REFRESH: case G_SYNC:
        for (LONG i = 0; i < 10; i++) { LONG a = i * 1024 / 20; R(g, 7 + GdiCos(a + 64) * 5 / 4096, 7 + GdiSin(a + 64) * 5 / 4096, 2, 2, GREEN); R(g, 7 - GdiCos(a + 64) * 5 / 4096, 7 - GdiSin(a + 64) * 5 / 4096, 2, 2, gl == G_SYNC ? BLUE : GREEN); }
        Arrow(g, 11, 2, TRUE, GREEN); Arrow(g, 1, 13, FALSE, gl == G_SYNC ? BLUE : GREEN);
        break;
    /* ------------------------------------------------ page layout */
    case G_MARGINS: Paper(g, 2, 1, 12, 14); F(g, 4, 3, 8, 10, BLUE); break;
    case G_ORIENT: Paper(g, 1, 4, 14, 10); Paper(g, 5, 1, 7, 9); break;
    case G_PAGESIZE: Paper(g, 1, 4, 9, 11); Paper(g, 6, 1, 9, 11); break;
    case G_COLUMNS: Paper(g, 1, 1, 14, 14); for (LONG i = 0; i < 4; i++) { R(g, 3, 4 + i * 2, 4, 1, GREY); R(g, 9, 4 + i * 2, 4, 1, GREY); } break;
    case G_FORWARDOBJ: RR(g, 1, 1, 9, 9, 1, RGB(200, 206, 216), GREY); RR(g, 6, 6, 9, 9, 1, LBLUE, BLUE); break;
    case G_BACKOBJ: RR(g, 6, 6, 9, 9, 1, RGB(200, 206, 216), GREY); RR(g, 1, 1, 9, 9, 1, LBLUE, BLUE); break;
    case G_ROTATE: for (LONG i = 0; i < 14; i++) { LONG a = 256 + i * 1024 / 18; R(g, 7 + GdiCos(a) * 5 / 4096, 8 + GdiSin(a) * 5 / 4096, 2, 2, BLUE); } Arrow(g, 10, 3, TRUE, BLUE); break;
    case G_LAYOUT: Paper(g, 1, 1, 14, 14); R(g, 3, 3, 10, 3, LBLUE); R(g, 3, 8, 4, 5, RGB(200, 210, 225)); R(g, 9, 8, 4, 5, RGB(200, 210, 225)); break;
    case G_PAGES: Paper(g, 1, 3, 9, 12); Paper(g, 4, 2, 9, 12); Paper(g, 6, 0, 9, 12); break;
    case G_PAGE: Paper(g, 3, 1, 10, 14); Lines(g, 5, 4, 6, 5, 2, LBLUE); break;
    /* ------------------------------------------------ slides */
    case G_NEWSLIDE: Paper(g, 1, 2, 13, 10); R(g, 3, 4, 9, 2, ORANGE); Lines(g, 3, 8, 8, 2, 2, GREY); R(g, 12, 9, 2, 6, GREEN); R(g, 10, 11, 6, 2, GREEN); break;
    case G_PLAY: for (LONG i = 0; i < 7; i++) R(g, 4 + i, 2 + i, 1, 13 - 2 * i, GREEN); break;
    case G_TRANSITION: Paper(g, 1, 3, 8, 7); R(g, 7, 6, 8, 7, RGB(255, 210, 150)); F(g, 7, 6, 8, 7, ORANGE); break;
    case G_SORTER: for (LONG i = 0; i < 4; i++) Paper(g, 1 + (i % 2) * 8, 2 + (i / 2) * 7, 6, 5); break;
    case G_NOTES: Paper(g, 1, 1, 14, 8); R(g, 1, 10, 14, 5, RGB(255, 245, 200)); F(g, 1, 10, 14, 5, EDGE); Lines(g, 3, 12, 9, 1, 1, GREY); break;
    /* ------------------------------------------------ mail, calendar, people */
    case G_MAIL: Envelope(g, 1, 3, 14, 10, RGB(255, 246, 214)); break;
    case G_REPLY: case G_REPLYALL: case G_FORWARD: {
        BOOLEAN fwd = gl == G_FORWARD;
        Envelope(g, 4, 5, 11, 9, RGB(255, 246, 214));
        LONG ax = fwd ? 11 : 1;
        Arrow(g, fwd ? ax + 1 : ax, 4, fwd, fwd ? BLUE : PURPLE);
        R(g, fwd ? 7 : 4, 3, 5, 2, fwd ? BLUE : PURPLE);
        if (gl == G_REPLYALL) { Arrow(g, 1, 9, FALSE, PURPLE); }
        break;
    }
    case G_SENDRECV: Envelope(g, 3, 5, 10, 8, RGB(255, 246, 214)); Arrow(g, 1, 3, FALSE, GREEN); Arrow(g, 12, 13, TRUE, BLUE); break;
    case G_INBOX: RR(g, 1, 5, 14, 10, 1, RGB(140, 180, 230), BLUE); R(g, 4, 8, 8, 2, PAPER); Envelope(g, 4, 1, 8, 6, RGB(255, 246, 214)); break;
    case G_FOLDER: RR(g, 1, 3, 14, 11, 1, GOLD, RGB(220, 160, 40)); R(g, 1, 2, 6, 2, RGB(220, 160, 40)); break;
    case G_ATTACH: for (LONG i = 0; i < 10; i++) { R(g, 5, 3 + i, 1, 1, GREY); R(g, 10, 2 + i, 1, 1, GREY); } R(g, 6, 13, 4, 1, GREY); R(g, 6, 1, 4, 1, GREY); R(g, 7, 4, 1, 7, GREY); break;
    case G_FLAG: R(g, 3, 1, 1, 14, ink); for (LONG i = 0; i < 6; i++) R(g, 4, 2 + i, 9 - (i % 3), 1, RED); break;
    case G_CONTACT: Paper(g, 1, 2, 14, 12); Person(g, 3, 4, BLUE); Lines(g, 11, 6, 3, 3, 2, GREY); break;
    case G_PEOPLE: Person(g, 1, 3, BLUE); Person(g, 7, 5, GREEN); break;
    case G_INVITE: Person(g, 1, 3, BLUE); R(g, 12, 3, 2, 8, GREEN); R(g, 9, 6, 8, 2, GREEN); break;
    case G_ACCOUNT: Person(g, 1, 3, BLUE); Envelope(g, 8, 8, 8, 6, RGB(255, 246, 214)); break;
    case G_TASK: case G_TODO: Paper(g, 1, 1, 14, 14); Check(g, 3, 6, GREEN); Lines(g, 9, 5, 4, 3, 3, GREY); break;
    case G_STAR: case G_TAG: for (LONG i = 0; i < 6; i++) { R(g, 8 - i, 2 + i * 2, 1 + 2 * i, 2, GOLD); } R(g, 2, 7, 12, 2, GOLD); break;
    case G_DISCUSS: RR(g, 1, 1, 10, 8, 3, LBLUE, BLUE); RR(g, 5, 6, 10, 8, 3, RGB(255, 230, 160), ORANGE); break;
    /* ------------------------------------------------ notebook */
    case G_NOTEBOOK: RR(g, 2, 1, 12, 14, 1, RGB(170, 110, 180), PURPLE); for (LONG i = 0; i < 5; i++) R(g, 1, 3 + i * 3, 3, 1, ink); R(g, 6, 4, 6, 3, PAPER); break;
    case G_SECTION: RR(g, 1, 4, 14, 11, 1, PAPER, RGB(236, 238, 242)); F(g, 1, 4, 14, 11, EDGE); RR(g, 2, 1, 5, 4, 1, RGB(120, 170, 230), BLUE); RR(g, 8, 1, 5, 4, 1, RGB(255, 200, 120), ORANGE); break;
    case G_PEN: Pencil(g, 3, 3, BLUE); break;
    /* ------------------------------------------------ database */
    case G_DATABASE: Cylinder(g, 2, 1, 12, 14, RGB(200, 70, 70)); break;
    case G_DATASHEET: Grid(g, 1, 2, 14, 12, 3, 4, RGB(200, 80, 80)); break;
    case G_DESIGN: for (LONG i = 0; i < 12; i++) R(g, 2, 2 + i, 1 + i, 1, RGB(120, 160, 220)); R(g, 2, 13, 13, 1, ink); for (LONG i = 0; i < 4; i++) R(g, 4 + i * 3, 12, 1, 2, ink); break;
    case G_QUERY: Grid(g, 1, 4, 10, 11, 2, 3, RGB(200, 80, 80)); Disk(g, 8, 1, 7, LBLUE, BLUE); Text(g, "?", 11, 7, 5, TRUE, FALSE, FALSE, PAPER); break;
    case G_FORM: Paper(g, 1, 1, 14, 14); for (LONG i = 0; i < 3; i++) { R(g, 3, 4 + i * 4, 3, 1, ink); R(g, 7, 3 + i * 4, 6, 3, PAPER); F(g, 7, 3 + i * 4, 6, 3, BLUE); } break;
    case G_REPORT: Paper(g, 2, 1, 12, 14); R(g, 4, 3, 8, 2, RGB(200, 80, 80)); Lines(g, 4, 7, 8, 4, 2, GREY); break;
    case G_KEY: Disk(g, 1, 3, 7, GOLD, ORANGE); R(g, 3, 5, 3, 3, PAPER); R(g, 7, 6, 8, 2, ORANGE); R(g, 12, 8, 2, 3, ORANGE); break;
    case G_ROWADD: Grid(g, 1, 1, 12, 10, 2, 3, 0); R(g, 11, 9, 2, 6, GREEN); R(g, 9, 11, 6, 2, GREEN); break;
    case G_ROWDEL: Grid(g, 1, 1, 12, 10, 2, 3, 0); for (LONG i = 0; i < 5; i++) { R(g, 9 + i, 9 + i, 2, 2, RED); R(g, 13 - i, 9 + i, 2, 2, RED); } break;
    case G_FIELD: Paper(g, 1, 4, 14, 8); R(g, 3, 7, 1, 3, ink); Lines(g, 5, 7, 7, 1, 1, GREY); break;
    case G_RUN: Text(g, "!", 8, 14, 15, TRUE, FALSE, FALSE, RED); break;
    /* ------------------------------------------------ forms */
    case G_TEXTFIELD: R(g, 1, 4, 14, 8, PAPER); F(g, 1, 4, 14, 8, EDGE); R(g, 3, 6, 1, 4, ink); break;
    case G_NUMBERFIELD: R(g, 1, 4, 14, 8, PAPER); F(g, 1, 4, 14, 8, EDGE); Text(g, "12", 8, 11, 6, TRUE, FALSE, FALSE, BLUE); break;
    case G_CHECKBOX: R(g, 3, 3, 10, 10, PAPER); F(g, 3, 3, 10, 10, EDGE); Check(g, 4, 7, GREEN); break;
    case G_DROPDOWN: R(g, 1, 4, 14, 8, PAPER); F(g, 1, 4, 14, 8, EDGE); R(g, 10, 5, 4, 6, LBLUE); for (LONG i = 0; i < 3; i++) R(g, 10 + i / 2 + (i > 0), 7 + i, 3 - i, 1, ink); break;
    case G_DATE: R(g, 1, 4, 10, 8, PAPER); F(g, 1, 4, 10, 8, EDGE); Paper(g, 9, 6, 6, 8); R(g, 9, 6, 6, 2, RED); break;
    case G_OPTION: Disk(g, 3, 3, 10, PAPER, RGB(230, 234, 240)); RF(g, 3, 3, 10, 10, 5, EDGE); Disk(g, 6, 6, 4, GREEN, GREEN); break;
    case G_HEADING: Text(g, "H", 8, 13, 14, TRUE, FALSE, FALSE, BLUE); break;
    case G_LIST: for (LONG i = 0; i < 4; i++) { R(g, 1, 2 + i * 4, 2, 2, ink); R(g, 5, 2 + i * 4, 10, 2, GREY); } break;
    case G_PREVIEW: Paper(g, 1, 1, 10, 13); Disk(g, 6, 6, 9, PAPER, RGB(220, 236, 255)); RF(g, 6, 6, 9, 9, 4, BLUE); break;
    /* ------------------------------------------------ web */
    case G_WEB: Disk(g, 1, 1, 14, RGB(120, 190, 255), BLUE); R(g, 4, 4, 5, 4, GREEN); R(g, 8, 9, 4, 3, GREEN); R(g, 1, 8, 14, 1, ARGB(90, 255, 255, 255)); break;
    case G_PUBLISH: Disk(g, 1, 4, 11, RGB(120, 190, 255), BLUE); R(g, 3, 7, 4, 3, GREEN); R(g, 12, 3, 2, 9, ORANGE); for (LONG i = 0; i < 3; i++) R(g, 12 - i, 3 + i, 2 + 2 * i, 1, ORANGE); break;
    case G_CODE: Text(g, "</>", 8, 12, 10, TRUE, FALSE, FALSE, BLUE); break;
    case G_SPLIT: Paper(g, 1, 1, 14, 14); R(g, 1, 8, 14, 1, EDGE); R(g, 3, 3, 10, 3, LBLUE); Text(g, "<>", 8, 14, 6, TRUE, FALSE, FALSE, BLUE); break;
    case G_DOCLIB: RR(g, 1, 4, 14, 11, 1, GOLD, RGB(220, 160, 40)); Paper(g, 4, 1, 8, 9); Lines(g, 6, 3, 4, 3, 2, LBLUE); break;
    /* ------------------------------------------------ the programs */
    case G_WRITE: Tile(g, RGB(70, 130, 220), RGB(30, 80, 160)); Lines(g, 4, 4, 8, 4, 2, PAPER); Pencil(g, 6, 5, GOLD); break;
    case G_SHEETS: Tile(g, RGB(70, 170, 100), RGB(30, 115, 60)); R(g, 3, 3, 10, 10, ARGB(0, 0, 0, 0)); F(g, 3, 3, 10, 10, PAPER); R(g, 3, 6, 10, 1, PAPER); R(g, 6, 3, 1, 10, PAPER); R(g, 9, 3, 1, 10, PAPER); break;
    case G_SHOW: Tile(g, RGB(240, 130, 70), RGB(200, 70, 30)); F(g, 3, 3, 10, 8, PAPER); R(g, 5, 7, 2, 3, PAPER); R(g, 8, 5, 2, 5, PAPER); R(g, 7, 11, 2, 2, PAPER); break;
    case G_PUBLISHER: Tile(g, RGB(40, 160, 150), RGB(10, 110, 100)); R(g, 4, 3, 8, 10, PAPER); R(g, 5, 4, 6, 4, RGB(110, 200, 190)); Lines(g, 5, 9, 6, 2, 2, GREY); break;
    case G_BASE: Tile(g, RGB(200, 70, 70), RGB(150, 30, 40)); RR(g, 4, 4, 8, 9, 2, PAPER, RGB(235, 225, 225)); R(g, 4, 7, 8, 1, RGB(200, 70, 70)); R(g, 4, 10, 8, 1, RGB(200, 70, 70)); break;
    case G_MAILAPP: Tile(g, RGB(40, 120, 220), RGB(10, 70, 160)); Envelope(g, 3, 4, 10, 8, PAPER); break;
    case G_NOTEAPP: Tile(g, RGB(160, 80, 170), RGB(110, 40, 120)); R(g, 4, 3, 8, 10, PAPER); for (LONG i = 0; i < 4; i++) R(g, 3, 4 + i * 2, 2, 1, RGB(110, 40, 120)); Pencil(g, 6, 4, GOLD); break;
    case G_FORMSAPP: Tile(g, RGB(110, 90, 200), RGB(70, 50, 150)); for (LONG i = 0; i < 3; i++) { R(g, 3, 4 + i * 3, 2, 1, PAPER); R(g, 6, 3 + i * 3, 7, 2, PAPER); } break;
    case G_FILLAPP: Tile(g, RGB(110, 90, 200), RGB(70, 50, 150)); R(g, 3, 3, 10, 10, PAPER); Check(g, 5, 7, GREEN); break;
    case G_WORKSPACE: Tile(g, RGB(30, 150, 200), RGB(10, 100, 150)); RR(g, 3, 4, 7, 7, 1, PAPER, PAPER); RR(g, 6, 7, 7, 7, 1, RGB(200, 235, 250), RGB(200, 235, 250)); break;
    case G_PAGESAPP: Tile(g, RGB(30, 160, 120), RGB(10, 110, 80)); Disk(g, 3, 3, 10, PAPER, RGB(220, 240, 230)); R(g, 5, 5, 3, 3, GREEN); R(g, 8, 8, 3, 2, GREEN); break;
    case G_NONE: break;
    default: break;
    }
}

VOID OfcGlyph(PSURFACE s, RECT r, UCHAR Glyph, ULONG Ink)
{
    GC g = { s, (r.left + r.right) / 2 - 8, (r.top + r.bottom) / 2 - 8, 1, Ink };
    Draw(&g, Glyph);
}

VOID OfcGlyphLarge(PSURFACE s, RECT r, UCHAR Glyph)
{
    GC g = { s, (r.left + r.right) / 2 - 16, (r.top + r.bottom) / 2 - 16, 2, RGB(36, 42, 54) };
    Draw(&g, Glyph);
}
