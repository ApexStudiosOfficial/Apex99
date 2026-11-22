/*
 * sheets.c - Apex Sheets, Apex Office's spreadsheet: the grid, editing,
 * formatting, sorting, AutoSum, charts, and files (.asx keeps everything;
 * .csv trades with other spreadsheets).
 */
#include "sheets.h"

static SHWINDOW Win;
static const PCSTR Templates[] = { "Blank workbook", "Monthly budget", "Expense report", "Sales report", "Grade book" };
static const OFC_APP App = { "Apex Sheets", RGB(33, 115, 70), RGB(22, 84, 50), OBS_DOCUMENT, Templates, ARRAYSIZE(Templates),
                             G_SHEETS, "Spreadsheets: budgets, lists, formulas and charts" };

#define HDR_W    46
#define HDR_H    22
#define ROW_H    22
#define FBAR_H   32
#define SCROLL_W 15

enum { EL_GRID = 50, EL_COLHDR, EL_ROWHDR, EL_FBAR, EL_VSCROLL, EL_HSCROLL, EL_CORNER, EL_COLEDGE, EL_CHART = 60 };
enum {
    ID_PASTE = OFC_FIRST, ID_CUT, ID_COPY, ID_BOLD, ID_ITALIC, ID_UNDER, ID_COLOR, ID_FILL, ID_BORDER, ID_ALEFT, ID_ACENTER,
    ID_ARIGHT, ID_FORMAT, ID_CURRENCY, ID_PERCENT, ID_COMMA, ID_SUM, ID_SORTUP, ID_SORTDOWN, ID_CHART, ID_UNDO, ID_REDO,
    ID_FONT, ID_SAVE, ID_COLCHART, ID_LINECHART, ID_PIECHART, ID_CLEAR, ID_FUNCTION, ID_SORTUP2, ID_SORTDOWN2, ID_SUM2,
    ID_FONTDLG, ID_NUMDLG, ID_INTEGER,
};
enum { M_FILE = 2000, M_FORMAT = 2100, M_CHART = 2200, M_FUNC = 2300 };
enum { F_NEW, F_OPEN, F_SAVE, F_SAVEAS, F_SEP, F_CLOSE };

static const OFC_ITEM ClipItems[] = {
    { ID_PASTE, OB_BUTTON, G_PASTE, OF_LARGE, "Paste", 0, "Paste (Ctrl+V)\nAdd content from the Clipboard to the selected cells." },
    { ID_CUT, OB_BUTTON, G_CUT, 0, "Cut", 0, "Cut (Ctrl+X)\nCut the selection and put it on the Clipboard." },
    { ID_COPY, OB_BUTTON, G_COPY, OF_ROW, "Copy", 0, "Copy (Ctrl+C)\nCopy the selection and put it on the Clipboard." },
};
static const OFC_ITEM FontItems[] = {
    { ID_FONT, OB_DROP, 0, 0, "Apex Body", 140, "Font\nChange the font face of the selected cells." },
    { ID_BOLD, OB_TOGGLE, G_BOLD, OF_NOLABEL | OF_ROW, NULL, 0, "Bold (Ctrl+B)\nMake the selected text bold." },
    { ID_ITALIC, OB_TOGGLE, G_ITALIC, OF_NOLABEL, NULL, 0, "Italic (Ctrl+I)\nItalicize the selected text." },
    { ID_UNDER, OB_TOGGLE, G_UNDERLINE, OF_NOLABEL, NULL, 0, "Underline (Ctrl+U)\nUnderline the selected text." },
    { ID_BORDER, OB_TOGGLE, G_BORDER, OF_NOLABEL, NULL, 0, "Borders\nPut borders around the selected cells." },
    { ID_FILL, OB_COLOR, G_FILL, OF_NOLABEL, NULL, 0, "Fill Color\nColor the background of the selected cells." },
    { ID_COLOR, OB_COLOR, G_TEXTCOLOR, OF_NOLABEL, NULL, 0, "Font Color\nChange the text color." },
};
static const OFC_ITEM AlignItems[] = {
    { ID_ALEFT, OB_TOGGLE, G_ALEFT, OF_NOLABEL, NULL, 0, "Align Text Left\nAlign the text to the left." },
    { ID_ACENTER, OB_TOGGLE, G_ACENTER, OF_NOLABEL, NULL, 0, "Center\nCenter the text." },
    { ID_ARIGHT, OB_TOGGLE, G_ARIGHT, OF_NOLABEL, NULL, 0, "Align Text Right\nAlign the text to the right." },
};
static const OFC_ITEM NumberItems[] = {
    { ID_FORMAT, OB_DROP, 0, 0, "General", 112, "Number Format\nChoose how the values in the cells are displayed." },
    { ID_CURRENCY, OB_BUTTON, G_CURRENCY, OF_NOLABEL | OF_ROW, NULL, 0, "Accounting Number Format\nShow the value as currency." },
    { ID_PERCENT, OB_BUTTON, G_PERCENT, OF_NOLABEL, NULL, 0, "Percent Style (Ctrl+Shift+%)\nShow the value as a percentage." },
    { ID_COMMA, OB_BUTTON, G_COMMA, OF_NOLABEL, NULL, 0, "Comma Style\nShow the value with two decimal places." },
    { ID_INTEGER, OB_BUTTON, G_DECDEC, OF_NOLABEL, NULL, 0, "Decrease Decimal\nShow the value as a whole number." },
};
static const OFC_ITEM EditItems[] = {
    { ID_SUM, OB_BUTTON, G_SUM, 0, "AutoSum", 0, "AutoSum (Alt+=)\nAdd up the numbers above or to the left; the total goes in the selected cell." },
    { ID_SORTUP, OB_BUTTON, G_SORTUP, OF_ROW, "Sort A to Z", 0, "Sort A to Z\nSort the rows by the current column, lowest first." },
    { ID_CLEAR, OB_BUTTON, G_CLEARFMT, OF_ROW, "Clear", 0, "Clear\nDelete the contents of the selected cells." },
};
static const OFC_GROUP HomeGroups[] = {
    OFC_GROUP_OF("Clipboard", ClipItems, 0), OFC_GROUP_OF("Font", FontItems, ID_FONTDLG), OFC_GROUP_OF("Alignment", AlignItems, 0),
    OFC_GROUP_OF("Number", NumberItems, ID_NUMDLG), OFC_GROUP_OF("Editing", EditItems, 0),
};
static const OFC_ITEM ChartItems[] = {
    { ID_COLCHART, OB_BUTTON, G_CHART, OF_LARGE, "Column", 0, "Insert Column Chart\nCompare values across categories with vertical bars. Select the cells to chart first." },
    { ID_LINECHART, OB_BUTTON, G_REFRESH, OF_LARGE, "Line", 0, "Insert Line Chart\nShow trends over time. Select the cells to chart first." },
    { ID_PIECHART, OB_BUTTON, G_THEME, OF_LARGE, "Pie", 0, "Insert Pie Chart\nShow the parts of a whole. Select the cells to chart first." },
};
static const OFC_GROUP InsertGroups[] = { OFC_GROUP_OF("Charts", ChartItems, 0) };
static const OFC_ITEM FuncItems[] = {
    { ID_FUNCTION, OB_MENU, G_FX, OF_LARGE, "Insert\nFunction", 0, "Insert Function (Shift+F3)\nStart a formula with a function: SUM, AVERAGE, IF and more." },
    { ID_SUM2, OB_BUTTON, G_SUM, OF_LARGE, "AutoSum", 0, "AutoSum\nAdd up the numbers above or to the left." },
};
static const OFC_GROUP FormulaGroups[] = { OFC_GROUP_OF("Function Library", FuncItems, 0) };
static const OFC_ITEM SortItems[] = {
    { ID_SORTUP2, OB_BUTTON, G_SORTUP, OF_LARGE, "Sort\nA to Z", 0, "Sort Smallest to Largest\nSort the rows by the current column." },
    { ID_SORTDOWN2, OB_BUTTON, G_SORTDOWN, OF_LARGE, "Sort\nZ to A", 0, "Sort Largest to Smallest\nSort the rows by the current column, largest first." },
};
static const OFC_GROUP DataGroups[] = { OFC_GROUP_OF("Sort & Filter", SortItems, 0) };
static const OFC_TAB Tabs[] = { OFC_TAB_OF("Home", HomeGroups), OFC_TAB_OF("Insert", InsertGroups), OFC_TAB_OF("Formulas", FormulaGroups), OFC_TAB_OF("Data", DataGroups) };
static const OFC_ITEM Qat[] = {
    { ID_SAVE, OB_BUTTON, G_SAVE, 0, "Save", 0, "Save (Ctrl+S)" },
    { ID_UNDO, OB_BUTTON, G_UNDO, 0, "Undo", 0, "Undo (Ctrl+Z)" },
    { ID_REDO, OB_BUTTON, G_REDO, 0, "Redo", 0, "Redo (Ctrl+Y)" },
};
static PCSTR const Functions[] = { "SUM", "AVERAGE", "COUNT", "MIN", "MAX", "IF", "ROUND", "MEDIAN", "COUNTIF", "SUMIF", "CONCATENATE", "UPPER", "LEN", "ABS", "SQRT" };
static const PCSTR FormatNames[NF_COUNT] = { "General", "Number", "Currency", "Percent", "Whole number" };

static LONG CurR, CurC, AncR, AncC, TopRow, LeftCol;
static BOOLEAN Editing;
static SH_EDIT Edit;
static BOOLEAN Modified;
static WCHAR Path[260];
static CHAR DocName[128] = "Book1";
static OFC_BAR Bar;
static VOID Execute(OFC_COMMAND *c);
static LONG NewTemplate = -1;
static CHAR TitleBuf[200];
static CHAR Status[160];
static BOOLEAN CaretOn = TRUE;
static ULONGLONG CaretAt;
static int SelChart = -1;
static LONG DragX, DragY, DragA, DragB, ResizeCol = -1;
static int ChartMenuFor = -1;

/* ------------------------------------------------------------ geometry */
static RECT Grid(VOID) { RECT c = OfcContentRect(&Bar, ShClientRect(&Win)); c.top += FBAR_H; c.right -= SCROLL_W; c.bottom -= SCROLL_W; return c; }
static RECT Cells_(VOID) { RECT g = Grid(); g.left += HDR_W; g.top += HDR_H; return g; }
static LONG ColX(LONG c) { LONG x = 0; for (LONG k = 0; k < c && k < MAX_COLS; k++) x += ColW[k]; return x; }   /* sheet pixels */
static LONG ScreenX(LONG c) { return Cells_().left + ColX(c) - ColX(LeftCol); }
static LONG ScreenY(LONG r) { return Cells_().top + (r - TopRow) * ROW_H; }
static LONG VisibleRows(VOID) { RECT g = Cells_(); return (g.bottom - g.top) / ROW_H; }
static LONG LastVisibleCol(VOID) { RECT g = Cells_(); LONG c = LeftCol; LONG x = g.left; while (c < MAX_COLS && x + ColW[c] <= g.right) x += ColW[c++]; return c - 1; }
static LONG SelR1(VOID) { return MIN(CurR, AncR); }
static LONG SelR2(VOID) { return MAX(CurR, AncR); }
static LONG SelC1(VOID) { return MIN(CurC, AncC); }
static LONG SelC2(VOID) { return MAX(CurC, AncC); }
/* a whole row or column picked: only the part that's in use */
static LONG UseR2(VOID) { LONG r = SelR2(); return r - SelR1() > 500 ? MAX(SelR1(), (LONG)MaxRowUsed) : r; }
static LONG UseC2(VOID) { LONG c = SelC2(); return c - SelC1() > 60 ? MAX(SelC1(), (LONG)MaxColUsed) : c; }

static VOID ColName(LONG c, PCHAR o) { ULONG n = 0; if (c >= 26) o[n++] = (CHAR)('A' + c / 26 - 1); o[n++] = (CHAR)('A' + c % 26); o[n] = 0; }

static VOID ShowCell(LONG r, LONG c)
{
    if (r < TopRow) TopRow = r;
    if (r >= TopRow + VisibleRows()) TopRow = r - VisibleRows() + 1;
    if (c < LeftCol) LeftCol = c;
    while (c > LastVisibleCol() && LeftCol < c) LeftCol++;
    TopRow = MAX(TopRow, 0);
}

/* ------------------------------------------------------------ saving and loading (.asx) */
static VOID Escape(OFC_BUF *B, PCSTR s)
{
    for (; *s; s++) {
        if (*s == '\\') OfcPuts(B, "\\\\");
        else if (*s == '\n') OfcPuts(B, "\\n");
        else if (*s == '\t') OfcPuts(B, "\\t");
        else OfcPut(B, s, 1);
    }
}

static VOID Serialize(OFC_BUF *B)
{
    OfcPuts(B, "APEXSHEETS 1\r\n");
    for (LONG c = 0; c < MAX_COLS; c++) if (ColW[c] != 80) OfcPrintf(B, "col %ld %u\r\n", c, ColW[c]);
    for (ULONG i = 0; i < CellCount(); i++) {
        CELL *c = CellAt(i);
        if (!c->Input && !c->Flags && !c->Align && !c->Fmt && !c->Color && !c->Fill && !c->Family) continue;
        CHAR n[12];
        CellName(c->Row, c->Col, n);
        OfcPrintf(B, "cell %s %x %x %x %x %x %x\t", n, c->Flags, c->Align, c->Fmt, c->Color, c->Fill, c->Family);
        Escape(B, c->Input ? c->Input : "");
        OfcPuts(B, "\r\n");
    }
    for (int k = 0; k < MAX_CHARTS; k++) {
        CHART *h = &Charts[k];
        if (!h->Used) continue;
        OfcPrintf(B, "chart %u %u %u %u %u %ld %ld %ld %ld\t", h->Kind, h->R1, h->C1, h->R2, h->C2, h->X, h->Y, h->W, h->H);
        Escape(B, h->Title);
        OfcPuts(B, "\r\n");
    }
}

static ULONG Hex(PCSTR *s) { ULONG v = 0; while (**s == ' ') (*s)++; while (isdigit_(**s) || ((**s | 32) >= 'a' && (**s | 32) <= 'f')) { v = v * 16 + (ULONG)(isdigit_(**s) ? **s - '0' : (**s | 32) - 'a' + 10); (*s)++; } return v; }
static LONG Dec(PCSTR *s) { LONG v = 0; BOOLEAN neg = FALSE; while (**s == ' ') (*s)++; if (**s == '-') { neg = TRUE; (*s)++; } while (isdigit_(**s)) v = v * 10 + (*(*s)++ - '0'); return neg ? -v : v; }

static VOID Unescape(PCSTR s, PCHAR o, ULONG size)
{
    ULONG n = 0;
    for (; *s && n + 1 < size; s++) {
        if (*s == '\\' && s[1]) { s++; o[n++] = *s == 'n' ? '\n' : *s == 't' ? '\t' : *s; }
        else o[n++] = *s;
    }
    o[n] = 0;
}

static BOOLEAN Deserialize(PCHAR t)
{
    SheetClear();
    if (strncmp(t, "APEXSHEETS", 10)) return FALSE;
    CHAR buf[1024];
    for (PCHAR line = t; line && *line;) {
        PCHAR next = strchr(line, '\n');
        if (next) *next++ = 0;
        ULONG n = (ULONG)strlen(line);
        if (n && line[n - 1] == '\r') line[n - 1] = 0;
        PCSTR p = line;
        if (!strncmp(p, "col ", 4)) { p += 4; LONG c = Dec(&p); LONG w = Dec(&p); if (c >= 0 && c < MAX_COLS) ColW[c] = (USHORT)CLAMP(w, 12, 600); }
        else if (!strncmp(p, "cell ", 5)) {
            p += 5;
            LONG r, c;
            if (ParseRef(&p, &r, &c, NULL, NULL)) {
                CELL *cl = CellMake((ULONG)r, (ULONG)c);
                if (cl) {
                    cl->Flags = (UCHAR)Hex(&p); cl->Align = (UCHAR)Hex(&p); cl->Fmt = (UCHAR)Hex(&p); cl->Color = Hex(&p); cl->Fill = Hex(&p); cl->Family = (UCHAR)MIN(Hex(&p), (ULONG)DF_COUNT);
                    PCSTR tab = strchr(p, '\t');
                    if (tab) { Unescape(tab + 1, buf, sizeof(buf)); UCHAR keep = cl->Fmt; CellSetInput(cl, buf); cl->Fmt = keep; }
                }
            }
        } else if (!strncmp(p, "chart ", 6)) {
            p += 6;
            for (int k = 0; k < MAX_CHARTS; k++) if (!Charts[k].Used) {
                CHART *h = &Charts[k];
                h->Used = TRUE;
                h->Kind = (UCHAR)Dec(&p); h->R1 = (USHORT)Dec(&p); h->C1 = (USHORT)Dec(&p); h->R2 = (USHORT)Dec(&p); h->C2 = (USHORT)Dec(&p);
                h->X = Dec(&p); h->Y = Dec(&p); { LONG cw = Dec(&p), ch = Dec(&p); h->W = CLAMP(cw, 120, 900); h->H = CLAMP(ch, 90, 700); }
                PCSTR tab = strchr(p, '\t');
                if (tab) Unescape(tab + 1, h->Title, sizeof(h->Title));
                break;
            }
        }
        line = next;
    }
    Recalculate();
    return TRUE;
}

/* ------------------------------------------------------------ undo */
#define UNDOS 30
static PCHAR Undo[UNDOS], Redo[UNDOS];
static ULONG UndoCount, RedoCount;

static PCHAR Snapshot(VOID)
{
    OFC_BUF b = { 0 };
    Serialize(&b);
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

static VOID DoUndo(BOOLEAN IsRedo)
{
    PCHAR *from = IsRedo ? Redo : Undo, *to = IsRedo ? Undo : Redo;
    ULONG *fc = IsRedo ? &RedoCount : &UndoCount, *tc = IsRedo ? &UndoCount : &RedoCount;
    if (!*fc) return;
    PCHAR now = Snapshot();
    if (now) { if (*tc == UNDOS) ExFreePool(now); else to[(*tc)++] = now; }
    PCHAR s = from[--*fc];
    Deserialize(s);
    ExFreePool(s);
    Modified = TRUE;
}

static VOID ClearUndo(VOID)
{
    while (UndoCount) ExFreePool(Undo[--UndoCount]);
    while (RedoCount) ExFreePool(Redo[--RedoCount]);
}

/* ------------------------------------------------------------ editing */
static VOID Changed(VOID)
{
    Modified = TRUE;
    Recalculate();
    ShInvalidateWindow(&Win);
}

static VOID StartEdit(BOOLEAN Replace)
{
    CELL *c = CellGet((ULONG)CurR, (ULONG)CurC);
    Editing = TRUE;
    ShEditSet(&Edit, Replace || !c || !c->Input ? "" : c->Input, FALSE);
    Edit.Caret = Edit.Len;
    CaretOn = TRUE;
    CaretAt = ShTicks();
}

static VOID Commit(VOID)
{
    if (!Editing) return;
    Editing = FALSE;
    CELL *c = CellGet((ULONG)CurR, (ULONG)CurC);
    PCSTR old = c && c->Input ? c->Input : "";
    if (!strcmp(old, Edit.Text)) { ShInvalidateWindow(&Win); return; }
    PushUndo();
    /* formulas are kept in capitals, like Excel shows them */
    CHAR t[260];
    strcpy(t, Edit.Text);
    if (t[0] == '=') { BOOLEAN q = FALSE; for (PCHAR p = t; *p; p++) { if (*p == '"') q = !q; else if (!q) *p = (CHAR)toupper_(*p); } }
    if (!c && t[0]) c = CellMake((ULONG)CurR, (ULONG)CurC);
    if (c) CellSetInput(c, t);
    Changed();
}

static VOID MoveTo(LONG r, LONG c, BOOLEAN Extend)
{
    if (Editing) Commit();
    CurR = CLAMP(r, 0, MAX_ROWS - 1);
    CurC = CLAMP(c, 0, MAX_COLS - 1);
    if (!Extend) { AncR = CurR; AncC = CurC; }
    SelChart = -1;
    ShowCell(CurR, CurC);
    Status[0] = 0;
    ShInvalidateWindow(&Win);
}

typedef VOID (*CELL_FN)(CELL *C, ULONG Arg);
static VOID FnClear(CELL *c, ULONG a);
static VOID ForSelection(CELL_FN Fn, ULONG Arg)
{
    if (Editing) Commit();
    PushUndo();
    for (LONG r = SelR1(); r <= UseR2(); r++)
        for (LONG c = SelC1(); c <= UseC2(); c++) {
            CELL *cl = Fn == FnClear ? CellGet((ULONG)r, (ULONG)c) : CellMake((ULONG)r, (ULONG)c);
            if (cl) Fn(cl, Arg);
        }
    Changed();
}
static VOID FnFlag(CELL *c, ULONG a) { if (a & 0x100) c->Flags |= (UCHAR)a; else c->Flags &= (UCHAR)~a; }
static VOID FnAlign(CELL *c, ULONG a) { c->Align = (UCHAR)a; }
static VOID FnFmt(CELL *c, ULONG a) { c->Fmt = (UCHAR)a; }
static VOID FnColor(CELL *c, ULONG a) { c->Color = a; }
static VOID FnFill(CELL *c, ULONG a) { c->Fill = a; }
static VOID FnFamily(CELL *c, ULONG a) { c->Family = (UCHAR)(a + 1); }
static VOID FnClear(CELL *c, ULONG a) { UNREFERENCED_PARAMETER(a); CellClear(c, FALSE); }

static BOOLEAN AllFlag(UCHAR f)
{
    for (LONG r = SelR1(); r <= UseR2(); r++)
        for (LONG c = SelC1(); c <= UseC2(); c++) { CELL *cl = CellGet((ULONG)r, (ULONG)c); if (!cl || !(cl->Flags & f)) return FALSE; }
    return TRUE;
}
static VOID ToggleFlag(UCHAR f) { ForSelection(FnFlag, AllFlag(f) ? f : (0x100u | f)); }

/* ------------------------------------------------------------ the clipboard */
typedef struct { PCHAR Input; UCHAR Flags, Align, Fmt, Family; ULONG Color, Fill; } CLIPCELL;
static CLIPCELL *Clip;
static LONG ClipR, ClipC, ClipRows, ClipCols;
static PCHAR ClipText;

static VOID FreeClip(VOID)
{
    if (Clip) { for (LONG i = 0; i < ClipRows * ClipCols; i++) if (Clip[i].Input) ExFreePool(Clip[i].Input); ExFreePool(Clip); Clip = NULL; }
    if (ClipText) { ExFreePool(ClipText); ClipText = NULL; }
}

static VOID Copy(VOID)
{
    if (Editing) { ShSetClipboardText(Edit.Text, Edit.Len); return; }
    FreeClip();
    ClipR = SelR1(); ClipC = SelC1(); ClipRows = UseR2() - SelR1() + 1; ClipCols = UseC2() - SelC1() + 1;
    if (ClipRows * ClipCols > 20000) { ClipRows = ClipCols = 0; return; }
    Clip = ExAllocatePoolZero(NonPagedPool, sizeof(CLIPCELL) * ClipRows * ClipCols, 'pilC');
    OFC_BUF b = { 0 };
    for (LONG r = 0; r < ClipRows; r++) {
        for (LONG c = 0; c < ClipCols; c++) {
            CELL *cl = CellGet((ULONG)(ClipR + r), (ULONG)(ClipC + c));
            if (cl && Clip) {
                CLIPCELL *k = &Clip[r * ClipCols + c];
                if (cl->Input) { ULONG n = (ULONG)strlen(cl->Input); k->Input = ExAllocatePoolWithTag(NonPagedPool, n + 1, 'pilC'); if (k->Input) memcpy(k->Input, cl->Input, n + 1); }
                k->Flags = cl->Flags; k->Align = cl->Align; k->Fmt = cl->Fmt; k->Color = cl->Color; k->Fill = cl->Fill; k->Family = cl->Family;
            }
            CHAR t[256] = "";
            if (cl) FormatValue(cl, t, sizeof(t));
            if (c) OfcPut(&b, "\t", 1);
            OfcPuts(&b, t);
        }
        OfcPut(&b, "\r\n", 2);
    }
    if (b.Data) {
        ShSetClipboardText(b.Data, b.Len);
        ClipText = b.Data;                     /* to know if the clipboard is still ours */
    }
}

static VOID Paste(VOID)
{
    ULONG n;
    PCSTR t = ShGetClipboardText(&n);
    if (Editing) {
        for (ULONG i = 0; t && i < n && Edit.Len + 1 < sizeof(Edit.Text); i++) if (t[i] != '\r' && t[i] != '\n') { KEY_EVENT k = { 0 }; k.Ch = t[i]; ShEditKey(&Edit, &k); }
        ShInvalidateWindow(&Win);
        return;
    }
    if (!t || !n) return;
    PushUndo();
    if (Clip && ClipText && n == strlen(ClipText) && !memcmp(t, ClipText, n)) {
        /* ours: formulas move with the paste, formats come along */
        for (LONG r = 0; r < ClipRows; r++)
            for (LONG c = 0; c < ClipCols; c++) {
                CLIPCELL *k = &Clip[r * ClipCols + c];
                CELL *cl = CellMake((ULONG)(CurR + r), (ULONG)(CurC + c));
                if (!cl) continue;
                if (k->Input && k->Input[0] == '=') {
                    CHAR f[512];
                    ShiftFormula(k->Input, CurR - ClipR, CurC - ClipC, f, sizeof(f));
                    CellSetInput(cl, f);
                } else CellSetInput(cl, k->Input);
                cl->Flags = k->Flags; cl->Align = k->Align; cl->Fmt = k->Fmt; cl->Color = k->Color; cl->Fill = k->Fill; cl->Family = k->Family;
            }
        AncR = CurR + ClipRows - 1; AncC = CurC + ClipCols - 1;
    } else {
        /* text from elsewhere: tabs separate the columns, lines the rows */
        LONG r = CurR, c = CurC;
        CHAR v[260];
        ULONG o = 0;
        for (ULONG i = 0; i <= n; i++) {
            CHAR ch = i < n ? t[i] : '\n';
            if (ch == '\r') continue;
            if (ch == '\t' || ch == '\n') {
                v[o] = 0;
                CELL *cl = o ? CellMake((ULONG)r, (ULONG)c) : CellGet((ULONG)r, (ULONG)c);
                if (cl) CellSetInput(cl, v);
                o = 0;
                if (ch == '\t') c++; else { r++; c = CurC; if (i + 1 >= n) break; }
                continue;
            }
            if (o < sizeof(v) - 1) v[o++] = ch;
        }
    }
    Changed();
}

/* ------------------------------------------------------------ AutoSum and sorting */
static BOOLEAN IsNumberCell(LONG r, LONG c) { VALUE v = CellValue((ULONG)r, (ULONG)c); return v.T == V_NUM; }

static VOID AutoSum(VOID)
{
    if (Editing) Commit();
    LONG r = CurR, c = CurC;
    CHAR a[12], b[12], f[64];
    if (r > 0 && IsNumberCell(r - 1, c)) {
        LONG top = r - 1;
        while (top > 0 && IsNumberCell(top - 1, c)) top--;
        CellName((ULONG)top, (ULONG)c, a); CellName((ULONG)r - 1, (ULONG)c, b);
    } else if (c > 0 && IsNumberCell(r, c - 1)) {
        LONG left = c - 1;
        while (left > 0 && IsNumberCell(r, left - 1)) left--;
        CellName((ULONG)r, (ULONG)left, a); CellName((ULONG)r, (ULONG)c - 1, b);
    } else { strcpy(Status, "AutoSum: put the cell under a column of numbers (or right of a row of them)."); ShDing(); return; }
    _snprintf(f, sizeof(f), "=SUM(%s:%s)", a, b);
    PushUndo();
    CELL *cl = CellMake((ULONG)r, (ULONG)c);
    if (cl) CellSetInput(cl, f);
    Changed();
}

static LONG CompareRows(LONG ra, LONG rb, LONG Col)
{
    VALUE a = CellValue((ULONG)ra, (ULONG)Col), b = CellValue((ULONG)rb, (ULONG)Col);
    /* empty cells go last, then numbers before text */
    if (a.T == V_EMPTY || b.T == V_EMPTY) return a.T == V_EMPTY ? (b.T == V_EMPTY ? 0 : 1) : -1;
    if (a.T == V_NUM && b.T == V_NUM) return a.N < b.N ? -1 : a.N > b.N ? 1 : 0;
    if (a.T == V_NUM) return -1;
    if (b.T == V_NUM) return 1;
    return _stricmp(a.S ? a.S : "", b.S ? b.S : "");
}

static VOID SwapRows(LONG ra, LONG rb, LONG c1, LONG c2)
{
    for (LONG c = c1; c <= c2; c++) {
        CELL *a = CellMake((ULONG)ra, (ULONG)c), *b = CellMake((ULONG)rb, (ULONG)c);
        if (!a || !b) continue;
        CELL t = *a;
        a->Input = b->Input; a->Str = b->Str; a->Kind = b->Kind; a->Num = b->Num; a->Err = b->Err;
        a->Flags = b->Flags; a->Align = b->Align; a->Fmt = b->Fmt; a->Color = b->Color; a->Fill = b->Fill;
        b->Input = t.Input; b->Str = t.Str; b->Kind = t.Kind; b->Num = t.Num; b->Err = t.Err;
        b->Flags = t.Flags; b->Align = t.Align; b->Fmt = t.Fmt; b->Color = t.Color; b->Fill = t.Fill;
    }
}

static VOID Sort(BOOLEAN Down)
{
    if (Editing) Commit();
    LONG r1 = SelR1(), r2 = SelR2(), c1 = SelC1(), c2 = SelC2();
    if (r1 == r2) {
        /* one row picked: sort the block of rows around it, below a header row of text */
        r1 = 0;
        r2 = (LONG)MaxRowUsed;
        c1 = 0;
        c2 = (LONG)MaxColUsed;
        VALUE h = CellValue(0, (ULONG)CurC), h2 = CellValue(1, (ULONG)CurC);
        if (h.T == V_STR && h2.T == V_NUM) r1 = 1;
    }
    PushUndo();
    Recalculate();
    for (LONG i = r1 + 1; i <= r2; i++)                              /* insertion sort: stable */
        for (LONG k = i; k > r1; k--) {
            LONG cmp = CompareRows(k - 1, k, CurC);
            if (Down ? cmp < 0 && CellValue((ULONG)k, (ULONG)CurC).T != V_EMPTY : cmp > 0) { SwapRows(k - 1, k, c1, c2); Recalculate(); }
            else break;
        }
    Changed();
    _snprintf(Status, sizeof(Status), "Sorted %s by column %c", Down ? "Z to A" : "A to Z", 'A' + (CHAR)(CurC % 26));
}

/* ------------------------------------------------------------ charts */
static const ULONG SeriesColors[] = { RGB(68, 114, 196), RGB(237, 125, 49), RGB(165, 165, 165), RGB(255, 192, 0), RGB(91, 155, 213), RGB(112, 173, 71), RGB(38, 68, 120), RGB(158, 72, 14) };

static VOID NewChart(VOID)
{
    if (Editing) Commit();
    if (SelR1() == SelR2() && SelC1() == SelC2()) { strcpy(Status, "Select the cells to chart first (labels and numbers)."); ShDing(); return; }
    for (int k = 0; k < MAX_CHARTS; k++) if (!Charts[k].Used) {
        PushUndo();
        CHART *h = &Charts[k];
        memset(h, 0, sizeof(*h));
        h->Used = TRUE;
        h->R1 = (USHORT)SelR1(); h->C1 = (USHORT)SelC1(); h->R2 = (USHORT)SelR2(); h->C2 = (USHORT)SelC2();
        h->X = ColX(SelC2() + 1) + 24;
        h->Y = SelR1() * ROW_H;
        h->W = 420; h->H = 260;
        VALUE t = CellValue(h->R1, h->C2);
        strcpy(h->Title, t.T == V_STR && t.S ? "" : "Chart");
        if (t.T == V_STR && t.S) strncpy(h->Title, t.S, sizeof(h->Title) - 1);
        SelChart = k;
        Changed();
        return;
    }
    strcpy(Status, "A sheet can have 8 charts.");
}

static RECT ChartRect(CHART *h)
{
    RECT g = Cells_();
    return MakeRect(g.left + h->X - ColX(LeftCol), g.top + h->Y - TopRow * ROW_H, h->W, h->H);
}

static VOID DrawChart(PSURFACE s, CHART *h, BOOLEAN Selected)
{
    RECT r = ChartRect(h);
    GdiFillRect(s, MakeRect(r.left + 3, r.top + 4, h->W, h->H), ARGB(50, 0, 0, 0));
    GdiFillRect(s, r, RGB(255, 255, 255));
    GdiRoundFrame(s, r, 0, Selected ? RGB(33, 115, 70) : RGB(190, 190, 190));
    if (Selected) for (int i = 0; i < 4; i++) GdiFillRect(s, MakeRect(i % 2 ? r.right - 4 : r.left - 3, i / 2 ? r.bottom - 4 : r.top - 3, 7, 7), RGB(33, 115, 70));
    PAPXFONT tf = WebFont(APEX_FONT_SANS, TRUE, FALSE, 16), sf = WebFont(APEX_FONT_SANS, FALSE, FALSE, 12);
    LONG tw = FontMeasure(tf, h->Title);
    FontDraw(s, tf, (r.left + r.right - tw) / 2, r.top + 24, h->Title, RGB(60, 60, 60));
    /* the data: labels down the first column if it's text, series names along the first row if it's text */
    BOOLEAN labelCol = CellValue(h->R1 + (h->R2 > h->R1 ? 1 : 0), h->C1).T == V_STR && h->C2 > h->C1;
    BOOLEAN headRow = h->R2 > h->R1 && CellValue(h->R1, h->C2).T == V_STR;
    LONG r0 = h->R1 + (headRow ? 1 : 0), c0 = h->C1 + (labelCol ? 1 : 0);
    LONG nPts = h->R2 - r0 + 1, nSer = h->C2 - c0 + 1;
    if (nPts <= 0 || nSer <= 0) return;
    nPts = MIN(nPts, 60);
    nSer = MIN(nSer, 8);
    double mn = 0, mx = 0;
    for (LONG p = 0; p < nPts; p++) for (LONG k = 0; k < nSer; k++) { VALUE v = CellValue((ULONG)(r0 + p), (ULONG)(c0 + k)); if (v.T == V_NUM) { if (v.N < mn) mn = v.N; if (v.N > mx) mx = v.N; } }
    if (mx == mn) mx = mn + 1;
    RECT plot = { r.left + 48, r.top + 38, r.right - 16 - (nSer > 1 || h->Kind == 2 ? 90 : 0), r.bottom - 28 };
    RECT clip = s->Clip, pc;
    if (h->Kind == 2) {
        /* a pie of the first series */
        double total = 0;
        for (LONG p = 0; p < nPts; p++) { VALUE v = CellValue((ULONG)(r0 + p), (ULONG)c0); if (v.T == V_NUM && v.N > 0) total += v.N; }
        LONG rad = MIN(plot.right - plot.left, plot.bottom - plot.top) / 2 - 4;
        LONG cx = (plot.left + plot.right) / 2, cy = (plot.top + plot.bottom) / 2;
        if (total > 0 && rad > 4 && IntersectRect(&pc, &clip, &r)) {
            double ends[60];
            double acc = 0;
            for (LONG p = 0; p < nPts; p++) { VALUE v = CellValue((ULONG)(r0 + p), (ULONG)c0); if (v.T == V_NUM && v.N > 0) acc += v.N; ends[p] = acc / total * 6.283185307179586; }
            for (LONG y = -rad; y <= rad; y++) {
                LONG sy = cy + y;
                if (sy < pc.top || sy >= pc.bottom) continue;
                PULONG row = s->Bits + sy * s->Stride;
                for (LONG x = -rad; x <= rad; x++) {
                    if (x * x + y * y > rad * rad) continue;
                    LONG sx = cx + x;
                    if (sx < pc.left || sx >= pc.right) continue;
                    double a = atan2((double)x, (double)-y);
                    if (a < 0) a += 6.283185307179586;
                    LONG p = 0;
                    while (p < nPts - 1 && a > ends[p]) p++;
                    row[sx] = SeriesColors[p % ARRAYSIZE(SeriesColors)];
                }
            }
        }
        for (LONG p = 0; p < nPts && p < 10; p++) {
            CHAR l[64] = "";
            if (labelCol) { VALUE v = CellValue((ULONG)(r0 + p), h->C1); if (v.S) strncpy(l, v.S, sizeof(l) - 1); } else _snprintf(l, sizeof(l), "%ld", p + 1);
            GdiFillRect(s, MakeRect(plot.right + 12, plot.top + 6 + p * 18, 10, 10), SeriesColors[p % ARRAYSIZE(SeriesColors)]);
            FontDrawFit(s, sf, plot.right + 26, plot.top + 15 + p * 18, l, RGB(60, 60, 60), r.right - plot.right - 30);
        }
        return;
    }
    /* axes and gridlines */
    for (int g = 0; g <= 4; g++) {
        LONG y = plot.bottom - (plot.bottom - plot.top) * g / 4;
        GdiFillRect(s, MakeRect(plot.left, y, plot.right - plot.left, 1), g ? RGB(230, 230, 230) : RGB(150, 150, 150));
        CHAR t[32];
        FormatNumber(mn + (mx - mn) * g / 4, NF_GENERAL, t, sizeof(t));
        if (strlen(t) > 7) t[7] = 0;
        FontDraw(s, sf, plot.left - 6 - FontMeasure(sf, t), y + 4, t, RGB(100, 100, 100));
    }
    LONG pw = plot.right - plot.left, ph = plot.bottom - plot.top;
    LONG zeroY = plot.bottom - (LONG)((0 - mn) / (mx - mn) * ph);
    if (IntersectRect(&pc, &clip, &r)) GdiSetClip(s, &pc);
    for (LONG p = 0; p < nPts; p++) {
        LONG slot = pw / nPts, x0 = plot.left + p * slot;
        for (LONG k = 0; k < nSer; k++) {
            VALUE v = CellValue((ULONG)(r0 + p), (ULONG)(c0 + k));
            if (v.T != V_NUM) continue;
            LONG y = plot.bottom - (LONG)((v.N - mn) / (mx - mn) * ph);
            ULONG col = SeriesColors[k % ARRAYSIZE(SeriesColors)];
            if (h->Kind == 0) {
                LONG bw = MAX(2, (slot - 8) / nSer), bx = x0 + 4 + k * bw;
                GdiFillRect(s, MakeRect(bx, MIN(y, zeroY), bw - 1, MAX(1, y > zeroY ? y - zeroY : zeroY - y)), col);
            } else {
                LONG cx = x0 + slot / 2;
                if (p + 1 < nPts) {
                    VALUE n2 = CellValue((ULONG)(r0 + p + 1), (ULONG)(c0 + k));
                    if (n2.T == V_NUM) {
                        LONG y2 = plot.bottom - (LONG)((n2.N - mn) / (mx - mn) * ph);
                        for (int t = 0; t < 2; t++) GdiLine(s, cx, y + t, cx + slot, y2 + t, col);
                    }
                }
                GdiFillRect(s, MakeRect(cx - 2, y - 2, 5, 5), col);
            }
        }
        /* the category label */
        if (labelCol && nPts <= 20) {
            VALUE v = CellValue((ULONG)(r0 + p), h->C1);
            if (v.S) FontDrawFit(s, sf, x0 + 2, plot.bottom + 16, v.S, RGB(90, 90, 90), slot - 4);
        }
    }
    GdiSetClip(s, &clip);
    if (nSer > 1)
        for (LONG k = 0; k < nSer; k++) {
            CHAR l[64];
            VALUE v = headRow ? CellValue(h->R1, (ULONG)(c0 + k)) : (VALUE){ 0 };
            if (v.T == V_STR && v.S) strncpy(l, v.S, sizeof(l) - 1), l[63] = 0; else { CHAR cn[4]; ColName(c0 + k, cn); _snprintf(l, sizeof(l), "Column %s", cn); }
            GdiFillRect(s, MakeRect(plot.right + 12, plot.top + 6 + k * 18, 10, 10), SeriesColors[k % ARRAYSIZE(SeriesColors)]);
            FontDrawFit(s, sf, plot.right + 26, plot.top + 15 + k * 18, l, RGB(60, 60, 60), r.right - plot.right - 30);
        }
}

/* ------------------------------------------------------------ files */
static VOID SetTitle(VOID)
{
    OfcTitle(&Win, &Bar, TitleBuf, sizeof(TitleBuf), Modified);
    ShInvalidateTaskbar();
}

static VOID NewSheet(VOID)
{
    SheetClear();
    CurR = CurC = AncR = AncC = TopRow = LeftCol = 0;
    Editing = FALSE;
    SelChart = -1;
    Modified = FALSE;
    Path[0] = 0;
    static ULONG bookNo;
    _snprintf(DocName, sizeof(DocName), "Book%lu", ++bookNo);
    ClearUndo();
    SetTitle();
}

/* CSV: "a,b" with quotes around fields that need them */
static VOID LoadCsv(PCSTR t, ULONG n)
{
    SheetClear();
    LONG r = 0, c = 0;
    CHAR v[512];
    ULONG o = 0;
    BOOLEAN q = FALSE;
    CHAR sep = ',';
    /* a file with more semicolons than commas on its first line uses semicolons */
    ULONG commas = 0, semis = 0;
    for (ULONG i = 0; i < n && t[i] != '\n'; i++) { if (t[i] == ',') commas++; else if (t[i] == ';') semis++; else if (t[i] == '\t') semis += 2; }
    if (semis > commas) { sep = ';'; for (ULONG i = 0; i < n && t[i] != '\n'; i++) if (t[i] == '\t') { sep = '\t'; break; } }
    ULONG i = n >= 3 && (UCHAR)t[0] == 0xEF ? 3 : 0;
    for (; i <= n; i++) {
        CHAR ch = i < n ? t[i] : '\n';
        if (q) {
            if (ch == '"' && i + 1 < n && t[i + 1] == '"') { if (o < sizeof(v) - 1) v[o++] = '"'; i++; }
            else if (ch == '"') q = FALSE;
            else if (o < sizeof(v) - 1) v[o++] = ch;
            continue;
        }
        if (ch == '"' && !o) { q = TRUE; continue; }
        if (ch == '\r') continue;
        if (ch == sep || ch == '\n') {
            v[o] = 0;
            if (o) { CELL *cl = CellMake((ULONG)r, (ULONG)c); if (cl) CellSetInput(cl, v); }
            o = 0;
            if (ch == sep) c++; else { r++; c = 0; }
            if (r >= MAX_ROWS) break;
            continue;
        }
        if (o < sizeof(v) - 1) v[o++] = ch;
    }
    Recalculate();
}

static VOID SaveCsv(OFC_BUF *b)
{
    Recalculate();
    for (ULONG r = 0; r <= MaxRowUsed; r++) {
        for (ULONG c = 0; c <= MaxColUsed; c++) {
            if (c) OfcPut(b, ",", 1);
            CELL *cl = CellGet(r, c);
            if (!cl || cl->Kind == V_EMPTY) continue;
            CHAR t[256];
            if (cl->Kind == V_NUM) FormatNumber(cl->Num, NF_GENERAL, t, sizeof(t)); else FormatValue(cl, t, sizeof(t));
            BOOLEAN quote = strchr(t, ',') || strchr(t, '"') || strchr(t, '\n');
            if (quote) OfcPut(b, "\"", 1);
            for (PCSTR p = t; *p; p++) { if (*p == '"') OfcPut(b, "\"", 1); OfcPut(b, p, 1); }
            if (quote) OfcPut(b, "\"", 1);
        }
        OfcPut(b, "\r\n", 2);
    }
}

static BOOLEAN LoadFile(PCWSTR File)
{
    PVOID data;
    ULONG size;
    NTSTATUS st = IoReadWholeFile(File, &data, &size);
    if (!NT_SUCCESS(st)) {
        CHAR m[300], n[160], why[96];
        OfcLeafUtf8(File, n, sizeof(n));
        ShStatusText(st, why, sizeof(why));
        _snprintf(m, sizeof(m), "%s\n\nApex Sheets can't open this file. %s", n, why);
        ShErrorBox(&Win, "Apex Sheets", m);
        return FALSE;
    }
    PCHAR t = ExAllocatePoolWithTag(NonPagedPool, size + 1, 'eliF');
    if (t) {
        memcpy(t, data, size);
        t[size] = 0;
        if (!strncmp(t, "APEXSHEETS", 10)) Deserialize(t); else LoadCsv(t, size);
        ExFreePool(t);
    }
    ExFreePool(data);
    wcsncpy(Path, File, 259);
    OfcLeafUtf8(File, DocName, sizeof(DocName));
    OfcAddRecent(&Bar, File);
    CurR = CurC = AncR = AncC = TopRow = LeftCol = 0;
    Editing = FALSE;
    SelChart = -1;
    Modified = FALSE;
    ClearUndo();
    SetTitle();
    ShInvalidateWindow(&Win);
    return TRUE;
}

static BOOLEAN SaveTo(PCWSTR File)
{
    if (Editing) Commit();
    OFC_BUF b = { 0 };
    BOOLEAN csv = OfcHasExt(File, L".csv");
    if (csv) SaveCsv(&b); else Serialize(&b);
    NTSTATUS st = b.Failed ? STATUS_INSUFFICIENT_RESOURCES : IoWriteWholeFile(File, b.Data ? b.Data : "", b.Len);
    OfcBufFree(&b);
    if (!NT_SUCCESS(st)) {
        CHAR m[300], why[96];
        ShStatusText(st, why, sizeof(why));
        _snprintf(m, sizeof(m), "The workbook couldn't be saved.\n\n%s", why);
        ShErrorBox(&Win, "Apex Sheets", m);
        return FALSE;
    }
    wcsncpy(Path, File, 259);
    OfcLeafUtf8(File, DocName, sizeof(DocName));
    OfcAddRecent(&Bar, File);
    Modified = FALSE;
    SetTitle();
    ShFilesChanged();
    _snprintf(Status, sizeof(Status), csv ? "Saved %s (CSV keeps the values, not formulas, formats or charts)" : "Saved %s", DocName);
    return TRUE;
}

/* ------------------------------------------------------------ templates (CSV, with formulas) */
static PCSTR const TemplateCsv[] = {
    NULL,
    "Monthly Budget,,\nIncome,Amount,\nSalary,3200,\nOther,250,\nTotal income,=SUM(B3:B4),\n,,\nExpenses,Amount,Share\nRent,1100,=B8/B$15\nGroceries,420,=B9/B$15\n"
    "Transport,140,=B10/B$15\nUtilities,230,=B11/B$15\nInsurance,120,=B12/B$15\nFun,180,=B13/B$15\nSavings,300,=B14/B$15\nTotal expenses,=SUM(B8:B14),\n,,\nLeft over,=B5-B15,\n",
    "Expense Report,,,\nDate,Description,Category,Amount\n11/2/2026,Train ticket,Travel,48.5\n11/3/2026,Hotel,Lodging,189\n11/3/2026,Dinner with client,Meals,72.25\n"
    "11/4/2026,Taxi,Travel,23\n,,,\n,,Total,=SUM(D3:D6)\n",
    "Sales Report,,,,,\nRegion,Q1,Q2,Q3,Q4,Total\nNorth,12500,13800,14100,15900,=SUM(B3:E3)\nSouth,9800,10400,9900,11200,=SUM(B4:E4)\nEast,15200,14900,16300,17100,=SUM(B5:E5)\n"
    "West,11100,12300,12900,13400,=SUM(B6:E6)\nTotal,=SUM(B3:B6),=SUM(C3:C6),=SUM(D3:D6),=SUM(E3:E6),=SUM(F3:F6)\nAverage,=AVERAGE(B3:B6),=AVERAGE(C3:C6),=AVERAGE(D3:D6),=AVERAGE(E3:E6),=AVERAGE(F3:F6)\n",
    "Grade Book,,,,,\nStudent,Test 1,Test 2,Test 3,Average,Result\nAlex,88,92,79,=AVERAGE(B3:D3),\"=IF(E3>=70,\"\"Pass\"\",\"\"Fail\"\")\"\nSam,72,65,70,=AVERAGE(B4:D4),\"=IF(E4>=70,\"\"Pass\"\",\"\"Fail\"\")\"\n"
    "Jordan,95,98,91,=AVERAGE(B5:D5),\"=IF(E5>=70,\"\"Pass\"\",\"\"Fail\"\")\"\nTaylor,61,74,58,=AVERAGE(B6:D6),\"=IF(E6>=70,\"\"Pass\"\",\"\"Fail\"\")\"\n,,,,,\nClass average,=AVERAGE(B3:B6),=AVERAGE(C3:C6),=AVERAGE(D3:D6),=AVERAGE(E3:E6),\n",
};
static VOID FromTemplate(LONG T)
{
    if (T <= 0 || T >= (LONG)ARRAYSIZE(TemplateCsv)) return;
    LoadCsv(TemplateCsv[T], (ULONG)strlen(TemplateCsv[T]));
    CELL *t = CellMake(0, 0);
    if (t) { t->Flags |= CF_BOLD; t->Color = 0xFF1F497D; t->Family = DF_HEADINGS + 1; }
    for (ULONG c = 0; c <= MaxColUsed; c++) { CELL *h = CellGet(1, c); if (h) { h->Flags |= CF_BOLD | CF_BORDER; h->Fill = 0xFFDBE5F1; } }
    if (T == 1) for (ULONG c = 0; c < 3; c++) { CELL *h = CellGet(6, c); if (h) { h->Flags |= CF_BOLD; h->Fill = 0xFFDBE5F1; } }
    Recalculate();
    for (ULONG r = 2; r <= MaxRowUsed; r++) for (ULONG c = 1; c <= MaxColUsed; c++) {
        CELL *k = CellGet(r, c);
        if (!k || k->Kind != V_NUM) continue;
        if (T == 4) k->Fmt = c == 4 ? NF_NUMBER : NF_GENERAL;
        else k->Fmt = T == 1 && c == 2 ? NF_PERCENT : NF_CURRENCY;
    }
    ColW[0] = 130;
    _snprintf(DocName, sizeof(DocName), "%s", Templates[T]);
    Modified = TRUE;
    SetTitle();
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
    case AFTER_CLOSE: Modified = FALSE; ShCloseWindow(&Win); NewSheet(); break;
    case AFTER_NEW: NewSheet(); FromTemplate(NewTemplate); NewTemplate = -1; ShInvalidateWindow(&Win); break;
    case AFTER_OPEN: {
        WCHAR f[260];
        OfcDocumentsFolder(f, ARRAYSIZE(f));
        ShFileDialogEx(&Win, FALSE, "Open", f, NULL, L".asx", "Apex Sheets (.asx) or CSV (.csv)", OpenDone, NULL);
        break;
    }
    case AFTER_OPENFILE: LoadFile(AfterFile); break;
    }
}

static VOID SaveAsDone(PVOID Ctx, PCWSTR File)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (!File) { After = AFTER_NOTHING; return; }
    if (SaveTo(File)) RunAfter();
    ShInvalidateWindow(&Win);
}

static VOID SaveAs(VOID)
{
    WCHAR f[260], name[140];
    OfcDocumentsFolder(f, ARRAYSIZE(f));
    if (Path[0]) { wcscpy(f, Path); PWCHAR s = wcsrchr(f, L'\\'); if (s) *s = 0; }
    RtlAnsiToUnicode(name, ARRAYSIZE(name), DocName);
    if (!OfcHasExt(name, L".asx") && !OfcHasExt(name, L".csv")) wcscat(name, L".asx");
    ShFileDialogEx(&Win, TRUE, "Save As", f, name, L".asx", ".asx keeps formulas, formats and charts; .csv is for other programs", SaveAsDone, NULL);
}

static VOID Save(VOID) { if (Path[0]) { if (SaveTo(Path)) RunAfter(); ShInvalidateWindow(&Win); } else SaveAs(); }
static VOID AskDone(int Choice) { if (Choice == 0) Save(); else if (Choice == 1) RunAfter(); else After = AFTER_NOTHING; }
static VOID Then(int What) { After = What; if (Editing) Commit(); if (Modified) OfcAskSave(&Win, "Apex Sheets", DocName, AskDone); else RunAfter(); }

/* ------------------------------------------------------------ toolbar state */
static VOID GetState(int Id, OFC_STATE *s)
{
    CELL *c = CellGet((ULONG)CurR, (ULONG)CurC);
    switch (Id) {
    case ID_BOLD: s->Checked = AllFlag(CF_BOLD); break;
    case ID_ITALIC: s->Checked = AllFlag(CF_ITALIC); break;
    case ID_UNDER: s->Checked = AllFlag(CF_UNDERLINE); break;
    case ID_BORDER: s->Checked = AllFlag(CF_BORDER); break;
    case ID_ALEFT: s->Checked = c && c->Align == AL_LEFT; break;
    case ID_ACENTER: s->Checked = c && c->Align == AL_CENTER; break;
    case ID_ARIGHT: s->Checked = c && c->Align == AL_RIGHT; break;
    case ID_FORMAT: s->Text = FormatNames[c && c->Fmt < NF_COUNT ? c->Fmt : 0]; break;
    case ID_COLOR: s->Color = c && c->Color ? c->Color : RGB(0, 0, 0); break;
    case ID_FILL: s->Color = c && c->Fill ? c->Fill : RGB(255, 255, 0); break;
    case ID_UNDO: s->Disabled = !UndoCount; break;
    case ID_REDO: s->Disabled = !RedoCount; break;
    case ID_FONT: s->Text = OfcFamilies[c && c->Family ? c->Family - 1 : DF_BODY].Name; break;
    }
}

static CHAR InfoBuf[400];
static PCSTR Info(VOID)
{
    CHAR where[300] = "Not saved yet";
    if (Path[0]) ShUtf16ToUtf8(where, sizeof(where), Path, (ULONG)wcslen(Path));
    ULONG charts = 0;
    for (int k = 0; k < MAX_CHARTS; k++) if (Charts[k].Used) charts++;
    CHAR last[12] = "-";
    if (CellCount()) CellName(MaxRowUsed, MaxColUsed, last);
    _snprintf(InfoBuf, sizeof(InfoBuf), "Location\t%s\nCells used\t%lu\nLast cell\t%s\nCharts\t%lu\nStatus\t%s", where, CellCount(), last, charts,
              !Path[0] ? "Not saved yet" : Modified ? "Changed since it was last saved" : "Saved");
    return InfoBuf;
}

static OFC_BAR Bar = { &App, Tabs, ARRAYSIZE(Tabs), GetState, NULL, Qat, ARRAYSIZE(Qat), DocName, Info };

/* ------------------------------------------------------------ painting */
static PAPXFONT CellFont(CELL *c) { return OfcFont(c && c->Family ? (UCHAR)(c->Family - 1) : DF_BODY, 11, c && (c->Flags & CF_BOLD), c && (c->Flags & CF_ITALIC)); }

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT cl)
{
    RECT clip = s->Clip, g = Grid(), cells = Cells_(), gc;
    PAPXFONT hf = Apxw.FontUi;
    LONG rows = VisibleRows() + 1, lastCol = LastVisibleCol() + 1;
    /* the formula bar */
    RECT ct = OfcContentRect(&Bar, cl);
    RECT fb = MakeRect(cl.left, ct.top, cl.right - cl.left, FBAR_H);
    GdiFillRect(s, fb, RGB(250, 250, 250));
    GdiFillRect(s, MakeRect(fb.left, fb.bottom - 1, fb.right - fb.left, 1), RGB(210, 214, 220));
    CHAR name[24], a[12], b[12];
    CellName((ULONG)CurR, (ULONG)CurC, a);
    if (SelR1() != SelR2() || SelC1() != SelC2()) { CellName((ULONG)SelR1(), (ULONG)SelC1(), a); CellName((ULONG)SelR2(), (ULONG)SelC2(), b); _snprintf(name, sizeof(name), "%s:%s", a, b); }
    else strcpy(name, a);
    RECT nb = MakeRect(fb.left + 6, fb.top + 4, 86, FBAR_H - 8);
    GdiFillRect(s, nb, RGB(255, 255, 255)); GdiRoundFrame(s, nb, 1, RGB(190, 195, 203));
    FontDraw(s, hf, nb.left + 6, nb.top + 17, name, RGB(30, 30, 30));
    FontDraw(s, WebFont(APEX_FONT_SERIF, FALSE, TRUE, 14), nb.right + 12, nb.top + 17, "fx", RGB(110, 110, 110));
    RECT eb = MakeRect(nb.right + 36, fb.top + 4, fb.right - nb.right - 44, FBAR_H - 8);
    if (Editing) ShEditPaint(s, eb, &Edit, ShIsActive(w), CaretOn);
    else {
        CELL *c = CellGet((ULONG)CurR, (ULONG)CurC);
        GdiFillRect(s, eb, RGB(255, 255, 255)); GdiRoundFrame(s, eb, 1, RGB(190, 195, 203));
        if (c && c->Input) FontDrawFit(s, hf, eb.left + 5, eb.top + 17, c->Input, RGB(30, 30, 30), eb.right - eb.left - 10);
    }

    if (!IntersectRect(&gc, &clip, &g)) goto chrome;
    GdiSetClip(s, &gc);
    GdiFillRect(s, g, RGB(255, 255, 255));
    /* cells */
    RECT ccl;
    if (IntersectRect(&ccl, &gc, &cells)) {
        GdiSetClip(s, &ccl);
        for (LONG r = TopRow; r < TopRow + rows && r < MAX_ROWS; r++) {
            LONG y = ScreenY(r);
            for (LONG c = LeftCol; c <= lastCol && c < MAX_COLS; c++) {
                LONG x = ScreenX(c), wdt = ColW[c];
                CELL *k = CellGet((ULONG)r, (ULONG)c);
                if (k && k->Fill) GdiFillRect(s, MakeRect(x, y, wdt, ROW_H), k->Fill | 0xFF000000u);
                GdiFillRect(s, MakeRect(x + wdt - 1, y, 1, ROW_H), RGB(218, 220, 224));
                GdiFillRect(s, MakeRect(x, y + ROW_H - 1, wdt, 1), RGB(218, 220, 224));
            }
        }
        /* the selection */
        LONG sx1 = ScreenX(SelC1()), sx2 = ScreenX(SelC2() + 1), sy1 = ScreenY(SelR1()), sy2 = ScreenY(SelR2() + 1);
        if (SelR1() != SelR2() || SelC1() != SelC2()) GdiFillRect(s, (RECT){ sx1, sy1, sx2, sy2 }, ARGB(40, 33, 115, 70));
        /* values: text runs on into empty neighbours, numbers sit right */
        for (LONG r = TopRow; r < TopRow + rows && r < MAX_ROWS; r++) {
            LONG y = ScreenY(r);
            for (LONG c = 0; c <= lastCol && c < MAX_COLS; c++) {
                CELL *k = CellGet((ULONG)r, (ULONG)c);
                if (!k || k->Kind == V_EMPTY) continue;
                if (Editing && r == CurR && c == CurC) continue;
                CHAR t[256];
                FormatValue(k, t, sizeof(t));
                PAPXFONT f = CellFont(k);
                LONG tw = FontMeasure(f, t), x = ScreenX(c), wdt = ColW[c];
                UCHAR al = k->Align ? k->Align : (k->Kind == V_NUM ? AL_RIGHT : k->Kind == V_BOOL || k->Kind == V_ERR ? AL_CENTER : AL_LEFT);
                LONG right = x + wdt;
                if (k->Kind == V_STR && al == AL_LEFT) {
                    LONG nc = c + 1;
                    while (right < x + tw + 6 && nc < MAX_COLS && !CellGet((ULONG)r, (ULONG)nc)) right += ColW[nc++];
                    if (right < x + tw + 6 && nc < MAX_COLS) { CELL *nk = CellGet((ULONG)r, (ULONG)nc); if (nk && nk->Kind == V_EMPTY) right += ColW[nc]; }
                } else if (k->Kind == V_NUM && tw > wdt - 6) strcpy(t, "###"), tw = FontMeasure(f, t);
                if (c < LeftCol && right <= ScreenX(LeftCol)) continue;
                LONG tx = al == AL_RIGHT ? x + wdt - 4 - tw : al == AL_CENTER ? x + (wdt - tw) / 2 : x + 4;
                RECT cc = { x + 1, y, right - 1, y + ROW_H }, ic;
                if (!IntersectRect(&ic, &ccl, &cc)) continue;
                GdiSetClip(s, &ic);
                ULONG col = k->Color ? k->Color | 0xFF000000u : k->Kind == V_ERR ? RGB(200, 30, 30) : RGB(20, 20, 20);
                FontDraw(s, f, tx, y + 16, t, col);
                if (k->Flags & CF_UNDERLINE) GdiFillRect(s, MakeRect(tx, y + 18, tw, 1), col);
                GdiSetClip(s, &ccl);
            }
        }
        /* borders */
        for (LONG r = TopRow; r < TopRow + rows && r < MAX_ROWS; r++)
            for (LONG c = LeftCol; c <= lastCol && c < MAX_COLS; c++) {
                CELL *k = CellGet((ULONG)r, (ULONG)c);
                if (k && (k->Flags & CF_BORDER)) GdiRoundFrame(s, MakeRect(ScreenX(c) - 1, ScreenY(r) - 1, ColW[c] + 1, ROW_H + 1), 0, RGB(40, 40, 40));
            }
        /* the selection's outline and the active cell */
        GdiRoundFrame(s, (RECT){ sx1 - 1, sy1 - 1, sx2 + 1, sy2 + 1 }, 0, RGB(33, 115, 70));
        GdiRoundFrame(s, (RECT){ sx1 - 2, sy1 - 2, sx2 + 2, sy2 + 2 }, 0, RGB(33, 115, 70));
        GdiFillRect(s, MakeRect(sx2 - 3, sy2 - 3, 6, 6), RGB(33, 115, 70));
        if (Editing) {
            LONG x = ScreenX(CurC), y = ScreenY(CurR);
            LONG wdt = MAX(ColW[CurC], FontMeasure(Apxw.FontUi, Edit.Text) + 16);
            RECT er = MakeRect(x, y, wdt, ROW_H);
            GdiFillRect(s, er, RGB(255, 255, 255));
            GdiRoundFrame(s, er, 0, RGB(33, 115, 70));
            FontDraw(s, WebFont(APEX_FONT_SANS, FALSE, FALSE, 13), x + 4, y + 16, Edit.Text, RGB(0, 0, 0));
            if (CaretOn) {
                CHAR t[260];
                memcpy(t, Edit.Text, Edit.Caret);
                t[Edit.Caret] = 0;
                GdiFillRect(s, MakeRect(x + 4 + FontMeasure(WebFont(APEX_FONT_SANS, FALSE, FALSE, 13), t), y + 3, 1, ROW_H - 6), RGB(0, 0, 0));
            }
        }
        /* charts float above the cells */
        for (int k = 0; k < MAX_CHARTS; k++) if (Charts[k].Used) DrawChart(s, &Charts[k], k == SelChart);
        GdiSetClip(s, &gc);
    }
    /* headers */
    GdiFillRect(s, MakeRect(g.left, g.top, g.right - g.left, HDR_H), RGB(242, 243, 245));
    GdiFillRect(s, MakeRect(g.left, g.top, HDR_W, g.bottom - g.top), RGB(242, 243, 245));
    for (LONG c = LeftCol; c <= lastCol && c < MAX_COLS; c++) {
        LONG x = ScreenX(c);
        BOOLEAN sel = c >= SelC1() && c <= SelC2();
        if (sel) GdiFillRect(s, MakeRect(x, g.top, ColW[c], HDR_H), RGB(210, 225, 215));
        CHAR n[4];
        ColName(c, n);
        FontDraw(s, hf, x + (ColW[c] - FontMeasure(hf, n)) / 2, g.top + 16, n, sel ? RGB(22, 84, 50) : RGB(90, 90, 90));
        GdiFillRect(s, MakeRect(x + ColW[c] - 1, g.top + 3, 1, HDR_H - 6), RGB(200, 200, 205));
    }
    for (LONG r = TopRow; r < TopRow + rows && r < MAX_ROWS; r++) {
        LONG y = ScreenY(r);
        BOOLEAN sel = r >= SelR1() && r <= SelR2();
        if (sel) GdiFillRect(s, MakeRect(g.left, y, HDR_W, ROW_H), RGB(210, 225, 215));
        CHAR n[8];
        _snprintf(n, sizeof(n), "%ld", r + 1);
        FontDraw(s, hf, g.left + (HDR_W - FontMeasure(hf, n)) / 2, y + 16, n, sel ? RGB(22, 84, 50) : RGB(90, 90, 90));
        GdiFillRect(s, MakeRect(g.left + 3, y + ROW_H - 1, HDR_W - 6, 1), RGB(200, 200, 205));
    }
    GdiFillRect(s, MakeRect(g.left, g.top, HDR_W, HDR_H), RGB(232, 233, 236));
    GdiFillRect(s, MakeRect(g.left, g.top + HDR_H - 1, g.right - g.left, 1), RGB(190, 192, 198));
    GdiFillRect(s, MakeRect(g.left + HDR_W - 1, g.top, 1, g.bottom - g.top), RGB(190, 192, 198));
    GdiSetClip(s, &clip);
    /* scroll bars: they show where in the used area we are */
    {
        RECT vs = { g.right, g.top, g.right + SCROLL_W, g.bottom }, hs = { g.left, g.bottom, g.right, g.bottom + SCROLL_W };
        GdiFillRect(s, vs, RGB(240, 240, 240)); GdiFillRect(s, hs, RGB(240, 240, 240));
        GdiFillRect(s, MakeRect(g.right, g.bottom, SCROLL_W, SCROLL_W), RGB(230, 230, 230));
        LONG total = MAX((LONG)MaxRowUsed + 40, TopRow + rows + 10), vh = vs.bottom - vs.top;
        LONG th = MAX(24, vh * rows / total), ty = vs.top + (vh - th) * TopRow / MAX(total - rows, 1);
        GdiRoundRect(s, MakeRect(vs.left + 3, ty, SCROLL_W - 6, th), 4, RGB(192, 192, 192), RGB(182, 182, 182));
        LONG ctot = MAX((LONG)MaxColUsed + 10, lastCol + 4), hw = hs.right - hs.left, cols = lastCol - LeftCol + 1;
        LONG tw = MAX(24, hw * cols / ctot), tx = hs.left + (hw - tw) * LeftCol / MAX(ctot - cols, 1);
        GdiRoundRect(s, MakeRect(tx, hs.top + 3, tw, SCROLL_W - 6), 4, RGB(192, 192, 192), RGB(182, 182, 182));
    }
chrome: ;
    /* the status bar: what the selection adds up to */
    CHAR right[160] = "";
    if (SelR1() != SelR2() || SelC1() != SelC2()) {
        double sum = 0;
        ULONG count = 0, nums = 0;
        for (LONG r = SelR1(); r <= MIN(SelR2(), (LONG)MaxRowUsed); r++)
            for (LONG c = SelC1(); c <= MIN(SelC2(), (LONG)MaxColUsed); c++) {
                CELL *k = CellGet((ULONG)r, (ULONG)c);
                if (!k || k->Kind == V_EMPTY) continue;
                count++;
                if (k->Kind == V_NUM) { sum += k->Num; nums++; }
            }
        CHAR sv[48], av[48];
        FormatNumber(sum, NF_GENERAL, sv, sizeof(sv));
        FormatNumber(nums ? sum / nums : 0, NF_GENERAL, av, sizeof(av));
        if (nums) _snprintf(right, sizeof(right), "Average: %s     Count: %u     Sum: %s", av, count, sv);
        else if (count) _snprintf(right, sizeof(right), "Count: %u", count);
    }
    Bar.DocName = DocName;
    OfcPaintChrome(w, s, cl, &Bar, Status[0] ? Status : Editing ? "Enter" : NULL, right[0] ? right : NULL);
    OfcOverlaysPaint(s, w->Hot);
}

/* ------------------------------------------------------------ input */
static VOID CellAtPoint(LONG x, LONG y, LONG *r, LONG *c)
{
    RECT g = Cells_();
    *r = TopRow + (y - g.top) / ROW_H;
    if (y < g.top) *r = TopRow - 1;
    LONG cx = g.left, col = LeftCol;
    while (col < MAX_COLS - 1 && cx + ColW[col] <= x) cx += ColW[col++];
    if (x < g.left) col = LeftCol - 1;
    *r = CLAMP(*r, 0, MAX_ROWS - 1);
    *c = CLAMP(col, 0, MAX_COLS - 1);
}

static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    int p = OfcOverlaysHit(x, y);
    if (p) return p;
    int t = OfcHitTest(&Bar, c, x, y);
    if (t > 0) return t;
    if (t < 0) return 0;
    RECT g = Grid(), cells = Cells_(), ct = OfcContentRect(&Bar, c);
    if (y >= ct.top && y < ct.top + FBAR_H) return x > c.left + 130 ? EL_FBAR : 0;
    for (int k = MAX_CHARTS - 1; k >= 0; k--) if (Charts[k].Used) { RECT r = ChartRect(&Charts[k]); if (PtInRect(&r, x, y) && PtInRect(&cells, x, y)) return EL_CHART + k; }
    if (PtInRect(&cells, x, y)) return EL_GRID;
    if (x >= g.left && x < g.left + HDR_W && y >= g.top && y < g.top + HDR_H) return EL_CORNER;
    if (y >= g.top && y < g.top + HDR_H && x >= cells.left && x < g.right) {
        for (LONG col = LeftCol; col <= LastVisibleCol() + 1; col++) { LONG e = ScreenX(col + 1); if (x >= e - 4 && x <= e + 3) return EL_COLEDGE; }
        return EL_COLHDR;
    }
    if (x >= g.left && x < g.left + HDR_W && y >= cells.top && y < g.bottom) return EL_ROWHDR;
    if (x >= g.right && x < g.right + SCROLL_W && y >= g.top && y < g.bottom) return EL_VSCROLL;
    if (y >= g.bottom && y < g.bottom + SCROLL_W && x >= g.left && x < g.right) return EL_HSCROLL;
    return 0;
}

static VOID Command(int Id, RECT c);

static BOOLEAN PointMode(VOID)
{
    /* typing a formula and the last thing typed wants a reference: clicking a cell adds its name */
    if (!Editing || Edit.Text[0] != '=' || !Edit.Len) return FALSE;
    CHAR last = Edit.Text[Edit.Caret ? Edit.Caret - 1 : 0];
    return strchr("=(+-*/,:^&<>", last) != NULL;
}

static VOID Drag(PSHWINDOW w, int id, LONG x, LONG y, DRAG_PHASE Phase)
{
    LONG r, c;
    if (id == EL_GRID) {
        if (OfcPaletteIsOpen()) return;
        CellAtPoint(x, y, &r, &c);
        if (Phase == DRAG_BEGIN) {
            if (PointMode()) {
                CHAR n[12];
                CellName((ULONG)r, (ULONG)c, n);
                for (PCHAR p = n; *p; p++) { KEY_EVENT k = { 0 }; k.Ch = *p; ShEditKey(&Edit, &k); }
                DragA = r; DragB = c;
                ShInvalidateWindow(w);
                return;
            }
            MoveTo(r, c, (ShModifiers() & SH_MOD_SHIFT) != 0);
        } else if (Phase == DRAG_MOVE && !Editing) {
            RECT g = Cells_();
            if (y > g.bottom) TopRow++; else if (y < g.top && TopRow) TopRow--;
            CurR = r; CurC = c;
            ShInvalidateWindow(w);
        }
        return;
    }
    if (id >= EL_CHART && id < EL_CHART + MAX_CHARTS) {
        CHART *h = &Charts[id - EL_CHART];
        if (Phase == DRAG_BEGIN) {
            SelChart = id - EL_CHART;
            RECT cr = ChartRect(h);
            DragX = x; DragY = y; DragA = h->X; DragB = h->Y;
            ResizeCol = x > cr.right - 12 && y > cr.bottom - 12 ? -2 : -1;      /* the corner resizes */
            if (ResizeCol == -2) { DragA = h->W; DragB = h->H; }
            else PushUndo();
        } else if (ResizeCol == -2) { h->W = CLAMP(DragA + x - DragX, 160, 900); h->H = CLAMP(DragB + y - DragY, 110, 700); Modified = TRUE; }
        else { h->X = MAX(0, DragA + x - DragX); h->Y = MAX(0, DragB + y - DragY); Modified = TRUE; }
        if (Phase == DRAG_END) ResizeCol = -1;
        ShInvalidateWindow(w);
        return;
    }
    if (id == EL_COLEDGE) {
        RECT g = Cells_();
        if (Phase == DRAG_BEGIN) {
            for (LONG col = LeftCol; col <= LastVisibleCol() + 1; col++) { LONG e = ScreenX(col + 1); if (x >= e - 4 && x <= e + 3) { ResizeCol = col; break; } }
            UNREFERENCED_PARAMETER(g);
            if (ResizeCol >= 0) PushUndo();
        } else if (ResizeCol >= 0) { ColW[ResizeCol] = (USHORT)CLAMP(x - ScreenX(ResizeCol), 16, 600); Modified = TRUE; }
        if (Phase == DRAG_END) ResizeCol = -1;
        ShInvalidateWindow(w);
        return;
    }
    if (id == EL_COLHDR || id == EL_ROWHDR) {
        CellAtPoint(MAX(x, Cells_().left), MAX(y, Cells_().top), &r, &c);
        if (Phase == DRAG_BEGIN) { if (Editing) Commit(); AncR = id == EL_COLHDR ? 0 : r; AncC = id == EL_ROWHDR ? 0 : c; }
        CurR = id == EL_COLHDR ? MAX_ROWS - 1 : r;
        CurC = id == EL_ROWHDR ? MAX_COLS - 1 : c;
        if (Phase == DRAG_BEGIN) { if (id == EL_COLHDR) { AncR = MAX_ROWS - 1; CurR = 0; } else { AncC = MAX_COLS - 1; CurC = 0; } }
        SelChart = -1;
        ShInvalidateWindow(w);
        return;
    }
    if (id == EL_VSCROLL || id == EL_HSCROLL) {
        RECT g = Grid();
        if (Phase == DRAG_BEGIN) { DragY = y; DragX = x; DragA = TopRow; DragB = LeftCol; return; }
        if (id == EL_VSCROLL) { LONG total = MAX((LONG)MaxRowUsed + 40, TopRow + VisibleRows() + 10); TopRow = CLAMP(DragA + (y - DragY) * total / MAX(g.bottom - g.top, 1), 0, MAX_ROWS - 1); }
        else { LONG total = MAX((LONG)MaxColUsed + 10, 30); LeftCol = CLAMP(DragB + (x - DragX) * total / MAX(g.right - g.left, 1), 0, MAX_COLS - 1); }
        ShInvalidateWindow(w);
    }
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
            ForSelection(f == ID_COLOR ? FnColor : FnFill, has ? col | 0xFF000000u : 0);
        }
        return;
    }
    if (id >= OFC_LISTITEM - 1 && id < OFC_LISTITEM + 64 && OfcListIsOpen()) {
        if (id == OFC_LISTITEM - 1) return;
        LONG k = id - OFC_LISTITEM;
        OfcListClose(w);
        ForSelection(FnFamily, k == 1 ? DF_HEADINGS : k == 2 ? DF_BODY : (ULONG)(k - 4));
        return;
    }
    if (OfcOverlayOpen()) { OfcOverlaysClose(w); return; }
    if (id > 0 && id != EL_GRID && id != EL_FBAR && id != EL_CORNER && !(id >= EL_CHART && id < EL_CHART + MAX_CHARTS) &&
        id != EL_COLHDR && id != EL_ROWHDR && id != EL_VSCROLL && id != EL_HSCROLL && id != EL_COLEDGE) {
        OFC_COMMAND cmd;
        if (OfcClick(&Bar, w, c, id, Dbl, &cmd)) Execute(&cmd);
        return;
    }
    if (id == EL_GRID && Dbl && !Editing) StartEdit(FALSE);
    else if (id == EL_FBAR && !Editing) StartEdit(FALSE);
    else if (id == EL_FBAR) ShEditClick(&Edit, MakeRect(c.left + 128, OfcContentRect(&Bar, c).top + 4, c.right - c.left - 136, FBAR_H - 8), x);
    else if (id == EL_CORNER) { if (Editing) Commit(); AncR = AncC = 0; CurR = MAX_ROWS - 1; CurC = MAX_COLS - 1; }
    else if (id >= EL_CHART && id < EL_CHART + MAX_CHARTS && Dbl) {
        CHART *h = &Charts[id - EL_CHART];
        h->Kind = (UCHAR)((h->Kind + 1) % 3);
        Modified = TRUE;
    }
    UNREFERENCED_PARAMETER(y);
    ShInvalidateWindow(w);
}

static VOID ContextMenu(PSHWINDOW w, int id, LONG x, LONG y)
{
    if (id >= EL_CHART && id < EL_CHART + MAX_CHARTS) {
        ChartMenuFor = id - EL_CHART;
        SelChart = ChartMenuFor;
        static PCSTR const m[] = { "Columns", "Lines", "Pie", NULL, "Delete chart" };
        OfcMenu(w, x, y, m, ARRAYSIZE(m), M_CHART, Charts[ChartMenuFor].Kind);
        return;
    }
    if (id == EL_GRID) {
        LONG r, c;
        CellAtPoint(x, y, &r, &c);
        if (r < SelR1() || r > SelR2() || c < SelC1() || c > SelC2()) MoveTo(r, c, FALSE);
        static SH_MENU_ITEM m[6];
        m[0] = (SH_MENU_ITEM){ "Cut", ID_CUT };
        m[1] = (SH_MENU_ITEM){ "Copy", ID_COPY };
        m[2] = (SH_MENU_ITEM){ "Paste", ID_PASTE };
        m[3] = (SH_MENU_ITEM){ NULL, 0 };
        m[4] = (SH_MENU_ITEM){ "Clear contents", 3000 };
        m[5] = (SH_MENU_ITEM){ "Make a chart", ID_CHART };
        ShShowPopupMenu(w, m, 6, x, y);
    }
}

static VOID Command(int Id, RECT c)
{
    RECT r = OfcItemRect(&Bar, c, Id);
    if (Id != ID_SUM && Id != ID_SORTUP && Id != ID_SORTDOWN && Id != ID_CHART && Id != ID_SUM2 && Id != ID_SORTUP2 && Id != ID_SORTDOWN2 &&
        Id != ID_COLCHART && Id != ID_LINECHART && Id != ID_PIECHART) Status[0] = 0;
    switch (Id) {
    case ID_PASTE: Paste(); break;
    case ID_COPY: Copy(); break;
    case ID_CUT: Copy(); if (!Editing) ForSelection(FnClear, 0); break;
    case ID_BOLD: ToggleFlag(CF_BOLD); break;
    case ID_ITALIC: ToggleFlag(CF_ITALIC); break;
    case ID_UNDER: ToggleFlag(CF_UNDERLINE); break;
    case ID_BORDER: ToggleFlag(CF_BORDER); break;
    case ID_COLOR: OfcPaletteOpen(&Win, r, ID_COLOR, TRUE); break;
    case ID_FILL: OfcPaletteOpen(&Win, r, ID_FILL, TRUE); break;
    case ID_FONT: case ID_FONTDLG: { CELL *k = CellGet((ULONG)CurR, (ULONG)CurC); OfcFontList(&Win, OfcItemRect(&Bar, c, ID_FONT), ID_FONT, k && k->Family ? k->Family - 1 : DF_BODY); break; }
    case ID_NUMDLG: { CELL *k = CellGet((ULONG)CurR, (ULONG)CurC); OfcMenu(&Win, r.left, r.bottom, FormatNames, NF_COUNT, M_FORMAT, k ? k->Fmt : 0); break; }
    case ID_INTEGER: ForSelection(FnFmt, NF_INTEGER); break;
    case ID_SAVE: Save(); break;
    case ID_CLEAR: ForSelection(FnClear, 0); break;
    case ID_COLCHART: case ID_LINECHART: case ID_PIECHART: {
        int before = -1;
        for (int k = 0; k < MAX_CHARTS; k++) if (!Charts[k].Used) { before = k; break; }
        NewChart();
        if (before >= 0 && Charts[before].Used) Charts[before].Kind = (UCHAR)(Id - ID_COLCHART);
        break;
    }
    case ID_FUNCTION: OfcMenu(&Win, r.left, r.bottom, Functions, ARRAYSIZE(Functions), M_FUNC, -1); break;
    case ID_SUM2: AutoSum(); break;
    case ID_SORTUP2: Sort(FALSE); break;
    case ID_SORTDOWN2: Sort(TRUE); break;
    case ID_ALEFT: ForSelection(FnAlign, AL_LEFT); break;
    case ID_ACENTER: ForSelection(FnAlign, AL_CENTER); break;
    case ID_ARIGHT: ForSelection(FnAlign, AL_RIGHT); break;
    case ID_FORMAT: { CELL *k = CellGet((ULONG)CurR, (ULONG)CurC); OfcMenu(&Win, r.left, r.bottom, FormatNames, NF_COUNT, M_FORMAT, k ? k->Fmt : 0); break; }
    case ID_CURRENCY: ForSelection(FnFmt, NF_CURRENCY); break;
    case ID_PERCENT: ForSelection(FnFmt, NF_PERCENT); break;
    case ID_COMMA: ForSelection(FnFmt, NF_NUMBER); break;
    case ID_SUM: AutoSum(); break;
    case ID_SORTUP: Sort(FALSE); break;
    case ID_SORTDOWN: Sort(TRUE); break;
    case ID_CHART: NewChart(); break;
    case ID_UNDO: if (Editing) { Editing = FALSE; } else DoUndo(FALSE); break;
    case ID_REDO: DoUndo(TRUE); break;
    case 3000: ForSelection(FnClear, 0); break;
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
    Command(c->Id, ShClientRect(&Win));
}

static VOID MenuCommand(PSHWINDOW w, int Cmd)
{
    if (Cmd >= M_FILE && Cmd < M_FILE + 10) {
        switch (Cmd - M_FILE) {
        case F_NEW: Then(AFTER_NEW); break;
        case F_OPEN: Then(AFTER_OPEN); break;
        case F_SAVE: Save(); break;
        case F_SAVEAS: SaveAs(); break;
        case F_CLOSE: ShRequestClose(w); break;
        }
    } else if (Cmd >= M_FORMAT && Cmd < M_FORMAT + NF_COUNT) ForSelection(FnFmt, (ULONG)(Cmd - M_FORMAT));
    else if (Cmd >= M_FUNC && Cmd < M_FUNC + (int)ARRAYSIZE(Functions)) {
        CHAR f[32];
        _snprintf(f, sizeof(f), "=%s(", Functions[Cmd - M_FUNC]);
        StartEdit(FALSE);
        ShEditSet(&Edit, f, FALSE);
    }
    else if (Cmd >= M_CHART && Cmd < M_CHART + 5 && ChartMenuFor >= 0) {
        PushUndo();
        if (Cmd - M_CHART == 4) { Charts[ChartMenuFor].Used = FALSE; SelChart = -1; }
        else Charts[ChartMenuFor].Kind = (UCHAR)(Cmd - M_CHART);
        Modified = TRUE;
    } else Command(Cmd, ShClientRect(w));
    ShInvalidateWindow(w);
}

static VOID Wheel(PSHWINDOW w, LONG Delta)
{
    if (OfcListWheel(w, Delta)) return;
    if (ShModifiers() & SH_MOD_SHIFT) LeftCol = CLAMP(LeftCol - Delta, 0, MAX_COLS - 1);
    else TopRow = CLAMP(TopRow - Delta * 3, 0, MAX_ROWS - 1);
    ShInvalidateWindow(w);
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Up) return;
    if (OfcKey(&Bar, w, k)) return;
    if (OfcOverlayOpen()) { OfcOverlaysClose(w); if (k->Code == 0x01) return; }
    BOOLEAN sh = k->Shift;
    if (SelChart >= 0 && !Editing) {
        if (k->Code == 0x53 || k->Ch == '\b') { PushUndo(); Charts[SelChart].Used = FALSE; SelChart = -1; Modified = TRUE; ShInvalidateWindow(w); return; }
        if (k->Code == 0x01) { SelChart = -1; ShInvalidateWindow(w); return; }
    }
    if (k->Ctrl) {
        switch (k->Code) {
        case 0x2E: Copy(); return;
        case 0x2D: Command(ID_CUT, ShClientRect(w)); return;
        case 0x2F: Paste(); return;
        case 0x2C: if (!Editing) { DoUndo(FALSE); ShInvalidateWindow(w); } return;
        case 0x15: DoUndo(TRUE); ShInvalidateWindow(w); return;
        case 0x30: ToggleFlag(CF_BOLD); return;
        case 0x17: ToggleFlag(CF_ITALIC); return;
        case 0x16: ToggleFlag(CF_UNDERLINE); return;
        case 0x1F: Save(); ShInvalidateWindow(w); return;
        case 0x18: Then(AFTER_OPEN); return;
        case 0x31: Then(AFTER_NEW); return;
        case 0x1E: if (!Editing) { AncR = AncC = 0; CurR = (LONG)MaxRowUsed; CurC = (LONG)MaxColUsed; ShInvalidateWindow(w); return; } break;
        case 0x47: MoveTo(0, 0, sh); return;
        case 0x4F: MoveTo((LONG)MaxRowUsed, (LONG)MaxColUsed, sh); return;
        case 0x20: if (!Editing) { PushUndo(); for (LONG c = SelC1(); c <= SelC2(); c++) for (LONG r = SelR1() + 1; r <= SelR2(); r++) {   /* Ctrl+D: fill down */
                       CELL *src = CellGet((ULONG)SelR1(), (ULONG)c), *dst = CellMake((ULONG)r, (ULONG)c);
                       if (!dst) continue;
                       if (src && src->Input && src->Input[0] == '=') { CHAR f[512]; ShiftFormula(src->Input, r - SelR1(), 0, f, sizeof(f)); CellSetInput(dst, f); }
                       else CellSetInput(dst, src ? src->Input : NULL);
                       if (src) { dst->Flags = src->Flags; dst->Align = src->Align; dst->Fmt = src->Fmt; dst->Color = src->Color; dst->Fill = src->Fill; }
                   } Changed(); return; } break;
        }
        if (!Editing) return;
    }
    if (Editing) {
        if (k->Ch == '\n') { Commit(); MoveTo(CurR + (sh ? -1 : 1), CurC, FALSE); return; }
        if (k->Ch == '\t') { Commit(); MoveTo(CurR, CurC + (sh ? -1 : 1), FALSE); return; }
        if (k->Code == 0x01) { Editing = FALSE; ShInvalidateWindow(w); return; }
        if (k->Code == 0x48 || k->Code == 0x50) { Commit(); MoveTo(CurR + (k->Code == 0x48 ? -1 : 1), CurC, FALSE); return; }
        ShEditKey(&Edit, k);
        CaretOn = TRUE;
        CaretAt = ShTicks();
        ShInvalidateWindow(w);
        return;
    }
    switch (k->Code) {
    case 0x48: MoveTo(CurR - 1, CurC, sh); return;
    case 0x50: MoveTo(CurR + 1, CurC, sh); return;
    case 0x4B: MoveTo(CurR, CurC - 1, sh); return;
    case 0x4D: MoveTo(CurR, CurC + 1, sh); return;
    case 0x49: TopRow = MAX(0, TopRow - VisibleRows()); MoveTo(CurR - VisibleRows(), CurC, sh); return;
    case 0x51: TopRow += VisibleRows(); MoveTo(CurR + VisibleRows(), CurC, sh); return;
    case 0x47: MoveTo(CurR, 0, sh); return;
    case 0x3C: StartEdit(FALSE); ShInvalidateWindow(w); return;                    /* F2 */
    case 0x53: ForSelection(FnClear, 0); return;                                   /* Delete */
    }
    if (k->Ch == '\n') { MoveTo(CurR + (sh ? -1 : 1), CurC, FALSE); return; }
    if (k->Ch == '\t') { MoveTo(CurR, CurC + (sh ? -1 : 1), FALSE); return; }
    if (k->Ch == '\b') { StartEdit(TRUE); ShInvalidateWindow(w); return; }
    if ((UCHAR)k->Ch >= 32) {
        StartEdit(TRUE);
        ShEditKey(&Edit, k);
        ShInvalidateWindow(w);
    }
}

static VOID Tick(PSHWINDOW w)
{
    OfcTick(&Bar, w);
    if (Editing && ShIsActive(w) && ShTicks() - CaretAt > 530) {
        CaretAt = ShTicks();
        CaretOn = !CaretOn;
        ShInvalidateWindow(w);
    }
    static BOOLEAN wasModified;
    if (wasModified != Modified) { wasModified = Modified; SetTitle(); }
}

static BOOLEAN QueryClose(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    if (Editing) Commit();
    if (Modified) { Then(AFTER_CLOSE); return FALSE; }
    NewSheet();
    return TRUE;
}

NTSTATUS ProgramMain(PAPEX_PROGRAM_ARGS Args)
{
    ShFpuEnable();
    if (Args->FirstRun) {
        OfcInit(&Bar, Args);
        Win.Icon = ShIcons.Doc16;
        WCHAR ip[260];
        ShJoinPath(ip, ARRAYSIZE(ip), Args->Folder, L"SHEETS16.AIM");
        PAPXIMAGE ic = ShLoadImageFile(ip);
        if (ic) Win.Icon = ic;
        RECT wa = ShWorkArea();
        LONG ww = MIN(1000, wa.right - wa.left - 20), wh = MIN(720, wa.bottom - wa.top - 20);
        Win.Rect = MakeRect(wa.left + (wa.right - wa.left - ww) / 2 + 20, wa.top + 20, ww, wh);
        Win.MinW = 560;
        Win.MinH = 360;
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
        NewSheet();
        ShRegisterWindow(&Win);
    }
    if (Args->Document) {
        if (Modified && Win.Open) { wcsncpy(AfterFile, Args->Document, 259); Then(AFTER_OPENFILE); }
        else LoadFile(Args->Document);
    }
    OfcOpen(&Bar, &Win, Args);                  /* the splash first, the first time (Milestone 29) */
    return STATUS_SUCCESS;
}
