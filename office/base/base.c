/*
 * base.c - Apex Base, Apex Office's database (like Access 2010).
 *
 * A database (.abase) holds tables, queries, forms and reports, listed in the Navigation Pane
 * and opened as tabs. Tables open in Datasheet view (type straight into the grid; the * row
 * adds a record) or Design view (fields and their data types: AutoNumber, Text, Memo, Number,
 * Currency, Date/Time, Yes/No). Queries pick a table's records by criteria (>100, Like "A*",
 * Between... and so on) and sort them; they show as a datasheet, in Design view or as SQL.
 * Forms show one record at a time and reports lay records out for reading, with totals.
 * Records can be sorted and filtered by selection, and tables come in from and go out to CSV.
 */
#include "ofc.h"

static SHWINDOW Win;
static const PCSTR Templates[] = { "Blank database", "Contacts", "Inventory", "Events", "Projects", "Students" };
static const OFC_APP App = { "Apex Base", RGB(164, 55, 58), RGB(124, 36, 40), OBS_DOCUMENT, Templates, ARRAYSIZE(Templates),
                             G_BASE, "Databases: tables, queries, forms and reports" };

#define MAXF     24
#define MAXT     24
#define MAXQ     24
#define MAXFR    24
#define MAXDOCS  10
#define NAV_W    200
#define TABS_H   25
#define NAVBAR_H 24
#define HDR_H    24
#define ROW_H    22
#define SEL_W    22

enum { FT_AUTO, FT_TEXT, FT_MEMO, FT_NUMBER, FT_CURRENCY, FT_DATE, FT_YESNO, FT_COUNT };
static const PCSTR TypeNames[FT_COUNT] = { "AutoNumber", "Text", "Memo", "Number", "Currency", "Date/Time", "Yes/No" };

typedef struct _FIELD { CHAR Name[40]; UCHAR Type; CHAR Desc[80]; } FIELD;
typedef struct _TABLE {
    CHAR Name[48];
    FIELD F[MAXF];
    ULONG FC;
    LONG Width[MAXF];
    PCHAR *Cell;                        /* Rows x MAXF strings (NULL = empty) */
    ULONG Rows, Cap;
    LONG NextId;
} TABLE;
typedef struct _QUERY {
    CHAR Name[48];
    CHAR Table[48];
    BOOLEAN Show[MAXF];
    CHAR Crit[MAXF][48];
    int Sort;                           /* -1 none */
    BOOLEAN Desc;
} QUERY;
typedef struct _FREP { CHAR Name[48]; CHAR Source[48]; } FREP;    /* a form or a report: what it shows */

enum { K_TABLE, K_QUERY, K_FORM, K_REPORT };
static TABLE *Tables[MAXT];
static QUERY *Queries[MAXQ];
static FREP *Forms[MAXFR], *Reports[MAXFR];
static ULONG TableCount, QueryCount, FormCount, ReportCount;
static BOOLEAN GroupShut[4];
static int NavSel = -1;                 /* the selected object: kind * 100 + index */

enum { V_NORMAL, V_DESIGN, V_SQL };
typedef struct _DOCT {
    UCHAR Kind, View;
    ULONG Idx;
    ULONG Cur, Col;                     /* the current record (in Rows) and field */
    LONG Top, ScrollX, ScrollY;
    int SortCol;                        /* -1 none: a column of the view */
    BOOLEAN SortDesc, Filtered;
    int FilterCol;
    CHAR FilterVal[64];
    PULONG Rows;                        /* the table rows this shows, in order */
    ULONG RowCount;
} DOCT;
static DOCT Docs[MAXDOCS];
static ULONG DocCount;
static int CurDoc = -1;
static int DesignRow;                   /* table design: the current field */

/* editing in place: a cell, a design row, a query criterion, a form's box, or the search box */
enum { E_NONE, E_CELL, E_DESIGN, E_CRIT, E_FORM, E_SEARCH };
static int EditKind;
static ULONG EditA, EditB;
static OFC_TEXT Ed, SearchBox;
static BOOLEAN CaretOn = TRUE;
static ULONGLONG CaretAt;
static CHAR Status[200];
static OFC_DOC Doc;
static OFC_BAR Bar;
static PCHAR Clip;

enum {
    ID_VIEW = OFC_FIRST, ID_PASTE, ID_CUT, ID_COPY, ID_SORTUP, ID_SORTDOWN, ID_NOSORT, ID_SELECTION, ID_TOGGLEFILTER, ID_NEWREC,
    ID_SAVE, ID_DELREC, ID_FIND, ID_TABLE, ID_TABLEDESIGN, ID_QUERYDESIGN, ID_FORM, ID_REPORT, ID_IMPORT, ID_EXPORT,
    ID_COMPACT, ID_ADDTEXT, ID_ADDNUM, ID_ADDCUR, ID_ADDDATE, ID_ADDYESNO, ID_ADDMEMO, ID_DELFIELD, ID_INSROWS, ID_DELROWS,
    ID_RUN, ID_SHOWTABLE, ID_SQL, ID_CTX_DS, ID_CTX_DESIGN, ID_CTX_QUERY, ID_RENAME,
};
enum { M_VIEW = 2000, M_TYPE = 2100, M_TABLEFOR = 2200, M_NAV = 2300, M_SORT = 2400 };
enum {
    EL_NAVHDR = 3000, EL_NAVITEM = 3100, EL_DOCTAB = 3500, EL_DOCCLOSE = 3550, EL_AREA = 3600,
    EL_HDR = 0x9000, EL_SELECTOR = 0x9100, EL_NAVBTN = 0x9200, EL_SEARCH = 0x9210, EL_FILTERBTN = 0x9211,
    EL_DESIGN = 0x9300, EL_QSORT = 0x9400, EL_QSHOW = 0x9480, EL_QCRIT = 0x9500, EL_QTABLE = 0x95F0, EL_FORMBOX = 0x9600,
    EL_CELL = 0x10000,
};

static const OFC_ITEM ViewItems[] = { { ID_VIEW, OB_MENU, G_DATASHEET, OF_LARGE, "View", 0, "View\nSwitch between Datasheet, Design and SQL views." } };
static const OFC_ITEM ClipItems[] = {
    { ID_PASTE, OB_BUTTON, G_PASTE, OF_LARGE, "Paste", 0, "Paste (Ctrl+V)" },
    { ID_CUT, OB_BUTTON, G_CUT, 0, "Cut", 0, "Cut (Ctrl+X)" },
    { ID_COPY, OB_BUTTON, G_COPY, OF_ROW, "Copy", 0, "Copy (Ctrl+C)" },
};
static const OFC_ITEM SortItems[] = {
    { ID_SORTUP, OB_BUTTON, G_SORTUP, 0, "Ascending", 0, "Ascending\nSort the records by this field, A to Z or smallest to largest." },
    { ID_SORTDOWN, OB_BUTTON, G_SORTDOWN, OF_ROW, "Descending", 0, "Descending\nSort the records by this field, Z to A or largest to smallest." },
    { ID_NOSORT, OB_BUTTON, G_CLEARFMT, OF_ROW, "Remove Sort", 0, "Remove Sort\nBack to the records' own order." },
    { ID_SELECTION, OB_BUTTON, G_FILTER, OF_COL, "Selection", 0, "Filter by Selection\nShow only the records with the value in the current field." },
    { ID_TOGGLEFILTER, OB_TOGGLE, G_FILTER, OF_ROW, "Toggle Filter", 0, "Toggle Filter\nTurn the filter off and on again." },
};
static const OFC_ITEM RecItems[] = {
    { ID_NEWREC, OB_BUTTON, G_ROWADD, 0, "New", 0, "New Record (Ctrl++)\nGo to the empty record at the end." },
    { ID_SAVE, OB_BUTTON, G_SAVE, OF_ROW, "Save", 0, "Save (Ctrl+S)" },
    { ID_DELREC, OB_BUTTON, G_ROWDEL, OF_ROW, "Delete", 0, "Delete Record\nRemove the current record." },
};
static const OFC_ITEM FindItems[] = { { ID_FIND, OB_BUTTON, G_FIND, OF_LARGE, "Find", 0, "Find (Ctrl+F)\nSearch the records for text." } };
static const OFC_GROUP HomeGroups[] = {
    OFC_GROUP_OF("Views", ViewItems, 0), OFC_GROUP_OF("Clipboard", ClipItems, 0), OFC_GROUP_OF("Sort & Filter", SortItems, 0),
    OFC_GROUP_OF("Records", RecItems, 0), OFC_GROUP_OF("Find", FindItems, 0),
};
static const OFC_ITEM CTabItems[] = {
    { ID_TABLE, OB_BUTTON, G_TABLE, OF_LARGE, "Table", 0, "Table\nA new table, in Datasheet view: type and the fields appear." },
    { ID_TABLEDESIGN, OB_BUTTON, G_DESIGN, OF_LARGE, "Table\nDesign", 0, "Table Design\nA new table, in Design view: name its fields and their types first." },
};
static const OFC_ITEM CQueryItems[] = { { ID_QUERYDESIGN, OB_BUTTON, G_QUERY, OF_LARGE, "Query\nDesign", 0, "Query Design\nPick records from a table by what's in them." } };
static const OFC_ITEM CFormItems[] = { { ID_FORM, OB_BUTTON, G_FORM, OF_LARGE, "Form", 0, "Form\nA form for the table or query picked in the Navigation Pane: one record at a time." } };
static const OFC_ITEM CRepItems[] = { { ID_REPORT, OB_BUTTON, G_REPORT, OF_LARGE, "Report", 0, "Report\nA report of the table or query picked in the Navigation Pane, with totals." } };
static const OFC_GROUP CreateGroups[] = {
    OFC_GROUP_OF("Tables", CTabItems, 0), OFC_GROUP_OF("Queries", CQueryItems, 0), OFC_GROUP_OF("Forms", CFormItems, 0), OFC_GROUP_OF("Reports", CRepItems, 0),
};
static const OFC_ITEM ImpItems[] = { { ID_IMPORT, OB_BUTTON, G_OPEN, OF_LARGE, "Text\nFile", 0, "Import Text File\nMake a table from a CSV file." } };
static const OFC_ITEM ExpItems[] = { { ID_EXPORT, OB_BUTTON, G_SAVEAS, OF_LARGE, "Text\nFile", 0, "Export to Text File\nSave the records you're looking at as a CSV file." } };
static const OFC_GROUP ExtGroups[] = { OFC_GROUP_OF("Import & Link", ImpItems, 0), OFC_GROUP_OF("Export", ExpItems, 0) };
static const OFC_ITEM ToolItems[] = {
    { ID_COMPACT, OB_BUTTON, G_DATABASE, OF_LARGE, "Compact &\nRepair", 0, "Compact & Repair Database\nCheck every table and save the database again, as small as it goes." },
    { ID_RENAME, OB_BUTTON, G_FIELD, OF_LARGE, "Rename\nObject", 0, "Rename\nRename the table, query, form or report picked in the Navigation Pane." },
};
static const OFC_GROUP ToolGroups[] = { OFC_GROUP_OF("Tools", ToolItems, 0) };
static const OFC_ITEM FieldAddItems[] = {
    { ID_ADDTEXT, OB_BUTTON, G_TEXTFIELD, 0, "Text", 0, "Text field" },
    { ID_ADDNUM, OB_BUTTON, G_NUMBERFIELD, OF_ROW, "Number", 0, "Number field" },
    { ID_ADDCUR, OB_BUTTON, G_CURRENCY, OF_ROW, "Currency", 0, "Currency field" },
    { ID_ADDDATE, OB_BUTTON, G_DATE, OF_COL, "Date & Time", 0, "Date & Time field" },
    { ID_ADDYESNO, OB_BUTTON, G_CHECKBOX, OF_ROW, "Yes/No", 0, "Yes/No field" },
    { ID_ADDMEMO, OB_BUTTON, G_NOTES, OF_ROW, "Memo", 0, "Memo field: long text" },
    { ID_DELFIELD, OB_BUTTON, G_DELETE, OF_LARGE, "Delete", 0, "Delete Field\nRemove the current field, and what's in it." },
};
static const OFC_GROUP FieldGroups[] = { OFC_GROUP_OF("Add & Delete", FieldAddItems, 0) };
static const OFC_ITEM DesignToolItems[] = {
    { ID_INSROWS, OB_BUTTON, G_INSROW, OF_LARGE, "Insert\nRows", 0, "Insert Rows\nA new field above the current one." },
    { ID_DELROWS, OB_BUTTON, G_ROWDEL, OF_LARGE, "Delete\nRows", 0, "Delete Rows\nRemove the current field." },
};
static const OFC_GROUP DesignGroups[] = { OFC_GROUP_OF("Tools", DesignToolItems, 0) };
static const OFC_ITEM QResItems[] = {
    { ID_VIEW, OB_MENU, G_DATASHEET, OF_LARGE, "View", 0, "View" },
    { ID_RUN, OB_BUTTON, G_RUN, OF_LARGE, "Run", 0, "Run\nShow the records the query picks." },
};
static const OFC_ITEM QSetItems[] = {
    { ID_SHOWTABLE, OB_MENU, G_TABLE, OF_LARGE, "Show\nTable", 0, "Show Table\nPick the table the query reads." },
    { ID_SQL, OB_BUTTON, G_CODE, OF_LARGE, "SQL\nView", 0, "SQL View\nThe query as an SQL statement." },
};
static const OFC_GROUP QueryGroups[] = { OFC_GROUP_OF("Results", QResItems, 0), OFC_GROUP_OF("Query Setup", QSetItems, 0) };
static const OFC_TAB Tabs[] = {
    OFC_TAB_OF("Home", HomeGroups), OFC_TAB_OF("Create", CreateGroups), OFC_TAB_OF("External Data", ExtGroups), OFC_TAB_OF("Database Tools", ToolGroups),
    { "Fields", FieldGroups, ARRAYSIZE(FieldGroups), ID_CTX_DS, "Table Tools", RGB(222, 168, 60) },
    { "Design", DesignGroups, ARRAYSIZE(DesignGroups), ID_CTX_DESIGN, "Table Tools", RGB(222, 168, 60) },
    { "Design", QueryGroups, ARRAYSIZE(QueryGroups), ID_CTX_QUERY, "Query Tools", RGB(110, 160, 60) },
};
static const OFC_ITEM Qat[] = {
    { ID_SAVE, OB_BUTTON, G_SAVE, 0, "Save", 0, "Save (Ctrl+S)" },
    { ID_NEWREC, OB_BUTTON, G_ROWADD, 0, "New Record", 0, "New Record" },
};

/* ------------------------------------------------------------ values */
static PCSTR CellOf(TABLE *t, ULONG r, ULONG f) { PCHAR c = t->Cell[r * MAXF + f]; return c ? c : ""; }
static VOID SetCell(TABLE *t, ULONG r, ULONG f, PCSTR v)
{
    PCHAR *c = &t->Cell[r * MAXF + f];
    if (*c) ExFreePool(*c);
    *c = v && *v ? OfcStrDup(v) : NULL;
}

/* 64-bit division without the compiler's helpers (there's no libgcc here) */
static ULONGLONG DivU(ULONGLONG a, ULONG b, PULONG Rem)
{
    ULONGLONG q = 0, r = 0;
    for (int i = 63; i >= 0; i--) {
        r = (r << 1) | ((a >> i) & 1);
        if (r >= b) { r -= b; q |= 1ULL << i; }
    }
    if (Rem) *Rem = (ULONG)r;
    return q;
}
static LONGLONG DivS(LONGLONG a, ULONG b) { return a < 0 ? -(LONGLONG)DivU((ULONGLONG)-a, b, NULL) : (LONGLONG)DivU((ULONGLONG)a, b, NULL); }

/* numbers as fixed point: 1/10000ths */
static BOOLEAN ParseNum(PCSTR s, LONGLONG *v)
{
    LONGLONG n = 0;
    LONG frac = 0, div = 1;
    BOOLEAN neg = FALSE, any = FALSE, dot = FALSE;
    while (*s == ' ' || *s == '$') s++;
    if (*s == '-') { neg = TRUE; s++; }
    if (*s == '(') { neg = TRUE; s++; }
    while (*s == '$') s++;
    for (; *s; s++) {
        if (isdigit_(*s)) { any = TRUE; if (dot) { if (div < 10000) { frac = frac * 10 + (*s - '0'); div *= 10; } } else n = n * 10 + (*s - '0'); }
        else if (*s == '.' && !dot) dot = TRUE;
        else if (*s == ',' || *s == ')' || *s == ' ' || *s == '%') continue;
        else return FALSE;
    }
    if (!any) return FALSE;
    *v = (n * 10000 + (LONGLONG)(frac * (10000 / div))) * (neg ? -1 : 1);
    return TRUE;
}
static VOID NumText(LONGLONG v, int Places, BOOLEAN Commas, PCHAR out, ULONG size)
{
    BOOLEAN neg = v < 0;
    if (neg) v = -v;
    ULONG scale = Places == 2 ? 100 : 10000, frac;
    ULONGLONG r = DivU((ULONGLONG)v + (Places == 2 ? 50 : 0), 10000 / scale, NULL);
    ULONGLONG whole = DivU(r, scale, &frac);
    CHAR w[32], g[48];
    _snprintf(w, sizeof(w), "%I64u", whole);
    ULONG n = (ULONG)strlen(w), o = 0;
    for (ULONG i = 0; i < n; i++) { g[o++] = w[i]; if (Commas && (n - i - 1) % 3 == 0 && i + 1 < n) g[o++] = ','; }
    g[o] = 0;
    if (Places == 2) _snprintf(out, size, "%s%s.%02lu", neg ? "-" : "", g, frac);
    else {
        /* up to four places, without the zeros at the end */
        CHAR f[8];
        _snprintf(f, sizeof(f), "%04lu", frac);
        int k = 3;
        while (k >= 0 && f[k] == '0') f[k--] = 0;
        _snprintf(out, size, "%s%s%s%s", neg ? "-" : "", g, f[0] ? "." : "", f);
    }
}
/* what a cell shows */
static VOID Display(UCHAR Type, PCSTR v, PCHAR out, ULONG size)
{
    LONGLONG n;
    if (Type == FT_CURRENCY && *v && ParseNum(v, &n)) { CHAR t[48]; NumText(n < 0 ? -n : n, 2, TRUE, t, sizeof(t)); _snprintf(out, size, n < 0 ? "($%s)" : "$%s", t); return; }
    if (Type == FT_NUMBER && *v && ParseNum(v, &n)) { NumText(n, 4, FALSE, out, size); return; }
    _snprintf(out, size, "%s", v);
    for (PCHAR p = out; *p; p++) if (*p == '\n' || *p == '\r') *p = ' ';
}
/* a typed value, made the way the field keeps it; FALSE when it isn't one */
static BOOLEAN Normalize(UCHAR Type, PCSTR in, PCHAR out, ULONG size)
{
    while (*in == ' ') in++;
    if (!*in) { out[0] = 0; return TRUE; }
    LONGLONG n;
    switch (Type) {
    case FT_NUMBER: if (!ParseNum(in, &n)) return FALSE; NumText(n, 4, FALSE, out, size); return TRUE;
    case FT_CURRENCY: if (!ParseNum(in, &n)) return FALSE; NumText(n, 4, FALSE, out, size); return TRUE;
    case FT_DATE: {
        CHAR t[40];
        _snprintf(t, sizeof(t), "%s", in);
        if (t[0] == '#') { memmove(t, t + 1, strlen(t)); PCHAR h = strchr(t, '#'); if (h) *h = 0; }
        LONG d = OfcParseDate(t);
        if (!d && !OfcStrICmp(t, "today")) d = OfcToday();
        if (!d) return FALSE;
        OfcDateText(d, out, size);
        return TRUE;
    }
    case FT_YESNO:
        if (!OfcStrICmp(in, "yes") || !OfcStrICmp(in, "true") || !OfcStrICmp(in, "on") || !strcmp(in, "1") || !strcmp(in, "-1") || !OfcStrICmp(in, "x")) { strcpy(out, "1"); return TRUE; }
        if (!OfcStrICmp(in, "no") || !OfcStrICmp(in, "false") || !OfcStrICmp(in, "off") || !strcmp(in, "0")) { strcpy(out, "0"); return TRUE; }
        return FALSE;
    case FT_AUTO: if (!ParseNum(in, &n)) return FALSE; _snprintf(out, size, "%I64d", DivS(n, 10000)); return TRUE;
    default: _snprintf(out, size, "%s", in); return TRUE;
    }
}
static int Compare(UCHAR Type, PCSTR a, PCSTR b)
{
    if (!*a || !*b) return *a ? 1 : *b ? -1 : 0;    /* empty first */
    LONGLONG x, y;
    switch (Type) {
    case FT_AUTO: case FT_NUMBER: case FT_CURRENCY: case FT_YESNO:
        if (ParseNum(a, &x) && ParseNum(b, &y)) return x < y ? -1 : x > y;
        break;
    case FT_DATE: { LONG p = OfcParseDate(a), q = OfcParseDate(b); return p < q ? -1 : p > q; }
    }
    return OfcStrICmp(a, b);
}
/* * and ? patterns, as Like uses them */
static BOOLEAN Wild(PCSTR p, PCSTR s)
{
    for (;; p++, s++) {
        if (*p == '*') { while (*p == '*') p++; if (!*p) return TRUE; for (; *s; s++) if (Wild(p, s)) return TRUE; return FALSE; }
        if (!*p) return !*s;
        if (!*s) return FALSE;
        if (*p != '?' && tolower_((UCHAR)*p) != tolower_((UCHAR)*s)) return FALSE;
    }
}
static VOID Unquote(PCHAR t)
{
    ULONG n = (ULONG)strlen(t);
    while (n && t[n - 1] == ' ') t[--n] = 0;
    if (n >= 2 && ((t[0] == '"' && t[n - 1] == '"') || (t[0] == '\'' && t[n - 1] == '\'') || (t[0] == '#' && t[n - 1] == '#'))) { t[n - 1] = 0; memmove(t, t + 1, n - 1); }
}
/* does a value meet a criterion: =, <>, <, >, <=, >=, Like, Between x And y, Is Null, Is Not Null, or just a value */
static BOOLEAN Meets(UCHAR Type, PCSTR v, PCSTR Crit)
{
    CHAR c[64], a[64];
    _snprintf(c, sizeof(c), "%s", Crit);
    PCHAR p = c;
    while (*p == ' ') p++;
    if (!*p) return TRUE;
    if (!OfcStrICmp(p, "is null")) return !*v;
    if (!OfcStrICmp(p, "is not null")) return *v != 0;
    if (!_strnicmp(p, "not ", 4)) return !Meets(Type, v, p + 4);
    if (!_strnicmp(p, "like ", 5)) { p += 5; while (*p == ' ') p++; Unquote(p); return Wild(p, v); }
    if (!_strnicmp(p, "between ", 8)) {
        p += 8;
        PCHAR and = NULL;
        for (PCHAR q = p; *q; q++) if (!_strnicmp(q, " and ", 5)) { and = q; break; }
        if (!and) return FALSE;
        *and = 0;
        CHAR lo[64], hi[64], nl[64], nh[64];
        _snprintf(lo, sizeof(lo), "%s", p); _snprintf(hi, sizeof(hi), "%s", and + 5);
        Unquote(lo); Unquote(hi);
        if (!Normalize(Type, lo, nl, sizeof(nl)) || !Normalize(Type, hi, nh, sizeof(nh))) return FALSE;
        return *v && Compare(Type, v, nl) >= 0 && Compare(Type, v, nh) <= 0;
    }
    int op = 0;                         /* 0 =, 1 <>, 2 <, 3 >, 4 <=, 5 >= */
    if (!strncmp(p, "<>", 2)) { op = 1; p += 2; }
    else if (!strncmp(p, "<=", 2)) { op = 4; p += 2; }
    else if (!strncmp(p, ">=", 2)) { op = 5; p += 2; }
    else if (*p == '<') { op = 2; p++; }
    else if (*p == '>') { op = 3; p++; }
    else if (*p == '=') p++;
    while (*p == ' ') p++;
    _snprintf(a, sizeof(a), "%s", p);
    Unquote(a);
    if (op == 0 && strchr(a, '*') && Type <= FT_MEMO) return Wild(a, v);
    CHAR n[64];
    if (!Normalize(Type, a, n, sizeof(n))) _snprintf(n, sizeof(n), "%s", a);
    if (op < 2 && Type == FT_YESNO && !*v) v = "0";
    int k = Compare(Type, v, n);
    if (op >= 2 && !*v) return FALSE;
    switch (op) { case 0: return k == 0; case 1: return k != 0; case 2: return k < 0; case 3: return k > 0; case 4: return k <= 0; default: return k >= 0; }
}

/* ------------------------------------------------------------ objects */
static TABLE *FindTable(PCSTR Name) { for (ULONG i = 0; i < TableCount; i++) if (!OfcStrICmp(Tables[i]->Name, Name)) return Tables[i]; return NULL; }
static QUERY *FindQuery(PCSTR Name) { for (ULONG i = 0; i < QueryCount; i++) if (!OfcStrICmp(Queries[i]->Name, Name)) return Queries[i]; return NULL; }
static BOOLEAN NameTaken(PCSTR n)
{
    if (FindTable(n) || FindQuery(n)) return TRUE;
    for (ULONG i = 0; i < FormCount; i++) if (!OfcStrICmp(Forms[i]->Name, n)) return TRUE;
    for (ULONG i = 0; i < ReportCount; i++) if (!OfcStrICmp(Reports[i]->Name, n)) return TRUE;
    return FALSE;
}
static VOID FreshName(PCSTR Base, PCHAR Out)
{
    for (int k = 1; k < 999; k++) { _snprintf(Out, 48, "%s%d", Base, k); if (!NameTaken(Out)) return; }
}
static BOOLEAN Grow(TABLE *t, ULONG Need)
{
    if (Need <= t->Cap) return TRUE;
    ULONG cap = MAX(Need, t->Cap * 2 + 16);
    PCHAR *c = OfcAlloc(cap * MAXF * sizeof(PCHAR));
    if (!c) return FALSE;
    if (t->Cell) { memcpy(c, t->Cell, t->Rows * MAXF * sizeof(PCHAR)); ExFreePool(t->Cell); }
    t->Cell = c;
    t->Cap = cap;
    return TRUE;
}
static LONG DefaultWidth(UCHAR Type) { return Type == FT_MEMO ? 220 : Type == FT_TEXT ? 140 : Type == FT_YESNO ? 70 : Type == FT_AUTO ? 64 : 100; }
static VOID AddField(TABLE *t, PCSTR Name, UCHAR Type)
{
    if (t->FC >= MAXF) return;
    FIELD *f = &t->F[t->FC];
    _snprintf(f->Name, sizeof(f->Name), "%s", Name);
    f->Type = Type;
    f->Desc[0] = 0;
    t->Width[t->FC] = MAX(DefaultWidth(Type), FontMeasure(Apxw.FontUi, Name) + 30);
    t->FC++;
}
static TABLE *NewTable(PCSTR Name)
{
    if (TableCount >= MAXT) return NULL;
    TABLE *t = OfcAlloc(sizeof(TABLE));
    if (!t) return NULL;
    _snprintf(t->Name, sizeof(t->Name), "%s", Name);
    t->NextId = 1;
    Tables[TableCount++] = t;
    return t;
}
static LONG AddRow(TABLE *t)
{
    if (!Grow(t, t->Rows + 1)) return -1;
    ULONG r = t->Rows++;
    memset(&t->Cell[r * MAXF], 0, MAXF * sizeof(PCHAR));
    for (ULONG f = 0; f < t->FC; f++) if (t->F[f].Type == FT_AUTO) { CHAR id[16]; _snprintf(id, sizeof(id), "%ld", t->NextId++); SetCell(t, r, f, id); }
    return (LONG)r;
}
/* a row of values, separated by | (for the templates) */
static VOID Row(TABLE *t, PCSTR Values)
{
    LONG r = AddRow(t);
    if (r < 0) return;
    ULONG f = 0;
    while (f < t->FC && t->F[f].Type == FT_AUTO) f++;
    for (PCSTR p = Values; f < t->FC; f++) {
        PCSTR e = strchr(p, '|');
        CHAR v[200], n[200];
        ULONG len = e ? (ULONG)(e - p) : (ULONG)strlen(p);
        len = MIN(len, (ULONG)sizeof(v) - 1);
        memcpy(v, p, len); v[len] = 0;
        if (Normalize(t->F[f].Type, v, n, sizeof(n))) SetCell(t, (ULONG)r, f, n);
        if (!e) break;
        p = e + 1;
    }
}
static VOID DeleteRow(TABLE *t, ULONG r)
{
    if (r >= t->Rows) return;
    for (ULONG f = 0; f < MAXF; f++) SetCell(t, r, f, NULL);
    memmove(&t->Cell[r * MAXF], &t->Cell[(r + 1) * MAXF], (t->Rows - r - 1) * MAXF * sizeof(PCHAR));
    t->Rows--;
}
static VOID FreeTable(TABLE *t) { if (!t) return; for (ULONG r = 0; r < t->Rows; r++) for (ULONG f = 0; f < MAXF; f++) SetCell(t, r, f, NULL); if (t->Cell) ExFreePool(t->Cell); ExFreePool(t); }
static QUERY *NewQuery(PCSTR Name, TABLE *t)
{
    if (QueryCount >= MAXQ || !t) return NULL;
    QUERY *q = OfcAlloc(sizeof(QUERY));
    if (!q) return NULL;
    _snprintf(q->Name, sizeof(q->Name), "%s", Name);
    _snprintf(q->Table, sizeof(q->Table), "%s", t->Name);
    for (ULONG f = 0; f < MAXF; f++) q->Show[f] = TRUE;
    q->Sort = -1;
    Queries[QueryCount++] = q;
    return q;
}
static FREP *NewFrep(FREP **List, PULONG Count, PCSTR Name, PCSTR Source)
{
    if (*Count >= MAXFR) return NULL;
    FREP *f = OfcAlloc(sizeof(FREP));
    if (!f) return NULL;
    _snprintf(f->Name, sizeof(f->Name), "%s", Name);
    _snprintf(f->Source, sizeof(f->Source), "%s", Source);
    List[(*Count)++] = f;
    return f;
}
static VOID FreeAll(VOID)
{
    for (ULONG i = 0; i < TableCount; i++) FreeTable(Tables[i]);
    for (ULONG i = 0; i < QueryCount; i++) ExFreePool(Queries[i]);
    for (ULONG i = 0; i < FormCount; i++) ExFreePool(Forms[i]);
    for (ULONG i = 0; i < ReportCount; i++) ExFreePool(Reports[i]);
    for (ULONG i = 0; i < DocCount; i++) if (Docs[i].Rows) ExFreePool(Docs[i].Rows);
    TableCount = QueryCount = FormCount = ReportCount = DocCount = 0;
    CurDoc = -1;
    NavSel = -1;
    EditKind = E_NONE;
}

/* ------------------------------------------------------------ what a document shows: a table, and which of its fields and rows */
typedef struct { TABLE *T; QUERY *Q; ULONG Cols[MAXF]; ULONG ColCount; } SOURCE;
static BOOLEAN SourceOf(UCHAR Kind, ULONG Idx, SOURCE *s)
{
    memset(s, 0, sizeof(*s));
    if (Kind == K_FORM || Kind == K_REPORT) {
        FREP *f = Kind == K_FORM ? Forms[Idx] : Reports[Idx];
        s->T = FindTable(f->Source);
        if (!s->T) { s->Q = FindQuery(f->Source); if (s->Q) s->T = FindTable(s->Q->Table); }
    } else if (Kind == K_QUERY) { s->Q = Queries[Idx]; s->T = FindTable(s->Q->Table); }
    else s->T = Tables[Idx];
    if (!s->T) return FALSE;
    for (ULONG f = 0; f < s->T->FC; f++) if (!s->Q || s->Q->Show[f]) s->Cols[s->ColCount++] = f;
    return TRUE;
}
static SOURCE Src;                      /* the current document's */
static DOCT *D(VOID) { return CurDoc >= 0 ? &Docs[CurDoc] : NULL; }
static PCSTR DocName(DOCT *d)
{
    switch (d->Kind) { case K_TABLE: return Tables[d->Idx]->Name; case K_QUERY: return Queries[d->Idx]->Name; case K_FORM: return Forms[d->Idx]->Name; default: return Reports[d->Idx]->Name; }
}

static TABLE *SortT; static ULONG SortF; static BOOLEAN SortDescG;
static int RowCmp(ULONG a, ULONG b) { int k = Compare(SortT->F[SortF].Type, CellOf(SortT, a, SortF), CellOf(SortT, b, SortF)); return SortDescG ? -k : k; }
static VOID SortRows(PULONG r, ULONG n)
{
    /* insertion sort: stable, and tables here are small */
    for (ULONG i = 1; i < n; i++) { ULONG v = r[i]; ULONG k = i; while (k > 0 && RowCmp(r[k - 1], v) > 0) { r[k] = r[k - 1]; k--; } r[k] = v; }
}
static VOID BuildView(DOCT *d)
{
    SOURCE s;
    if (d->Rows) { ExFreePool(d->Rows); d->Rows = NULL; }
    d->RowCount = 0;
    if (!SourceOf(d->Kind, d->Idx, &s) || !s.T->Rows) return;
    d->Rows = OfcAlloc(s.T->Rows * sizeof(ULONG));
    if (!d->Rows) return;
    for (ULONG r = 0; r < s.T->Rows; r++) {
        BOOLEAN ok = TRUE;
        if (s.Q) for (ULONG f = 0; f < s.T->FC && ok; f++) if (s.Q->Crit[f][0]) ok = Meets(s.T->F[f].Type, CellOf(s.T, r, f), s.Q->Crit[f]);
        if (ok && d->Filtered && d->FilterCol >= 0 && (ULONG)d->FilterCol < s.T->FC) ok = Compare(s.T->F[d->FilterCol].Type, CellOf(s.T, r, d->FilterCol), d->FilterVal) == 0;
        if (ok) d->Rows[d->RowCount++] = r;
    }
    SortT = s.T;
    if (s.Q && s.Q->Sort >= 0 && (ULONG)s.Q->Sort < s.T->FC) { SortF = (ULONG)s.Q->Sort; SortDescG = s.Q->Desc; SortRows(d->Rows, d->RowCount); }
    if (d->SortCol >= 0 && (ULONG)d->SortCol < s.T->FC) { SortF = (ULONG)d->SortCol; SortDescG = d->SortDesc; SortRows(d->Rows, d->RowCount); }
}
static VOID Refresh(VOID)
{
    for (ULONG i = 0; i < DocCount; i++) BuildView(&Docs[i]);
    DOCT *d = D();
    if (d) SourceOf(d->Kind, d->Idx, &Src); else memset(&Src, 0, sizeof(Src));
}
static VOID Changed(VOID) { OfcDocChanged(&Doc); }

/* ------------------------------------------------------------ files: APEXBASE 1 */
static VOID PutField(OFC_BUF *b, PCSTR v) { OfcPutEscaped(b, v, (ULONG)strlen(v)); }
static BOOLEAN Save(PCWSTR File)
{
    OFC_BUF b = { 0 };
    OfcPuts(&b, "APEXBASE 1\r\n");
    for (ULONG i = 0; i < TableCount; i++) {
        TABLE *t = Tables[i];
        OfcPuts(&b, "table\t"); PutField(&b, t->Name); OfcPrintf(&b, "\t%ld\r\n", t->NextId);
        for (ULONG f = 0; f < t->FC; f++) { OfcPrintf(&b, "field\t%u\t%ld\t", t->F[f].Type, t->Width[f]); PutField(&b, t->F[f].Name); OfcPuts(&b, "\t"); PutField(&b, t->F[f].Desc); OfcPuts(&b, "\r\n"); }
        for (ULONG r = 0; r < t->Rows; r++) {
            OfcPuts(&b, "row");
            for (ULONG f = 0; f < t->FC; f++) { OfcPuts(&b, "\t"); PutField(&b, CellOf(t, r, f)); }
            OfcPuts(&b, "\r\n");
        }
    }
    for (ULONG i = 0; i < QueryCount; i++) {
        QUERY *q = Queries[i];
        OfcPuts(&b, "query\t"); PutField(&b, q->Name); OfcPuts(&b, "\t"); PutField(&b, q->Table); OfcPrintf(&b, "\t%d\t%u\r\n", q->Sort, q->Desc);
        for (ULONG f = 0; f < MAXF; f++) if (!q->Show[f] || q->Crit[f][0]) { OfcPrintf(&b, "crit\t%lu\t%u\t", f, q->Show[f]); PutField(&b, q->Crit[f]); OfcPuts(&b, "\r\n"); }
    }
    for (ULONG i = 0; i < FormCount; i++) { OfcPuts(&b, "form\t"); PutField(&b, Forms[i]->Name); OfcPuts(&b, "\t"); PutField(&b, Forms[i]->Source); OfcPuts(&b, "\r\n"); }
    for (ULONG i = 0; i < ReportCount; i++) { OfcPuts(&b, "report\t"); PutField(&b, Reports[i]->Name); OfcPuts(&b, "\t"); PutField(&b, Reports[i]->Source); OfcPuts(&b, "\r\n"); }
    NTSTATUS st = b.Failed ? STATUS_INSUFFICIENT_RESOURCES : IoWriteWholeFile(File, b.Data, b.Len);
    OfcBufFree(&b);
    if (!NT_SUCCESS(st)) { OfcDocFileError(&Doc, File, st, TRUE); return FALSE; }
    _snprintf(Status, sizeof(Status), "Saved %s", Doc.Name);
    return TRUE;
}
static LONG Atol(PCSTR s) { LONG v = 0; BOOLEAN n = *s == '-'; if (n) s++; while (isdigit_(*s)) v = v * 10 + (*s++ - '0'); return n ? -v : v; }
static VOID OpenObject(UCHAR Kind, ULONG Idx, UCHAR View);
static BOOLEAN Load(PCWSTR File)
{
    OFC_LINES L;
    if (!OfcLinesOpen(&L, File)) { OfcDocFileError(&Doc, File, STATUS_OBJECT_NAME_NOT_FOUND, FALSE); return FALSE; }
    PCHAR line = OfcNextLine(&L);
    if (!line || strncmp(line, "APEXBASE", 8)) { OfcLinesClose(&L); OfcDocFileError(&Doc, File, STATUS_INVALID_PARAMETER, FALSE); return FALSE; }
    FreeAll();
    TABLE *t = NULL;
    QUERY *q = NULL;
    while ((line = OfcNextLine(&L)) != NULL) {
        PCHAR p = line, kind = OfcField(&p);
        if (!strcmp(kind, "table")) { PCHAR n = OfcField(&p); t = NewTable(n); if (t) t->NextId = MAX(1, Atol(OfcField(&p))); }
        else if (!strcmp(kind, "field") && t && t->FC < MAXF) {
            UCHAR ty = (UCHAR)MIN(Atol(OfcField(&p)), FT_COUNT - 1);
            LONG w = Atol(OfcField(&p));
            AddField(t, OfcField(&p), ty);
            _snprintf(t->F[t->FC - 1].Desc, sizeof(t->F[0].Desc), "%s", OfcField(&p));
            if (w > 20) t->Width[t->FC - 1] = MIN(w, 600);
        } else if (!strcmp(kind, "row") && t && Grow(t, t->Rows + 1)) {
            ULONG r = t->Rows++;
            memset(&t->Cell[r * MAXF], 0, MAXF * sizeof(PCHAR));
            for (ULONG f = 0; f < t->FC && p; f++) SetCell(t, r, f, OfcField(&p));
        } else if (!strcmp(kind, "query")) {
            PCHAR n = OfcField(&p), tn = OfcField(&p);
            TABLE *qt = FindTable(tn);
            q = qt ? NewQuery(n, qt) : NULL;
            if (q) { q->Sort = Atol(OfcField(&p)); q->Desc = Atol(OfcField(&p)) != 0; }
        } else if (!strcmp(kind, "crit") && q) {
            ULONG f = (ULONG)Atol(OfcField(&p));
            if (f < MAXF) { q->Show[f] = Atol(OfcField(&p)) != 0; _snprintf(q->Crit[f], sizeof(q->Crit[f]), "%s", OfcField(&p)); }
        } else if (!strcmp(kind, "form")) { PCHAR n = OfcField(&p); NewFrep(Forms, &FormCount, n, OfcField(&p)); }
        else if (!strcmp(kind, "report")) { PCHAR n = OfcField(&p); NewFrep(Reports, &ReportCount, n, OfcField(&p)); }
    }
    OfcLinesClose(&L);
    if (TableCount) OpenObject(K_TABLE, 0, V_NORMAL);
    Status[0] = 0;
    return TRUE;
}

/* ------------------------------------------------------------ templates */
static VOID NewDb(LONG T)
{
    FreeAll();
    TABLE *t;
    switch (T) {
    case 1:                                             /* contacts */
        t = NewTable("Contacts");
        AddField(t, "ID", FT_AUTO); AddField(t, "First Name", FT_TEXT); AddField(t, "Last Name", FT_TEXT); AddField(t, "Company", FT_TEXT);
        AddField(t, "E-mail Address", FT_TEXT); AddField(t, "Business Phone", FT_TEXT); AddField(t, "City", FT_TEXT); AddField(t, "Birthday", FT_DATE);
        AddField(t, "Notes", FT_MEMO);
        t->Width[4] = 170;
        Row(t, "Nancy|Freehafer|Northwind Traders|nancy@example.com|(555) 555-0101|Seattle|12/8/1978|Met at the trade show");
        Row(t, "Andrew|Cencini|Northwind Traders|andrew@example.com|(555) 555-0102|Bellevue|2/19/1982|");
        Row(t, "Jan|Kotas|Contoso|jan@example.com|(555) 555-0103|Redmond|8/30/1975|Prefers e-mail");
        Row(t, "Mariya|Sergienko|Fabrikam|mariya@example.com|(555) 555-0104|Kirkland|1/9/1990|");
        Row(t, "Steven|Thorpe|Contoso|steven@example.com|(555) 555-0105|Seattle|3/4/1969|");
        Row(t, "Michael|Neipper|Adventure Works|michael@example.com|(555) 555-0106|Redmond|7/2/1985|Call before 5");
        { QUERY *q = NewQuery("Seattle Contacts", t); if (q) { strcpy(q->Crit[6], "Seattle"); q->Sort = 2; } }
        NewFrep(Forms, &FormCount, "Contact Details", "Contacts");
        NewFrep(Reports, &ReportCount, "Contact List", "Contacts");
        break;
    case 2:                                             /* inventory */
        t = NewTable("Products");
        AddField(t, "ID", FT_AUTO); AddField(t, "Product Name", FT_TEXT); AddField(t, "Category", FT_TEXT); AddField(t, "Unit Price", FT_CURRENCY);
        AddField(t, "In Stock", FT_NUMBER); AddField(t, "Reorder Level", FT_NUMBER); AddField(t, "Discontinued", FT_YESNO);
        t->Width[1] = 180;
        Row(t, "Chai|Beverages|18|39|10|No");
        Row(t, "Chang|Beverages|19|17|25|No");
        Row(t, "Aniseed Syrup|Condiments|10|13|25|No");
        Row(t, "Chef's Cajun Seasoning|Condiments|22|53|0|No");
        Row(t, "Grandma's Boysenberry Spread|Condiments|25|120|25|No");
        Row(t, "Dried Pears|Produce|30|15|10|No");
        Row(t, "Northwoods Cranberry Sauce|Condiments|40|6|0|Yes");
        Row(t, "Ikura|Seafood|31|31|0|No");
        Row(t, "Queso Cabrales|Dairy Products|21|22|30|No");
        Row(t, "Konbu|Seafood|6|24|5|No");
        { QUERY *q = NewQuery("Products to Reorder", t); if (q) { strcpy(q->Crit[4], "<25"); strcpy(q->Crit[6], "No"); q->Sort = 4; } }
        NewFrep(Forms, &FormCount, "Product Details", "Products");
        NewFrep(Reports, &ReportCount, "Inventory List", "Products");
        break;
    case 3:                                             /* events */
        t = NewTable("Events");
        AddField(t, "ID", FT_AUTO); AddField(t, "Title", FT_TEXT); AddField(t, "Start Date", FT_DATE); AddField(t, "Location", FT_TEXT);
        AddField(t, "Cost", FT_CURRENCY); AddField(t, "Attendees", FT_NUMBER); AddField(t, "Description", FT_MEMO);
        t->Width[1] = 170;
        Row(t, "Annual meeting|1/15/2027|Main hall|1200|80|Yearly update for members");
        Row(t, "Spring fair|4/10/2027|Park|800|300|");
        Row(t, "Workshop: budgeting|2/20/2027|Room 2|150|25|Bring a laptop");
        Row(t, "Summer picnic|7/4/2027|Lakeside|450|120|");
        Row(t, "Volunteer dinner|11/20/2026|Cafe|600|40|Thank-you dinner");
        { QUERY *q = NewQuery("Upcoming Events", t); if (q) { strcpy(q->Crit[2], ">=#12/1/2026#"); q->Sort = 2; } }
        NewFrep(Forms, &FormCount, "Event Details", "Events");
        NewFrep(Reports, &ReportCount, "Event Calendar", "Events");
        break;
    case 4:                                             /* projects */
        t = NewTable("Tasks");
        AddField(t, "ID", FT_AUTO); AddField(t, "Task", FT_TEXT); AddField(t, "Project", FT_TEXT); AddField(t, "Assigned To", FT_TEXT);
        AddField(t, "Due Date", FT_DATE); AddField(t, "Hours", FT_NUMBER); AddField(t, "Done", FT_YESNO);
        t->Width[1] = 180;
        Row(t, "Write the plan|Website|Nancy|11/20/2026|6|Yes");
        Row(t, "Design the pages|Website|Andrew|12/4/2026|20|No");
        Row(t, "Build the pages|Website|Jan|12/18/2026|40|No");
        Row(t, "Order supplies|Office move|Mariya|11/25/2026|2|No");
        Row(t, "Pack the files|Office move|Steven|12/10/2026|12|No");
        Row(t, "Set up desks|Office move|Michael|12/12/2026|8|No");
        { QUERY *q = NewQuery("Open Tasks", t); if (q) { strcpy(q->Crit[6], "No"); q->Sort = 4; } }
        NewFrep(Forms, &FormCount, "Task Details", "Tasks");
        NewFrep(Reports, &ReportCount, "Tasks by Project", "Tasks");
        break;
    case 5:                                             /* students */
        t = NewTable("Students");
        AddField(t, "ID", FT_AUTO); AddField(t, "First Name", FT_TEXT); AddField(t, "Last Name", FT_TEXT); AddField(t, "Grade", FT_NUMBER);
        AddField(t, "Enrolled", FT_DATE); AddField(t, "Average", FT_NUMBER); AddField(t, "Fees Paid", FT_YESNO);
        Row(t, "Ana|Lopez|10|8/25/2025|91.5|Yes");
        Row(t, "Ben|Carter|11|8/25/2024|84|Yes");
        Row(t, "Chloe|Nguyen|10|8/25/2025|95.25|No");
        Row(t, "David|Kim|12|8/25/2023|78|Yes");
        Row(t, "Ella|Brown|11|1/12/2026|88.75|Yes");
        { QUERY *q = NewQuery("Honor Roll", t); if (q) { strcpy(q->Crit[5], ">=90"); q->Sort = 5; q->Desc = TRUE; } }
        NewFrep(Forms, &FormCount, "Student Details", "Students");
        NewFrep(Reports, &ReportCount, "Class List", "Students");
        break;
    default:
        t = NewTable("Table1");
        AddField(t, "ID", FT_AUTO);
        AddField(t, "Field1", FT_TEXT);
        break;
    }
    Status[0] = 0;
    OpenObject(K_TABLE, 0, V_NORMAL);
}

/* ------------------------------------------------------------ documents */
static VOID EndEdit(BOOLEAN Keep);
static VOID OpenObject(UCHAR Kind, ULONG Idx, UCHAR View)
{
    EndEdit(TRUE);
    for (ULONG i = 0; i < DocCount; i++)
        if (Docs[i].Kind == Kind && Docs[i].Idx == Idx) { CurDoc = (int)i; if (View != 0xFF) Docs[i].View = View; Refresh(); ShInvalidateWindow(&Win); return; }
    if (DocCount >= MAXDOCS) {                          /* the oldest tab makes room */
        if (Docs[0].Rows) ExFreePool(Docs[0].Rows);
        memmove(&Docs[0], &Docs[1], sizeof(DOCT) * (DocCount - 1));
        DocCount--;
    }
    DOCT *d = &Docs[DocCount];
    memset(d, 0, sizeof(*d));
    d->Kind = Kind; d->Idx = Idx; d->View = View == 0xFF ? V_NORMAL : View;
    d->SortCol = -1; d->FilterCol = -1;
    CurDoc = (int)DocCount++;
    NavSel = Kind * 100 + (int)Idx;
    DesignRow = 0;
    Refresh();
    ShInvalidateWindow(&Win);
}
static VOID CloseDoc(ULONG i)
{
    if (i >= DocCount) return;
    EndEdit(TRUE);
    if (Docs[i].Rows) ExFreePool(Docs[i].Rows);
    memmove(&Docs[i], &Docs[i + 1], sizeof(DOCT) * (DocCount - i - 1));
    DocCount--;
    CurDoc = DocCount ? (int)MIN(i, DocCount - 1) : -1;
    Refresh();
}
/* every document of an object goes when it does; the others' numbers move down */
static VOID ObjectGone(UCHAR Kind, ULONG Idx)
{
    for (ULONG i = 0; i < DocCount;) {
        if (Docs[i].Kind == Kind && Docs[i].Idx == Idx) { CloseDoc(i); continue; }
        if (Docs[i].Kind == Kind && Docs[i].Idx > Idx) Docs[i].Idx--;
        i++;
    }
}

/* ------------------------------------------------------------ geometry */
static RECT Content(VOID) { return OfcContentRect(&Bar, ShClientRect(&Win)); }
static RECT NavRect(VOID) { RECT c = Content(); return (RECT){ c.left, c.top, c.left + NAV_W, c.bottom }; }
static RECT DocTabsRect(VOID) { RECT c = Content(); return (RECT){ c.left + NAV_W + 1, c.top, c.right, c.top + TABS_H }; }
static RECT Area(VOID)                  /* below the tabs, above the record navigation bar */
{
    RECT c = Content();
    DOCT *d = D();
    BOOLEAN bar = d && d->View == V_NORMAL && d->Kind != K_REPORT;
    return (RECT){ c.left + NAV_W + 1, c.top + TABS_H, c.right, c.bottom - (bar ? NAVBAR_H : 0) };
}
static RECT NavBarRect(VOID) { RECT c = Content(); return (RECT){ c.left + NAV_W + 1, c.bottom - NAVBAR_H, c.right, c.bottom }; }
static PAPXFONT GridFont(VOID) { return OfcFont(DF_BODY, 11, FALSE, FALSE); }
static LONG VisibleRows(VOID) { RECT a = Area(); return MAX(1, (a.bottom - a.top - HDR_H) / ROW_H); }
static LONG ColX(ULONG c)               /* a datasheet column's left, on screen */
{
    RECT a = Area();
    LONG x = a.left + SEL_W - D()->ScrollX;
    for (ULONG i = 0; i < c && i < Src.ColCount; i++) x += Src.T->Width[Src.Cols[i]];
    return x;
}
static RECT CellRect(ULONG Pos, ULONG c)  /* Pos: the record's place in the view (RowCount = the new record) */
{
    RECT a = Area();
    LONG y = a.top + HDR_H + ((LONG)Pos - D()->Top) * ROW_H;
    return MakeRect(ColX(c), y, Src.T->Width[Src.Cols[c]], ROW_H);
}
static VOID KeepInView(VOID)
{
    DOCT *d = D();
    if (!d) return;
    LONG vis = VisibleRows();
    if ((LONG)d->Cur < d->Top) d->Top = (LONG)d->Cur;
    if ((LONG)d->Cur >= d->Top + vis) d->Top = (LONG)d->Cur - vis + 1;
    d->Top = MAX(0, d->Top);
    if (d->Kind == K_FORM || !Src.T || d->Col >= Src.ColCount) return;
    RECT a = Area();
    LONG x = ColX(d->Col) + d->ScrollX - a.left - SEL_W, w = Src.T->Width[Src.Cols[d->Col]];
    LONG vw = a.right - a.left - SEL_W;
    if (x < d->ScrollX) d->ScrollX = x;
    if (x + w > d->ScrollX + vw) d->ScrollX = MIN(x, x + w - vw);
}

/* ------------------------------------------------------------ editing in place */
static RECT EditRect(VOID);
static VOID BeginEdit(int Kind, ULONG A, ULONG B, PCSTR Initial, BOOLEAN SelectAll)
{
    EndEdit(TRUE);
    EditKind = Kind; EditA = A; EditB = B;
    OfcTextSet(&Ed, Initial, (ULONG)strlen(Initial));
    Ed.SingleLine = TRUE;
    Ed.Font = Kind == E_SEARCH ? Apxw.FontUi : GridFont();
    Ed.Color = RGB(0, 0, 0);
    if (SelectAll) OfcTextSelectAll(&Ed); else Ed.Caret = Ed.Anchor = Ed.Len;
    CaretOn = TRUE; CaretAt = ShTicks();
}
static BOOLEAN CommitCell(TABLE *t, ULONG Pos, ULONG f, PCSTR Text)
{
    DOCT *d = D();
    CHAR n[512];
    if (t->F[f].Type == FT_AUTO) return TRUE;
    if (!Normalize(t->F[f].Type, Text, n, sizeof(n))) {
        CHAR m[200];
        _snprintf(m, sizeof(m), "The value you entered isn't valid for the %s field, which takes %s values.", t->F[f].Name, TypeNames[t->F[f].Type]);
        ShErrorBox(&Win, "Apex Base", m);
        return FALSE;
    }
    if (Pos >= d->RowCount) {                           /* the new record */
        if (!n[0]) return TRUE;
        LONG r = AddRow(t);
        if (r < 0) return FALSE;
        SetCell(t, (ULONG)r, f, n);
        Changed();
        Refresh();
        /* the new record is the last one, whatever the order */
        for (ULONG i = 0; i < d->RowCount; i++) if (d->Rows[i] == (ULONG)r) d->Cur = i;
        return TRUE;
    }
    ULONG r = d->Rows[Pos];
    if (strcmp(CellOf(t, r, f), n)) { SetCell(t, r, f, n); Changed(); }
    return TRUE;
}
static VOID EndEdit(BOOLEAN Keep)
{
    int k = EditKind;
    EditKind = E_NONE;
    if (!Keep || k == E_NONE || k == E_SEARCH) return;
    CHAR t[512];
    ULONG n = MIN(Ed.Len, (ULONG)sizeof(t) - 1);
    memcpy(t, Ed.Text, n);
    t[n] = 0;
    DOCT *d = D();
    if (!d || !Src.T) return;
    TABLE *tb = Src.T;
    switch (k) {
    case E_CELL: if (EditB < Src.ColCount) CommitCell(tb, EditA, Src.Cols[EditB], t); break;
    case E_FORM: CommitCell(tb, d->Cur, EditA, t); break;
    case E_DESIGN:
        if (d->Kind != K_TABLE) break;
        if (EditA >= tb->FC) {                          /* the empty row: a new field */
            if (!t[0] || EditB != 0 || tb->FC >= MAXF) break;
            AddField(tb, t, FT_TEXT);
        } else if (EditB == 0) {
            if (!t[0]) break;
            _snprintf(tb->F[EditA].Name, sizeof(tb->F[0].Name), "%s", t);
        } else _snprintf(tb->F[EditA].Desc, sizeof(tb->F[0].Desc), "%s", t);
        Changed();
        break;
    case E_CRIT:
        if (Src.Q && EditA < MAXF && strcmp(Src.Q->Crit[EditA], t)) { _snprintf(Src.Q->Crit[EditA], sizeof(Src.Q->Crit[0]), "%s", t); Changed(); }
        break;
    }
    Refresh();
}

/* ------------------------------------------------------------ painting */
static VOID Txt(PSURFACE s, PAPXFONT f, LONG x, LONG top, PCSTR t, ULONG c) { FontDraw(s, f, x, top + f->Ascent, t, c); }
static VOID TxtIn(PSURFACE s, PAPXFONT f, RECT r, PCSTR t, ULONG c, int Align)   /* clipped to r, centred top to bottom */
{
    RECT clip = s->Clip, x;
    if (!IntersectRect(&x, &clip, &r)) return;
    GdiSetClip(s, &x);
    LONG w = FontMeasure(f, t), tx = Align == 2 ? r.right - 5 - w : Align == 1 ? r.left + (r.right - r.left - w) / 2 : r.left + 5;
    FontDraw(s, f, tx, r.top + (r.bottom - r.top - (f->Ascent + f->Descent)) / 2 + f->Ascent, t, c);
    GdiSetClip(s, &clip);
}
static VOID CheckBox(PSURFACE s, RECT r, BOOLEAN On)
{
    RECT b = MakeRect(r.left + (r.right - r.left - 13) / 2, r.top + (r.bottom - r.top - 13) / 2, 13, 13);
    GdiGradientRect(s, b, RGB(255, 255, 255), RGB(232, 236, 242));
    GdiRoundFrame(s, b, 1, RGB(120, 128, 142));
    if (On) for (int q = 0; q < 7; q++) GdiFillRect(s, MakeRect(b.left + 2 + q, b.top + (q < 3 ? 5 + q : 10 - q), 2, 2), RGB(30, 60, 120));
}
static int ObjGlyph(UCHAR k) { return k == K_TABLE ? G_TABLE : k == K_QUERY ? G_QUERY : k == K_FORM ? G_FORM : G_REPORT; }
static PCSTR ObjName(UCHAR k, ULONG i) { return k == K_TABLE ? Tables[i]->Name : k == K_QUERY ? Queries[i]->Name : k == K_FORM ? Forms[i]->Name : Reports[i]->Name; }
static ULONG ObjCount(UCHAR k) { return k == K_TABLE ? TableCount : k == K_QUERY ? QueryCount : k == K_FORM ? FormCount : ReportCount; }

static VOID PaintNav(PSHWINDOW w, PSURFACE s)
{
    RECT nav = NavRect();
    GdiFillRect(s, nav, RGB(255, 255, 255));
    GdiFillRect(s, MakeRect(nav.right - 1, nav.top, 1, nav.bottom - nav.top), RGB(160, 168, 180));
    RECT h = MakeRect(nav.left, nav.top, NAV_W - 1, 26);
    GdiGradientRect(s, h, RGB(232, 237, 245), RGB(213, 222, 236));
    TxtIn(s, Apxw.FontUiBold, h, "All Apex Base Objects", RGB(30, 57, 91), 0);
    static const PCSTR groups[4] = { "Tables", "Queries", "Forms", "Reports" };
    LONG y = nav.top + 28;
    for (UCHAR g = 0; g < 4; g++) {
        RECT gr = MakeRect(nav.left + 1, y, NAV_W - 3, 24);
        GdiGradientRect(s, gr, w->Hot == EL_NAVHDR + g ? RGB(255, 240, 200) : RGB(240, 243, 248), w->Hot == EL_NAVHDR + g ? RGB(255, 226, 160) : RGB(226, 232, 241));
        TxtIn(s, Apxw.FontUiBold, gr, groups[g], RGB(30, 57, 91), 0);
        /* the chevrons: up when open */
        for (int q = 0; q < 4; q++) {
            LONG cx = gr.right - 16, cy = gr.top + 9;
            if (GroupShut[g]) GdiFillRect(s, MakeRect(cx + q, cy + q, 8 - 2 * q, 1), RGB(80, 100, 130));
            else GdiFillRect(s, MakeRect(cx + q, cy + 4 - q, 8 - 2 * q, 1), RGB(80, 100, 130));
        }
        y += 25;
        if (GroupShut[g]) continue;
        for (ULONG i = 0; i < ObjCount(g); i++) {
            RECT ir = MakeRect(nav.left + 1, y, NAV_W - 3, 22);
            int id = EL_NAVITEM + g * 100 + (int)i;
            if (NavSel == g * 100 + (int)i) GdiRoundRect(s, ir, 1, RGB(255, 226, 150), RGB(252, 200, 110));
            else if (w->Hot == id) GdiRoundRect(s, ir, 1, RGB(255, 245, 204), RGB(255, 232, 166));
            OfcGlyph(s, MakeRect(ir.left + 6, ir.top, 18, 22), (UCHAR)ObjGlyph(g), RGB(60, 70, 90));
            RECT tr = { ir.left + 28, ir.top, ir.right, ir.bottom };
            TxtIn(s, Apxw.FontUi, tr, ObjName(g, i), RGB(20, 20, 20), 0);
            y += 22;
        }
        y += 2;
    }
}

static VOID PaintTabs(PSHWINDOW w, PSURFACE s)
{
    RECT tr = DocTabsRect();
    GdiFillRect(s, tr, RGB(213, 222, 236));
    GdiFillRect(s, MakeRect(tr.left, tr.bottom - 1, tr.right - tr.left, 1), RGB(150, 160, 175));
    LONG x = tr.left + 4;
    for (ULONG i = 0; i < DocCount; i++) {
        PCSTR n = DocName(&Docs[i]);
        LONG tw = MIN(190, FontMeasure(Apxw.FontUi, n) + 52);
        BOOLEAN cur = (int)i == CurDoc;
        RECT t = MakeRect(x, tr.top + 3, tw, tr.bottom - tr.top - 3);
        GdiGradientRect(s, t, cur ? RGB(255, 255, 255) : w->Hot == EL_DOCTAB + (int)i ? RGB(255, 245, 210) : RGB(236, 240, 247), cur ? RGB(255, 255, 255) : RGB(222, 229, 240));
        GdiRoundFrame(s, InflateRectR(t, 0), 0, RGB(150, 160, 175));
        if (cur) GdiFillRect(s, MakeRect(t.left + 1, t.bottom - 1, tw - 2, 1), RGB(255, 255, 255));
        OfcGlyph(s, MakeRect(t.left + 4, t.top, 18, t.bottom - t.top), (UCHAR)ObjGlyph(Docs[i].Kind), RGB(60, 70, 90));
        RECT lt = { t.left + 24, t.top, t.right - 20, t.bottom };
        TxtIn(s, Apxw.FontUi, lt, n, RGB(20, 20, 20), 0);
        if (cur || w->Hot == EL_DOCCLOSE + (int)i) {
            RECT cr = MakeRect(t.right - 18, t.top + 4, 14, 14);
            if (w->Hot == EL_DOCCLOSE + (int)i) GdiRoundRect(s, cr, 2, RGB(232, 120, 100), RGB(200, 70, 50));
            ULONG ink = w->Hot == EL_DOCCLOSE + (int)i ? RGB(255, 255, 255) : RGB(100, 108, 120);
            for (int q = 0; q < 7; q++) { GdiFillRect(s, MakeRect(cr.left + 3 + q, cr.top + 3 + q, 2, 1), ink); GdiFillRect(s, MakeRect(cr.left + 9 - q, cr.top + 3 + q, 2, 1), ink); }
        }
        x += tw + 2;
    }
}

static VOID PaintDatasheet(PSHWINDOW w, PSURFACE s, RECT a)
{
    DOCT *d = D();
    TABLE *t = Src.T;
    PAPXFONT f = GridFont();
    GdiFillRect(s, a, RGB(255, 255, 255));
    RECT clip = s->Clip, x;
    IntersectRect(&x, &clip, &a);
    GdiSetClip(s, &x);
    /* the column headers */
    GdiGradientRect(s, MakeRect(a.left, a.top, a.right - a.left, HDR_H), RGB(246, 248, 251), RGB(225, 231, 240));
    for (ULONG c = 0; c < Src.ColCount; c++) {
        LONG cx = ColX(c), cw = t->Width[Src.Cols[c]];
        if (cx > a.right) break;
        RECT hr = MakeRect(cx, a.top, cw, HDR_H);
        if (w->Hot == EL_HDR + (int)c) GdiGradientRect(s, hr, RGB(255, 245, 210), RGB(255, 226, 160));
        if (c == d->Col) GdiFillRect(s, MakeRect(cx, a.top + HDR_H - 3, cw, 3), RGB(242, 196, 90));
        CHAR h[64];
        _snprintf(h, sizeof(h), "%s", t->F[Src.Cols[c]].Name);
        TxtIn(s, Apxw.FontUi, hr, h, RGB(20, 20, 20), 0);
        if (d->SortCol == (int)Src.Cols[c] || (Src.Q && Src.Q->Sort == (int)Src.Cols[c] && d->SortCol < 0)) {
            BOOLEAN desc = d->SortCol >= 0 ? d->SortDesc : Src.Q->Desc;
            for (int q = 0; q < 4; q++) GdiFillRect(s, MakeRect(hr.right - 14 + q, hr.top + (desc ? 9 + q : 12 - q), 7 - 2 * q, 1), RGB(80, 90, 110));
        }
        if (d->Filtered && d->FilterCol == (int)Src.Cols[c]) OfcGlyph(s, MakeRect(hr.right - 34, hr.top, 18, HDR_H), G_FILTER, RGB(80, 90, 110));
        GdiFillRect(s, MakeRect(hr.right - 1, a.top, 1, HDR_H), RGB(172, 182, 197));
    }
    GdiFillRect(s, MakeRect(a.left, a.top, SEL_W, HDR_H), RGB(225, 231, 240));
    GdiFillRect(s, MakeRect(a.left, a.top + HDR_H - 1, a.right - a.left, 1), RGB(150, 160, 175));
    /* the rows, then the new record */
    LONG vis = VisibleRows() + 1;
    for (LONG k = 0; k < vis; k++) {
        ULONG pos = (ULONG)(d->Top + k);
        if (pos > d->RowCount) break;
        BOOLEAN isNew = pos == d->RowCount;
        LONG y = a.top + HDR_H + k * ROW_H;
        if (isNew && Src.Q) break;                      /* no new records through a query with criteria? allowed in Access, but keep it simple */
        ULONG r = isNew ? 0 : d->Rows[pos];
        BOOLEAN cur = pos == d->Cur;
        if (!isNew && (pos & 1)) GdiFillRect(s, MakeRect(a.left + SEL_W, y, a.right - a.left - SEL_W, ROW_H), RGB(242, 242, 242));
        for (ULONG c = 0; c < Src.ColCount; c++) {
            RECT cr = CellRect(pos, c);
            if (cr.left > a.right) break;
            ULONG fi = Src.Cols[c];
            if (cur && c == d->Col && EditKind != E_CELL) GdiFillRect(s, cr, RGB(255, 236, 170));
            else if (cur) GdiFillRect(s, cr, RGB(255, 249, 222));
            if (EditKind == E_CELL && EditA == pos && EditB == c) continue;
            UCHAR ty = t->F[fi].Type;
            if (isNew) { if (ty == FT_AUTO && c == 0) TxtIn(s, f, cr, "(New)", RGB(120, 120, 120), 0); else if (ty == FT_YESNO) CheckBox(s, cr, FALSE); }
            else if (ty == FT_YESNO) CheckBox(s, cr, CellOf(t, r, fi)[0] == '1');
            else {
                CHAR v[200];
                Display(ty, CellOf(t, r, fi), v, sizeof(v));
                TxtIn(s, f, cr, v, RGB(0, 0, 0), ty == FT_NUMBER || ty == FT_CURRENCY || ty == FT_AUTO || ty == FT_DATE ? 2 : 0);
            }
        }
        /* the grid lines and the record selector */
        GdiFillRect(s, MakeRect(a.left, y + ROW_H - 1, ColX(Src.ColCount) - a.left, 1), RGB(208, 215, 229));
        RECT sel = MakeRect(a.left, y, SEL_W, ROW_H);
        GdiGradientRect(s, sel, cur ? RGB(255, 226, 150) : RGB(240, 243, 248), cur ? RGB(252, 200, 110) : RGB(226, 232, 241));
        GdiFillRect(s, MakeRect(sel.right - 1, y, 1, ROW_H), RGB(172, 182, 197));
        if (cur && !isNew) for (int q = 0; q < 5; q++) GdiFillRect(s, MakeRect(sel.left + 8 + q, y + 6 + q, 1, 10 - 2 * q), RGB(40, 50, 70));
        if (isNew) TxtIn(s, Apxw.FontUiBold, sel, "*", RGB(40, 50, 70), 1);
    }
    for (ULONG c = 0; c <= Src.ColCount; c++) {
        LONG cx = c < Src.ColCount ? ColX(c) : ColX(Src.ColCount);
        LONG bottom = MIN(a.bottom, a.top + HDR_H + (LONG)(d->RowCount + 1 - d->Top) * ROW_H);
        GdiFillRect(s, MakeRect(cx - 1, a.top + HDR_H, 1, bottom - a.top - HDR_H), RGB(208, 215, 229));
    }
    if (EditKind == E_CELL) {
        RECT er = EditRect();
        GdiFillRect(s, er, RGB(255, 255, 255));
        GdiRoundFrame(s, er, 0, RGB(242, 196, 90));
        RECT tr = { er.left + 4, er.top + 2, er.right - 3, er.bottom - 1 };
        OfcTextPaint(&Ed, s, tr, TRUE, CaretOn);
    }
    GdiSetClip(s, &clip);
}

static VOID PaintTableDesign(PSHWINDOW w, PSURFACE s, RECT a)
{
    TABLE *t = Src.T;
    GdiFillRect(s, a, RGB(255, 255, 255));
    static const PCSTR heads[3] = { "Field Name", "Data Type", "Description" };
    LONG cw[3] = { 200, 140, MAX(200, a.right - a.left - 400) };
    LONG x = a.left + SEL_W;
    GdiGradientRect(s, MakeRect(a.left, a.top, a.right - a.left, HDR_H), RGB(246, 248, 251), RGB(225, 231, 240));
    for (int c = 0; c < 3; c++) { TxtIn(s, Apxw.FontUi, MakeRect(x, a.top, cw[c], HDR_H), heads[c], RGB(20, 20, 20), 0); GdiFillRect(s, MakeRect(x + cw[c] - 1, a.top, 1, HDR_H), RGB(172, 182, 197)); x += cw[c]; }
    PAPXFONT f = GridFont();
    for (ULONG r = 0; r <= t->FC && r < MAXF; r++) {
        LONG y = a.top + HDR_H + (LONG)r * ROW_H;
        BOOLEAN cur = (int)r == DesignRow;
        RECT sel = MakeRect(a.left, y, SEL_W, ROW_H);
        GdiGradientRect(s, sel, cur ? RGB(255, 226, 150) : RGB(240, 243, 248), cur ? RGB(252, 200, 110) : RGB(226, 232, 241));
        if (r < t->FC && t->F[r].Type == FT_AUTO) OfcGlyph(s, sel, G_KEY, RGB(190, 150, 30));
        x = a.left + SEL_W;
        for (int c = 0; c < 3; c++) {
            RECT cr = MakeRect(x, y, cw[c], ROW_H);
            if (cur) GdiFillRect(s, cr, RGB(255, 249, 222));
            if (w->Hot == EL_DESIGN + (int)r * 4 + c) GdiFillRect(s, cr, RGB(255, 242, 200));
            if (!(EditKind == E_DESIGN && EditA == r && EditB == (ULONG)c) && r < t->FC) {
                PCSTR v = c == 0 ? t->F[r].Name : c == 1 ? TypeNames[t->F[r].Type] : t->F[r].Desc;
                TxtIn(s, f, cr, v, RGB(0, 0, 0), 0);
                if (c == 1) for (int q = 0; q < 4; q++) GdiFillRect(s, MakeRect(cr.right - 14 + q, cr.top + 9 + q, 7 - 2 * q, 1), RGB(80, 90, 110));
            }
            GdiFillRect(s, MakeRect(cr.right - 1, y, 1, ROW_H), RGB(208, 215, 229));
            x += cw[c];
        }
        GdiFillRect(s, MakeRect(a.left, y + ROW_H - 1, x - a.left, 1), RGB(208, 215, 229));
    }
    if (EditKind == E_DESIGN) {
        RECT er = EditRect();
        GdiFillRect(s, er, RGB(255, 255, 255));
        GdiRoundFrame(s, er, 0, RGB(242, 196, 90));
        OfcTextPaint(&Ed, s, (RECT){ er.left + 4, er.top + 2, er.right - 3, er.bottom - 1 }, TRUE, CaretOn);
    }
    /* Field Properties, below */
    LONG py = a.top + HDR_H + (LONG)(t->FC + 2) * ROW_H;
    if (DesignRow < (int)t->FC && py + 80 < a.bottom) {
        FIELD *fd = &t->F[DesignRow];
        GdiFillRect(s, MakeRect(a.left, py, a.right - a.left, 1), RGB(150, 160, 175));
        Txt(s, Apxw.FontUiBold, a.left + 10, py + 8, "Field Properties", RGB(30, 57, 91));
        CHAR l[200];
        static const PCSTR fmts[FT_COUNT] = { "Long Integer, increments by 1", "Up to 255 characters", "Long text", "General Number",
                                              "Currency ($#,##0.00)", "Short Date (11/11/2026)", "Yes/No: a check box" };
        _snprintf(l, sizeof(l), "Format:  %s", fmts[fd->Type]);
        Txt(s, Apxw.FontUi, a.left + 20, py + 32, l, RGB(40, 40, 40));
        _snprintf(l, sizeof(l), "Required:  %s     Indexed:  %s", fd->Type == FT_AUTO ? "Yes" : "No", fd->Type == FT_AUTO ? "Yes (No Duplicates)" : "No");
        Txt(s, Apxw.FontUi, a.left + 20, py + 52, l, RGB(40, 40, 40));
        Txt(s, Apxw.FontSmall, a.left + 20, py + 76, "A field name can be up to 64 characters long, including spaces. Press F1 for help on field names.", RGB(110, 110, 110));
    }
}

static VOID BuildSql(QUERY *q, TABLE *t, OFC_BUF *b)
{
    OfcPuts(b, "SELECT ");
    BOOLEAN first = TRUE;
    ULONG shown = 0;
    for (ULONG f = 0; f < t->FC; f++) if (q->Show[f]) { OfcPrintf(b, "%s[%s].[%s]", first ? "" : shown % 3 == 0 ? ",\n       " : ", ", t->Name, t->F[f].Name); first = FALSE; shown++; }
    if (first) OfcPuts(b, "*");
    OfcPrintf(b, "\nFROM [%s]", t->Name);
    first = TRUE;
    for (ULONG f = 0; f < t->FC; f++) if (q->Crit[f][0]) {
        PCSTR c = q->Crit[f];
        BOOLEAN op = *c == '<' || *c == '>' || *c == '=' || !_strnicmp(c, "like ", 5) || !_strnicmp(c, "between ", 8) || !_strnicmp(c, "is ", 3) || !_strnicmp(c, "not ", 4);
        BOOLEAN quote = !op && t->F[f].Type <= FT_MEMO;
        BOOLEAN hash = !op && t->F[f].Type == FT_DATE;
        if (!op && t->F[f].Type == FT_YESNO) { CHAR n[8]; c = Normalize(FT_YESNO, c, n, sizeof(n)) && n[0] == '1' ? "True" : "False"; }
        OfcPrintf(b, "\n%s ([%s].[%s] %s%s%s%s)", first ? "WHERE" : "  AND", t->Name, t->F[f].Name, op ? "" : "= ", quote ? "\"" : hash ? "#" : "", c, quote ? "\"" : hash ? "#" : "");
        first = FALSE;
    }
    if (q->Sort >= 0 && (ULONG)q->Sort < t->FC) OfcPrintf(b, "\nORDER BY [%s].[%s]%s", t->Name, t->F[q->Sort].Name, q->Desc ? " DESC" : "");
    OfcPuts(b, ";");
}

static VOID PaintQueryDesign(PSHWINDOW w, PSURFACE s, RECT a)
{
    QUERY *q = Src.Q;
    TABLE *t = Src.T;
    GdiFillRect(s, a, RGB(255, 255, 255));
    /* the table, as a field list box */
    GdiFillRect(s, MakeRect(a.left, a.top, a.right - a.left, 150), RGB(236, 240, 246));
    RECT box = MakeRect(a.left + 24, a.top + 14, 170, 124);
    GdiFillRect(s, InflateRectR(box, 0), RGB(255, 255, 255));
    GdiRoundFrame(s, box, 0, RGB(120, 140, 170));
    RECT tb = MakeRect(box.left, box.top, box.right - box.left, 22);
    GdiGradientRect(s, tb, RGB(214, 226, 244), RGB(190, 208, 236));
    TxtIn(s, Apxw.FontUiBold, tb, t->Name, RGB(20, 40, 70), 0);
    for (ULONG f = 0; f < t->FC && f < 5; f++) {
        RECT fr = MakeRect(box.left + 6, box.top + 24 + (LONG)f * 19, box.right - box.left - 12, 19);
        if (t->F[f].Type == FT_AUTO) OfcGlyph(s, MakeRect(fr.left, fr.top, 16, 19), G_KEY, RGB(190, 150, 30));
        TxtIn(s, Apxw.FontUi, (RECT){ fr.left + 16, fr.top, fr.right, fr.bottom }, t->F[f].Name, RGB(20, 20, 20), 0);
    }
    if (t->FC > 5) Txt(s, Apxw.FontSmall, box.left + 22, box.bottom - 16, "...", RGB(100, 100, 100));
    Txt(s, Apxw.FontSmall, box.right + 20, box.top + 4, "The query reads this table. To pick another, use Show Table on the Design tab.", RGB(90, 96, 108));
    /* the design grid: a column per field */
    LONG gy = a.top + 158, lw = 70, cw = 128;
    static const PCSTR rows[5] = { "Field:", "Table:", "Sort:", "Show:", "Criteria:" };
    for (int r = 0; r < 5; r++) {
        RECT lr = MakeRect(a.left, gy + r * ROW_H, lw, ROW_H);
        GdiFillRect(s, lr, RGB(240, 243, 248));
        TxtIn(s, Apxw.FontUiBold, lr, rows[r], RGB(30, 40, 60), 0);
    }
    RECT clip = s->Clip, x;
    RECT grid = { a.left + lw, gy, a.right, gy + 5 * ROW_H };
    IntersectRect(&x, &clip, &grid);
    GdiSetClip(s, &x);
    PAPXFONT f = GridFont();
    for (ULONG c = 0; c < t->FC; c++) {
        LONG cx = a.left + lw + (LONG)c * cw - D()->ScrollX;
        for (int r = 0; r < 5; r++) {
            RECT cr = MakeRect(cx, gy + r * ROW_H, cw, ROW_H);
            int hot = r == 2 ? EL_QSORT + (int)c : r == 3 ? EL_QSHOW + (int)c : r == 4 ? EL_QCRIT + (int)c : -1;
            if (w->Hot == hot) GdiFillRect(s, cr, RGB(255, 245, 210));
            if (r == 0) TxtIn(s, f, cr, t->F[c].Name, RGB(0, 0, 0), 0);
            else if (r == 1) TxtIn(s, f, cr, t->Name, RGB(80, 80, 80), 0);
            else if (r == 2) TxtIn(s, f, cr, q->Sort == (int)c ? (q->Desc ? "Descending" : "Ascending") : "", RGB(0, 0, 0), 0);
            else if (r == 3) CheckBox(s, cr, q->Show[c]);
            else if (!(EditKind == E_CRIT && EditA == c)) TxtIn(s, f, cr, q->Crit[c], RGB(0, 0, 0), 0);
            GdiFillRect(s, MakeRect(cr.right - 1, cr.top, 1, ROW_H), RGB(208, 215, 229));
            GdiFillRect(s, MakeRect(cr.left, cr.bottom - 1, cw, 1), RGB(208, 215, 229));
        }
    }
    if (EditKind == E_CRIT) {
        RECT er = EditRect();
        GdiFillRect(s, er, RGB(255, 255, 255));
        GdiRoundFrame(s, er, 0, RGB(242, 196, 90));
        OfcTextPaint(&Ed, s, (RECT){ er.left + 4, er.top + 2, er.right - 3, er.bottom - 1 }, TRUE, CaretOn);
    }
    GdiSetClip(s, &clip);
    Txt(s, Apxw.FontSmall, a.left + 10, gy + 5 * ROW_H + 10,
        "Criteria: a value (Seattle), or >100, <=#1/1/2027#, <>0, Like \"A*\", Between 10 And 20, Is Null, Not \"x\". Click Sort to cycle it; Run shows the records.", RGB(90, 96, 108));
}

static VOID PaintSql(PSURFACE s, RECT a)
{
    GdiFillRect(s, a, RGB(255, 255, 255));
    OFC_BUF b = { 0 };
    BuildSql(Src.Q, Src.T, &b);
    if (!b.Data) return;
    LONG y = a.top + 12;
    PCHAR line = b.Data;
    for (;;) {
        PCHAR nl = strchr(line, '\n');
        if (nl) *nl = 0;
        Txt(s, Apxw.FontMono, a.left + 14, y, line, RGB(0, 0, 0));
        y += 20;
        if (!nl) break;
        line = nl + 1;
    }
    Txt(s, Apxw.FontSmall, a.left + 14, y + 16, "SQL View shows the query as Apex Base runs it. Change it in Design view.", RGB(110, 110, 110));
    OfcBufFree(&b);
}

static RECT FormBox(ULONG i, RECT a)
{
    LONG y = a.top + 92 - D()->ScrollY;
    for (ULONG k = 0; k < i; k++) y += Src.T->F[Src.Cols[k]].Type == FT_MEMO ? 76 : 32;
    return MakeRect(a.left + 190, y, MIN(340, a.right - a.left - 220), Src.T->F[Src.Cols[i]].Type == FT_MEMO ? 66 : 24);
}
static VOID PaintForm(PSHWINDOW w, PSURFACE s, RECT a)
{
    DOCT *d = D();
    TABLE *t = Src.T;
    GdiFillRect(s, a, RGB(255, 255, 255));
    RECT clip = s->Clip, x;
    IntersectRect(&x, &clip, &a);
    GdiSetClip(s, &x);
    RECT hdr = MakeRect(a.left, a.top - d->ScrollY, a.right - a.left, 64);
    GdiGradientRect(s, hdr, RGB(219, 229, 241), RGB(184, 204, 228));
    OfcGlyphLarge(s, MakeRect(hdr.left + 14, hdr.top, 36, 64), G_FORM);
    Txt(s, OfcFont(DF_HEADINGS, 20, FALSE, FALSE), hdr.left + 60, hdr.top + 14, DocName(d), RGB(23, 54, 93));
    BOOLEAN isNew = d->Cur >= d->RowCount;
    ULONG r = isNew ? 0 : d->Rows[d->Cur];
    PAPXFONT f = GridFont();
    for (ULONG i = 0; i < Src.ColCount; i++) {
        ULONG fi = Src.Cols[i];
        RECT b = FormBox(i, a);
        RECT lr = MakeRect(a.left + 20, b.top, 160, 24);
        TxtIn(s, f, lr, t->F[fi].Name, RGB(60, 60, 60), 2);
        UCHAR ty = t->F[fi].Type;
        if (ty == FT_YESNO) { CheckBox(s, MakeRect(b.left, b.top, 20, 24), !isNew && CellOf(t, r, fi)[0] == '1'); continue; }
        GdiFillRect(s, b, ty == FT_AUTO ? RGB(244, 244, 244) : RGB(255, 255, 255));
        GdiRoundFrame(s, b, 0, w->Hot == EL_FORMBOX + (int)i ? RGB(229, 195, 101) : RGB(160, 170, 185));
        if (EditKind == E_FORM && EditA == fi) { OfcTextPaint(&Ed, s, (RECT){ b.left + 4, b.top + 2, b.right - 3, b.top + 22 }, TRUE, CaretOn); continue; }
        CHAR v[300];
        if (isNew) _snprintf(v, sizeof(v), "%s", ty == FT_AUTO ? "(New)" : "");
        else Display(ty, CellOf(t, r, fi), v, sizeof(v));
        TxtIn(s, f, MakeRect(b.left, b.top, b.right - b.left, 24), v, isNew ? RGB(120, 120, 120) : RGB(0, 0, 0), 0);
    }
    GdiSetClip(s, &clip);
}

static VOID PaintReport(PSURFACE s, RECT a)
{
    DOCT *d = D();
    TABLE *t = Src.T;
    GdiFillRect(s, a, RGB(171, 178, 190));
    RECT clip = s->Clip, x;
    IntersectRect(&x, &clip, &a);
    GdiSetClip(s, &x);
    LONG total = 0;
    for (ULONG c = 0; c < Src.ColCount; c++) total += MIN(t->Width[Src.Cols[c]], 200);
    LONG pw = MAX(MIN(560, a.right - a.left - 32), MIN(total + 60, a.right - a.left - 32));
    LONG avail = pw - 60;
    RECT page = MakeRect(a.left + MAX(16, (a.right - a.left - pw) / 2), a.top + 16 - d->ScrollY, pw, 150 + (LONG)d->RowCount * 22 + 90);
    GdiFillRect(s, MakeRect(page.left + 4, page.top + 4, pw, page.bottom - page.top), ARGB(70, 0, 0, 0));
    GdiFillRect(s, page, RGB(255, 255, 255));
    LONG x0 = page.left + 30, y = page.top + 26;
    Txt(s, OfcFont(DF_HEADINGS, 20, TRUE, FALSE), x0, y, DocName(d), RGB(23, 54, 93));
    CHAR today[64];
    OfcDateLong(OfcToday(), today, sizeof(today));
    Txt(s, Apxw.FontSmall, page.right - 30 - FontMeasure(Apxw.FontSmall, today), y + 8, today, RGB(90, 90, 90));
    y += 50;
    PAPXFONT hf = OfcFont(DF_BODY, 11, TRUE, FALSE), f = GridFont();
    LONG cx = x0;
    LONG cws[MAXF];
    for (ULONG c = 0; c < Src.ColCount; c++) {
        UCHAR ty = t->F[Src.Cols[c]].Type;
        cws[c] = MIN(t->Width[Src.Cols[c]], 200);
        if (total > avail) cws[c] = cws[c] * avail / total;   /* narrower columns so they all fit */
        TxtIn(s, hf, MakeRect(cx, y, cws[c], 22), t->F[Src.Cols[c]].Name, RGB(23, 54, 93), ty == FT_NUMBER || ty == FT_CURRENCY ? 2 : 0);
        cx += cws[c];
    }
    GdiFillRect(s, MakeRect(x0, y + 24, cx - x0, 2), RGB(79, 129, 189));
    y += 30;
    LONGLONG sums[MAXF] = { 0 };
    for (ULONG k = 0; k < d->RowCount; k++) {
        ULONG r = d->Rows[k];
        cx = x0;
        for (ULONG c = 0; c < Src.ColCount; c++) {
            ULONG fi = Src.Cols[c];
            UCHAR ty = t->F[fi].Type;
            CHAR v[200];
            LONGLONG n;
            if ((ty == FT_NUMBER || ty == FT_CURRENCY) && ParseNum(CellOf(t, r, fi), &n)) sums[c] += n;
            if (ty == FT_YESNO) CheckBox(s, MakeRect(cx, y, 20, 22), CellOf(t, r, fi)[0] == '1');
            else { Display(ty, CellOf(t, r, fi), v, sizeof(v)); TxtIn(s, f, MakeRect(cx, y, cws[c], 22), v, RGB(0, 0, 0), ty == FT_NUMBER || ty == FT_CURRENCY ? 2 : 0); }
            cx += cws[c];
        }
        GdiFillRect(s, MakeRect(x0, y + 21, cx - x0, 1), RGB(220, 226, 234));
        y += 22;
    }
    /* totals */
    GdiFillRect(s, MakeRect(x0, y + 4, cx - x0, 1), RGB(79, 129, 189));
    y += 10;
    cx = x0;
    for (ULONG c = 0; c < Src.ColCount; c++) {
        UCHAR ty = t->F[Src.Cols[c]].Type;
        if (ty == FT_NUMBER || ty == FT_CURRENCY) {
            CHAR v[48], raw[48];
            NumText(sums[c], 4, FALSE, raw, sizeof(raw));
            Display(ty, raw, v, sizeof(v));
            TxtIn(s, hf, MakeRect(cx, y, cws[c], 22), v, RGB(0, 0, 0), 2);
        }
        cx += cws[c];
    }
    CHAR cnt[64];
    _snprintf(cnt, sizeof(cnt), d->RowCount == 1 ? "1 record" : "%lu records", d->RowCount);
    Txt(s, hf, x0, y + 3, cnt, RGB(23, 54, 93));
    Txt(s, Apxw.FontSmall, x0, y + 40, "Page 1 of 1", RGB(120, 120, 120));
    GdiSetClip(s, &clip);
}

static VOID PaintNavBar(PSHWINDOW w, PSURFACE s)
{
    DOCT *d = D();
    RECT nb = NavBarRect();
    GdiGradientRect(s, nb, RGB(240, 243, 248), RGB(224, 230, 239));
    GdiFillRect(s, MakeRect(nb.left, nb.top, nb.right - nb.left, 1), RGB(160, 168, 180));
    Txt(s, Apxw.FontUi, nb.left + 8, nb.top + 4, "Record:", RGB(40, 40, 40));
    static const PCSTR btn[5] = { "|\xE2\x97\x80", "\xE2\x97\x80", "\xE2\x96\xB6", "\xE2\x96\xB6|", "\xE2\x96\xB6*" };
    LONG x = nb.left + 62;
    for (int i = 0; i < 5; i++) {
        RECT br = MakeRect(x, nb.top + 3, 24, NAVBAR_H - 6);
        if (w->Hot == EL_NAVBTN + i) GdiRoundRect(s, br, 2, RGB(255, 236, 180), RGB(255, 214, 120));
        /* drawn arrows: first, previous, next, last, new */
        LONG cx = br.left + 12, cy = br.top + (br.bottom - br.top) / 2;
        ULONG ink = RGB(50, 60, 80);
        BOOLEAN left = i < 2;
        for (int q = 0; q < 5; q++) GdiFillRect(s, MakeRect(left ? cx - 2 + q : cx + 2 - q, cy - q, 1, q * 2 + 1), ink);
        if (i == 0) GdiFillRect(s, MakeRect(cx - 5, cy - 4, 2, 9), ink);
        if (i == 3) GdiFillRect(s, MakeRect(cx + 4, cy - 4, 2, 9), ink);
        if (i == 4) GdiFillRect(s, MakeRect(cx + 5, cy - 6, 3, 3), RGB(230, 160, 30));
        UNREFERENCED_PARAMETER(btn);
        x += 26;
        if (i == 1) {
            CHAR n[48];
            if (d->Cur >= d->RowCount) _snprintf(n, sizeof(n), "%lu of %lu", d->RowCount + 1, d->RowCount + 1);
            else _snprintf(n, sizeof(n), "%lu of %lu", d->Cur + 1, d->RowCount);
            RECT nr = MakeRect(x, nb.top + 3, 84, NAVBAR_H - 6);
            GdiFillRect(s, nr, RGB(255, 255, 255));
            GdiRoundFrame(s, nr, 0, RGB(170, 178, 190));
            TxtIn(s, Apxw.FontUi, nr, n, RGB(0, 0, 0), 1);
            x += 90;
        }
    }
    x += 10;
    RECT fb = MakeRect(x, nb.top + 3, 90, NAVBAR_H - 6);
    if (w->Hot == EL_FILTERBTN) GdiRoundRect(s, fb, 2, RGB(255, 236, 180), RGB(255, 214, 120));
    OfcGlyph(s, MakeRect(fb.left, fb.top, 18, fb.bottom - fb.top), G_FILTER, d->Filtered ? RGB(200, 120, 0) : RGB(140, 146, 156));
    TxtIn(s, Apxw.FontUi, MakeRect(fb.left + 18, fb.top, 72, fb.bottom - fb.top), d->Filtered ? "Filtered" : d->FilterCol >= 0 ? "Unfiltered" : "No Filter", RGB(40, 40, 40), 0);
    x += 96;
    RECT sr = MakeRect(x, nb.top + 3, 160, NAVBAR_H - 6);
    GdiFillRect(s, sr, RGB(255, 255, 255));
    GdiRoundFrame(s, sr, 0, EditKind == E_SEARCH ? RGB(229, 195, 101) : RGB(170, 178, 190));
    if (EditKind == E_SEARCH) OfcTextPaint(&Ed, s, (RECT){ sr.left + 4, sr.top + 1, sr.right - 20, sr.bottom - 1 }, TRUE, CaretOn);
    else TxtIn(s, Apxw.FontUi, sr, SearchBox.Len ? "" : "Search", RGB(140, 146, 156), 0);
    OfcGlyph(s, MakeRect(sr.right - 18, sr.top, 16, sr.bottom - sr.top), G_FIND, RGB(110, 116, 126));
}
static RECT NavBtnRect(int i)
{
    RECT nb = NavBarRect();
    if (i < 5) { LONG x = nb.left + 62 + i * 26 + (i >= 2 ? 90 : 0); return MakeRect(x, nb.top + 3, 24, NAVBAR_H - 6); }
    LONG x = nb.left + 62 + 5 * 26 + 90 + 10;
    if (i == 5) return MakeRect(x, nb.top + 3, 90, NAVBAR_H - 6);
    return MakeRect(x + 96, nb.top + 3, 160, NAVBAR_H - 6);
}

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    RECT clip = s->Clip, x, cc = OfcContentRect(&Bar, c);
    if (IntersectRect(&x, &clip, &cc)) {
        GdiSetClip(s, &x);
        PaintNav(w, s);
        PaintTabs(w, s);
        DOCT *d = D();
        RECT a = Area();
        if (!d || !Src.T) {
            GdiFillRect(s, (RECT){ a.left, a.top, a.right, cc.bottom }, RGB(255, 255, 255));
            Txt(s, Apxw.FontUi, a.left + 30, a.top + 30, "Open a table, query, form or report from the Navigation Pane, or make one on the Create tab.", RGB(110, 116, 126));
        } else {
            RECT ac;
            IntersectRect(&ac, &x, &a);
            GdiSetClip(s, &ac);
            if (d->View == V_SQL && Src.Q) PaintSql(s, a);
            else if (d->View == V_DESIGN && d->Kind == K_TABLE) PaintTableDesign(w, s, a);
            else if (d->View == V_DESIGN && d->Kind == K_QUERY) PaintQueryDesign(w, s, a);
            else if (d->Kind == K_FORM) PaintForm(w, s, a);
            else if (d->Kind == K_REPORT) PaintReport(s, a);
            else PaintDatasheet(w, s, a);
            GdiSetClip(s, &x);
            if (d->View == V_NORMAL && d->Kind != K_REPORT) PaintNavBar(w, s);
        }
        GdiSetClip(s, &clip);
    }
    CHAR left[220], right[64] = "";
    DOCT *d = D();
    static const PCSTR views[3] = { "Datasheet View", "Design View", "SQL View" };
    if (Status[0]) _snprintf(left, sizeof(left), "%s", Status);
    else if (d) _snprintf(left, sizeof(left), "%s", d->Kind == K_FORM ? "Form View" : d->Kind == K_REPORT ? "Report View" : views[d->View]);
    else _snprintf(left, sizeof(left), "Ready");
    if (d && d->Filtered) strcpy(right, "Filtered");
    Bar.DocName = Doc.Name;
    OfcPaintChrome(w, s, c, &Bar, left, right);
    OfcOverlaysPaint(s, w->Hot);
}

static RECT EditRect(VOID)
{
    DOCT *d = D();
    RECT a = Area();
    if (EditKind == E_CELL) return CellRect(EditA, EditB);
    if (EditKind == E_DESIGN) { LONG cw[3] = { 200, 140, MAX(200, a.right - a.left - 400) }; LONG x = a.left + SEL_W; for (ULONG c = 0; c < EditB; c++) x += cw[c]; return MakeRect(x, a.top + HDR_H + (LONG)EditA * ROW_H, cw[EditB], ROW_H); }
    if (EditKind == E_CRIT) return MakeRect(a.left + 70 + (LONG)EditA * 128 - d->ScrollX, a.top + 158 + 4 * ROW_H, 128, ROW_H);
    if (EditKind == E_FORM) { for (ULONG i = 0; i < Src.ColCount; i++) if (Src.Cols[i] == EditA) return FormBox(i, a); }
    return NavBtnRect(6);
}

/* ------------------------------------------------------------ commands */
static VOID MoveTo(ULONG Pos)
{
    DOCT *d = D();
    if (!d) return;
    EndEdit(TRUE);
    ULONG max = d->RowCount + ((d->Kind == K_TABLE || d->Kind == K_FORM) && !Src.Q ? 1 : 0);
    if (!max) { d->Cur = 0; return; }
    d->Cur = MIN(Pos, max - 1);
    KeepInView();
}
static VOID DeleteRecord(PVOID Ctx, int Button)
{
    UNREFERENCED_PARAMETER(Ctx);
    DOCT *d = D();
    if (Button != 0 || !d || d->Cur >= d->RowCount || !Src.T) return;
    DeleteRow(Src.T, d->Rows[d->Cur]);
    Changed();
    Refresh();
    if (d->Cur && d->Cur >= d->RowCount) d->Cur = d->RowCount ? d->RowCount - 1 : 0;
    ShInvalidateWindow(&Win);
}
static PCSTR CurValue(VOID)
{
    DOCT *d = D();
    if (!d || !Src.T || d->Cur >= d->RowCount || d->Col >= Src.ColCount) return "";
    return CellOf(Src.T, d->Rows[d->Cur], Src.Cols[d->Col]);
}
static VOID FindNext(PCSTR What)
{
    DOCT *d = D();
    if (!d || !Src.T || !*What || !d->RowCount) return;
    for (ULONG k = 1; k <= d->RowCount; k++) {
        ULONG pos = (d->Cur + k) % d->RowCount;
        for (ULONG c = 0; c < Src.ColCount; c++) {
            CHAR v[300];
            Display(Src.T->F[Src.Cols[c]].Type, CellOf(Src.T, d->Rows[pos], Src.Cols[c]), v, sizeof(v));
            if (OfcStrIStr(v, What)) { d->Cur = pos; d->Col = c; KeepInView(); return; }
        }
    }
    _snprintf(Status, sizeof(Status), "Apex Base finished searching the records. The search item was not found.");
}
static VOID CsvField(OFC_BUF *b, PCSTR v)
{
    BOOLEAN q = strchr(v, ',') || strchr(v, '"') || strchr(v, '\n');
    if (!q) { OfcPuts(b, v); return; }
    OfcPuts(b, "\"");
    for (; *v; v++) { if (*v == '"') OfcPuts(b, "\""); OfcPut(b, v, 1); }
    OfcPuts(b, "\"");
}
static VOID ExportDone(PVOID Ctx, PCWSTR File)
{
    UNREFERENCED_PARAMETER(Ctx);
    DOCT *d = D();
    if (!File || !d || !Src.T) return;
    OFC_BUF b = { 0 };
    for (ULONG c = 0; c < Src.ColCount; c++) { if (c) OfcPuts(&b, ","); CsvField(&b, Src.T->F[Src.Cols[c]].Name); }
    OfcPuts(&b, "\r\n");
    for (ULONG k = 0; k < d->RowCount; k++) {
        for (ULONG c = 0; c < Src.ColCount; c++) { if (c) OfcPuts(&b, ","); CsvField(&b, CellOf(Src.T, d->Rows[k], Src.Cols[c])); }
        OfcPuts(&b, "\r\n");
    }
    NTSTATUS st = b.Failed ? STATUS_INSUFFICIENT_RESOURCES : IoWriteWholeFile(File, b.Data, b.Len);
    OfcBufFree(&b);
    if (!NT_SUCCESS(st)) OfcDocFileError(&Doc, File, st, TRUE);
    else { _snprintf(Status, sizeof(Status), "Exported %lu records.", d->RowCount); ShFilesChanged(); }
    ShInvalidateWindow(&Win);
}
/* the next CSV field: quotes and doubled quotes; Line moves past it */
static BOOLEAN CsvNext(PCHAR *Line, PCHAR Out, ULONG Size)
{
    PCHAR p = *Line;
    if (!p) return FALSE;
    ULONG o = 0;
    if (*p == '"') {
        p++;
        for (; *p; p++) {
            if (*p == '"') { if (p[1] == '"') p++; else { p++; break; } }
            if (o + 1 < Size) Out[o++] = *p;
        }
    } else while (*p && *p != ',') { if (o + 1 < Size) Out[o++] = *p; p++; }
    Out[o] = 0;
    *Line = *p == ',' ? p + 1 : NULL;
    return TRUE;
}
static VOID ImportDone(PVOID Ctx, PCWSTR File)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (!File) return;
    OFC_LINES L;
    if (!OfcLinesOpen(&L, File)) { OfcDocFileError(&Doc, File, STATUS_OBJECT_NAME_NOT_FOUND, FALSE); return; }
    CHAR name[64], leaf[64];
    OfcLeafUtf8(File, leaf, sizeof(leaf));
    PCHAR dot = strrchr(leaf, '.');
    if (dot) *dot = 0;
    _snprintf(name, sizeof(name), "%s", leaf);
    if (NameTaken(name)) FreshName(leaf, name);
    TABLE *t = NewTable(name);
    if (!t) { OfcLinesClose(&L); return; }
    AddField(t, "ID", FT_AUTO);
    PCHAR line = OfcNextLine(&L), p = line;
    CHAR v[256];
    while (line && CsvNext(&p, v, sizeof(v)) && t->FC < MAXF) AddField(t, v[0] ? v : "Field", FT_TEXT);
    while ((line = OfcNextLine(&L)) != NULL) {
        if (!*line) continue;
        LONG r = AddRow(t);
        if (r < 0) break;
        p = line;
        for (ULONG f = 1; f < t->FC && CsvNext(&p, v, sizeof(v)); f++) SetCell(t, (ULONG)r, f, v);
    }
    OfcLinesClose(&L);
    /* columns that hold only numbers or only dates become Number and Date/Time fields */
    for (ULONG f = 1; f < t->FC; f++) {
        BOOLEAN num = t->Rows > 0, date = t->Rows > 0;
        for (ULONG r = 0; r < t->Rows; r++) {
            PCSTR c = CellOf(t, r, f);
            LONGLONG n;
            if (!*c) continue;
            if (!ParseNum(c, &n)) num = FALSE;
            if (!OfcParseDate(c)) date = FALSE;
        }
        if (date) t->F[f].Type = FT_DATE; else if (num) t->F[f].Type = FT_NUMBER;
        if (date || num) for (ULONG r = 0; r < t->Rows; r++) { CHAR n[64]; if (Normalize(t->F[f].Type, CellOf(t, r, f), n, sizeof(n))) SetCell(t, r, f, n); }
    }
    Changed();
    _snprintf(Status, sizeof(Status), "Imported %lu records into the table %s.", t->Rows, t->Name);
    OpenObject(K_TABLE, TableCount - 1, V_NORMAL);
}

static int RenameKind, RenameIdx;
static VOID RenameDone(PVOID Ctx, PCSTR Text, BOOLEAN Checked)
{
    UNREFERENCED_PARAMETER(Ctx); UNREFERENCED_PARAMETER(Checked);
    if (!Text || !*Text) return;
    PCHAR n = (PCHAR)ObjName((UCHAR)RenameKind, (ULONG)RenameIdx);
    if (!OfcStrICmp(n, Text)) return;
    if (NameTaken(Text)) { ShErrorBox(&Win, "Apex Base", "There's already an object with that name. Pick another."); return; }
    CHAR old[48];
    _snprintf(old, sizeof(old), "%s", n);
    _snprintf(n, 48, "%s", Text);
    /* what uses the old name follows it */
    for (ULONG i = 0; i < QueryCount; i++) if (!OfcStrICmp(Queries[i]->Table, old)) _snprintf(Queries[i]->Table, 48, "%s", Text);
    for (ULONG i = 0; i < FormCount; i++) if (!OfcStrICmp(Forms[i]->Source, old)) _snprintf(Forms[i]->Source, 48, "%s", Text);
    for (ULONG i = 0; i < ReportCount; i++) if (!OfcStrICmp(Reports[i]->Source, old)) _snprintf(Reports[i]->Source, 48, "%s", Text);
    Changed();
    Refresh();
    ShInvalidateWindow(&Win);
}
static VOID DeleteObject(PVOID Ctx, int Button)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (Button != 0) return;
    UCHAR k = (UCHAR)RenameKind;
    ULONG i = (ULONG)RenameIdx;
    if (i >= ObjCount(k)) return;
    ObjectGone(k, i);
    if (k == K_TABLE) { FreeTable(Tables[i]); memmove(&Tables[i], &Tables[i + 1], sizeof(PVOID) * (--TableCount - i)); }
    else if (k == K_QUERY) { ExFreePool(Queries[i]); memmove(&Queries[i], &Queries[i + 1], sizeof(PVOID) * (--QueryCount - i)); }
    else if (k == K_FORM) { ExFreePool(Forms[i]); memmove(&Forms[i], &Forms[i + 1], sizeof(PVOID) * (--FormCount - i)); }
    else { ExFreePool(Reports[i]); memmove(&Reports[i], &Reports[i + 1], sizeof(PVOID) * (--ReportCount - i)); }
    NavSel = -1;
    Changed();
    Refresh();
    ShInvalidateWindow(&Win);
}

/* what Form and Report are made from: the object picked in the Navigation Pane, or the one open */
static PCSTR PickedSource(VOID)
{
    if (NavSel >= 0 && NavSel / 100 == K_TABLE && (ULONG)(NavSel % 100) < TableCount) return Tables[NavSel % 100]->Name;
    if (NavSel >= 0 && NavSel / 100 == K_QUERY && (ULONG)(NavSel % 100) < QueryCount) return Queries[NavSel % 100]->Name;
    DOCT *d = D();
    if (d && (d->Kind == K_TABLE || d->Kind == K_QUERY)) return DocName(d);
    return TableCount ? Tables[0]->Name : NULL;
}

static VOID AddFieldCmd(UCHAR Type)
{
    DOCT *d = D();
    if (!d || d->Kind != K_TABLE || !Src.T || Src.T->FC >= MAXF) return;
    EndEdit(TRUE);
    CHAR n[40];
    for (int k = 1; k < 99; k++) {
        _snprintf(n, sizeof(n), "Field%d", k);
        BOOLEAN taken = FALSE;
        for (ULONG f = 0; f < Src.T->FC; f++) if (!OfcStrICmp(Src.T->F[f].Name, n)) taken = TRUE;
        if (!taken) break;
    }
    AddField(Src.T, n, Type);
    Changed();
    Refresh();
    d->Col = Src.ColCount - 1;
    KeepInView();
}
static VOID DeleteField(ULONG f)
{
    TABLE *t = Src.T;
    if (!t || f >= t->FC || t->FC < 2) return;
    EndEdit(FALSE);
    for (ULONG r = 0; r < t->Rows; r++) {
        SetCell(t, r, f, NULL);
        memmove(&t->Cell[r * MAXF + f], &t->Cell[r * MAXF + f + 1], (MAXF - f - 1) * sizeof(PCHAR));
        t->Cell[r * MAXF + MAXF - 1] = NULL;
    }
    memmove(&t->F[f], &t->F[f + 1], (t->FC - f - 1) * sizeof(FIELD));
    memmove(&t->Width[f], &t->Width[f + 1], (t->FC - f - 1) * sizeof(LONG));
    t->FC--;
    /* the queries on this table: their columns move too */
    for (ULONG i = 0; i < QueryCount; i++) if (!OfcStrICmp(Queries[i]->Table, t->Name)) {
        QUERY *q = Queries[i];
        memmove(&q->Show[f], &q->Show[f + 1], (MAXF - f - 1) * sizeof(BOOLEAN));
        memmove(&q->Crit[f], &q->Crit[f + 1], (MAXF - f - 1) * sizeof(q->Crit[0]));
        q->Show[MAXF - 1] = TRUE; q->Crit[MAXF - 1][0] = 0;
        if (q->Sort == (int)f) q->Sort = -1; else if (q->Sort > (int)f) q->Sort--;
    }
    for (ULONG i = 0; i < DocCount; i++) { Docs[i].SortCol = -1; Docs[i].Filtered = FALSE; Docs[i].FilterCol = -1; Docs[i].Col = 0; }
    Changed();
    Refresh();
}
static VOID InsertField(ULONG at)
{
    TABLE *t = Src.T;
    if (!t || t->FC >= MAXF || at > t->FC) return;
    AddField(t, "", FT_TEXT);           /* at the end, then moved up */
    FIELD nf = t->F[t->FC - 1];
    LONG nw = t->Width[t->FC - 1];
    memmove(&t->F[at + 1], &t->F[at], (t->FC - 1 - at) * sizeof(FIELD));
    memmove(&t->Width[at + 1], &t->Width[at], (t->FC - 1 - at) * sizeof(LONG));
    t->F[at] = nf; t->Width[at] = nw;
    for (ULONG r = 0; r < t->Rows; r++) {
        memmove(&t->Cell[r * MAXF + at + 1], &t->Cell[r * MAXF + at], (t->FC - 1 - at) * sizeof(PCHAR));
        t->Cell[r * MAXF + at] = NULL;
    }
    _snprintf(t->F[at].Name, sizeof(t->F[at].Name), "Field%lu", t->FC);
    Changed();
    Refresh();
}

static VOID Execute(OFC_COMMAND *c)
{
    if (OfcDocCommand(&Doc, c)) return;
    DOCT *d = D();
    RECT r = c->Anchor;
    Status[0] = 0;
    switch (c->Id) {
    case ID_VIEW: {
        if (!d) break;
        if (d->Kind == K_TABLE) { static PCSTR const m[] = { "Datasheet View", "Design View" }; OfcMenu(&Win, r.left, r.bottom, m, 2, M_VIEW, d->View); }
        else if (d->Kind == K_QUERY) { static PCSTR const m[] = { "Datasheet View", "Design View", "SQL View" }; OfcMenu(&Win, r.left, r.bottom, m, 3, M_VIEW, d->View); }
        break;
    }
    case ID_RUN: if (d) { EndEdit(TRUE); d->View = V_NORMAL; d->Cur = 0; d->Top = 0; Refresh(); _snprintf(Status, sizeof(Status), "The query picked %lu records.", d->RowCount); } break;
    case ID_SQL: if (d && d->Kind == K_QUERY) { EndEdit(TRUE); d->View = V_SQL; } break;
    case ID_SHOWTABLE: {
        static PCSTR names[MAXT];
        for (ULONG i = 0; i < TableCount; i++) names[i] = Tables[i]->Name;
        OfcMenu(&Win, r.left, r.bottom, names, TableCount, M_TABLEFOR, -1);
        break;
    }
    case ID_COPY: case ID_CUT:
        if (EditKind != E_NONE) { OfcTextCopy(&Ed); if (c->Id == ID_CUT) OfcTextInsert(&Ed, "", 0); }
        else { PCSTR v = CurValue(); ShSetClipboardText(v, (ULONG)strlen(v)); if (Clip) ExFreePool(Clip); Clip = OfcStrDup(v); }
        break;
    case ID_PASTE: {
        ULONG n;
        PCSTR t = ShGetClipboardText(&n);
        if (!t) break;
        if (EditKind != E_NONE) { OfcTextInsert(&Ed, t, n); break; }
        if (d && d->View == V_NORMAL && d->Kind == K_TABLE && d->Col < Src.ColCount) {
            PCHAR v = OfcStrDupN(t, n);
            if (v) { CommitCell(Src.T, d->Cur, Src.Cols[d->Col], v); ExFreePool(v); Refresh(); }
        }
        break;
    }
    case ID_SORTUP: case ID_SORTDOWN:
        if (d && d->Col < Src.ColCount) { d->SortCol = (int)Src.Cols[d->Col]; d->SortDesc = c->Id == ID_SORTDOWN; Refresh(); d->Cur = 0; d->Top = 0; }
        break;
    case ID_NOSORT: if (d) { d->SortCol = -1; Refresh(); } break;
    case ID_SELECTION:
        if (d && d->Col < Src.ColCount && d->Cur < d->RowCount) {
            d->FilterCol = (int)Src.Cols[d->Col];
            _snprintf(d->FilterVal, sizeof(d->FilterVal), "%s", CurValue());
            d->Filtered = TRUE;
            Refresh(); d->Cur = 0; d->Top = 0;
        }
        break;
    case ID_TOGGLEFILTER: if (d && d->FilterCol >= 0) { d->Filtered = !d->Filtered; Refresh(); d->Cur = 0; d->Top = 0; } break;
    case ID_NEWREC: if (d && (d->Kind == K_TABLE || d->Kind == K_FORM) && !Src.Q) { if (d->View != V_NORMAL) d->View = V_NORMAL; MoveTo(d->RowCount); } break;
    case ID_SAVE: EndEdit(TRUE); OfcDocSave(&Doc); break;
    case ID_DELREC:
        if (d && d->Cur < d->RowCount && d->View == V_NORMAL) {
            static PCSTR const b[] = { "Yes", "No" };
            ShMessageBox(&Win, "Apex Base", "You are about to delete 1 record. If you click Yes, you won't be able to undo this Delete operation.\nAre you sure you want to delete this record?",
                         MB_ICON_WARNING, b, 2, 1, 1, DeleteRecord, NULL);
        }
        break;
    case ID_FIND: if (d && d->View == V_NORMAL && d->Kind != K_REPORT) BeginEdit(E_SEARCH, 0, 0, "", TRUE); break;
    case ID_TABLE: case ID_TABLEDESIGN: {
        CHAR n[48];
        FreshName("Table", n);
        TABLE *t = NewTable(n);
        if (!t) break;
        AddField(t, "ID", FT_AUTO);
        if (c->Id == ID_TABLE) AddField(t, "Field1", FT_TEXT);
        Changed();
        OpenObject(K_TABLE, TableCount - 1, c->Id == ID_TABLE ? V_NORMAL : V_DESIGN);
        if (c->Id == ID_TABLEDESIGN) { DesignRow = 1; BeginEdit(E_DESIGN, 1, 0, "", FALSE); }
        break;
    }
    case ID_QUERYDESIGN: {
        PCSTR src = PickedSource();
        TABLE *t = src ? FindTable(src) : NULL;
        if (!t && src) { QUERY *sq = FindQuery(src); if (sq) t = FindTable(sq->Table); }
        if (!t) { ShErrorBox(&Win, "Apex Base", "Make a table first: a query picks records from a table."); break; }
        CHAR n[48];
        FreshName("Query", n);
        if (NewQuery(n, t)) { Changed(); OpenObject(K_QUERY, QueryCount - 1, V_DESIGN); }
        break;
    }
    case ID_FORM: case ID_REPORT: {
        PCSTR src = PickedSource();
        if (!src) { ShErrorBox(&Win, "Apex Base", "Make a table first, then pick it in the Navigation Pane."); break; }
        CHAR n[48];
        _snprintf(n, sizeof(n), "%s", src);
        if (NameTaken(n)) FreshName(src, n);
        if (c->Id == ID_FORM) { if (NewFrep(Forms, &FormCount, n, src)) OpenObject(K_FORM, FormCount - 1, V_NORMAL); }
        else if (NewFrep(Reports, &ReportCount, n, src)) OpenObject(K_REPORT, ReportCount - 1, V_NORMAL);
        Changed();
        break;
    }
    case ID_IMPORT: {
        WCHAR f[260];
        OfcDocumentsFolder(f, ARRAYSIZE(f));
        ShFileDialogEx(&Win, FALSE, "Get External Data - Text File", f, NULL, L".csv", "Comma-separated text (.csv): the first row has the field names", ImportDone, NULL);
        break;
    }
    case ID_EXPORT: {
        if (!d || !Src.T) { ShErrorBox(&Win, "Apex Base", "Open the table or query to export first."); break; }
        WCHAR f[260], n[80];
        OfcDocumentsFolder(f, ARRAYSIZE(f));
        OfcToWide(n, 70, DocName(d), (ULONG)strlen(DocName(d)));
        wcscat(n, L".csv");
        ShFileDialogEx(&Win, TRUE, "Export - Text File", f, n, L".csv", "Comma-separated text (.csv)", ExportDone, NULL);
        break;
    }
    case ID_COMPACT: {
        EndEdit(TRUE);
        ULONG recs = 0;
        for (ULONG i = 0; i < TableCount; i++) recs += Tables[i]->Rows;
        if (Doc.Path[0]) OfcDocSave(&Doc);
        _snprintf(Status, sizeof(Status), "Compacted and repaired: %lu tables and %lu records checked%s.", TableCount, recs, Doc.Path[0] ? ", and the database saved" : "");
        break;
    }
    case ID_RENAME:
        if (NavSel >= 0) {
            RenameKind = NavSel / 100; RenameIdx = NavSel % 100;
            ShInputBox(&Win, "Rename", "New name:", ObjName((UCHAR)RenameKind, (ULONG)RenameIdx), "OK", NULL, FALSE, RenameDone, NULL);
        }
        break;
    case ID_ADDTEXT: AddFieldCmd(FT_TEXT); break;
    case ID_ADDNUM: AddFieldCmd(FT_NUMBER); break;
    case ID_ADDCUR: AddFieldCmd(FT_CURRENCY); break;
    case ID_ADDDATE: AddFieldCmd(FT_DATE); break;
    case ID_ADDYESNO: AddFieldCmd(FT_YESNO); break;
    case ID_ADDMEMO: AddFieldCmd(FT_MEMO); break;
    case ID_DELFIELD: if (d && d->Col < Src.ColCount) DeleteField(Src.Cols[d->Col]); break;
    case ID_INSROWS: if (d && d->View == V_DESIGN) { EndEdit(TRUE); InsertField((ULONG)MIN(DesignRow, (int)Src.T->FC)); } break;
    case ID_DELROWS: if (d && d->View == V_DESIGN && DesignRow < (int)Src.T->FC) { if (Src.T->F[DesignRow].Type == FT_AUTO) ShErrorBox(&Win, "Apex Base", "The ID field is the table's primary key, so it stays."); else DeleteField((ULONG)DesignRow); } break;
    }
    ShInvalidateWindow(&Win);
}

/* ------------------------------------------------------------ the Ribbon's state */
static VOID GetState(int Id, OFC_STATE *s)
{
    DOCT *d = D();
    BOOLEAN ds = d && d->View == V_NORMAL && d->Kind != K_REPORT && Src.T;
    switch (Id) {
    case ID_CTX_DS: s->Checked = d && d->Kind == K_TABLE && d->View == V_NORMAL; break;
    case ID_CTX_DESIGN: s->Checked = d && d->Kind == K_TABLE && d->View == V_DESIGN; break;
    case ID_CTX_QUERY: s->Checked = d && d->Kind == K_QUERY; break;
    case ID_VIEW: s->Disabled = !d || d->Kind > K_QUERY; break;
    case ID_SORTUP: case ID_SORTDOWN: case ID_SELECTION: case ID_NOSORT: case ID_FIND: s->Disabled = !ds || d->Kind == K_FORM; break;
    case ID_TOGGLEFILTER: s->Disabled = !d || d->FilterCol < 0; s->Checked = d && d->Filtered; break;
    case ID_NEWREC: s->Disabled = !d || !(d->Kind == K_TABLE || (d->Kind == K_FORM && !Src.Q)); break;
    case ID_DELREC: s->Disabled = !ds || d->Cur >= d->RowCount; break;
    case ID_EXPORT: s->Disabled = !d || !Src.T; break;
    case ID_RENAME: s->Disabled = NavSel < 0; break;
    case ID_DELFIELD: s->Disabled = !d || !Src.T || Src.T->FC < 2; break;
    }
}
static CHAR InfoBuf[400];
static PCSTR Info(VOID)
{
    CHAR where[260] = "Not saved yet";
    if (Doc.Path[0]) ShUtf16ToUtf8(where, sizeof(where), Doc.Path, (ULONG)wcslen(Doc.Path));
    ULONG recs = 0;
    for (ULONG i = 0; i < TableCount; i++) recs += Tables[i]->Rows;
    _snprintf(InfoBuf, sizeof(InfoBuf), "Location\t%s\nTables\t%lu (%lu records)\nQueries\t%lu\nForms\t%lu\nReports\t%lu\nStatus\t%s", where, TableCount, recs, QueryCount, FormCount, ReportCount,
              !Doc.Path[0] ? "Not saved yet" : Doc.Modified ? "Changed since it was last saved" : "Saved");
    return InfoBuf;
}
static OFC_BAR Bar = { &App, Tabs, ARRAYSIZE(Tabs), GetState, NULL, Qat, ARRAYSIZE(Qat), NULL, Info };

/* ------------------------------------------------------------ input */
static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    int o = OfcOverlaysHit(x, y);
    if (o) return o;
    int t = OfcHitTest(&Bar, c, x, y);
    if (t > 0) return t;
    if (t < 0) return 0;
    RECT nav = NavRect();
    if (PtInRect(&nav, x, y)) {
        LONG yy = nav.top + 28;
        for (UCHAR g = 0; g < 4; g++) {
            if (y >= yy && y < yy + 24) return EL_NAVHDR + g;
            yy += 25;
            if (GroupShut[g]) continue;
            for (ULONG i = 0; i < ObjCount(g); i++) { if (y >= yy && y < yy + 22) return EL_NAVITEM + g * 100 + (int)i; yy += 22; }
            yy += 2;
        }
        return 0;
    }
    RECT tr = DocTabsRect();
    if (PtInRect(&tr, x, y)) {
        LONG xx = tr.left + 4;
        for (ULONG i = 0; i < DocCount; i++) {
            LONG tw = MIN(190, FontMeasure(Apxw.FontUi, DocName(&Docs[i])) + 52);
            if (x >= xx && x < xx + tw) return x >= xx + tw - 20 ? EL_DOCCLOSE + (int)i : EL_DOCTAB + (int)i;
            xx += tw + 2;
        }
        return 0;
    }
    DOCT *d = D();
    if (!d || !Src.T) return 0;
    if (d->View == V_NORMAL && d->Kind != K_REPORT) {
        RECT nb = NavBarRect();
        if (PtInRect(&nb, x, y)) {
            for (int i = 0; i < 7; i++) { RECT b = NavBtnRect(i); if (PtInRect(&b, x, y)) return i < 5 ? EL_NAVBTN + i : i == 5 ? EL_FILTERBTN : EL_SEARCH; }
            return 0;
        }
    }
    RECT a = Area();
    if (!PtInRect(&a, x, y)) return 0;
    if (d->View == V_DESIGN && d->Kind == K_TABLE) {
        LONG cw[3] = { 200, 140, MAX(200, a.right - a.left - 400) };
        LONG row = (y - a.top - HDR_H) / ROW_H;
        if (y < a.top + HDR_H || row > (LONG)Src.T->FC || row >= MAXF) return EL_AREA;
        LONG xx = a.left + SEL_W;
        for (int c = 0; c < 3; c++) { if (x >= xx && x < xx + cw[c]) return EL_DESIGN + row * 4 + c; xx += cw[c]; }
        return EL_AREA;
    }
    if (d->View == V_DESIGN && d->Kind == K_QUERY) {
        LONG gy = a.top + 158;
        if (y < gy + 2 * ROW_H || y >= gy + 5 * ROW_H || x < a.left + 70) return EL_AREA;
        LONG col = (x - a.left - 70 + d->ScrollX) / 128, r = (y - gy) / ROW_H;
        if (col >= (LONG)Src.T->FC) return EL_AREA;
        return r == 2 ? EL_QSORT + col : r == 3 ? EL_QSHOW + col : EL_QCRIT + col;
    }
    if (d->View == V_SQL || d->Kind == K_REPORT) return EL_AREA;
    if (d->Kind == K_FORM) {
        for (ULONG i = 0; i < Src.ColCount; i++) { RECT b = FormBox(i, a); if (Src.T->F[Src.Cols[i]].Type == FT_YESNO) b.right = b.left + 20; if (PtInRect(&b, x, y)) return EL_FORMBOX + (int)i; }
        return EL_AREA;
    }
    /* the datasheet */
    if (y < a.top + HDR_H) {
        for (ULONG ci = 0; ci < Src.ColCount; ci++) { LONG cx = ColX(ci); if (x >= cx && x < cx + Src.T->Width[Src.Cols[ci]]) return EL_HDR + (int)ci; }
        return EL_AREA;
    }
    LONG vis = (y - a.top - HDR_H) / ROW_H;
    ULONG pos = (ULONG)(d->Top + vis);
    ULONG max = d->RowCount + (Src.Q ? 0 : 1);
    if (pos >= max) return EL_AREA;
    if (x < a.left + SEL_W) return EL_SELECTOR + (int)vis;
    for (ULONG ci = 0; ci < Src.ColCount; ci++) { LONG cx = ColX(ci); if (x >= cx && x < cx + Src.T->Width[Src.Cols[ci]]) return EL_CELL + (int)vis * 32 + (int)ci; }
    return EL_AREA;
}

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    RECT c = ShClientRect(w);
    if (OfcOverlayOpen()) { OfcOverlaysClose(w); return; }
    DOCT *d = D();
    Status[0] = 0;
    if (id >= EL_NAVHDR && id < EL_NAVHDR + 4) { GroupShut[id - EL_NAVHDR] = !GroupShut[id - EL_NAVHDR]; ShInvalidateWindow(w); return; }
    if (id >= EL_NAVITEM && id < EL_NAVITEM + 400) {
        int k = id - EL_NAVITEM;
        NavSel = k;
        if (Dbl) OpenObject((UCHAR)(k / 100), (ULONG)(k % 100), 0xFF);
        ShInvalidateWindow(w);
        return;
    }
    if (id >= EL_DOCCLOSE && id < EL_DOCCLOSE + MAXDOCS) { CloseDoc((ULONG)(id - EL_DOCCLOSE)); ShInvalidateWindow(w); return; }
    if (id >= EL_DOCTAB && id < EL_DOCTAB + MAXDOCS) { EndEdit(TRUE); CurDoc = id - EL_DOCTAB; Refresh(); NavSel = Docs[CurDoc].Kind * 100 + (int)Docs[CurDoc].Idx; ShInvalidateWindow(w); return; }
    if (id >= EL_NAVBTN && id < EL_NAVBTN + 5 && d) {
        int b = id - EL_NAVBTN;
        ULONG last = d->RowCount ? d->RowCount - 1 : 0;
        MoveTo(b == 0 ? 0 : b == 1 ? (d->Cur ? d->Cur - 1 : 0) : b == 2 ? d->Cur + 1 : b == 3 ? last : d->RowCount);
        ShInvalidateWindow(w);
        return;
    }
    if (id == EL_FILTERBTN) { OFC_COMMAND cmd = { OFC_CMD_ITEM, ID_TOGGLEFILTER, -1 }; Execute(&cmd); return; }
    if (id == EL_SEARCH) { if (EditKind != E_SEARCH) BeginEdit(E_SEARCH, 0, 0, "", TRUE); ShInvalidateWindow(w); return; }
    if (id >= EL_CELL && id < EL_CELL + 64 * 32 && d) {
        ULONG vis = (ULONG)(id - EL_CELL) / 32, ci = (ULONG)(id - EL_CELL) % 32;
        ULONG pos = (ULONG)d->Top + vis;
        BOOLEAN same = pos == d->Cur && ci == d->Col;
        if (EditKind == E_CELL && EditA == pos && EditB == ci) { OfcTextClick(&Ed, EditRect(), x, y, FALSE, Dbl); ShInvalidateWindow(w); return; }
        EndEdit(TRUE);
        d = D();
        if (pos > d->RowCount) pos = d->RowCount;
        d->Cur = pos; d->Col = ci;
        UCHAR ty = Src.T->F[Src.Cols[ci]].Type;
        if (ty == FT_YESNO && d->Kind == K_TABLE) {        /* a click ticks the box */
            PCSTR v = pos < d->RowCount ? CellOf(Src.T, d->Rows[pos], Src.Cols[ci]) : "0";
            CommitCell(Src.T, pos, Src.Cols[ci], v[0] == '1' ? "0" : "1");
            Refresh();
        } else if ((same || Dbl) && ty != FT_AUTO && (d->Kind == K_TABLE || d->Kind == K_QUERY)) {
            PCSTR v = pos < d->RowCount ? CellOf(Src.T, d->Rows[pos], Src.Cols[ci]) : "";
            BeginEdit(E_CELL, pos, ci, v, Dbl);
            if (!Dbl) OfcTextClick(&Ed, EditRect(), x, y, FALSE, FALSE);
        }
        KeepInView();
        ShInvalidateWindow(w);
        return;
    }
    if (id >= EL_SELECTOR && id < EL_SELECTOR + 64 && d) { MoveTo((ULONG)(d->Top + id - EL_SELECTOR)); ShInvalidateWindow(w); return; }
    if (id >= EL_HDR && id < EL_HDR + MAXF && d) {
        EndEdit(TRUE);
        d->Col = (ULONG)(id - EL_HDR);
        if (Dbl && d->Kind == K_TABLE) {                 /* rename the field */
            DesignRow = (int)Src.Cols[d->Col];
            d->View = V_DESIGN;
            BeginEdit(E_DESIGN, (ULONG)DesignRow, 0, Src.T->F[DesignRow].Name, TRUE);
        } else {
            static PCSTR const m[] = { "Sort A to Z", "Sort Z to A", "Clear Sort", "Delete Field" };
            OfcMenu(w, x, y, m, d->Kind == K_TABLE ? 4 : 3, M_SORT, -1);
        }
        ShInvalidateWindow(w);
        return;
    }
    if (id >= EL_DESIGN && id < EL_DESIGN + MAXF * 4 + 4 && d) {
        ULONG row = (ULONG)(id - EL_DESIGN) / 4, col = (ULONG)(id - EL_DESIGN) % 4;
        if (EditKind == E_DESIGN && EditA == row && EditB == col) { OfcTextClick(&Ed, EditRect(), x, y, FALSE, Dbl); ShInvalidateWindow(w); return; }
        EndEdit(TRUE);
        DesignRow = (int)row;
        if (col == 1 && row < Src.T->FC) {
            if (Src.T->F[row].Type == FT_AUTO && row == 0) { _snprintf(Status, sizeof(Status), "The ID field is the table's primary key: it stays an AutoNumber."); }
            else { static PCSTR const m[] = { "Text", "Memo", "Number", "Currency", "Date/Time", "Yes/No" }; OfcMenu(w, x, y, m, 6, M_TYPE, Src.T->F[row].Type - 1); }
        } else if (col != 1) {
            PCSTR v = row < Src.T->FC ? (col == 0 ? Src.T->F[row].Name : Src.T->F[row].Desc) : "";
            BeginEdit(E_DESIGN, row, col, v, FALSE);
            OfcTextClick(&Ed, EditRect(), x, y, FALSE, Dbl);
        }
        ShInvalidateWindow(w);
        return;
    }
    if (id >= EL_QSORT && id < EL_QSORT + MAXF && Src.Q) {
        ULONG f = (ULONG)(id - EL_QSORT);
        EndEdit(TRUE);
        if (Src.Q->Sort != (int)f) { Src.Q->Sort = (int)f; Src.Q->Desc = FALSE; }
        else if (!Src.Q->Desc) Src.Q->Desc = TRUE;
        else Src.Q->Sort = -1;
        Changed(); Refresh();
        ShInvalidateWindow(w);
        return;
    }
    if (id >= EL_QSHOW && id < EL_QSHOW + MAXF && Src.Q) { EndEdit(TRUE); Src.Q->Show[id - EL_QSHOW] = !Src.Q->Show[id - EL_QSHOW]; Changed(); Refresh(); ShInvalidateWindow(w); return; }
    if (id >= EL_QCRIT && id < EL_QCRIT + MAXF && Src.Q) {
        ULONG f = (ULONG)(id - EL_QCRIT);
        if (EditKind == E_CRIT && EditA == f) OfcTextClick(&Ed, EditRect(), x, y, FALSE, Dbl);
        else { BeginEdit(E_CRIT, f, 0, Src.Q->Crit[f], FALSE); }
        ShInvalidateWindow(w);
        return;
    }
    if (id >= EL_FORMBOX && id < EL_FORMBOX + MAXF && d) {
        ULONG i = (ULONG)(id - EL_FORMBOX), fi = Src.Cols[i];
        UCHAR ty = Src.T->F[fi].Type;
        if (EditKind == E_FORM && EditA == fi) { OfcTextClick(&Ed, EditRect(), x, y, FALSE, Dbl); ShInvalidateWindow(w); return; }
        EndEdit(TRUE);
        d = D();
        if (ty == FT_AUTO) return;
        if (ty == FT_YESNO) { PCSTR v = d->Cur < d->RowCount ? CellOf(Src.T, d->Rows[d->Cur], fi) : "0"; CommitCell(Src.T, d->Cur, fi, v[0] == '1' ? "0" : "1"); Refresh(); }
        else { BeginEdit(E_FORM, fi, 0, d->Cur < d->RowCount ? CellOf(Src.T, d->Rows[d->Cur], fi) : "", FALSE); OfcTextClick(&Ed, EditRect(), x, y, FALSE, Dbl); }
        ShInvalidateWindow(w);
        return;
    }
    if (id == EL_AREA) { EndEdit(TRUE); ShInvalidateWindow(w); return; }
    if (id > 0) {
        EndEdit(TRUE);
        OFC_COMMAND cmd;
        if (OfcClick(&Bar, w, c, id, Dbl, &cmd)) Execute(&cmd);
    }
}

static VOID ContextMenu(PSHWINDOW w, int id, LONG x, LONG y)
{
    if (id >= EL_NAVITEM && id < EL_NAVITEM + 400) {
        NavSel = id - EL_NAVITEM;
        UCHAR k = (UCHAR)(NavSel / 100);
        static PCSTR const mt[] = { "Open", "Design View", "Rename", "Delete" };
        static PCSTR const mo[] = { "Open", "Rename", "Delete" };
        if (k <= K_QUERY) OfcMenu(w, x, y, mt, 4, M_NAV, -1);
        else OfcMenu(w, x, y, mo, 3, M_NAV + 10, -1);
        ShInvalidateWindow(w);
    } else if (id >= EL_DOCTAB && id < EL_DOCTAB + MAXDOCS) {
        CurDoc = id - EL_DOCTAB; Refresh();
        static PCSTR const m[] = { "Close" };
        OfcMenu(w, x, y, m, 1, M_NAV + 20, -1);
    }
}

static VOID MenuCommand(PSHWINDOW w, int Cmd)
{
    DOCT *d = D();
    if (Cmd >= M_VIEW && Cmd < M_VIEW + 3 && d) { EndEdit(TRUE); d->View = (UCHAR)(Cmd - M_VIEW); if (d->View == V_NORMAL) { Refresh(); d->Cur = MIN(d->Cur, d->RowCount); } }
    else if (Cmd >= M_TYPE && Cmd < M_TYPE + 6 && d && DesignRow < (int)Src.T->FC) {
        UCHAR ty = (UCHAR)(Cmd - M_TYPE + 1);
        TABLE *t = Src.T;
        if (t->F[DesignRow].Type != ty) {
            /* the values change to the new type where they can; those that can't are cleared, as Access warns */
            ULONG lost = 0;
            for (ULONG r = 0; r < t->Rows; r++) {
                CHAR n[512];
                PCSTR v = CellOf(t, r, (ULONG)DesignRow);
                if (!*v) continue;
                if (Normalize(ty, v, n, sizeof(n))) SetCell(t, r, (ULONG)DesignRow, n); else { SetCell(t, r, (ULONG)DesignRow, NULL); lost++; }
            }
            t->F[DesignRow].Type = ty;
            if (lost) _snprintf(Status, sizeof(Status), "%lu values didn't fit the %s type and were cleared.", lost, TypeNames[ty]);
            Changed(); Refresh();
        }
    }
    else if (Cmd >= M_TABLEFOR && Cmd < M_TABLEFOR + MAXT && Src.Q) {
        TABLE *t = Tables[Cmd - M_TABLEFOR];
        if (OfcStrICmp(Src.Q->Table, t->Name)) {
            _snprintf(Src.Q->Table, sizeof(Src.Q->Table), "%s", t->Name);
            for (ULONG f = 0; f < MAXF; f++) { Src.Q->Show[f] = TRUE; Src.Q->Crit[f][0] = 0; }
            Src.Q->Sort = -1;
            Changed(); Refresh();
        }
    }
    else if (Cmd >= M_SORT && Cmd < M_SORT + 4) {
        static const int ids[4] = { ID_SORTUP, ID_SORTDOWN, ID_NOSORT, ID_DELFIELD };
        OFC_COMMAND cmd = { OFC_CMD_ITEM, ids[Cmd - M_SORT], -1 };
        Execute(&cmd);
    }
    else if (Cmd >= M_NAV && Cmd < M_NAV + 30 && NavSel >= 0) {
        UCHAR k = (UCHAR)(NavSel / 100);
        ULONG i = (ULONG)(NavSel % 100);
        int what = Cmd - M_NAV;
        if (what >= 10 && what < 20) what = what == 10 ? 0 : what == 11 ? 2 : 3;
        if (what == 20) { if (CurDoc >= 0) CloseDoc((ULONG)CurDoc); }
        else if (what == 0) OpenObject(k, i, V_NORMAL);
        else if (what == 1) OpenObject(k, i, V_DESIGN);
        else if (what == 2) { RenameKind = k; RenameIdx = (int)i; ShInputBox(&Win, "Rename", "New name:", ObjName(k, i), "OK", NULL, FALSE, RenameDone, NULL); }
        else if (what == 3) {
            RenameKind = k; RenameIdx = (int)i;
            CHAR m[160];
            _snprintf(m, sizeof(m), "Do you want to delete the %s '%s'?%s", k == K_TABLE ? "table" : k == K_QUERY ? "query" : k == K_FORM ? "form" : "report", ObjName(k, i),
                      k == K_TABLE ? " Its records go too." : "");
            static PCSTR const b[] = { "Yes", "No" };
            ShMessageBox(&Win, "Apex Base", m, MB_ICON_WARNING, b, 2, 1, 1, DeleteObject, NULL);
        }
    }
    ShInvalidateWindow(w);
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Up) return;
    if (OfcKey(&Bar, w, k)) return;
    if (OfcOverlayOpen()) { OfcOverlaysClose(w); if (k->Code == 0x01) return; }
    DOCT *d = D();
    Status[0] = 0;
    if (k->Ctrl && k->Code == 0x1F) { EndEdit(TRUE); OfcDocSave(&Doc); return; }
    if (k->Ctrl && k->Code == 0x18) { OfcDocOpen(&Doc, NULL); return; }
    if (k->Ctrl && k->Code == 0x31) { OfcDocNew(&Doc, 0); return; }
    if (k->Ctrl && k->Code == 0x21) { OFC_COMMAND cmd = { OFC_CMD_ITEM, ID_FIND, -1 }; Execute(&cmd); return; }
    if (!d || !Src.T) return;
    if (EditKind == E_SEARCH) {
        if (k->Code == 0x01) { EditKind = E_NONE; ShInvalidateWindow(w); return; }
        if (k->Ch == '\n') { CHAR q[128]; ULONG n = MIN(Ed.Len, 127u); memcpy(q, Ed.Text, n); q[n] = 0; FindNext(q); ShInvalidateWindow(w); return; }
        OfcTextKey(&Ed, k);
        if (OfcTextChanged(&Ed)) { CHAR q[128]; ULONG n = MIN(Ed.Len, 127u); memcpy(q, Ed.Text, n); q[n] = 0; if (d->Cur) d->Cur--; FindNext(q); }
        CaretOn = TRUE; CaretAt = ShTicks();
        ShInvalidateWindow(w);
        return;
    }
    if (EditKind != E_NONE) {
        if (k->Code == 0x01) { EndEdit(FALSE); ShInvalidateWindow(w); return; }
        BOOLEAN next = k->Ch == '\n' || (k->Ch == '\t' && !k->Shift) || k->Code == 0x0F;
        BOOLEAN vert = k->Code == 0x48 || k->Code == 0x50;
        if (next || vert) {
            int kind = EditKind;
            ULONG a = EditA, b = EditB;
            EndEdit(TRUE);
            d = D();
            if (kind == E_CELL) {
                if (vert) MoveTo(k->Code == 0x48 ? (d->Cur ? d->Cur - 1 : 0) : d->Cur + 1);
                else if (k->Shift) { if (d->Col) d->Col--; }
                else if (d->Col + 1 < Src.ColCount) d->Col++;
                else { d->Col = 0; while (d->Col + 1 < Src.ColCount && Src.T->F[Src.Cols[d->Col]].Type == FT_AUTO) d->Col++; MoveTo(d->Cur + 1); }
                KeepInView();
            } else if (kind == E_DESIGN) {
                ULONG nb = b + (b == 0 ? 2 : 0), na = a;
                if (vert) { na = k->Code == 0x48 ? (a ? a - 1 : 0) : a + 1; nb = b; }
                else if (b == 2) { na = a + 1; nb = 0; }
                if (na <= Src.T->FC && na < MAXF) { DesignRow = (int)na; if (nb != 1) BeginEdit(E_DESIGN, na, nb, na < Src.T->FC ? (nb == 0 ? Src.T->F[na].Name : Src.T->F[na].Desc) : "", TRUE); }
            } else if (kind == E_FORM) {
                for (ULONG i = 0; i + 1 < Src.ColCount; i++) if (Src.Cols[i] == a) {
                    ULONG nf = Src.Cols[i + 1];
                    if (Src.T->F[nf].Type != FT_YESNO && Src.T->F[nf].Type != FT_AUTO) BeginEdit(E_FORM, nf, 0, d->Cur < d->RowCount ? CellOf(Src.T, d->Rows[d->Cur], nf) : "", TRUE);
                    break;
                }
            } else if (kind == E_CRIT) Refresh();
            ShInvalidateWindow(w);
            return;
        }
        OfcTextKey(&Ed, k);
        CaretOn = TRUE; CaretAt = ShTicks();
        ShInvalidateWindow(w);
        return;
    }
    if (k->Ctrl) {
        OFC_COMMAND cmd = { OFC_CMD_ITEM, 0, -1 };
        switch (k->Code) {
        case 0x2E: cmd.Id = ID_COPY; break;
        case 0x2D: cmd.Id = ID_CUT; break;
        case 0x2F: cmd.Id = ID_PASTE; break;
        case 0x0D: case 0x4E: cmd.Id = ID_NEWREC; break;    /* Ctrl++ */
        case 0x0C: case 0x4A: cmd.Id = ID_DELREC; break;    /* Ctrl+- */
        default: return;
        }
        Execute(&cmd);
        return;
    }
    if (d->View == V_NORMAL && (d->Kind == K_TABLE || d->Kind == K_QUERY)) {
        switch (k->Code) {
        case 0x48: MoveTo(d->Cur ? d->Cur - 1 : 0); break;
        case 0x50: MoveTo(d->Cur + 1); break;
        case 0x49: MoveTo(d->Cur > (ULONG)VisibleRows() ? d->Cur - (ULONG)VisibleRows() : 0); break;
        case 0x51: MoveTo(d->Cur + (ULONG)VisibleRows()); break;
        case 0x4B: if (d->Col) d->Col--; KeepInView(); break;
        case 0x4D: case 0x0F: if (d->Col + 1 < Src.ColCount) d->Col++; KeepInView(); break;
        case 0x47: d->Col = 0; KeepInView(); break;
        case 0x4F: d->Col = Src.ColCount ? Src.ColCount - 1 : 0; KeepInView(); break;
        case 0x53: if (d->Kind == K_TABLE && d->Cur < d->RowCount && d->Col < Src.ColCount) { CommitCell(Src.T, d->Cur, Src.Cols[d->Col], ""); Refresh(); } break;
        case 0x3C:                                      /* F2: edit, keeping what's there */
            if (d->Col < Src.ColCount && Src.T->F[Src.Cols[d->Col]].Type != FT_AUTO) BeginEdit(E_CELL, d->Cur, d->Col, d->Cur < d->RowCount ? CurValue() : "", FALSE);
            break;
        default:
            if (d->Col < Src.ColCount && ((UCHAR)k->Ch >= 32 || k->Ch == '\n')) {
                UCHAR ty = Src.T->F[Src.Cols[d->Col]].Type;
                if (k->Ch == '\n') { MoveTo(d->Cur + 1); break; }
                if (ty == FT_YESNO && k->Ch == ' ') { PCSTR v = d->Cur < d->RowCount ? CurValue() : "0"; CommitCell(Src.T, d->Cur, Src.Cols[d->Col], v[0] == '1' ? "0" : "1"); Refresh(); break; }
                if (ty == FT_AUTO || ty == FT_YESNO) break;
                /* typing replaces what's in the cell */
                BeginEdit(E_CELL, d->Cur, d->Col, "", FALSE);
                OfcTextKey(&Ed, k);
            }
        }
        ShInvalidateWindow(w);
        return;
    }
    if (d->Kind == K_FORM && d->View == V_NORMAL) {
        if (k->Code == 0x49) MoveTo(d->Cur ? d->Cur - 1 : 0);
        else if (k->Code == 0x51) MoveTo(d->Cur + 1);
        ShInvalidateWindow(w);
    }
}

static VOID Wheel(PSHWINDOW w, LONG Delta)
{
    if (OfcListWheel(w, Delta)) return;
    DOCT *d = D();
    if (!d) return;
    RECT nav = NavRect();
    if (ShMouseX < nav.right) return;
    if (d->Kind == K_REPORT || d->Kind == K_FORM) d->ScrollY = MAX(0, d->ScrollY - Delta * 60);
    else if (d->View == V_NORMAL) { LONG max = MAX(0, (LONG)d->RowCount + 1 - VisibleRows()); EndEdit(TRUE); d->Top = CLAMP(d->Top - Delta * 3, 0, max); }
    ShInvalidateWindow(w);
}

static VOID Drag(PSHWINDOW w, int id, LONG x, LONG y, DRAG_PHASE Phase)
{
    /* dragging a column header's right edge sizes the column */
    static LONG startX, startW;
    static int col = -1;
    DOCT *d = D();
    if (!d || !Src.T) return;
    if (Phase == DRAG_BEGIN) {
        col = -1;
        if (id < EL_HDR || id >= EL_HDR + MAXF) return;
        ULONG c = (ULONG)(id - EL_HDR);
        LONG right = ColX(c) + Src.T->Width[Src.Cols[c]];
        if (x >= right - 6) col = (int)c;
        else if (c > 0 && x < ColX(c) + 4) col = (int)c - 1;
        if (col >= 0) { startX = x; startW = Src.T->Width[Src.Cols[col]]; }
        return;
    }
    UNREFERENCED_PARAMETER(y);
    if (col < 0) return;
    Src.T->Width[Src.Cols[col]] = CLAMP(startW + x - startX, 30, 600);
    if (Phase == DRAG_END) { col = -1; Changed(); }
    ShInvalidateWindow(w);
}

static VOID Tick(PSHWINDOW w)
{
    OfcTick(&Bar, w);
    if (EditKind != E_NONE && ShIsActive(w) && ShTicks() - CaretAt > 530) { CaretAt = ShTicks(); CaretOn = !CaretOn; ShInvalidateWindow(w); }
}

static BOOLEAN QueryClose(PSHWINDOW w) { UNREFERENCED_PARAMETER(w); EndEdit(TRUE); return OfcDocQueryClose(&Doc); }

NTSTATUS ProgramMain(PAPEX_PROGRAM_ARGS Args)
{
    if (Args->FirstRun) {
        OfcInit(&Bar, Args);
        OfcTextInit(&Ed, NULL);
        OfcTextInit(&SearchBox, NULL);
        Doc = (OFC_DOC){ &Win, &Bar, L".abase", "Apex Base databases (.abase)", "Database", NewDb, Load, Save };
        Win.Icon = ShIcons.Doc16;
        WCHAR ip[260];
        ShJoinPath(ip, ARRAYSIZE(ip), Args->Folder, L"BASE16.AIM");
        PAPXIMAGE ic = ShLoadImageFile(ip);
        if (ic) Win.Icon = ic;
        RECT wa = ShWorkArea();
        LONG ww = MIN(1000, wa.right - wa.left - 20), wh = MIN(740, wa.bottom - wa.top - 20);
        Win.Rect = MakeRect(wa.left + (wa.right - wa.left - ww) / 2, wa.top + 10, ww, wh);
        Win.MinW = 680;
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
        OfcDocInit(&Doc);
        ShRegisterWindow(&Win);
    }
    if (Args->Document) OfcDocOpen(&Doc, Args->Document);
    OfcOpen(&Bar, &Win, Args);                  /* the splash first, the first time (Milestone 29) */
    return STATUS_SUCCESS;
}
