/*
 * calc.c - Apex Sheets' cells and formulas.
 *
 * Formulas follow the spreadsheet conventions everyone knows: =A1+B2*2,
 * ranges (A1:B5), absolute references ($A$1), text in quotes joined with &,
 * comparisons, and functions: SUM AVERAGE MIN MAX COUNT COUNTA PRODUCT
 * IF AND OR NOT ROUND ROUNDUP ROUNDDOWN ABS SQRT INT MOD POWER PI LEN UPPER
 * LOWER LEFT RIGHT MID TRIM CONCAT CONCATENATE MEDIAN COUNTIF SUMIF.
 * Errors show as #DIV/0!, #VALUE!, #REF!, #NAME?, #CIRC! and #NUM!.
 */
#include "sheets.h"

USHORT ColW[MAX_COLS];
CHART Charts[MAX_CHARTS];
ULONG MaxRowUsed, MaxColUsed;

#define HASH 32768
static CELL Cells[MAX_CELLS / 2];
static ULONG CellUsed;
static USHORT Hash[HASH];               /* 1 + index, 0 = empty */
static ULONG Gen = 1;

static ULONG HashOf(ULONG r, ULONG c) { return ((r * 2654435761u) ^ (c * 40503u)) & (HASH - 1); }

CELL *CellGet(ULONG Row, ULONG Col)
{
    if (Row >= MAX_ROWS || Col >= MAX_COLS) return NULL;
    for (ULONG h = HashOf(Row, Col), k = 0; k < HASH; k++, h = (h + 1) & (HASH - 1)) {
        USHORT i = Hash[h];
        if (!i) return NULL;
        CELL *c = &Cells[i - 1];
        if (c->Row == Row && c->Col == Col) return c;
    }
    return NULL;
}

CELL *CellMake(ULONG Row, ULONG Col)
{
    CELL *c = CellGet(Row, Col);
    if (c || Row >= MAX_ROWS || Col >= MAX_COLS) return c;
    if (CellUsed >= ARRAYSIZE(Cells)) return NULL;
    c = &Cells[CellUsed++];
    memset(c, 0, sizeof(*c));
    c->Row = (USHORT)Row;
    c->Col = (USHORT)Col;
    for (ULONG h = HashOf(Row, Col);; h = (h + 1) & (HASH - 1))
        if (!Hash[h]) { Hash[h] = (USHORT)CellUsed; break; }
    if (Row > MaxRowUsed) MaxRowUsed = Row;
    if (Col > MaxColUsed) MaxColUsed = Col;
    return c;
}

ULONG CellCount(VOID) { return CellUsed; }
CELL *CellAt(ULONG Index) { return Index < CellUsed ? &Cells[Index] : NULL; }

VOID CellClear(CELL *C, BOOLEAN Formats)
{
    if (C->Input) { ExFreePool(C->Input); C->Input = NULL; }
    if (C->Str) { ExFreePool(C->Str); C->Str = NULL; }
    C->Kind = V_EMPTY;
    C->Num = 0;
    if (Formats) { C->Flags = C->Align = C->Fmt = 0; C->Color = C->Fill = 0; }
}

VOID SheetClear(VOID)
{
    for (ULONG i = 0; i < CellUsed; i++) CellClear(&Cells[i], TRUE);
    CellUsed = 0;
    memset(Hash, 0, sizeof(Hash));
    for (ULONG c = 0; c < MAX_COLS; c++) ColW[c] = 80;
    memset(Charts, 0, sizeof(Charts));
    MaxRowUsed = MaxColUsed = 0;
}

static PCHAR Dup(PCSTR s)
{
    ULONG n = (ULONG)strlen(s);
    PCHAR d = ExAllocatePoolWithTag(NonPagedPool, n + 1, 'lleC');
    if (d) memcpy(d, s, n + 1);
    return d;
}

VOID CellSetInput(CELL *C, PCSTR Text)
{
    CellClear(C, FALSE);
    if (!Text || !*Text) return;
    C->Input = Dup(Text);
    /* "12%" and "$5" set the format, like Excel */
    if (Text[0] != '=') {
        double n;
        UCHAR fmt = NF_GENERAL;
        if (ParseNumber(Text, &n, &fmt) && fmt != NF_GENERAL && C->Fmt == NF_GENERAL) C->Fmt = fmt;
    }
}

/* ------------------------------------------------------------ references */
VOID CellName(ULONG Row, ULONG Col, PCHAR Out)
{
    CHAR c[4];
    ULONG n = 0;
    if (Col >= 26) c[n++] = (CHAR)('A' + Col / 26 - 1);
    c[n++] = (CHAR)('A' + Col % 26);
    c[n] = 0;
    _snprintf(Out, 12, "%s%u", c, Row + 1);
}

BOOLEAN ParseRef(PCSTR *S, LONG *Row, LONG *Col, BOOLEAN *AbsRow, BOOLEAN *AbsCol)
{
    PCSTR s = *S;
    BOOLEAN ac = FALSE, ar = FALSE;
    if (*s == '$') { ac = TRUE; s++; }
    if (!isalpha_(*s)) return FALSE;
    LONG col = 0;
    int letters = 0;
    while (isalpha_(*s) && letters < 3) { col = col * 26 + (toupper_(*s) - 'A' + 1); s++; letters++; }
    if (isalpha_(*s)) return FALSE;
    if (*s == '$') { ar = TRUE; s++; }
    if (!isdigit_(*s)) return FALSE;
    LONG row = 0;
    while (isdigit_(*s)) { row = row * 10 + (*s - '0'); s++; if (row > 1000000) return FALSE; }
    if (isalpha_(*s) || *s == '(' || *s == '_') return FALSE;
    if (col < 1 || row < 1) return FALSE;
    *Row = row - 1;
    *Col = col - 1;
    if (AbsRow) *AbsRow = ar;
    if (AbsCol) *AbsCol = ac;
    *S = s;
    return TRUE;
}

/* copy a formula somewhere else: relative references move with it */
VOID ShiftFormula(PCSTR In, LONG dRow, LONG dCol, PCHAR Out, ULONG Size)
{
    ULONG o = 0;
    BOOLEAN quoted = FALSE;
    for (PCSTR s = In; *s && o + 12 < Size;) {
        if (*s == '"') { quoted = !quoted; Out[o++] = *s++; continue; }
        if (!quoted && (isalpha_(*s) || *s == '$') && (s == In || !isalpha_(s[-1]))) {
            PCSTR p = s;
            LONG r, c;
            BOOLEAN ar, ac;
            if (ParseRef(&p, &r, &c, &ar, &ac)) {
                if (!ar) r += dRow;
                if (!ac) c += dCol;
                if (r < 0 || c < 0 || r >= MAX_ROWS || c >= MAX_COLS) { memcpy(Out + o, "#REF!", 5); o += 5; }
                else {
                    CHAR n[16], col[4];
                    ULONG k = 0;
                    if (c >= 26) col[k++] = (CHAR)('A' + c / 26 - 1);
                    col[k++] = (CHAR)('A' + c % 26);
                    col[k] = 0;
                    _snprintf(n, sizeof(n), "%s%s%s%ld", ac ? "$" : "", col, ar ? "$" : "", r + 1);
                    ULONG nl = (ULONG)strlen(n);
                    memcpy(Out + o, n, nl);
                    o += nl;
                }
                s = p;
                continue;
            }
            while (isalpha_(*s) || isdigit_(*s) || *s == '$' || *s == '_') Out[o++] = *s++;    /* a function name */
            continue;
        }
        Out[o++] = *s++;
    }
    Out[o] = 0;
}

/* ------------------------------------------------------------ numbers */
BOOLEAN ParseNumber(PCSTR s, double *Out, UCHAR *Fmt)
{
    while (*s == ' ') s++;
    BOOLEAN neg = FALSE, cur = FALSE, any = FALSE;
    if (*s == '-') { neg = TRUE; s++; } else if (*s == '+') s++;
    if (*s == '$') { cur = TRUE; s++; }
    double v = 0;
    while (isdigit_(*s) || (*s == ',' && any)) { if (*s != ',') { v = v * 10 + (*s - '0'); any = TRUE; } s++; }
    if (*s == '.') {
        s++;
        double f = 0.1;
        while (isdigit_(*s)) { v += (*s - '0') * f; f /= 10; s++; any = TRUE; }
    }
    if (!any) return FALSE;
    if (*s == 'e' || *s == 'E') {
        PCSTR e = s + 1;
        BOOLEAN en = FALSE;
        if (*e == '-') { en = TRUE; e++; } else if (*e == '+') e++;
        if (isdigit_(*e)) {
            LONG x = 0;
            while (isdigit_(*e)) x = x * 10 + (*e++ - '0');
            v = v * pow(10, en ? -x : x);
            s = e;
        }
    }
    BOOLEAN pct = FALSE;
    if (*s == '%') { pct = TRUE; s++; }
    while (*s == ' ') s++;
    if (*s) return FALSE;
    if (pct) v /= 100;
    *Out = neg ? -v : v;
    if (Fmt) *Fmt = pct ? NF_PERCENT : cur ? NF_CURRENCY : NF_GENERAL;
    return TRUE;
}

/* digits of a non-negative number rounded to Dec places, with thousands separators if wanted */
static VOID Fixed(double v, int Dec, BOOLEAN Sep, PCHAR Out, ULONG Size)
{
    double scale = 1;
    for (int i = 0; i < Dec; i++) scale *= 10;
    v = floor(v * scale + 0.5);
    /* split into the integer part and the fraction, digit by digit (no 64-bit integer division) */
    CHAR digits[48];
    int n = 0;
    double w = v;
    if (w < 1) digits[n++] = '0';
    while (w >= 1 && n < 40) {
        double q = floor(w / 10);
        int d = (int)(w - q * 10 + 0.5);
        if (d > 9) d = 9;
        if (d < 0) d = 0;
        digits[n++] = (CHAR)('0' + d);
        w = q;
    }
    while (n <= Dec) digits[n++] = '0';
    ULONG o = 0;
    int intDigits = n - Dec;
    for (int i = n - 1; i >= 0 && o + 2 < Size; i--) {
        int pos = i - Dec;                       /* how many integer digits are left after this one */
        Out[o++] = digits[i];
        if (pos > 0 && Sep && pos % 3 == 0) Out[o++] = ',';
        if (i == Dec && Dec > 0) Out[o++] = '.';
    }
    UNREFERENCED_PARAMETER(intDigits);
    Out[o] = 0;
}

static VOID General(double v, PCHAR Out, ULONG Size)
{
    if (v == 0) { strcpy(Out, "0"); return; }
    BOOLEAN neg = v < 0;
    double a = neg ? -v : v;
    CHAR t[64];
    if (a >= 1e11 || a < 1e-9) {
        /* scientific: 1.23E+12 */
        int e = 0;
        while (a >= 10) { a /= 10; e++; }
        while (a < 1) { a *= 10; e--; }
        Fixed(a, 5, FALSE, t, sizeof(t));
        ULONG n = (ULONG)strlen(t);
        while (n > 1 && t[n - 1] == '0') t[--n] = 0;
        if (n && t[n - 1] == '.') t[--n] = 0;
        _snprintf(Out, Size, "%s%sE%c%02d", neg ? "-" : "", t, e < 0 ? '-' : '+', e < 0 ? -e : e);
        return;
    }
    /* up to 10 significant digits */
    int intDigits = 1;
    for (double p = 10; p <= a && intDigits < 12; p *= 10) intDigits++;
    int dec = 10 - intDigits;
    if (dec < 0) dec = 0;
    Fixed(a, dec, FALSE, t, sizeof(t));
    ULONG n = (ULONG)strlen(t);
    if (strchr(t, '.')) { while (n && t[n - 1] == '0') t[--n] = 0; if (n && t[n - 1] == '.') t[--n] = 0; }
    _snprintf(Out, Size, "%s%s", neg && strcmp(t, "0") ? "-" : "", t);
}

VOID FormatNumber(double v, UCHAR Fmt, PCHAR Out, ULONG Size)
{
    CHAR t[64];
    BOOLEAN neg = v < 0;
    double a = neg ? -v : v;
    switch (Fmt) {
    case NF_NUMBER: Fixed(a, 2, TRUE, t, sizeof(t)); _snprintf(Out, Size, "%s%s", neg ? "-" : "", t); break;
    case NF_CURRENCY: Fixed(a, 2, TRUE, t, sizeof(t)); _snprintf(Out, Size, "%s$%s", neg ? "-" : "", t); break;
    case NF_PERCENT: {
        double p = a * 100;
        int dec = floor(p) == p ? 0 : (floor(p * 10) == p * 10 ? 1 : 2);
        Fixed(p, dec, FALSE, t, sizeof(t));
        _snprintf(Out, Size, "%s%s%%", neg ? "-" : "", t);
        break;
    }
    case NF_INTEGER: Fixed(a, 0, TRUE, t, sizeof(t)); _snprintf(Out, Size, "%s%s", neg && strcmp(t, "0") ? "-" : "", t); break;
    default: General(v, Out, Size); break;
    }
}

/* ------------------------------------------------------------ the evaluator */
typedef struct {
    PCSTR s;
    ULONG Row, Col;                     /* the cell being computed */
    CHAR Scratch[4096];                 /* strings made along the way */
    ULONG Used;
} EVAL;

static VALUE Num(double n) { VALUE v = { V_NUM, 0, n, NULL }; return v; }
static VALUE Err(UCHAR e) { VALUE v = { V_ERR, e, 0, NULL }; return v; }
static VALUE Bool(BOOLEAN b) { VALUE v = { V_BOOL, 0, b ? 1 : 0, NULL }; return v; }
static VALUE Str(PCSTR s) { VALUE v = { V_STR, 0, 0, s }; return v; }

static PCSTR Keep(EVAL *E, PCSTR s, ULONG n)
{
    if (E->Used + n + 1 > sizeof(E->Scratch)) n = sizeof(E->Scratch) - E->Used - 1;
    PCHAR d = E->Scratch + E->Used;
    memcpy(d, s, n);
    d[n] = 0;
    E->Used += n + 1;
    return d;
}

static VOID Skip(EVAL *E) { while (*E->s == ' ') E->s++; }

static BOOLEAN ToNum(VALUE v, double *n, UCHAR *e)
{
    switch (v.T) {
    case V_NUM: case V_BOOL: *n = v.N; return TRUE;
    case V_EMPTY: *n = 0; return TRUE;
    case V_STR: { UCHAR f; if (ParseNumber(v.S, n, &f)) return TRUE; *e = E_VALUE; return FALSE; }
    default: *e = v.Err; return FALSE;
    }
}

static PCSTR ToStr(EVAL *E, VALUE v)
{
    if (v.T == V_STR) return v.S;
    if (v.T == V_EMPTY) return "";
    if (v.T == V_BOOL) return v.N ? "TRUE" : "FALSE";
    CHAR t[48];
    General(v.N, t, sizeof(t));
    return Keep(E, t, (ULONG)strlen(t));
}

VALUE CellValue(ULONG Row, ULONG Col);
static VALUE Expr(EVAL *E);

/* a range or a single reference at the cursor: fills r1..c2, returns FALSE if there isn't one */
static BOOLEAN Range(EVAL *E, LONG *r1, LONG *c1, LONG *r2, LONG *c2)
{
    PCSTR save = E->s;
    Skip(E);
    if (!ParseRef(&E->s, r1, c1, NULL, NULL)) { E->s = save; return FALSE; }
    if (*E->s == ':') {
        E->s++;
        if (!ParseRef(&E->s, r2, c2, NULL, NULL)) { E->s = save; return FALSE; }
        if (*r2 < *r1) { LONG t = *r1; *r1 = *r2; *r2 = t; }
        if (*c2 < *c1) { LONG t = *c1; *c1 = *c2; *c2 = t; }
    } else { *r2 = *r1; *c2 = *c1; }
    return TRUE;
}

/* the values a function gets: ranges are walked */
#define MAXARGS 64
typedef struct { VALUE V[MAXARGS]; ULONG N; BOOLEAN FromRange[MAXARGS]; } ARGS;

static VOID AddArg(ARGS *A, VALUE v, BOOLEAN FromRange) { if (A->N < MAXARGS) { A->FromRange[A->N] = FromRange; A->V[A->N++] = v; } }

/* aggregate over arguments and ranges without storing every cell */
typedef struct { double Sum, Prod, Min, Max; ULONG Count, CountA; UCHAR Err; double Vals[512]; ULONG NVals; } AGG;

static VOID Agg(AGG *g, VALUE v, BOOLEAN Direct)
{
    if (v.T == V_ERR) { if (!g->Err) g->Err = v.Err; return; }
    if (v.T != V_EMPTY) g->CountA++;
    double n;
    if (v.T == V_NUM || (Direct && v.T == V_BOOL)) n = v.N;
    else if (Direct && v.T == V_STR) { UCHAR f; if (!ParseNumber(v.S, &n, &f)) { if (!g->Err) g->Err = E_VALUE; return; } }
    else return;
    g->Sum += n;
    g->Prod *= n;
    if (!g->Count || n < g->Min) g->Min = n;
    if (!g->Count || n > g->Max) g->Max = n;
    g->Count++;
    if (g->NVals < ARRAYSIZE(g->Vals)) g->Vals[g->NVals++] = n;
}

/* a function call: Name( already read */
static VALUE Call(EVAL *E, PCSTR Name)
{
    static const PCSTR aggs[] = { "SUM", "AVERAGE", "AVG", "MIN", "MAX", "COUNT", "COUNTA", "PRODUCT", "MEDIAN" };
    int agg = -1;
    for (int i = 0; i < (int)ARRAYSIZE(aggs); i++) if (!strcmp(Name, aggs[i])) agg = i;
    if (agg >= 0) {
        AGG *g = ExAllocatePoolZero(NonPagedPool, sizeof(AGG), 'ggAS');
        if (!g) return Err(E_NUM);
        g->Prod = 1;
        Skip(E);
        while (*E->s && *E->s != ')') {
            LONG r1, c1, r2, c2;
            PCSTR save = E->s;
            if (Range(E, &r1, &c1, &r2, &c2) && (Skip(E), *E->s == ',' || *E->s == ')')) {
                for (LONG r = r1; r <= MIN(r2, (LONG)MaxRowUsed); r++)
                    for (LONG c = c1; c <= MIN(c2, (LONG)MaxColUsed); c++)
                        if (CellGet((ULONG)r, (ULONG)c)) Agg(g, CellValue((ULONG)r, (ULONG)c), FALSE);
            } else {
                E->s = save;
                Agg(g, Expr(E), TRUE);
            }
            Skip(E);
            if (*E->s == ',') E->s++; else break;
            Skip(E);
        }
        if (*E->s == ')') E->s++;
        VALUE v;
        if (g->Err) v = Err(g->Err);
        else switch (agg) {
            case 0: v = Num(g->Sum); break;
            case 1: case 2: v = g->Count ? Num(g->Sum / g->Count) : Err(E_DIV0); break;
            case 3: v = Num(g->Count ? g->Min : 0); break;
            case 4: v = Num(g->Count ? g->Max : 0); break;
            case 5: v = Num(g->Count); break;
            case 6: v = Num(g->CountA); break;
            case 7: v = Num(g->Count ? g->Prod : 0); break;
            default: {
                if (!g->NVals) { v = Err(E_NUM); break; }
                /* sort a copy, take the middle */
                for (ULONG i = 1; i < g->NVals; i++) for (ULONG k = i; k && g->Vals[k - 1] > g->Vals[k]; k--) { double t = g->Vals[k]; g->Vals[k] = g->Vals[k - 1]; g->Vals[k - 1] = t; }
                v = Num(g->NVals % 2 ? g->Vals[g->NVals / 2] : (g->Vals[g->NVals / 2 - 1] + g->Vals[g->NVals / 2]) / 2);
            }
        }
        ExFreePool(g);
        return v;
    }
    /* COUNTIF(range, criterion) and SUMIF(range, criterion[, sum range]) */
    if (!strcmp(Name, "COUNTIF") || !strcmp(Name, "SUMIF")) {
        LONG r1, c1, r2, c2, s1 = 0, d1 = 0, s2, d2;
        if (!Range(E, &r1, &c1, &r2, &c2)) return Err(E_VALUE);
        Skip(E);
        if (*E->s != ',') return Err(E_VALUE);
        E->s++;
        VALUE crit = Expr(E);
        BOOLEAN sumRange = FALSE;
        Skip(E);
        if (*E->s == ',') { E->s++; sumRange = Range(E, &s1, &d1, &s2, &d2); }
        Skip(E);
        if (*E->s == ')') E->s++;
        /* the criterion: a value, or ">5", "<=3", "<>x" */
        PCSTR cs = ToStr(E, crit);
        int op = 0;                                 /* 0 =, 1 <>, 2 <, 3 <=, 4 >, 5 >= */
        if (!strncmp(cs, "<>", 2)) { op = 1; cs += 2; } else if (!strncmp(cs, "<=", 2)) { op = 3; cs += 2; }
        else if (!strncmp(cs, ">=", 2)) { op = 5; cs += 2; } else if (*cs == '<') { op = 2; cs++; } else if (*cs == '>') { op = 4; cs++; }
        else if (*cs == '=') cs++;
        double cn;
        UCHAR f;
        BOOLEAN numeric = ParseNumber(cs, &cn, &f);
        double sum = 0;
        ULONG count = 0;
        for (LONG r = r1; r <= MIN(r2, (LONG)MaxRowUsed); r++)
            for (LONG c = c1; c <= MIN(c2, (LONG)MaxColUsed); c++) {
                VALUE v = CellValue((ULONG)r, (ULONG)c);
                BOOLEAN m;
                if (numeric && v.T == V_NUM) {
                    m = op == 0 ? v.N == cn : op == 1 ? v.N != cn : op == 2 ? v.N < cn : op == 3 ? v.N <= cn : op == 4 ? v.N > cn : v.N >= cn;
                } else {
                    int k = _stricmp(ToStr(E, v), cs);
                    m = op == 0 ? !k : op == 1 ? k != 0 : op == 2 ? k < 0 : op == 3 ? k <= 0 : op == 4 ? k > 0 : k >= 0;
                    if (numeric && op >= 2) m = FALSE;
                }
                if (!m) continue;
                count++;
                VALUE sv = sumRange ? CellValue((ULONG)(s1 + r - r1), (ULONG)(d1 + c - c1)) : v;
                if (sv.T == V_NUM) sum += sv.N;
            }
        return Name[0] == 'C' ? Num(count) : Num(sum);
    }
    /* the rest take plain arguments */
    ARGS *A = ExAllocatePoolZero(NonPagedPool, sizeof(ARGS), 'sgrA');
    if (!A) return Err(E_NUM);
    BOOLEAN lazyIf = !strcmp(Name, "IF");
    Skip(E);
    VALUE result = Err(E_NAME);
    if (lazyIf) {
        /* IF(test, then, else): only the branch taken is worked out (so =IF(B1=0,0,A1/B1) works) */
        VALUE t = Expr(E);
        Skip(E);
        double tn;
        UCHAR te = 0;
        BOOLEAN ok = t.T == V_STR ? FALSE : ToNum(t, &tn, &te);
        VALUE thenV = Bool(FALSE), elseV = Bool(FALSE);
        BOOLEAN haveElse = FALSE;
        if (*E->s == ',') { E->s++; thenV = Expr(E); Skip(E); }
        if (*E->s == ',') { E->s++; elseV = Expr(E); Skip(E); haveElse = TRUE; }
        if (*E->s == ')') E->s++;
        if (t.T == V_ERR) result = t;
        else if (!ok) result = Err(E_VALUE);
        else result = tn != 0 ? thenV : haveElse ? elseV : Bool(FALSE);
        ExFreePool(A);
        return result;
    }
    while (*E->s && *E->s != ')') {
        AddArg(A, Expr(E), FALSE);
        Skip(E);
        if (*E->s == ',') E->s++; else break;
        Skip(E);
    }
    if (*E->s == ')') E->s++;
    for (ULONG i = 0; i < A->N; i++) if (A->V[i].T == V_ERR && strcmp(Name, "ISERROR") && strcmp(Name, "IFERROR")) { result = A->V[i]; goto done; }
    double a0 = 0, a1 = 0, a2 = 0;
    UCHAR e = 0;
#define NUMARG(i, out) do { if (A->N <= (i) || !ToNum(A->V[i], &out, &e)) { result = Err(e ? e : E_VALUE); goto done; } } while (0)
    if (!strcmp(Name, "AND") || !strcmp(Name, "OR")) {
        BOOLEAN all = TRUE, any = FALSE;
        for (ULONG i = 0; i < A->N; i++) { double n; if (!ToNum(A->V[i], &n, &e)) { result = Err(E_VALUE); goto done; } if (n) any = TRUE; else all = FALSE; }
        result = Bool(Name[0] == 'A' ? all : any);
    } else if (!strcmp(Name, "NOT")) { NUMARG(0, a0); result = Bool(a0 == 0); }
    else if (!strcmp(Name, "ROUND") || !strcmp(Name, "ROUNDUP") || !strcmp(Name, "ROUNDDOWN")) {
        NUMARG(0, a0);
        if (A->N > 1) NUMARG(1, a1);
        double p = pow(10, a1);
        double x = a0 * p;
        x = Name[5] == 'U' ? (x < 0 ? -ceil(-x - 1e-9) : ceil(x - 1e-9)) : Name[5] == 'D' ? (x < 0 ? -floor(-x) : floor(x)) : (x < 0 ? -floor(-x + 0.5) : floor(x + 0.5));
        result = Num(x / p);
    }
    else if (!strcmp(Name, "ABS")) { NUMARG(0, a0); result = Num(a0 < 0 ? -a0 : a0); }
    else if (!strcmp(Name, "SQRT")) { NUMARG(0, a0); result = a0 < 0 ? Err(E_NUM) : Num(sqrt(a0)); }
    else if (!strcmp(Name, "INT")) { NUMARG(0, a0); result = Num(floor(a0)); }
    else if (!strcmp(Name, "MOD")) { NUMARG(0, a0); NUMARG(1, a1); result = a1 == 0 ? Err(E_DIV0) : Num(a0 - a1 * floor(a0 / a1)); }
    else if (!strcmp(Name, "POWER")) { NUMARG(0, a0); NUMARG(1, a1); result = Num(pow(a0, a1)); }
    else if (!strcmp(Name, "PI")) result = Num(3.14159265358979323846);
    else if (!strcmp(Name, "LEN")) { PCSTR t = A->N ? ToStr(E, A->V[0]) : ""; ULONG n = 0; for (PCSTR p = t; *p; p++) if (((UCHAR)*p & 0xC0) != 0x80) n++; result = Num(n); }
    else if (!strcmp(Name, "UPPER") || !strcmp(Name, "LOWER") || !strcmp(Name, "TRIM")) {
        PCSTR t = A->N ? ToStr(E, A->V[0]) : "";
        CHAR b[512];
        ULONG o = 0;
        BOOLEAN sp = TRUE;
        for (PCSTR p = t; *p && o < sizeof(b) - 1; p++) {
            if (Name[0] == 'T') { if (*p == ' ') { if (!sp) b[o++] = ' '; sp = TRUE; } else { b[o++] = *p; sp = FALSE; } }
            else b[o++] = (CHAR)(Name[0] == 'U' ? toupper_(*p) : tolower_(*p));
        }
        while (Name[0] == 'T' && o && b[o - 1] == ' ') o--;
        result = Str(Keep(E, b, o));
    }
    else if (!strcmp(Name, "LEFT") || !strcmp(Name, "RIGHT") || !strcmp(Name, "MID")) {
        PCSTR t = A->N ? ToStr(E, A->V[0]) : "";
        ULONG n = (ULONG)strlen(t);
        if (Name[0] == 'M') {
            NUMARG(1, a1); NUMARG(2, a2);
            ULONG st = a1 < 1 ? 0 : (ULONG)a1 - 1, cnt = a2 < 0 ? 0 : (ULONG)a2;
            if (st > n) st = n;
            result = Str(Keep(E, t + st, MIN(cnt, n - st)));
        } else {
            a1 = 1;
            if (A->N > 1) NUMARG(1, a1);
            ULONG k = a1 < 0 ? 0 : MIN((ULONG)a1, n);
            result = Str(Keep(E, Name[0] == 'L' ? t : t + n - k, k));
        }
    }
    else if (!strcmp(Name, "CONCAT") || !strcmp(Name, "CONCATENATE")) {
        CHAR b[512];
        ULONG o = 0;
        for (ULONG i = 0; i < A->N; i++) { PCSTR t = ToStr(E, A->V[i]); ULONG k = MIN((ULONG)strlen(t), (ULONG)sizeof(b) - 1 - o); memcpy(b + o, t, k); o += k; }
        result = Str(Keep(E, b, o));
    }
    else if (!strcmp(Name, "ISBLANK")) result = Bool(A->N && A->V[0].T == V_EMPTY);
    else if (!strcmp(Name, "ISNUMBER")) result = Bool(A->N && A->V[0].T == V_NUM);
    else if (!strcmp(Name, "ISERROR")) result = Bool(A->N && A->V[0].T == V_ERR);
    else if (!strcmp(Name, "IFERROR")) result = A->N > 1 && A->V[0].T == V_ERR ? A->V[1] : A->N ? A->V[0] : Err(E_VALUE);
    else if (!strcmp(Name, "TRUE")) result = Bool(TRUE);
    else if (!strcmp(Name, "FALSE")) result = Bool(FALSE);
done:
#undef NUMARG
    ExFreePool(A);
    return result;
}

static VALUE Primary(EVAL *E)
{
    Skip(E);
    CHAR c = *E->s;
    if (c == '(') {
        E->s++;
        VALUE v = Expr(E);
        Skip(E);
        if (*E->s == ')') E->s++;
        return v;
    }
    if (c == '"') {
        E->s++;
        CHAR b[512];
        ULONG o = 0;
        while (*E->s) {
            if (*E->s == '"') { if (E->s[1] == '"') { if (o < sizeof(b) - 1) b[o++] = '"'; E->s += 2; continue; } E->s++; break; }
            if (o < sizeof(b) - 1) b[o++] = *E->s;
            E->s++;
        }
        return Str(Keep(E, b, o));
    }
    if (c == '-') { E->s++; VALUE v = Primary(E); double n; UCHAR e = 0; if (!ToNum(v, &n, &e)) return Err(e); return Num(-n); }
    if (c == '+') { E->s++; return Primary(E); }
    if (isdigit_(c) || c == '.') {
        double v = 0;
        while (isdigit_(*E->s)) v = v * 10 + (*E->s++ - '0');
        if (*E->s == '.') { E->s++; double f = 0.1; while (isdigit_(*E->s)) { v += (*E->s++ - '0') * f; f /= 10; } }
        if (*E->s == 'e' || *E->s == 'E') {
            E->s++;
            BOOLEAN en = *E->s == '-';
            if (*E->s == '-' || *E->s == '+') E->s++;
            LONG x = 0;
            while (isdigit_(*E->s)) x = x * 10 + (*E->s++ - '0');
            v *= pow(10, en ? -x : x);
        }
        return Num(v);
    }
    if (c == '#') {                                           /* #REF! written by a shifted copy */
        while (*E->s && *E->s != ')' && *E->s != ',' && *E->s != ' ') E->s++;
        return Err(E_REF);
    }
    if (isalpha_(c) || c == '$') {
        /* a reference, or a function */
        LONG r, col;
        PCSTR p = E->s;
        if (ParseRef(&p, &r, &col, NULL, NULL) && *p != ':') {
            E->s = p;
            if (r >= MAX_ROWS || col >= MAX_COLS) return Err(E_REF);
            return CellValue((ULONG)r, (ULONG)col);
        }
        if (ParseRef(&p, &r, &col, NULL, NULL) && *p == ':') {
            /* a range on its own: its first cell (like Excel's implicit intersection, simplified) */
            E->s = p + 1;
            LONG r2, c2;
            ParseRef(&E->s, &r2, &c2, NULL, NULL);
            return CellValue((ULONG)r, (ULONG)col);
        }
        CHAR name[24];
        ULONG n = 0;
        while ((isalpha_(*E->s) || isdigit_(*E->s) || *E->s == '.') && n < sizeof(name) - 1) name[n++] = (CHAR)toupper_(*E->s++);
        name[n] = 0;
        Skip(E);
        if (*E->s == '(') { E->s++; return Call(E, name); }
        if (!strcmp(name, "TRUE")) return Bool(TRUE);
        if (!strcmp(name, "FALSE")) return Bool(FALSE);
        return Err(E_NAME);
    }
    if (*E->s) E->s++;
    return Err(E_VALUE);
}

static VALUE Power(EVAL *E)
{
    VALUE a = Primary(E);
    Skip(E);
    while (*E->s == '^') {
        E->s++;
        VALUE b = Primary(E);
        double x, y;
        UCHAR e = 0;
        if (!ToNum(a, &x, &e) || !ToNum(b, &y, &e)) return Err(e);
        a = Num(pow(x, y));
        Skip(E);
    }
    if (*E->s == '%') { E->s++; double x; UCHAR e = 0; if (!ToNum(a, &x, &e)) return Err(e); a = Num(x / 100); }
    return a;
}

static VALUE Term(EVAL *E)
{
    VALUE a = Power(E);
    for (;;) {
        Skip(E);
        CHAR op = *E->s;
        if (op != '*' && op != '/') return a;
        E->s++;
        VALUE b = Power(E);
        double x, y;
        UCHAR e = 0;
        if (!ToNum(a, &x, &e) || !ToNum(b, &y, &e)) return Err(e);
        if (op == '/' && y == 0) return Err(E_DIV0);
        a = Num(op == '*' ? x * y : x / y);
    }
}

static VALUE Sum(EVAL *E)
{
    VALUE a = Term(E);
    for (;;) {
        Skip(E);
        CHAR op = *E->s;
        if (op != '+' && op != '-') return a;
        E->s++;
        VALUE b = Term(E);
        double x, y;
        UCHAR e = 0;
        if (!ToNum(a, &x, &e) || !ToNum(b, &y, &e)) return Err(e);
        a = Num(op == '+' ? x + y : x - y);
    }
}

static VALUE Concat(EVAL *E)
{
    VALUE a = Sum(E);
    for (;;) {
        Skip(E);
        if (*E->s != '&') return a;
        E->s++;
        VALUE b = Sum(E);
        if (a.T == V_ERR) return a;
        if (b.T == V_ERR) return b;
        PCSTR x = ToStr(E, a), y = ToStr(E, b);
        CHAR t[512];
        ULONG n = 0;
        for (; *x && n < sizeof(t) - 1; x++) t[n++] = *x;
        for (; *y && n < sizeof(t) - 1; y++) t[n++] = *y;
        a = Str(Keep(E, t, n));
    }
}

static VALUE Expr(EVAL *E)
{
    VALUE a = Concat(E);
    for (;;) {
        Skip(E);
        int op = 0;
        PCSTR s = E->s;
        if (s[0] == '<' && s[1] == '>') op = 1; else if (s[0] == '<' && s[1] == '=') op = 3; else if (s[0] == '>' && s[1] == '=') op = 5;
        else if (s[0] == '=') op = 6; else if (s[0] == '<') op = 2; else if (s[0] == '>') op = 4;
        if (!op) return a;
        E->s += op == 1 || op == 3 || op == 5 ? 2 : 1;
        VALUE b = Concat(E);
        if (a.T == V_ERR) return a;
        if (b.T == V_ERR) return b;
        int cmp;
        if ((a.T == V_NUM || a.T == V_BOOL || a.T == V_EMPTY) && (b.T == V_NUM || b.T == V_BOOL || b.T == V_EMPTY))
            cmp = a.N < b.N ? -1 : a.N > b.N ? 1 : 0;
        else cmp = _stricmp(ToStr(E, a), ToStr(E, b));
        BOOLEAN r = op == 6 ? !cmp : op == 1 ? cmp != 0 : op == 2 ? cmp < 0 : op == 3 ? cmp <= 0 : op == 4 ? cmp > 0 : cmp >= 0;
        a = Bool(r);
    }
}

/* ------------------------------------------------------------ cells */
static VOID Compute(CELL *C)
{
    if (C->Str) { ExFreePool(C->Str); C->Str = NULL; }
    C->Kind = V_EMPTY;
    C->Num = 0;
    C->Err = 0;
    PCSTR in = C->Input;
    if (!in || !*in) return;
    if (in[0] != '=') {
        double n;
        UCHAR f;
        if (ParseNumber(in, &n, &f)) { C->Kind = V_NUM; C->Num = n; return; }
        if (!_stricmp(in, "TRUE") || !_stricmp(in, "FALSE")) { C->Kind = V_BOOL; C->Num = in[0] == 'T' || in[0] == 't'; return; }
        C->Kind = V_STR;
        C->Str = Dup(in[0] == '\'' ? in + 1 : in);
        return;
    }
    EVAL *E = ExAllocatePoolWithTag(NonPagedPool, sizeof(EVAL), 'lavE');
    if (!E) { C->Kind = V_ERR; C->Err = E_NUM; return; }
    E->s = in + 1;
    E->Row = C->Row;
    E->Col = C->Col;
    E->Used = 0;
    VALUE v = Expr(E);
    Skip(E);
    if (*E->s && v.T != V_ERR) v = Err(E_VALUE);           /* something left over: a typo */
    C->Kind = v.T;
    C->Num = v.N;
    C->Err = v.Err;
    if (v.T == V_STR) C->Str = Dup(v.S);
    if (v.T == V_NUM && (v.N != v.N || v.N > 1e300 || v.N < -1e300)) { C->Kind = V_ERR; C->Err = E_NUM; }
    ExFreePool(E);
}

VALUE CellValue(ULONG Row, ULONG Col)
{
    CELL *c = CellGet(Row, Col);
    VALUE v = { V_EMPTY, 0, 0, NULL };
    if (!c || !c->Input) return v;
    if (c->Gen != Gen) {
        static ULONG depth;
        if (c->Busy) return Err(E_CIRC);                    /* it refers back to itself */
        if (depth > 160) return Err(E_NUM);                 /* too long a chain to follow here */
        c->Busy = TRUE;
        depth++;
        Compute(c);
        depth--;
        c->Busy = FALSE;
        c->Gen = Gen;
    }
    v.T = c->Kind;
    v.N = c->Num;
    v.Err = c->Err;
    v.S = c->Str ? c->Str : "";
    return v;
}

/* top to bottom, left to right: what a cell needs is usually above or left of it, so chains stay short */
VOID Recalculate(VOID)
{
    Gen++;
    static USHORT order[ARRAYSIZE(Cells)];
    ULONG n = 0;
    for (ULONG i = 0; i < CellUsed; i++) if (Cells[i].Input) order[n++] = (USHORT)i;
    /* shell sort by (row, column) */
    for (ULONG gap = n / 2; gap; gap /= 2)
        for (ULONG i = gap; i < n; i++) {
            USHORT t = order[i];
            ULONG key = (ULONG)Cells[t].Row << 8 | Cells[t].Col;
            ULONG j = i;
            while (j >= gap && ((ULONG)Cells[order[j - gap]].Row << 8 | Cells[order[j - gap]].Col) > key) { order[j] = order[j - gap]; j -= gap; }
            order[j] = t;
        }
    for (ULONG i = 0; i < n; i++) CellValue(Cells[order[i]].Row, Cells[order[i]].Col);
}

VOID FormatValue(CELL *C, PCHAR Out, ULONG Size)
{
    static const PCSTR errs[] = { "", "#DIV/0!", "#VALUE!", "#REF!", "#NAME?", "#CIRC!", "#NUM!", "#N/A" };
    Out[0] = 0;
    switch (C->Kind) {
    case V_NUM: FormatNumber(C->Num, C->Fmt, Out, Size); break;
    case V_STR: strncpy(Out, C->Str ? C->Str : "", Size - 1); Out[Size - 1] = 0; break;
    case V_BOOL: strcpy(Out, C->Num ? "TRUE" : "FALSE"); break;
    case V_ERR: strcpy(Out, errs[C->Err < ARRAYSIZE(errs) ? C->Err : 2]); break;
    }
}
