/*
 * weblayout.c - Apex Thundershock's layout and painting. A styled document
 * becomes a flat list of things to draw (DITEMs) in page coordinates:
 * blocks with their backgrounds and borders, lines of words, pictures, form
 * controls, list bullets and tables. Floats push the lines beside them aside;
 * tables size their columns from what's in them, the way browsers of old did.
 *
 * Runs on the desktop thread (it loads the page fonts as they're needed).
 */
#include "web.h"

/* ------------------------------------------------------------ fonts */
static const UCHAR Sizes[] = { 10, 12, 13, 14, 16, 18, 20, 24, 32, 40, 48, 64 };
static PAPXFONT FontCache[3][4][ARRAYSIZE(Sizes)];
static BOOLEAN FontTried[3][4][ARRAYSIZE(Sizes)];

PAPXFONT WebFont(UCHAR Family, BOOLEAN Bold, BOOLEAN Italic, LONG Size)
{
    if (Family > FF_MONO) Family = FF_SANS;
    ULONG si = 0;
    LONG best = 1000;
    for (ULONG i = 0; i < ARRAYSIZE(Sizes); i++) {
        LONG d = Size - Sizes[i];
        if (d < 0) d = -d;
        if (d < best || (d == best && Sizes[i] < Size)) { best = d; si = i; }
    }
    if (Family == FF_MONO) { Italic = FALSE; if (Sizes[si] > 16) si = 4; }
    ULONG st = (Bold ? 1 : 0) + (Italic ? 2 : 0);
    if (!FontTried[Family][st][si]) {
        FontTried[Family][st][si] = TRUE;
        static const WCHAR fam[3] = { L'S', L'F', L'M' }, sty[4] = { L'R', L'B', L'I', L'X' };
        WCHAR path[64];
        wcscpy(path, L"\\SystemRoot\\FONTS\\HTML\\");
        ULONG n = (ULONG)wcslen(path);
        path[n++] = fam[Family];
        path[n++] = sty[st];
        if (Sizes[si] >= 10) path[n++] = (WCHAR)(L'0' + Sizes[si] / 10);
        path[n++] = (WCHAR)(L'0' + Sizes[si] % 10);
        path[n] = 0;
        wcscat(path, L".FNT");
        FontCache[Family][st][si] = FontLoadFile(path);
    }
    PAPXFONT f = FontCache[Family][st][si];
    if (!f && st) return WebFont(Family, FALSE, FALSE, Size);
    if (!f && Family != FF_SANS) return WebFont(FF_SANS, Bold, Italic, Size);
    return f ? f : Apxw.FontUi;
}

static PAPXFONT FontOf(WSTYLE *St) { return WebFont(St->Family, St->Bold, St->Italic, St->FontSize); }

/* ------------------------------------------------------------ the context */
typedef struct { LONG X0, X1, Top, Bottom; UCHAR Side; } WFLOAT;
#define MAX_FLOATS 64

typedef struct {
    WDOC *D;
    WLAYOUT *L;
    WFLOAT Floats[MAX_FLOATS];
    ULONG FloatCount, FloatBase;
    int Depth;
    WNODE *Link;                /* the <a> we're inside */
    WNODE *Elem;                /* the element whose content this is (for scripts' events) */
    ULONG Back;                 /* an inline background we're inside */
    LONG LastBg;                /* LayoutBlock: the index of its background item, or -1 */
    LONG ForceW;                /* a flex item that is a form control: the width flex gave it (Milestone 31) */
    LONG Escape;                /* LayoutBlock: a bottom margin that collapses through it */
    struct { WNODE *N; LONG X, Y; } Abs[256], Fixed[64];   /* positioned boxes waiting for their containing block */
    ULONG AbsCount, FixedCount;
    LONG ViewW, ViewH;
} LCTX;

typedef struct {
    LONG Left, Right;           /* the content box */
    LONG Y;
    LONG Margin;                /* a bottom margin waiting to collapse with the next one */
    UCHAR Align;
    BOOLEAN Open;               /* a line is being filled */
    ULONG First;                /* its first item */
    LONG X0, X1, X, Top, Asc, Desc;
    BOOLEAN Space;              /* a collapsible space before the next word */
    LONG Indent;                /* inline padding to add before the next thing */
    WNODE *Defer[8];            /* floats met mid-line: placed after it */
    ULONG DeferCount;
} FLOW;

static LONG LayoutBlock(LCTX *C, WNODE *n, LONG x, LONG y, LONG w);
static VOID FlowNode(LCTX *C, FLOW *F, WNODE *n);
static VOID Measure(LCTX *C, WNODE *n, LONG *Min, LONG *Max, LONG Avail);

static LONG ItemAdd(LCTX *C, UCHAR Kind)
{
    WLAYOUT *L = C->L;
    if (L->Count == L->Cap) {
        ULONG cap = L->Cap ? L->Cap * 2 : 1024;
        if (cap > 400000) return -1;
        DITEM *n = ExAllocatePoolWithTag(NonPagedPool, cap * sizeof(DITEM), 'tyLW');
        if (!n) return -1;
        if (L->Items) { memcpy(n, L->Items, L->Count * sizeof(DITEM)); ExFreePool(L->Items); }
        L->Items = n;
        L->Cap = cap;
    }
    DITEM *i = &L->Items[L->Count];
    memset(i, 0, sizeof(*i));
    i->Kind = Kind;
    i->Link = C->Link;
    i->Elem = C->Elem;
    return (LONG)L->Count++;
}

static VOID Shift(LCTX *C, ULONG From, LONG Dx, LONG Dy)
{
    for (ULONG i = From; i < C->L->Count; i++) { C->L->Items[i].X += Dx; C->L->Items[i].Y += Dy; }
}

static LONG Res(WLEN l, LONG Base) { return l.U == U_PX ? l.V : l.U == U_PCT ? Base * l.V / 100 + l.Px : 0; }

static BOOLEAN Visible(WNODE *n)
{
    if (n->Type == N_TEXT) return TRUE;
    return n->Style && n->Style->Display != D_NONE && n->Style->Hidden != 1;
}

static BOOLEAN BlockLevel(WSTYLE *St)
{
    switch (St->Display) {
    case D_BLOCK: case D_LIST_ITEM: case D_TABLE: case D_ROW: case D_CELL: case D_ROW_GROUP: case D_CAPTION: return TRUE;
    }
    return FALSE;
}

static BOOLEAN Replaced(WNODE *n)
{
    return n->Type == N_ELEMENT && (n->Tag == TAG_IMG || n->Tag == TAG_INPUT || n->Tag == TAG_BUTTON || n->Tag == TAG_SELECT ||
                                    n->Tag == TAG_TEXTAREA || n->Tag == TAG_SVG);
}

/* ------------------------------------------------------------ floats */
static VOID Avail(LCTX *C, LONG Y, LONG H, LONG *L, LONG *R)
{
    for (ULONG i = C->FloatBase; i < C->FloatCount; i++) {
        WFLOAT *f = &C->Floats[i];
        if (f->Bottom <= Y || f->Top >= Y + MAX(H, 1)) continue;
        if (f->Side == 1) *L = MAX(*L, f->X1);
        else *R = MIN(*R, f->X0);
    }
}

static LONG NextFloatBottom(LCTX *C, LONG Y)
{
    LONG b = -1;
    for (ULONG i = C->FloatBase; i < C->FloatCount; i++)
        if (C->Floats[i].Bottom > Y && (b < 0 || C->Floats[i].Bottom < b)) b = C->Floats[i].Bottom;
    return b;
}

static LONG FloatsBottom(LCTX *C, UCHAR Sides)
{
    LONG b = 0;
    for (ULONG i = C->FloatBase; i < C->FloatCount; i++)
        if (C->Floats[i].Side & Sides) b = MAX(b, C->Floats[i].Bottom);
    return b;
}

/* ------------------------------------------------------------ text helpers */
static LONG SpaceWidth(PAPXFONT f) { LONG w = FontMeasureN(f, " ", 1); return w > 0 ? w : 4; }

static VOID LineMetrics(PAPXFONT f, WSTYLE *St, LONG *Asc, LONG *Desc)
{
    LONG fh = f->Ascent + f->Descent;
    LONG lh = St->LineHeight ? St->LineHeight : MAX(f->LineHeight, fh);
    if (lh < fh / 2) lh = fh;
    *Asc = f->Ascent + (lh - fh) / 2;
    *Desc = lh - *Asc;
}

static PCSTR Transform(LCTX *C, PCSTR T, ULONG Len, UCHAR How)
{
    PCHAR o = WebAlloc(&C->D->Arena, Len + 1);
    if (!o) return T;
    BOOLEAN start = TRUE;
    for (ULONG i = 0; i < Len; i++) {
        CHAR c = T[i];
        if (How == 1 || (How == 3 && start)) c = (CHAR)toupper((UCHAR)c);
        else if (How == 2) c = (CHAR)tolower((UCHAR)c);
        start = isspace((UCHAR)T[i]) || T[i] == '-';
        o[i] = c;
    }
    return o;
}

/* ------------------------------------------------------------ lines */
static VOID PlaceFloat(LCTX *C, FLOW *F, WNODE *n);

static VOID OpenLine(LCTX *C, FLOW *F, LONG H)
{
    if (F->Open) return;
    F->Y += F->Margin;
    F->Margin = 0;
    F->Top = F->Y;
    for (int tries = 0; tries < 30; tries++) {
        LONG l = F->Left, r = F->Right;
        Avail(C, F->Top, H, &l, &r);
        F->X0 = l;
        F->X1 = r;
        if (r - l >= MIN(60, F->Right - F->Left) || (l == F->Left && r == F->Right)) break;
        LONG nb = NextFloatBottom(C, F->Top);
        if (nb < 0) break;
        F->Top = nb;
    }
    F->X = F->X0 + F->Indent;
    F->Indent = 0;
    F->First = C->L->Count;
    F->Asc = F->Desc = 0;
    F->Open = TRUE;
    F->Space = FALSE;
}

static VOID EndLine(LCTX *C, FLOW *F)
{
    if (!F->Open) return;
    F->Open = FALSE;
    F->Space = FALSE;
    if (F->First == C->L->Count && !F->Asc && !F->Desc) {
        F->Y = MAX(F->Y, F->Top);
    } else {
        LONG dx = 0, free = F->X1 - F->X;
        if (free > 0 && F->Align == TA_CENTER) dx = free / 2;
        else if (free > 0 && F->Align == TA_RIGHT) dx = free;
        Shift(C, F->First, dx, F->Top + F->Asc);
        F->Y = F->Top + F->Asc + F->Desc;
    }
    /* floats that came up mid-line */
    ULONG n = F->DeferCount;
    F->DeferCount = 0;
    for (ULONG i = 0; i < n; i++) PlaceFloat(C, F, F->Defer[i]);
}

/* make room for a W-wide thing on the current line; returns its x */
static LONG BeginAtom(LCTX *C, FLOW *F, LONG W, LONG H, BOOLEAN NoWrap, LONG SpaceW)
{
    if (!F->Open) OpenLine(C, F, H);
    LONG sp = F->Space && F->X > F->X0 ? SpaceW : 0;
    if (!NoWrap && F->X + sp + W > F->X1 && F->X > F->X0) {
        EndLine(C, F);
        OpenLine(C, F, H);
        sp = 0;
    }
    F->X += sp;
    F->Space = FALSE;
    return F->X;
}

static VOID EndAtom(FLOW *F, LONG W, LONG Asc, LONG Desc)
{
    F->X += W;
    F->Asc = MAX(F->Asc, Asc);
    F->Desc = MAX(F->Desc, Desc);
}

static VOID ForceBreak(LCTX *C, FLOW *F, WSTYLE *St)
{
    PAPXFONT f = FontOf(St);
    LONG a, d;
    LineMetrics(f, St, &a, &d);
    if (!F->Open) OpenLine(C, F, a + d);
    F->Asc = MAX(F->Asc, a);
    F->Desc = MAX(F->Desc, d);
    EndLine(C, F);
}

/* one word (or a run of preformatted text) */
static VOID Word(LCTX *C, FLOW *F, PCSTR T, ULONG Len, PAPXFONT f, WSTYLE *St, BOOLEAN NoWrap)
{
    LONG a, d;
    LineMetrics(f, St, &a, &d);
    LONG w = FontMeasureN(f, T, Len);
    /* a word wider than the whole line (a long address): break it into pieces that fit */
    if (!NoWrap && w > F->Right - F->Left && Len > 1) {
        LONG room = F->Right - F->Left;
        ULONG i = 0;
        while (i < Len) {
            ULONG j = i, last = i;
            while (j < Len) {
                ULONG k = j + 1;
                while (k < Len && ((UCHAR)T[k] & 0xC0) == 0x80) k++;
                if (j > i && FontMeasureN(f, T + i, k - i) > room) break;
                j = k;
                last = j;
            }
            if (last == i) last = MIN(i + 1, Len);
            Word(C, F, T + i, last - i, f, St, TRUE);
            if (last < Len) EndLine(C, F);
            i = last;
        }
        return;
    }
    BOOLEAN spaced = F->Space && F->Open && F->X > F->X0;
    LONG x = BeginAtom(C, F, w, a + d, NoWrap, SpaceWidth(f));
    LONG gap = spaced && F->Open && F->First < C->L->Count ? MIN(SpaceWidth(f), 255) : 0;
    if (GetA(C->Back)) {
        LONG r = ItemAdd(C, DI_RECT);
        if (r >= 0) {
            DITEM *it = &C->L->Items[r];
            it->X = x; it->Y = -a; it->W = w + (F->Space ? 0 : 0); it->H = a + d;
            it->Back = C->Back;
        }
    }
    LONG i = ItemAdd(C, DI_TEXT);
    if (i >= 0) {
        DITEM *it = &C->L->Items[i];
        it->X = x; it->Y = 0; it->W = w; it->H = a + d;
        it->Font = f;
        it->Text = T;
        it->Len = Len;
        it->Color = St->Color;
        it->Underline = St->Underline;
        it->Strike = St->Strike;
        /* a space before it, on the same line: underlines run under it too */
        if (gap && i > 0) {
            DITEM *pv = &C->L->Items[i - 1];
            if (pv->Kind == DI_TEXT && pv->Link == it->Link && pv->Underline == it->Underline) it->Style = (UCHAR)gap;
        }
    }
    EndAtom(F, w, a, d);
}

static VOID FlowText(LCTX *C, FLOW *F, WNODE *t)
{
    WNODE *p = t->Parent;
    WSTYLE *St = p ? p->Style : NULL;
    if (!St) return;
    PAPXFONT f = FontOf(St);
    PCSTR s = t->Text;
    ULONG n = t->TextLen;
    if (St->Transform) s = Transform(C, s, n, St->Transform);
    if (St->WhiteSpace == WS_PRE || St->WhiteSpace == WS_PRE_WRAP) {
        BOOLEAN wrap = St->WhiteSpace == WS_PRE_WRAP;
        ULONG i = 0;
        while (i < n) {
            ULONG j = i;
            while (j < n && s[j] != '\n' && s[j] != '\r' && (!wrap || s[j] != ' ')) j++;
            if (j > i) {
                /* tabs: as spaces */
                BOOLEAN tab = FALSE;
                for (ULONG k = i; k < j; k++) if (s[k] == '\t') tab = TRUE;
                if (tab) {
                    PCHAR o = WebAlloc(&C->D->Arena, (j - i) * 8 + 1);
                    if (o) {
                        ULONG m = 0;
                        for (ULONG k = i; k < j; k++) {
                            if (s[k] == '\t') { do o[m++] = ' '; while (m % 8); } else o[m++] = s[k];
                        }
                        Word(C, F, o, m, f, St, !wrap);
                    }
                } else Word(C, F, s + i, j - i, f, St, !wrap);
            }
            if (j < n && s[j] == ' ') {                 /* pre-wrap: a space, kept */
                if (F->Open) F->X += SpaceWidth(f);
                i = j + 1;
                continue;
            }
            if (j < n) {
                if (s[j] == '\r' && j + 1 < n && s[j + 1] == '\n') j++;
                ForceBreak(C, F, St);
            }
            i = j + 1;
        }
        return;
    }
    BOOLEAN nowrap = St->WhiteSpace == WS_NOWRAP;
    ULONG i = 0;
    while (i < n) {
        if (isspace((UCHAR)s[i])) {
            if (F->Open && F->X > F->X0) F->Space = TRUE;
            i++;
            continue;
        }
        ULONG j = i;
        while (j < n && !isspace((UCHAR)s[j])) j++;
        /* nowrap text: the spaces belong to the run */
        if (nowrap) {
            ULONG k = j;
            while (k < n) {
                ULONG m = k;
                while (m < n && isspace((UCHAR)s[m])) m++;
                if (m == n) break;
                ULONG e = m;
                while (e < n && !isspace((UCHAR)s[e])) e++;
                if (m - k > 1) break;               /* keep it simple: single spaces only */
                k = e;
            }
            j = k;
        }
        Word(C, F, s + i, j - i, f, St, FALSE);
        i = j;
    }
}

/* ------------------------------------------------------------ pictures and form controls */
static VOID ImgSize(LCTX *C, WNODE *n, LONG Avail, LONG *W, LONG *H)
{
    WSTYLE *St = n->Style;
    WIMG *im = n->Img;
    LONG nw = 0, nh = 0;
    if (im && im->State == IMG_READY && im->Width > 0) { nw = im->Width; nh = im->Height; }
    LONG w = St->Width.U != U_AUTO ? Res(St->Width, Avail) : 0;
    LONG h = St->Height.U == U_PX ? St->Height.V : 0;
    if (w && !h) h = nw ? w * nh / nw : 0;
    else if (h && !w) w = nh ? h * nw / nh : 0;
    else if (!w && !h) { w = nw; h = nh; }
    if (w && !h) h = w;                              /* still loading: a square guess */
    if (h && !w) w = h;
    if (St->MaxWidth.U != U_AUTO) {
        LONG mw = Res(St->MaxWidth, Avail);
        if (mw > 0 && w > mw) { h = h * mw / w; w = mw; }
    }
    if (w > Avail && Avail > 32 && St->Width.U != U_PX) { h = h * Avail / w; w = Avail; }
    *W = CLAMP(w, 0, 4000);
    *H = CLAMP(h, 0, 4000);
    UNREFERENCED_PARAMETER(C);
}

static PCSTR InputType(WNODE *n)
{
    PCSTR t = WebAttr(n, "type");
    return t ? t : "text";
}

/* the text inside an element, spaces collapsed */
static PCSTR TextContent(LCTX *C, WNODE *n, ULONG Max)
{
    PCHAR o = WebAlloc(&C->D->Arena, Max + 1);
    if (!o) return "";
    ULONG k = 0;
    BOOLEAN sp = TRUE;
    WNODE *stack[32];
    int top = 0;
    WNODE *c = n->First;
    while (c && k < Max) {
        if (c->Type == N_TEXT) {
            for (ULONG i = 0; i < c->TextLen && k < Max; i++) {
                if (isspace((UCHAR)c->Text[i])) { if (!sp) { o[k++] = ' '; sp = TRUE; } }
                else { o[k++] = c->Text[i]; sp = FALSE; }
            }
        } else if (c->First && top < 32 && c->Tag != TAG_SCRIPT && c->Tag != TAG_STYLE) {
            stack[top++] = c;
            c = c->First;
            continue;
        }
        while (!c->Next && top) c = stack[--top];
        c = c->Next;
    }
    while (k && o[k - 1] == ' ') k--;
    o[k] = 0;
    return o;
}

static WNODE *SelectedOption(WNODE *sel)
{
    WNODE *first = NULL, *chosen = NULL;
    WNODE *stack[8];
    int top = 0;
    for (WNODE *c = sel->First; c;) {
        if (c->Type == N_ELEMENT && c->Tag == TAG_OPTION) {
            if (!first) first = c;
            if (c->Checked || (!chosen && WebAttr(c, "selected"))) chosen = c;
            if (c->Checked) break;
        } else if (c->Type == N_ELEMENT && c->First && top < 8) { stack[top++] = c; c = c->First; continue; }
        while (!c->Next && top) c = stack[--top];
        c = c->Next;
    }
    return chosen ? chosen : first;
}

/* a replaced element at (x, y) top left; returns its height, its width in *W */
static LONG EmitReplaced(LCTX *C, WNODE *n, LONG x, LONG y, LONG Avail, LONG *W, BOOLEAN Emit)
{
    WSTYLE *St = n->Style;
    LONG w = 0, h = 0;
    UCHAR kind = DI_INPUT, style = 0;
    PCSTR text = NULL;
    PAPXFONT f = n->Tag == TAG_IMG ? WebFont(FF_SANS, FALSE, FALSE, 13) : FontOf(St);
    if (n->Tag == TAG_IMG || n->Tag == TAG_SVG || (n->Tag == TAG_INPUT && !_stricmp(InputType(n), "image"))) {
        ImgSize(C, n, Avail, &w, &h);
        if (!w || !h) {
            /* nothing to show yet: the alt text if the picture failed */
            if (n->Img && n->Img->State == IMG_FAILED) {
                PCSTR alt = WebAttr(n, "alt");
                if (alt && *alt) {
                    PAPXFONT af = FontOf(St);
                    w = MIN(FontMeasure(af, alt) + 4, Avail);
                    h = af->LineHeight;
                    kind = DI_TEXT;
                    text = alt;
                    f = af;
                    goto emit;
                }
            }
            *W = 0;
            return 0;
        }
        kind = DI_IMAGE;
    } else if (n->Tag == TAG_INPUT) {
        PCSTR t = InputType(n);
        if (!_stricmp(t, "checkbox") || !_stricmp(t, "radio")) { w = 13; h = 13; kind = DI_CHECK; style = t[0] == 'r' || t[0] == 'R'; }
        else if (!_stricmp(t, "submit") || !_stricmp(t, "button") || !_stricmp(t, "reset")) {
            text = WebAttr(n, "value");
            if (!text) text = !_stricmp(t, "reset") ? "Reset" : "Submit";
            w = FontMeasure(f, text) + 20;
            h = 24;
            kind = DI_BUTTON;
        } else if (!_stricmp(t, "file")) { text = "Browse..."; w = 90; h = 24; kind = DI_BUTTON; }
        else {
            PCSTR sz = WebAttr(n, "size");
            LONG cols = 20;
            if (sz) { cols = 0; while (isdigit((UCHAR)*sz)) cols = cols * 10 + (*sz++ - '0'); if (cols < 1) cols = 20; }
            w = St->Width.U != U_AUTO ? Res(St->Width, Avail) : cols * 7 + 10;
            h = 24;
            kind = DI_INPUT;
        }
    } else if (n->Tag == TAG_BUTTON) {
        text = TextContent(C, n, 80);
        /* an icon button (its picture is a background or an <svg>): empty, sized by its own CSS - never "Submit" (Milestone 33) */
        w = *text ? FontMeasure(f, text) + 20 : 28;
        h = 24;
        kind = DI_BUTTON;
    } else if (n->Tag == TAG_SELECT) {
        WNODE *o = SelectedOption(n);
        text = o ? TextContent(C, o, 80) : "";
        LONG mw = 40;
        for (WNODE *c = n->First; c; c = c->Next)
            if (c->Type == N_ELEMENT && c->Tag == TAG_OPTION) mw = MAX(mw, FontMeasure(f, TextContent(C, c, 80)));
        w = MIN(mw + 30, 300);
        h = 24;
        kind = DI_BUTTON;
        style = 1;
    } else if (n->Tag == TAG_TEXTAREA) {
        PCSTR v = WebAttr(n, "cols"), r = WebAttr(n, "rows");
        LONG cols = 30, rows = 3;
        if (v) { cols = 0; while (isdigit((UCHAR)*v)) cols = cols * 10 + (*v++ - '0'); }
        if (r) { rows = 0; while (isdigit((UCHAR)*r)) rows = rows * 10 + (*r++ - '0'); }
        w = St->Width.U != U_AUTO ? Res(St->Width, Avail) : CLAMP(cols, 5, 120) * 7 + 10;
        h = St->Height.U == U_PX ? St->Height.V : CLAMP(rows, 1, 40) * 16 + 8;
        kind = DI_INPUT;
        style = 1;
    }
    if (kind == DI_BUTTON || kind == DI_INPUT) {
        /* padding and borders count (Milestone 31) */
        LONG ph = Res(St->Padding[1], Avail) + Res(St->Padding[3], Avail) + St->Border[1] + St->Border[3];
        LONG pv = Res(St->Padding[0], Avail) + Res(St->Padding[2], Avail) + St->Border[0] + St->Border[2];
        if (kind == DI_BUTTON && text && ph > 0) w = (*text ? FontMeasure(f, text) : 16) + MAX(ph, 8) + (style ? 22 : 0);
        if (n->Tag != TAG_TEXTAREA && pv > 0) h = MAX(h, f->LineHeight + pv);
        if (St->Width.U != U_AUTO) w = Res(St->Width, Avail) + (St->BorderBox ? 0 : ph);
    } else if (St->Width.U != U_AUTO && kind != DI_IMAGE && kind != DI_CHECK) w = Res(St->Width, Avail);
    if (St->Height.U == U_PX && kind != DI_IMAGE && kind != DI_CHECK && n->Tag != TAG_TEXTAREA) h = MAX(St->Height.V, 16);
    if (C->ForceW > 0 && kind != DI_IMAGE && kind != DI_CHECK) w = C->ForceW;
    C->ForceW = 0;
    w = CLAMP(w, 1, MAX(Avail, 13));
emit:
    if (Emit) {
        LONG i = ItemAdd(C, kind);
        if (i >= 0) {
            DITEM *it = &C->L->Items[i];
            it->X = x; it->Y = y; it->W = w; it->H = h;
            it->Node = n;
            it->Style = style;
            it->Font = f;
            it->Text = text;
            it->Len = text ? (ULONG)strlen(text) : 0;
            it->Color = St->Color;
            if (kind == DI_TEXT) { it->Y = y + f->Ascent; it->Color = RGB(110, 110, 110); }
            if ((kind == DI_BUTTON || kind == DI_INPUT) && (GetA(St->Background) || St->Grad || St->Radius)) {
                it->Styled = TRUE;
                it->Back = St->Background;
                it->Grad = St->Grad;
                it->Radius = St->Radius;
                it->EdgeW = St->Border[0];
                it->Edge = St->BorderColor;
                it->Shadow = St->Shadow; it->ShadowX = St->ShadowX; it->ShadowY = St->ShadowY; it->ShadowBlur = St->ShadowBlur;
            }
        }
    }
    *W = w;
    return h;
}

/* ------------------------------------------------------------ measuring (for tables and shrink-to-fit) */
typedef struct { LONG Min, Max, Line; } MEAS;

static VOID MeasureInto(LCTX *C, WNODE *n, MEAS *M, LONG Avail, int Depth);
static VOID MeasureFlexRow(LCTX *C, WNODE *n, MEAS *M, LONG Avail, int Depth);
static VOID MeasureGrid(LCTX *C, WNODE *n, MEAS *M, LONG Avail, int Depth);

static VOID MeasureChildren(LCTX *C, WNODE *n, MEAS *M, LONG Avail, int Depth)
{
    for (WNODE *c = n->First; c; c = c->Next) MeasureInto(C, c, M, Avail, Depth);
}

static LONG Extras(WSTYLE *St, LONG Base)
{
    return Res(St->Margin[1], Base) + Res(St->Margin[3], Base) + Res(St->Padding[1], Base) + Res(St->Padding[3], Base) +
           St->Border[1] + St->Border[3];
}

static VOID TableMeasure(LCTX *C, WNODE *t, LONG Avail, LONG *Min, LONG *Max);

static VOID MeasureInto(LCTX *C, WNODE *n, MEAS *M, LONG Avail, int Depth)
{
    if (Depth > 110) return;
    if (n->Type == N_TEXT) {
        WSTYLE *St = n->Parent ? n->Parent->Style : NULL;
        if (!St) return;
        PAPXFONT f = FontOf(St);
        LONG sw = SpaceWidth(f);
        PCSTR s = n->Text;
        ULONG len = n->TextLen;
        BOOLEAN pre = St->WhiteSpace == WS_PRE, nowrap = St->WhiteSpace == WS_NOWRAP || pre;
        ULONG i = 0;
        LONG run = 0;
        while (i < len) {
            if (pre && (s[i] == '\n')) { M->Max = MAX(M->Max, M->Line); M->Min = MAX(M->Min, run); M->Line = 0; run = 0; i++; continue; }
            if (isspace((UCHAR)s[i])) {
                if (M->Line) M->Line += sw;
                if (nowrap) run += sw; else run = 0;
                i++;
                continue;
            }
            ULONG j = i;
            while (j < len && !isspace((UCHAR)s[j])) j++;
            LONG w = FontMeasureN(f, s + i, j - i);
            M->Line += w;
            run += w;
            M->Min = MAX(M->Min, MIN(run, 600));
            i = j;
        }
        return;
    }
    WSTYLE *St = n->Style;
    if (!St || St->Display == D_NONE || St->Hidden == 1) return;
    if (St->Position == POS_ABSOLUTE || St->Position == POS_FIXED) return;          /* out of the flow */
    if (n->Tag == TAG_BR) { M->Max = MAX(M->Max, M->Line); M->Line = 0; return; }
    if (Replaced(n)) {
        LONG w;
        EmitReplaced(C, n, 0, 0, Avail, &w, FALSE);
        w += Res(St->Margin[1], Avail) + Res(St->Margin[3], Avail);
        M->Line += w;
        M->Min = MAX(M->Min, w);
        return;
    }
    LONG ex = Extras(St, Avail);
    if (St->Display == D_TABLE) {
        LONG mn, mx;
        TableMeasure(C, n, Avail, &mn, &mx);
        mn += Res(St->Margin[1], Avail) + Res(St->Margin[3], Avail);
        mx += Res(St->Margin[1], Avail) + Res(St->Margin[3], Avail);
        M->Max = MAX(M->Max, M->Line);
        M->Line = 0;
        M->Min = MAX(M->Min, mn);
        M->Max = MAX(M->Max, mx);
        return;
    }
    if (St->Display == D_INLINE) {
        M->Line += ex;
        MeasureChildren(C, n, M, Avail, Depth + 1);
        return;
    }
    /* a box: blocks and inline-blocks */
    MEAS s = { 0, 0, 0 };
    LONG inner = St->BorderBox ? Res(St->Padding[1], Avail) + Res(St->Padding[3], Avail) + St->Border[1] + St->Border[3] : 0;
    if (St->Width.U == U_PX) s.Min = s.Max = MAX(St->Width.V - inner, 0);
    else {
        if (St->Inner == IN_FLEX && St->FlexDir < 2) MeasureFlexRow(C, n, &s, Avail, Depth + 1);
        else if (St->Inner == IN_GRID) MeasureGrid(C, n, &s, Avail, Depth + 1);
        else MeasureChildren(C, n, &s, Avail, Depth + 1);
        s.Max = MAX(s.Max, s.Line);
        if (St->MaxWidth.U == U_PX) { s.Max = MIN(s.Max, St->MaxWidth.V - inner); s.Min = MIN(s.Min, St->MaxWidth.V - inner); }
    }
    s.Min += ex;
    s.Max += ex;
    if (St->Display == D_INLINE_BLOCK && !St->Float) {
        M->Line += s.Max;
        M->Min = MAX(M->Min, s.Min);
    } else {
        M->Max = MAX(M->Max, M->Line);
        M->Line = 0;
        M->Min = MAX(M->Min, s.Min);
        M->Max = MAX(M->Max, s.Max);
    }
}

/* min-content and max-content width of an element's box (with its padding and borders, not margins) */
static VOID Measure(LCTX *C, WNODE *n, LONG *Min, LONG *Max, LONG Avail)
{
    WSTYLE *St = n->Style;
    if (Replaced(n)) { LONG w; EmitReplaced(C, n, 0, 0, Avail, &w, FALSE); *Min = *Max = w; return; }
    if (St->Display == D_TABLE) { TableMeasure(C, n, Avail, Min, Max); return; }
    MEAS m = { 0, 0, 0 };
    if (St->Width.U == U_PX) {
        LONG bp = Res(St->Padding[1], Avail) + Res(St->Padding[3], Avail) + St->Border[1] + St->Border[3];
        *Min = *Max = St->BorderBox ? MAX(St->Width.V, bp) : St->Width.V + bp;
        return;
    }
    if (St->Inner == IN_FLEX && St->FlexDir < 2) MeasureFlexRow(C, n, &m, Avail, C->Depth);
    else if (St->Inner == IN_GRID) MeasureGrid(C, n, &m, Avail, C->Depth);
    else MeasureChildren(C, n, &m, Avail, C->Depth);
    m.Max = MAX(m.Max, m.Line);
    LONG ex = Res(St->Padding[1], Avail) + Res(St->Padding[3], Avail) + St->Border[1] + St->Border[3];
    *Min = m.Min + ex;
    *Max = m.Max + ex;
}

/* ------------------------------------------------------------ tables */
#define MAX_COLS 64
#define MAX_TROWS 2000
typedef struct {
    WNODE **Rows;
    ULONG RowCount;
    WNODE *Caption;
    ULONG Cols;
    LONG Min[MAX_COLS], Max[MAX_COLS], Pct[MAX_COLS], Fix[MAX_COLS], Width[MAX_COLS];
    LONG Spacing, Border;
} TGRID;

static BOOLEAN IsRow(WNODE *n) { return n->Type == N_ELEMENT && n->Style && (n->Style->Display == D_ROW || n->Tag == TAG_TR); }
static BOOLEAN IsCell(WNODE *n) { return n->Type == N_ELEMENT && n->Style && n->Style->Display != D_NONE && (n->Style->Display == D_CELL || n->Tag == TAG_TD || n->Tag == TAG_TH); }

static VOID FindRows(TGRID *G, WNODE *n, int Depth)
{
    for (WNODE *c = n->First; c && G->RowCount < MAX_TROWS; c = c->Next) {
        if (c->Type != N_ELEMENT || !Visible(c)) continue;
        if (IsRow(c)) G->Rows[G->RowCount++] = c;
        else if (c->Tag == TAG_CAPTION || c->Style->Display == D_CAPTION) { if (!G->Caption) G->Caption = c; }
        else if (c->Tag != TAG_TABLE && Depth < 3) FindRows(G, c, Depth + 1);
    }
}

/* the cells of a row, in order (looking through stray wrappers like <form>) */
static ULONG RowCells(WNODE *Row, WNODE **Out, ULONG Max)
{
    ULONG n = 0;
    for (WNODE *c = Row->First; c && n < Max; c = c->Next) {
        if (c->Type != N_ELEMENT) continue;
        if (IsCell(c)) Out[n++] = c;
        else if (Visible(c) && c->Tag != TAG_TABLE)
            for (WNODE *d = c->First; d && n < Max; d = d->Next) if (IsCell(d)) Out[n++] = d;
    }
    return n;
}

static LONG Span(WNODE *Cell)
{
    PCSTR s = WebAttr(Cell, "colspan");
    LONG v = 0;
    if (s) while (isdigit((UCHAR)*s)) v = v * 10 + (*s++ - '0');
    return CLAMP(v, 1, MAX_COLS);
}

static TGRID *BuildGrid(LCTX *C, WNODE *t, LONG Avail)
{
    TGRID *G = ExAllocatePoolZero(NonPagedPool, sizeof(TGRID), 'drGW');
    if (!G) return NULL;
    G->Rows = ExAllocatePoolWithTag(NonPagedPool, sizeof(WNODE *) * MAX_TROWS, 'drGW');
    if (!G->Rows) { ExFreePool(G); return NULL; }
    FindRows(G, t, 0);
    PCSTR sp = WebAttr(t, "cellspacing");
    G->Spacing = 2;
    if (sp) { G->Spacing = 0; while (isdigit((UCHAR)*sp)) G->Spacing = G->Spacing * 10 + (*sp++ - '0'); G->Spacing = MIN(G->Spacing, 30); }
    G->Border = t->Style->Border[0];
    if (t->Style->Collapse && !WebAttr(t, "cellspacing")) G->Spacing = 0;
    WNODE *cells[MAX_COLS];
    for (int pass = 0; pass < 2; pass++) {         /* single cells first, then the ones that span */
        for (ULONG r = 0; r < G->RowCount; r++) {
            ULONG nc = RowCells(G->Rows[r], cells, MAX_COLS);
            ULONG col = 0;
            for (ULONG k = 0; k < nc && col < MAX_COLS; k++) {
                LONG span = MIN(Span(cells[k]), (LONG)(MAX_COLS - col));
                if (pass == 0) G->Cols = MAX(G->Cols, col + (ULONG)span);
                if ((span == 1) == (pass == 0)) {
                    LONG mn, mx;
                    WSTYLE *St = cells[k]->Style;
                    C->Depth++;
                    Measure(C, cells[k], &mn, &mx, Avail);
                    C->Depth--;
                    if (span == 1) {
                        G->Min[col] = MAX(G->Min[col], mn);
                        G->Max[col] = MAX(G->Max[col], mx);
                        if (St->Width.U == U_PX) G->Fix[col] = MAX(G->Fix[col], St->Width.V + Res(St->Padding[1], 0) + Res(St->Padding[3], 0));
                        else if (St->Width.U == U_PCT) G->Pct[col] = MAX(G->Pct[col], St->Width.V);
                    } else {
                        LONG smin = 0, smax = 0;
                        for (LONG s = 0; s < span; s++) { smin += G->Min[col + s]; smax += G->Max[col + s]; }
                        smin += (span - 1) * G->Spacing;
                        smax += (span - 1) * G->Spacing;
                        if (mn > smin) for (LONG s = 0; s < span; s++) G->Min[col + s] += (mn - smin) / span;
                        if (mx > smax) for (LONG s = 0; s < span; s++) G->Max[col + s] += (mx - smax) / span;
                    }
                }
                col += (ULONG)span;
            }
        }
    }
    for (ULONG c = 0; c < G->Cols; c++) {
        if (G->Fix[c]) G->Max[c] = MAX(G->Min[c], G->Fix[c]);
        G->Max[c] = MAX(G->Max[c], G->Min[c]);
    }
    return G;
}

static VOID FreeGrid(TGRID *G) { if (G) { ExFreePool(G->Rows); ExFreePool(G); } }

static VOID TableMeasure(LCTX *C, WNODE *t, LONG Avail, LONG *Min, LONG *Max)
{
    WSTYLE *St = t->Style;
    *Min = *Max = 0;
    if (C->Depth > 50) return;
    C->Depth++;
    TGRID *G = BuildGrid(C, t, Avail);
    C->Depth--;
    if (!G) return;
    LONG mn = 0, mx = 0, pctw = 0;
    for (ULONG c = 0; c < G->Cols; c++) { mn += G->Min[c]; mx += G->Max[c]; }
    /* percentage columns stretch the table so the rest still fits */
    for (ULONG c = 0; c < G->Cols; c++) if (G->Pct[c] > 0 && G->Pct[c] < 100) pctw = MAX(pctw, G->Max[c] * 100 / G->Pct[c]);
    mx = MAX(mx, MIN(pctw, Avail));
    LONG ex = G->Spacing * ((LONG)G->Cols + 1) + St->Border[1] + St->Border[3];
    if (G->Caption) { LONG a, b; Measure(C, G->Caption, &a, &b, Avail); mn = MAX(mn, a); mx = MAX(mx, b); }
    *Min = mn + ex;
    *Max = mx + ex;
    if (St->Width.U == U_PX) { *Max = MAX(St->Width.V, *Min); *Min = MAX(*Min, MIN(St->Width.V, *Min)); }
    else if (St->Width.U == U_PCT) *Max = MAX(*Max, Avail * St->Width.V / 100 + St->Width.Px);
    FreeGrid(G);
}

/* the table's content (W is its border box width); returns the height */
static LONG LayoutTable(LCTX *C, WNODE *t, LONG x, LONG y, LONG W)
{
    WSTYLE *St = t->Style;
    TGRID *G = BuildGrid(C, t, W);
    if (!G) return 0;
    LONG inner = W - St->Border[1] - St->Border[3] - G->Spacing * ((LONG)G->Cols + 1);
    LONG smin = 0, smax = 0;
    for (ULONG c = 0; c < G->Cols; c++) {
        if (G->Pct[c]) G->Max[c] = MAX(G->Min[c], inner * G->Pct[c] / 100);
        smin += G->Min[c];
        smax += G->Max[c];
    }
    if (smax <= inner) {
        LONG extra = inner - smax, weight = 0;
        for (ULONG c = 0; c < G->Cols; c++) { G->Width[c] = G->Max[c]; if (!G->Fix[c] && !G->Pct[c]) weight += G->Max[c] + 1; }
        BOOLEAN all = !weight;
        if (all) for (ULONG c = 0; c < G->Cols; c++) weight += G->Max[c] + 1;
        LONG given = 0;
        for (ULONG c = 0; c < G->Cols && weight; c++) {
            if (!all && (G->Fix[c] || G->Pct[c])) continue;
            LONG add = extra * (G->Max[c] + 1) / weight;
            G->Width[c] += add;
            given += add;
        }
        if (G->Cols) G->Width[G->Cols - 1] += extra - given > 0 && weight ? extra - given : 0;
    } else if (smin >= inner) {
        for (ULONG c = 0; c < G->Cols; c++) G->Width[c] = G->Min[c];
    } else {
        for (ULONG c = 0; c < G->Cols; c++)
            G->Width[c] = G->Min[c] + (G->Max[c] - G->Min[c]) * (inner - smin) / MAX(smax - smin, 1);
    }
    LONG colx[MAX_COLS + 1];
    LONG cx = x + St->Border[3] + G->Spacing;
    for (ULONG c = 0; c < G->Cols; c++) { colx[c] = cx; cx += G->Width[c] + G->Spacing; }
    colx[G->Cols] = cx;

    LONG cy = y + St->Border[0];
    if (G->Caption) {
        C->Depth++;
        cy += LayoutBlock(C, G->Caption, x, cy, W);
        C->Depth--;
    }
    cy += G->Spacing;
    WNODE *cells[MAX_COLS];
    struct { ULONG First, End; LONG H, Bg; UCHAR VAlign; } info[MAX_COLS];
    for (ULONG r = 0; r < G->RowCount; r++) {
        WNODE *row = G->Rows[r];
        LONG rowBg = -1;
        if (row->Style && GetA(row->Style->Background)) {
            rowBg = ItemAdd(C, DI_RECT);
            if (rowBg >= 0) { C->L->Items[rowBg].X = colx[0]; C->L->Items[rowBg].Y = cy; C->L->Items[rowBg].W = cx - G->Spacing - colx[0]; C->L->Items[rowBg].Back = row->Style->Background; }
        }
        ULONG nc = RowCells(row, cells, MAX_COLS);
        LONG rowH = 0;
        ULONG col = 0, used = 0;
        for (ULONG k = 0; k < nc && col < G->Cols; k++) {
            LONG span = MIN(Span(cells[k]), (LONG)(G->Cols - col));
            LONG w = colx[col + span] - colx[col] - G->Spacing;
            info[used].First = C->L->Count;
            C->Depth++;
            LONG h = LayoutBlock(C, cells[k], colx[col], cy, w);
            C->Depth--;
            if (cells[k]->Style->Height.U == U_PX) h = MAX(h, cells[k]->Style->Height.V);
            info[used].Bg = C->LastBg;
            info[used].End = C->L->Count;
            info[used].H = h;
            info[used].VAlign = cells[k]->Style->VAlign;
            /* a row's valign (<tr valign=top>) */
            if (info[used].VAlign == VA_BASELINE && row->Style && row->Style->VAlign != VA_BASELINE) info[used].VAlign = row->Style->VAlign;
            used++;
            rowH = MAX(rowH, h);
            col += (ULONG)span;
        }
        if (row->Style && row->Style->Height.U == U_PX) rowH = MAX(rowH, row->Style->Height.V);
        for (ULONG k = 0; k < used; k++) {
            LONG dy = 0;
            UCHAR va = info[k].VAlign;
            if (va == VA_BASELINE || va == VA_MIDDLE) dy = (rowH - info[k].H) / 2;
            else if (va == VA_BOTTOM) dy = rowH - info[k].H;
            ULONG from = info[k].First;
            if (info[k].Bg >= 0 && (ULONG)info[k].Bg == from) { C->L->Items[from].H = rowH; from++; }
            if (dy > 0) for (ULONG i = from; i < info[k].End; i++) C->L->Items[i].Y += dy;
        }
        if (rowBg >= 0) C->L->Items[rowBg].H = rowH;
        cy += rowH + G->Spacing;
    }
    cy += St->Border[2];
    FreeGrid(G);
    return cy - y;
}

/* ------------------------------------------------------------ blocks */
static VOID BlockGeom(WSTYLE *St, LONG Cw, LONG *Xoff, LONG *W)
{
    LONG ml = Res(St->Margin[3], Cw), mr = Res(St->Margin[1], Cw);
    LONG bp = St->Border[1] + St->Border[3] + Res(St->Padding[1], Cw) + Res(St->Padding[3], Cw);
    LONG w;
    if (St->Width.U != U_AUTO) {
        w = Res(St->Width, Cw);
        if (St->BorderBox) w = MAX(w, bp);
        else if (!(St->Width.U == U_PCT && St->Width.V >= 100)) w += bp; else w = Cw - ml - mr;
    } else w = Cw - ml - mr;
    if (St->MaxWidth.U != U_AUTO) {
        LONG mw = Res(St->MaxWidth, Cw) + (St->MaxWidth.U == U_PX && !St->BorderBox ? bp : 0);
        if (w > mw) w = mw;
    }
    if (St->MinWidth.U == U_PX && w < St->MinWidth.V + (St->BorderBox ? 0 : bp)) w = St->MinWidth.V + (St->BorderBox ? 0 : bp);
    w = MIN(w, Cw - MAX(ml, 0));
    w = MAX(w, bp);
    BOOLEAN la = St->Margin[3].U == U_AUTO, ra = St->Margin[1].U == U_AUTO;
    if (la && ra) *Xoff = (Cw - w) / 2;
    else if (la) *Xoff = Cw - w - mr;
    else *Xoff = ml;
    if (*Xoff < 0 && (la || ra)) *Xoff = 0;
    *W = w;
}

static VOID ListMarker(LCTX *C, WNODE *n, LONG x, LONG y, ULONG FirstItem)
{
    WSTYLE *St = n->Style;
    if (St->ListStyle == LS_NONE) return;
    /* the first line's baseline */
    PAPXFONT f = FontOf(St);
    LONG base = y + f->Ascent;
    for (ULONG i = FirstItem; i < C->L->Count; i++) if (C->L->Items[i].Kind == DI_TEXT) { base = C->L->Items[i].Y; break; }
    if (St->ListStyle == LS_DISC || St->ListStyle == LS_CIRCLE || St->ListStyle == LS_SQUARE) {
        LONG s = MAX(5, St->FontSize / 3);
        LONG i = ItemAdd(C, DI_BULLET);
        if (i >= 0) {
            DITEM *it = &C->L->Items[i];
            it->X = x - s - 8; it->Y = base - f->Ascent / 2 - s / 2 + 1; it->W = it->H = s;
            it->Style = St->ListStyle;
            it->Color = St->Color;
            it->Link = NULL;
        }
        return;
    }
    /* numbered: count the list items before this one */
    LONG num = 1;
    WNODE *list = n->Parent;
    PCSTR start = list ? WebAttr(list, "start") : NULL;
    if (start) { BOOLEAN neg = *start == '-'; if (neg) start++; num = 0; while (isdigit((UCHAR)*start)) num = num * 10 + (*start++ - '0'); if (neg) num = -num; }
    for (WNODE *p = n->Prev; p; p = p->Prev) if (p->Type == N_ELEMENT && p->Style && p->Style->Display == D_LIST_ITEM) num++;
    PCSTR v = WebAttr(n, "value");
    if (v) { num = 0; while (isdigit((UCHAR)*v)) num = num * 10 + (*v++ - '0'); }
    PCHAR t = WebAlloc(&C->D->Arena, 16);
    if (!t) return;
    if (St->ListStyle == LS_ALPHA && num >= 1 && num <= 26) _snprintf(t, 16, "%c.", 'a' + (int)num - 1);
    else if (St->ListStyle == LS_ROMAN && num >= 1 && num < 40) {
        static const PCSTR r[] = { "", "i", "ii", "iii", "iv", "v", "vi", "vii", "viii", "ix" }, tens[] = { "", "x", "xx", "xxx" };
        _snprintf(t, 16, "%s%s.", tens[num / 10], r[num % 10]);
    } else _snprintf(t, 16, "%d.", (int)num);
    LONG w = FontMeasure(f, t);
    LONG i = ItemAdd(C, DI_TEXT);
    if (i >= 0) {
        DITEM *it = &C->L->Items[i];
        it->X = x - w - 6; it->Y = base; it->W = w; it->H = f->LineHeight;
        it->Font = f; it->Text = t; it->Len = (ULONG)strlen(t); it->Color = St->Color;
        it->Link = NULL;
    }
}

/* ------------------------------------------------------------ flex and grid
   The items of a flex or grid container: its child elements (in `order`), and runs of loose
   text between them, which become anonymous items. Positioned children wait for their
   containing block instead. */
typedef struct {
    WNODE *N;                   /* the element, or NULL: a run of text from First to End */
    WNODE *First, *End;
    SHORT Order;
    LONG Ml, Mr, Mt, Mb;
    BOOLEAN AutoL, AutoR;
    LONG Min, Max;              /* min- and max-content (border box) */
    LONG Base, Hyp, Size;       /* flex: base size, clamped, final (main axis, border box) */
    LONG Lo, Hi;                /* the main size's limits */
    LONG Grow, Shrink;
    LONG Col, Span, Row;        /* grid placement */
    LONG X, Y, W, H;            /* where it went (border box) */
    ULONG From, To;             /* its display items */
    LONG Bg;                    /* its background item, or -1 */
    UCHAR Align;
} FITEM;
#define MAX_FITEMS 512

static BOOLEAN Positioned(WSTYLE *St) { return St->Position == POS_ABSOLUTE || St->Position == POS_FIXED; }

static VOID QueueAbs(LCTX *C, WNODE *n, LONG X, LONG Y)
{
    if (n->Style->Position == POS_FIXED) {
        if (C->FixedCount < ARRAYSIZE(C->Fixed)) { C->Fixed[C->FixedCount].N = n; C->Fixed[C->FixedCount].X = X; C->Fixed[C->FixedCount].Y = Y; C->FixedCount++; }
    } else if (C->AbsCount < ARRAYSIZE(C->Abs)) { C->Abs[C->AbsCount].N = n; C->Abs[C->AbsCount].X = X; C->Abs[C->AbsCount].Y = Y; C->AbsCount++; }
}

static BOOLEAN LooseText(WNODE *c)
{
    if (c->Type != N_TEXT) return FALSE;
    for (ULONG i = 0; i < c->TextLen; i++) if (!isspace((UCHAR)c->Text[i])) return TRUE;
    return FALSE;
}

static ULONG CollectItems(LCTX *C, WNODE *n, FITEM *It, ULONG Max, LONG Cw, LONG Sx, LONG Sy)
{
    ULONG k = 0;
    for (WNODE *c = n->First; c && k < Max;) {
        if (c->Type == N_TEXT) {
            if (!LooseText(c)) { c = c->Next; continue; }
            FITEM *f = &It[k++];
            memset(f, 0, sizeof(*f));
            f->First = c;
            while (c && (c->Type == N_TEXT || (c->Style && c->Style->Display == D_INLINE && !Positioned(c->Style) && !c->Style->Inner))) c = c->Next;
            f->End = c;
            f->Bg = -1;
            continue;
        }
        WSTYLE *St = c->Style;
        if (!St || St->Display == D_NONE || St->Hidden == 1) { c = c->Next; continue; }
        if (Positioned(St)) { QueueAbs(C, c, Sx, Sy); c = c->Next; continue; }
        FITEM *f = &It[k++];
        memset(f, 0, sizeof(*f));
        f->N = c;
        f->Order = St->Order;
        f->Bg = -1;
        f->Ml = Res(St->Margin[3], Cw); f->Mr = Res(St->Margin[1], Cw);
        f->Mt = Res(St->Margin[0], Cw); f->Mb = Res(St->Margin[2], Cw);
        f->AutoL = St->Margin[3].U == U_AUTO; f->AutoR = St->Margin[1].U == U_AUTO;
        if (St->Margin[0].U == U_AUTO) f->Mt = 0;
        if (St->Margin[2].U == U_AUTO) f->Mb = 0;
        f->Grow = St->Grow;
        f->Shrink = St->Shrink;
        c = c->Next;
    }
    /* `order`, keeping document order among equals */
    for (ULONG i = 1; i < k; i++) {
        FITEM t = It[i];
        ULONG j = i;
        while (j > 0 && It[j - 1].Order > t.Order) { It[j] = It[j - 1]; j--; }
        It[j] = t;
    }
    return k;
}

static VOID MeasureItem(LCTX *C, FITEM *f, LONG Avail)
{
    if (!f->N) {
        MEAS m = { 0, 0, 0 };
        for (WNODE *c = f->First; c != f->End; c = c->Next) MeasureInto(C, c, &m, Avail, C->Depth + 1);
        f->Min = m.Min;
        f->Max = MAX(m.Max, m.Line);
        return;
    }
    C->Depth++;
    Measure(C, f->N, &f->Min, &f->Max, Avail);
    C->Depth--;
    f->Max = MAX(f->Max, f->Min);
}

/* lay out one item's box at (X, Y), W wide; returns its height */
static LONG PlaceItem(LCTX *C, WNODE *Parent, FITEM *f, LONG X, LONG Y, LONG W)
{
    f->From = C->L->Count;
    LONG h;
    if (f->N) {
        if (Replaced(f->N)) C->ForceW = W;
        h = LayoutBlock(C, f->N, X, Y, W);
        C->ForceW = 0;
        f->Bg = C->LastBg;
    } else {
        FLOW fl;
        memset(&fl, 0, sizeof(fl));
        fl.Left = X; fl.Right = X + W; fl.Y = Y;
        fl.Align = Parent->Style->TextAlign;
        WNODE *saveElem = C->Elem;
        C->Elem = Parent;
        for (WNODE *c = f->First; c != f->End; c = c->Next) FlowNode(C, &fl, c);
        EndLine(C, &fl);
        C->Elem = saveElem;
        h = fl.Y - Y;
        f->Bg = -1;
    }
    f->To = C->L->Count;
    f->X = X; f->Y = Y; f->W = W; f->H = h;
    return h;
}

static VOID MoveItem(LCTX *C, FITEM *f, LONG Dx, LONG Dy)
{
    if (!Dx && !Dy) return;
    for (ULONG i = f->From; i < f->To; i++) { C->L->Items[i].X += Dx; C->L->Items[i].Y += Dy; }
    f->X += Dx; f->Y += Dy;
}

/* align-items: stretch makes the background as tall as the line */
static VOID AlignCross(LCTX *C, FITEM *f, LONG Top, LONG Cross)
{
    LONG outer = f->H + f->Mt + f->Mb, dy = 0;
    WSTYLE *St = f->N ? f->N->Style : NULL;
    switch (f->Align) {
    case AI_CENTER: dy = (Cross - outer) / 2; break;
    case AI_END: dy = Cross - outer; break;
    case AI_STRETCH:
        if (St && St->Height.U == U_AUTO && f->Bg >= 0 && (ULONG)f->Bg == f->From) {
            C->L->Items[f->Bg].H = MAX(C->L->Items[f->Bg].H, Cross - f->Mt - f->Mb);
            f->H = C->L->Items[f->Bg].H;
        }
        break;
    }
    if (dy > 0) MoveItem(C, f, 0, Top + f->Mt + dy - f->Y);
}

static VOID MeasureFlexRow(LCTX *C, WNODE *n, MEAS *M, LONG Avail, int Depth)
{
    FITEM *it = ExAllocatePoolWithTag(NonPagedPool, sizeof(FITEM) * MAX_FITEMS, 'xlFW');
    if (!it) { MeasureChildren(C, n, M, Avail, Depth); return; }
    ULONG saveAbs = C->AbsCount, saveFixed = C->FixedCount;
    ULONG k = CollectItems(C, n, it, MAX_FITEMS, Avail, 0, 0);
    C->AbsCount = saveAbs; C->FixedCount = saveFixed;
    LONG sum = 0, sumMin = 0, maxMin = 0, gap = n->Style->ColGap;
    int saveDepth = C->Depth;
    C->Depth = Depth;
    for (ULONG i = 0; i < k; i++) {
        MeasureItem(C, &it[i], Avail);
        LONG m = it[i].Ml + it[i].Mr;
        sum += it[i].Max + m + (i ? gap : 0);
        sumMin += it[i].Min + m + (i ? gap : 0);
        maxMin = MAX(maxMin, it[i].Min + m);
    }
    C->Depth = saveDepth;
    M->Max = MAX(M->Max, M->Line);
    M->Line = 0;
    M->Max = MAX(M->Max, sum);
    M->Min = MAX(M->Min, n->Style->FlexWrap ? maxMin : sumMin);
    ExFreePool(it);
}

static VOID MeasureGrid(LCTX *C, WNODE *n, MEAS *M, LONG Avail, int Depth)
{
    FITEM *it = ExAllocatePoolWithTag(NonPagedPool, sizeof(FITEM) * MAX_FITEMS, 'xlFW');
    if (!it) { MeasureChildren(C, n, M, Avail, Depth); return; }
    WSTYLE *St = n->Style;
    ULONG saveAbs = C->AbsCount, saveFixed = C->FixedCount;
    ULONG k = CollectItems(C, n, it, MAX_FITEMS, Avail, 0, 0);
    C->AbsCount = saveAbs; C->FixedCount = saveFixed;
    LONG cols = St->TrackCount && !St->AutoFill ? St->TrackCount : 1, fixed = 0, widest = 0, minw = 0;
    int saveDepth = C->Depth;
    C->Depth = Depth;
    for (ULONG i = 0; i < k; i++) { MeasureItem(C, &it[i], Avail); widest = MAX(widest, it[i].Max + it[i].Ml + it[i].Mr); minw = MAX(minw, it[i].Min); }
    C->Depth = saveDepth;
    for (LONG c = 0; c < cols && St->TrackCount; c++) if (St->Track[c].U == U_PX) fixed += St->Track[c].V; else fixed += widest;
    if (!St->TrackCount) fixed = widest;
    M->Max = MAX(M->Max, M->Line);
    M->Line = 0;
    M->Max = MAX(M->Max, fixed + (cols - 1) * St->ColGap);
    M->Min = MAX(M->Min, minw);
    ExFreePool(it);
}

/* a flex container's content box at (X, Y), W wide; DefH: its definite height, or -1. Returns the content height. */
static LONG LayoutFlex(LCTX *C, WNODE *n, LONG X, LONG Y, LONG W, LONG DefH)
{
    WSTYLE *St = n->Style;
    FITEM *it = ExAllocatePoolWithTag(NonPagedPool, sizeof(FITEM) * MAX_FITEMS, 'xlFW');
    if (!it) return 0;
    ULONG k = CollectItems(C, n, it, MAX_FITEMS, W, X, Y);
    BOOLEAN column = St->FlexDir >= 2, reverse = St->FlexDir == 1 || St->FlexDir == 3;
    for (ULONG i = 0; i < k; i++) {
        WSTYLE *is = it[i].N ? it[i].N->Style : NULL;
        it[i].Align = is && is->AlignSelf ? (UCHAR)(is->AlignSelf - 1) : St->AlignItems;
    }
    if (reverse) for (ULONG i = 0; i < k / 2; i++) { FITEM t = it[i]; it[i] = it[k - 1 - i]; it[k - 1 - i] = t; }
    LONG total = 0;

    if (column) {
        LONG y = Y, gap = St->RowGap;
        for (ULONG i = 0; i < k; i++) {
            FITEM *f = &it[i];
            WSTYLE *is = f->N ? f->N->Style : NULL;
            LONG avail = MAX(W - f->Ml - f->Mr, 0), w, x;
            if (is && (is->Width.U != U_AUTO || is->MaxWidth.U != U_AUTO || f->AutoL || f->AutoR) && !Replaced(f->N)) {
                LONG xo;
                BlockGeom(is, W, &xo, &w);
                x = X + xo;
                if (f->Align == AI_CENTER && !f->AutoL && !f->AutoR) x = X + (W - w) / 2;
                else if (f->Align == AI_END && !f->AutoL && !f->AutoR) x = X + W - w - f->Mr;
            } else if (f->Align == AI_STRETCH && !(f->N && Replaced(f->N))) {
                w = avail;
                x = X + f->Ml;
            } else {
                MeasureItem(C, f, avail);
                w = CLAMP(f->Max, MIN(f->Min, avail), avail);
                x = f->Align == AI_CENTER ? X + (W - w) / 2 : f->Align == AI_END ? X + W - w - f->Mr : X + f->Ml;
            }
            if (i) y += gap;
            LONG h = PlaceItem(C, n, f, x, y + f->Mt, MAX(w, 0));
            y += f->Mt + h + f->Mb;
        }
        total = y - Y;
        if (DefH > total && k) {
            LONG free = DefH - total, grow = 0;
            for (ULONG i = 0; i < k; i++) grow += it[i].Grow;
            LONG shift = 0, between = 0, lead = 0;
            if (!grow) {
                if (St->Justify == JC_CENTER) lead = free / 2;
                else if (St->Justify == JC_END) lead = free;
                else if (St->Justify == JC_BETWEEN && k > 1) between = free / (LONG)(k - 1);
                else if (St->Justify == JC_AROUND) { between = free / (LONG)k; lead = between / 2; }
                else if (St->Justify == JC_EVENLY) { between = free / (LONG)(k + 1); lead = between; }
            }
            shift = lead;
            for (ULONG i = 0; i < k; i++) {
                MoveItem(C, &it[i], 0, shift);
                if (grow && it[i].Grow) {
                    LONG add = free * it[i].Grow / grow;
                    if (it[i].Bg >= 0 && (ULONG)it[i].Bg == it[i].From) C->L->Items[it[i].Bg].H += add;
                    shift += add;
                }
                shift += between;
            }
            total = DefH;
        }
        ExFreePool(it);
        return total;
    }

    /* rows: the main axis is horizontal */
    LONG gap = St->ColGap, rgap = St->RowGap;
    for (ULONG i = 0; i < k; i++) {
        FITEM *f = &it[i];
        WSTYLE *is = f->N ? f->N->Style : NULL;
        MeasureItem(C, f, W);
        LONG bp = is ? Res(is->Padding[1], W) + Res(is->Padding[3], W) + is->Border[1] + is->Border[3] : 0;
        BOOLEAN bb = is && is->BorderBox;
        if (is && is->Basis.U != U_AUTO) f->Base = Res(is->Basis, W) + (bb ? 0 : bp);
        else if (is && is->Width.U != U_AUTO && !Replaced(f->N)) f->Base = Res(is->Width, W) + (bb ? 0 : bp);
        else f->Base = f->Max;
        if (is && is->Basis.U != U_AUTO && bb) f->Base = MAX(f->Base, bp);
        f->Lo = is && is->MinWidth.U != U_AUTO ? Res(is->MinWidth, W) + (bb ? 0 : bp)
              : is && is->Overflow ? 0 : MIN(f->Min, is && is->Width.U == U_PX ? f->Base : f->Min);
        f->Hi = is && is->MaxWidth.U != U_AUTO ? Res(is->MaxWidth, W) + (bb ? 0 : bp) : 100000;
        if (f->Hi < f->Lo) f->Hi = f->Lo;
        f->Hyp = CLAMP(f->Base, f->Lo, f->Hi);
    }
    LONG y = Y;
    ULONG start = 0;
    while (start < k) {
        /* the items on this line */
        ULONG end = start;
        LONG used = 0;
        while (end < k) {
            LONG outer = it[end].Hyp + it[end].Ml + it[end].Mr + (end > start ? gap : 0);
            if (St->FlexWrap && end > start && used + outer > W) break;
            used += outer;
            end++;
        }
        /* grow or shrink to fit */
        LONG free = W - used, grow = 0, scaled = 0;
        for (ULONG i = start; i < end; i++) { grow += it[i].Grow; scaled += it[i].Shrink * MAX(it[i].Base, 1) / 100; it[i].Size = it[i].Hyp; }
        if (free > 0 && grow) {
            LONG given = 0;
            for (ULONG i = start; i < end; i++) {
                if (!it[i].Grow) continue;
                LONG add = free * it[i].Grow / grow;
                it[i].Size = MIN(it[i].Hyp + add, it[i].Hi);
                given += it[i].Size - it[i].Hyp;
            }
            free -= given;
        } else if (free < 0 && scaled) {
            LONG taken = 0;
            for (ULONG i = start; i < end; i++) {
                LONG cut = -free * (it[i].Shrink * MAX(it[i].Base, 1) / 100) / scaled;
                it[i].Size = MAX(it[i].Hyp - cut, it[i].Lo);
                taken += it[i].Hyp - it[i].Size;
            }
            free += taken;
        }
        /* auto margins take what's left, then justify-content */
        LONG autos = 0;
        for (ULONG i = start; i < end; i++) autos += it[i].AutoL + it[i].AutoR;
        LONG lead = 0, between = 0, cnt = (LONG)(end - start);
        UCHAR jc = St->Justify;
        if (reverse) jc = jc == JC_START ? JC_END : jc == JC_END ? JC_START : jc;
        if (free > 0 && autos) {
            LONG each = free / autos;
            for (ULONG i = start; i < end; i++) { if (it[i].AutoL) it[i].Ml = each; if (it[i].AutoR) it[i].Mr = each; }
            free = 0;
        } else if (free > 0) {
            if (jc == JC_END) lead = free;
            else if (jc == JC_CENTER) lead = free / 2;
            else if (jc == JC_BETWEEN && cnt > 1) between = free / (cnt - 1);
            else if (jc == JC_AROUND) { between = free / cnt; lead = between / 2; }
            else if (jc == JC_EVENLY) { between = free / (cnt + 1); lead = between; }
        }
        /* lay them out along the line */
        LONG x = X + lead, cross = 0;
        for (ULONG i = start; i < end; i++) {
            FITEM *f = &it[i];
            if (i > start) x += gap + between;
            x += f->Ml;
            LONG h = PlaceItem(C, n, f, x, y + f->Mt, MAX(f->Size, 0));
            cross = MAX(cross, f->Mt + h + f->Mb);
            x += f->Size + f->Mr;
        }
        if (!St->FlexWrap && DefH > cross) cross = DefH;
        for (ULONG i = start; i < end; i++) AlignCross(C, &it[i], y, cross);
        y += cross;
        start = end;
        if (start < k) y += rgap;
    }
    ExFreePool(it);
    return y - Y;
}

/* a grid container's content box: columns from grid-template-columns, items placed row by row */
static LONG LayoutGrid(LCTX *C, WNODE *n, LONG X, LONG Y, LONG W)
{
    WSTYLE *St = n->Style;
    FITEM *it = ExAllocatePoolWithTag(NonPagedPool, sizeof(FITEM) * MAX_FITEMS, 'xlFW');
    if (!it) return 0;
    ULONG k = CollectItems(C, n, it, MAX_FITEMS, W, X, Y);
    LONG gap = St->ColGap, rgap = St->RowGap;
    WLEN tr[WGRID_TRACKS];
    LONG cols = St->TrackCount;
    if (!cols) { cols = 1; tr[0].U = U_FR; tr[0].V = 100; }
    else if (St->AutoFill) {
        WLEN t = St->Track[0];
        LONG min = t.U == U_MINMAX || t.U == U_PX ? t.V : t.U == U_PCT ? W * t.V / 100 : 100;
        cols = CLAMP((W + gap) / MAX(min + gap, 1), 1, WGRID_TRACKS);
        for (LONG c = 0; c < cols; c++) { tr[c] = t; if (t.U == U_PX || t.U == U_PCT) { tr[c].U = U_PX; tr[c].V = (SHORT)min; } }
    } else for (LONG c = 0; c < cols; c++) tr[c] = St->Track[c];
    /* where everything goes */
    LONG row = 0, col = 0;
    for (ULONG i = 0; i < k; i++) {
        WSTYLE *is = it[i].N ? it[i].N->Style : NULL;
        LONG s = 0, span = 1;
        if (is) {
            LONG a = is->ColStart, b = is->ColEnd;
            if (a < 0) a = cols + 2 + a;
            if (b < 0) b = cols + 2 + b;
            if (a > 0) s = a;
            if (a > 0 && b > a) span = b - a;
            else if (is->ColSpan) span = is->ColSpan;
            else if (!a && b > 1) { span = 1; s = b - 1; }
        }
        span = CLAMP(span, 1, cols);
        if (s) {
            LONG c0 = CLAMP(s - 1, 0, cols - span);
            if (c0 < col) row++;
            col = c0;
        } else if (col + span > cols) { row++; col = 0; }
        it[i].Row = row; it[i].Col = col; it[i].Span = span;
        col += span;
        if (col >= cols) { row++; col = 0; }
    }
    /* the column widths */
    LONG width[WGRID_TRACKS], avail = W - gap * (cols - 1), used = 0, fr = 0, autos = 0;
    for (LONG c = 0; c < cols; c++) {
        width[c] = 0;
        if (tr[c].U == U_PX) width[c] = tr[c].V;
        else if (tr[c].U == U_PCT) width[c] = W * tr[c].V / 100 + tr[c].Px;
        else if (tr[c].U == U_FR) fr += tr[c].V;
        else if (tr[c].U == U_MINMAX) { fr += 100; width[c] = tr[c].V; }
        else {
            autos++;
            for (ULONG i = 0; i < k; i++) if (it[i].Col == c && it[i].Span == 1) { MeasureItem(C, &it[i], avail); width[c] = MAX(width[c], MIN(it[i].Max + it[i].Ml + it[i].Mr, avail)); }
        }
        used += width[c];
    }
    LONG left = avail - used;
    if (fr) {
        LONG nonfr = 0;
        for (LONG c = 0; c < cols; c++) if (tr[c].U != U_FR && tr[c].U != U_MINMAX) nonfr += width[c];
        LONG space = MAX(avail - nonfr, 0);
        for (LONG c = 0; c < cols; c++) {
            if (tr[c].U == U_FR) width[c] = space * tr[c].V / fr;
            else if (tr[c].U == U_MINMAX) width[c] = MAX((LONG)tr[c].V, space * 100 / fr);
        }
    } else if (autos && left > 0) {
        for (LONG c = 0; c < cols; c++) if (tr[c].U == U_AUTO) width[c] += left / autos;
    } else if (left < 0 && autos) {
        LONG over = -left;
        for (LONG c = 0; c < cols; c++) if (tr[c].U == U_AUTO) width[c] = MAX(width[c] - over / autos, 20);
    }
    LONG colx[WGRID_TRACKS + 1];
    colx[0] = X;
    for (LONG c = 0; c < cols; c++) colx[c + 1] = colx[c] + width[c] + gap;
    /* rows */
    LONG y = Y;
    ULONG i = 0;
    while (i < k) {
        LONG r = it[i].Row, rowH = 0;
        ULONG j = i;
        for (; j < k && it[j].Row == r; j++) {
            FITEM *f = &it[j];
            WSTYLE *is = f->N ? f->N->Style : NULL;
            LONG x0 = colx[f->Col], w = colx[f->Col + f->Span] - x0 - gap - f->Ml - f->Mr;
            f->Align = is && is->AlignSelf ? (UCHAR)(is->AlignSelf - 1) : St->AlignItems;
            if (is && (is->Width.U != U_AUTO || is->MaxWidth.U != U_AUTO)) {
                LONG xo, bw;
                BlockGeom(is, w + f->Ml + f->Mr, &xo, &bw);
                x0 += xo - f->Ml;
                w = bw;
            }
            LONG h = PlaceItem(C, n, f, x0 + f->Ml, y + f->Mt, MAX(w, 0));
            rowH = MAX(rowH, f->Mt + h + f->Mb);
        }
        for (ULONG q = i; q < j; q++) AlignCross(C, &it[q], y, rowH);
        y += rowH;
        i = j;
        if (i < k) y += rgap;
    }
    ExFreePool(it);
    return y - Y;
}

/* positioned boxes, once their containing block's padding box (X, Y, W, H) is known */
static VOID PlaceAbs(LCTX *C, WNODE *n, LONG Sx, LONG Sy, LONG X, LONG Y, LONG W, LONG H)
{
    WSTYLE *St = n->Style;
    LONG ml = Res(St->Margin[3], W), mr = Res(St->Margin[1], W), mt = Res(St->Margin[0], W), mb = Res(St->Margin[2], W);
    if (St->Margin[3].U == U_AUTO) ml = 0;
    if (St->Margin[1].U == U_AUTO) mr = 0;
    if (St->Margin[0].U == U_AUTO) mt = 0;
    if (St->Margin[2].U == U_AUTO) mb = 0;
    BOOLEAN hasL = St->Inset[3].U != U_AUTO, hasR = St->Inset[1].U != U_AUTO, hasT = St->Inset[0].U != U_AUTO, hasB = St->Inset[2].U != U_AUTO;
    LONG l = Res(St->Inset[3], W), r = Res(St->Inset[1], W), t = Res(St->Inset[0], H), b = Res(St->Inset[2], H);
    LONG bp = Res(St->Padding[1], W) + Res(St->Padding[3], W) + St->Border[1] + St->Border[3];
    LONG w;
    if (Replaced(n)) EmitReplaced(C, n, 0, 0, W, &w, FALSE);
    else if (St->Width.U != U_AUTO) w = Res(St->Width, W) + (St->BorderBox ? 0 : bp);
    else if (hasL && hasR) w = W - l - r - ml - mr;
    else {
        LONG mn, mx;
        C->Depth++;
        Measure(C, n, &mn, &mx, W);
        C->Depth--;
        LONG room = W - (hasL ? l : hasR ? r : 0) - ml - mr;
        w = MAX(MIN(mx, MAX(room, 0)), MIN(mn, W));
    }
    if (St->MaxWidth.U != U_AUTO) w = MIN(w, Res(St->MaxWidth, W) + (St->BorderBox ? 0 : bp));
    if (St->MinWidth.U != U_AUTO) w = MAX(w, Res(St->MinWidth, W) + (St->BorderBox ? 0 : bp));
    w = CLAMP(w, 1, 4000);
    LONG x = hasL ? X + l + ml : hasR ? X + W - r - mr - w : Sx + ml;
    if (hasL && hasR && St->Width.U != U_AUTO && St->Margin[3].U == U_AUTO && St->Margin[1].U == U_AUTO) x = X + l + (W - l - r - w) / 2;
    ULONG first = C->L->Count;
    WNODE *saveLink = C->Link, *saveElem = C->Elem;
    LONG h = LayoutBlock(C, n, x, 0, w);
    LONG bg = C->LastBg;
    C->Link = saveLink;
    C->Elem = saveElem;
    if (hasT && hasB && St->Height.U == U_AUTO) {                       /* stretched between top and bottom */
        LONG want = H - t - b - mt - mb;
        if (want > h && bg >= 0 && (ULONG)bg == first) { C->L->Items[bg].H = want; h = want; }
    }
    LONG y = hasT ? Y + t + mt : hasB ? Y + H - b - mb - h : Sy + mt;
    Shift(C, first, 0, y);
}

static VOID LayoutAbsFrom(LCTX *C, ULONG Base, LONG X, LONG Y, LONG W, LONG H)
{
    ULONG end = C->AbsCount;
    for (ULONG i = Base; i < end && i < ARRAYSIZE(C->Abs); i++) {
        WNODE *n = C->Abs[i].N;
        LONG sx = C->Abs[i].X, sy = C->Abs[i].Y;
        PlaceAbs(C, n, sx, sy, X, Y, W, H);
        C->AbsCount = end;                     /* what that box queued, it placed itself */
    }
    C->AbsCount = Base;
}

/* lay out an element's box at (x, y), W wide (border box); returns its height */
static LONG LayoutBlock(LCTX *C, WNODE *n, LONG x, LONG y, LONG W)
{
    WSTYLE *St = n->Style;
    C->LastBg = -1;
    C->Escape = 0;
    if (!St || C->Depth > 110) return 0;
    if (Replaced(n)) {
        LONG w;
        ULONG first = C->L->Count;
        LONG h = EmitReplaced(C, n, x, y, W, &w, TRUE);
        if (St->TransX || St->TransY) Shift(C, first, St->TransXPct ? w * St->TransX / 100 : St->TransX, St->TransYPct ? h * St->TransY / 100 : St->TransY);
        return h;
    }
    C->Depth++;
    if (n->Id) n->Y = y + 1;
    ULONG first = C->L->Count;
    ULONG absBase = C->AbsCount;
    BOOLEAN cb = St->Position != POS_STATIC || n == C->D->Root;      /* a containing block for positioned boxes inside */
    LONG bg = -1;
    BOOLEAN border = St->Border[0] || St->Border[1] || St->Border[2] || St->Border[3];
    if (GetA(St->Background) || St->Grad || border || GetA(St->Shadow)) {
        bg = ItemAdd(C, DI_RECT);
        if (bg >= 0) {
            DITEM *it = &C->L->Items[bg];
            it->Elem = n;
            it->X = x; it->Y = y; it->W = W;
            it->Back = St->Background;
            it->Grad = St->Grad;
            it->Shadow = St->Shadow;
            it->ShadowX = St->ShadowX;
            it->ShadowY = St->ShadowY;
            it->ShadowBlur = St->ShadowBlur;
            it->Color = St->BorderColor;
            it->Len = (ULONG)St->Border[0] | ((ULONG)St->Border[1] << 8) | ((ULONG)St->Border[2] << 16) | ((ULONG)St->Border[3] << 24);
            it->Style = St->Radius;
            it->Link = NULL;
        }
    }
    LONG pt = Res(St->Padding[0], W), pr = Res(St->Padding[1], W), pb = Res(St->Padding[2], W), pl = Res(St->Padding[3], W);
    LONG cx = x + St->Border[3] + pl, cy = y + St->Border[0] + pt, cw = MAX(W - St->Border[1] - St->Border[3] - pl - pr, 0);
    LONG vb = pt + pb + St->Border[0] + St->Border[2];                 /* the box's vertical padding and borders */
    LONG defH = St->Height.U == U_PX ? (St->BorderBox ? MAX(St->Height.V - vb, 0) : St->Height.V) : -1;
    LONG maxH = St->MaxHeight.U == U_PX ? (St->BorderBox ? MAX(St->MaxHeight.V - vb, 0) : St->MaxHeight.V) : -1;
    LONG minH = St->MinHeight.U == U_PX ? (St->BorderBox ? MAX(St->MinHeight.V - vb, 0) : St->MinHeight.V) : 0;
    if (defH >= 0 && maxH >= 0) defH = MIN(defH, maxH);
    /* overflow: hidden with a height: what doesn't fit is cut off */
    LONG clip = -1;
    if (St->Overflow && (defH >= 0 || maxH >= 0) && St->Display != D_TABLE) {
        clip = ItemAdd(C, DI_CLIP);
        if (clip >= 0) { C->L->Items[clip].X = x; C->L->Items[clip].Y = y; C->L->Items[clip].W = W; C->L->Items[clip].Link = NULL; }
    }
    /* a new block formatting context: floats inside stay inside */
    BOOLEAN item = n->Parent && n->Parent->Style && n->Parent->Style->Inner;
    BOOLEAN bfc = St->Display == D_CELL || St->Display == D_INLINE_BLOCK || St->Float || St->Overflow || n == C->D->Root ||
                  n->Tag == TAG_TD || n->Tag == TAG_TH || St->Display == D_TABLE || St->Inner || item || St->Position >= POS_ABSOLUTE;
    ULONG saveBase = C->FloatBase, saveCount = C->FloatCount;
    if (bfc) C->FloatBase = C->FloatCount;
    WNODE *saveLink = C->Link;
    WNODE *saveElem = C->Elem;
    C->Elem = n;
    ULONG saveBack = C->Back;
    C->Back = 0;
    if (n->Tag == TAG_A && WebAttr(n, "href")) C->Link = n;
    LONG ch, escape = 0;
    if (St->Display == D_TABLE) {
        ch = LayoutTable(C, n, x, y, W);
        ch -= St->Border[0] + St->Border[2];            /* the table drew its own borders' room */
        cy = y + St->Border[0];
        pt = pb = 0;
    } else if (St->Inner == IN_FLEX) {
        ch = LayoutFlex(C, n, cx, cy, cw, defH >= 0 ? defH : minH ? minH : -1);
    } else if (St->Inner == IN_GRID) {
        ch = LayoutGrid(C, n, cx, cy, cw);
    } else {
        FLOW f;
        memset(&f, 0, sizeof(f));
        f.Left = cx; f.Right = cx + cw; f.Y = cy;
        f.Align = St->TextAlign;
        for (WNODE *c = n->First; c; c = c->Next) FlowNode(C, &f, c);
        EndLine(C, &f);
        ch = f.Y - cy;
        if (pb || St->Border[2] || St->Inner) ch += f.Margin; else escape = f.Margin;
        if (bfc) { LONG fb = FloatsBottom(C, 3); if (fb > cy + ch) ch = fb - cy; }
    }
    C->Link = saveLink;
    C->Elem = saveElem;
    C->Back = saveBack;
    if (bfc) { C->FloatBase = saveBase; C->FloatCount = saveCount; }
    if (St->Display != D_TABLE) {
        if (defH >= 0 && (St->Overflow || ch < defH)) ch = St->Overflow ? defH : MAX(ch, defH);
        if (maxH >= 0 && clip >= 0) ch = MIN(ch, maxH);
        ch = MAX(ch, minH);
    }
    LONG h = ch + pt + pb + St->Border[0] + St->Border[2];
    if (St->Display == D_TABLE) h = ch + St->Border[0] + St->Border[2];
    if (bg >= 0) C->L->Items[bg].H = h;
    if (clip >= 0) {
        C->L->Items[clip].H = h;
        LONG u = ItemAdd(C, DI_UNCLIP);
        if (u >= 0) C->L->Items[u].Link = NULL;
    }
    if (St->Display == D_LIST_ITEM) ListMarker(C, n, x, y + St->Border[0] + pt, first);
    /* positioned boxes inside, now that this box's size is known */
    if (cb) {
        if (n == C->D->Root) LayoutAbsFrom(C, absBase, 0, 0, C->ViewW, MAX(h, C->ViewH));
        else LayoutAbsFrom(C, absBase, x + St->Border[3], y + St->Border[0], W - St->Border[1] - St->Border[3], h - St->Border[0] - St->Border[2]);
    }
    /* position: relative and transform: translate() move the box without moving anything else */
    LONG dx = 0, dy = 0;
    if (St->Position == POS_RELATIVE) {
        dx = St->Inset[3].U != U_AUTO ? Res(St->Inset[3], W) : St->Inset[1].U != U_AUTO ? -Res(St->Inset[1], W) : 0;
        dy = St->Inset[0].U == U_PX ? St->Inset[0].V : St->Inset[2].U == U_PX ? -St->Inset[2].V : 0;
    }
    dx += St->TransXPct ? W * St->TransX / 100 : St->TransX;
    dy += St->TransYPct ? h * St->TransY / 100 : St->TransY;
    if (dx || dy) Shift(C, first, dx, dy);
    /* position: sticky (Milestone 31): remember the box; painting moves it as the page scrolls */
    if (St->Position == POS_STICKY && St->Inset[0].U != U_AUTO && first < C->L->Count && C->L->PinCount < WEB_MAX_PINS) {
        WPIN *p = &C->L->Pins[C->L->PinCount++];
        memset(p, 0, sizeof(*p));
        p->From = first; p->To = C->L->Count;
        p->Kind = PIN_STICKY;
        p->Top = Res(St->Inset[0], C->ViewH);
        p->Y0d = y + dy - C->L->Items[first].Y;
        p->H = h;
        p->Parent = n->Parent;
    }
    for (ULONG i = 0; i < C->L->PinCount; i++) {
        WPIN *p = &C->L->Pins[i];
        if (p->Kind == PIN_STICKY && !p->HaveCb && p->Parent == n && p->From < C->L->Count) {
            p->CbD = y + dy + h - St->Border[2] - pb - C->L->Items[p->From].Y;
            p->HaveCb = TRUE;
        }
    }
    C->Depth--;
    C->LastBg = bg;
    C->Escape = escape;
    return h;
}

/* a block-level child in a flow */
static VOID BlockChild(LCTX *C, FLOW *F, WNODE *n)
{
    WSTYLE *St = n->Style;
    EndLine(C, F);
    LONG cw = F->Right - F->Left;
    if (St->Clear) {
        LONG fb = FloatsBottom(C, St->Clear);
        if (fb > F->Y + F->Margin) { F->Y = fb; F->Margin = 0; }
    }
    LONG mt = Res(St->Margin[0], cw), mb = Res(St->Margin[2], cw);
    LONG y = F->Y + (mt >= 0 && F->Margin >= 0 ? MAX(mt, F->Margin) : mt + F->Margin);
    LONG xoff, w;
    LONG left = F->Left, width = cw;
    if (St->Display == D_TABLE || St->Overflow) {
        /* boxes that start a formatting context sit beside floats, not under them */
        LONG l = F->Left, r = F->Right;
        Avail(C, y, 1, &l, &r);
        if (r - l >= 100) { left = l; width = r - l; }
    }
    if (St->Display == D_TABLE && St->Width.U == U_AUTO) {
        LONG mn, mx;
        TableMeasure(C, n, width, &mn, &mx);
        LONG ml = Res(St->Margin[3], width), mr = Res(St->Margin[1], width);
        w = MIN(mx, width - MAX(ml, 0) - MAX(mr, 0));
        w = MAX(w, mn);
        BOOLEAN la = St->Margin[3].U == U_AUTO, ra = St->Margin[1].U == U_AUTO;
        if ((la && ra) || F->Align == TA_CENTER) xoff = MAX((width - w) / 2, 0);
        else if (la || F->Align == TA_RIGHT) xoff = MAX(width - w - MAX(mr, 0), 0);
        else xoff = ml;
    } else {
        BlockGeom(St, width, &xoff, &w);
        if (St->Display == D_TABLE && F->Align == TA_CENTER && St->Margin[3].U != U_AUTO && !St->Margin[3].V) xoff = MAX((width - w) / 2, 0);
    }
    ULONG before = C->L->Count;
    LONG h = LayoutBlock(C, n, left + xoff, y, w);
    LONG esc = C->Escape;
    if (!h && C->L->Count == before) {
        /* an empty block: its margins collapse through it */
        F->Margin = MAX(MAX(F->Margin, mt), MAX(mb, esc));
        return;
    }
    F->Y = y + h;
    F->Margin = MAX(mb, esc);
}

static VOID PlaceFloat(LCTX *C, FLOW *F, WNODE *n)
{
    WSTYLE *St = n->Style;
    LONG cw = F->Right - F->Left;
    LONG ml = Res(St->Margin[3], cw), mr = Res(St->Margin[1], cw), mt = Res(St->Margin[0], cw), mb = Res(St->Margin[2], cw);
    if (St->Margin[3].U == U_AUTO) ml = 0;
    if (St->Margin[1].U == U_AUTO) mr = 0;
    LONG w;
    if (Replaced(n)) EmitReplaced(C, n, 0, 0, cw, &w, FALSE);
    else if (St->Width.U != U_AUTO) { LONG xo; BlockGeom(St, cw, &xo, &w); }
    else {
        LONG mn, mx;
        C->Depth++;
        Measure(C, n, &mn, &mx, cw);
        C->Depth--;
        w = MAX(MIN(mx, cw - ml - mr), mn);
        if (St->MaxWidth.U != U_AUTO) w = MIN(w, Res(St->MaxWidth, cw));
    }
    w = MAX(MIN(w, cw), 1);
    ULONG first = C->L->Count;
    WNODE *saveLink = C->Link;
    WNODE *saveElem = C->Elem;
    C->Elem = n;
    LONG h = LayoutBlock(C, n, 0, 0, w);
    C->Link = saveLink;
    C->Elem = saveElem;
    LONG y0 = F->Open ? F->Top : F->Y + F->Margin;
    LONG tw = w + ml + mr, th = h + mt + mb, x = F->Left;
    for (int tries = 0; tries < 40; tries++) {
        LONG l = F->Left, r = F->Right;
        Avail(C, y0, th, &l, &r);
        if (r - l >= tw || (l == F->Left && r == F->Right)) { x = St->Float == 1 ? l + ml : r - mr - w; break; }
        LONG nb = NextFloatBottom(C, y0);
        if (nb < 0) { x = St->Float == 1 ? l + ml : r - mr - w; break; }
        y0 = nb;
    }
    Shift(C, first, x, y0 + mt);
    if (C->FloatCount < MAX_FLOATS) {
        WFLOAT *fl = &C->Floats[C->FloatCount++];
        fl->X0 = x - ml; fl->X1 = x + w + mr; fl->Top = y0; fl->Bottom = y0 + th; fl->Side = St->Float == 1 ? 1 : 2;
    }
}

static VOID InlineBox(LCTX *C, FLOW *F, WNODE *n)
{
    WSTYLE *St = n->Style;
    LONG cw = F->Right - F->Left;
    LONG ml = Res(St->Margin[3], cw), mr = Res(St->Margin[1], cw), mt = Res(St->Margin[0], cw), mb = Res(St->Margin[2], cw);
    if (St->Margin[3].U == U_AUTO) ml = 0;
    if (St->Margin[1].U == U_AUTO) mr = 0;
    LONG w;
    if (Replaced(n)) {
        LONG h0 = EmitReplaced(C, n, 0, 0, cw, &w, FALSE);
        if (!w && !h0) return;
    } else if (St->Width.U != U_AUTO) { LONG xo; BlockGeom(St, cw, &xo, &w); }
    else {
        LONG mn, mx;
        C->Depth++;
        Measure(C, n, &mn, &mx, cw);
        C->Depth--;
        w = MAX(MIN(mx, cw - ml - mr), mn);
        if (St->MaxWidth.U != U_AUTO) w = MIN(w, Res(St->MaxWidth, cw));
    }
    w = MAX(w, 1);
    LONG x = BeginAtom(C, F, w + ml + mr, 20, FALSE, 4);
    ULONG first = C->L->Count;
    LONG h = LayoutBlock(C, n, x + ml, 0, w);
    LONG total = h + mt + mb;
    LONG asc = total, desc = 0;
    UCHAR va = St->VAlign;
    if (Replaced(n) && n->Tag != TAG_IMG) { asc = total - 6; desc = 6; }        /* controls: text baseline inside them */
    if (va == VA_MIDDLE) { asc = total / 2 + 4; desc = total - asc; }
    else if (va == VA_BOTTOM || va == VA_TOP) { asc = total - 4; desc = 4; }
    Shift(C, first, 0, -asc + mt);
    EndAtom(F, w + ml + mr, asc, desc);
}

static VOID FlowNode(LCTX *C, FLOW *F, WNODE *n)
{
    if (n->Type == N_TEXT) { FlowText(C, F, n); return; }
    WSTYLE *St = n->Style;
    if (!St || St->Display == D_NONE || St->Hidden == 1) return;
    if (C->Depth > 110) return;
    if (n->Tag == TAG_BR) {
        ForceBreak(C, F, n->Parent && n->Parent->Style ? n->Parent->Style : St);
        if (St->Clear) { LONG fb = FloatsBottom(C, St->Clear); if (fb > F->Y) F->Y = fb; }
        return;
    }
    if (n->Tag == TAG_WBR) return;
    if (Positioned(St)) {
        /* out of the flow: placed by its containing block, or here when it has no top or bottom */
        if (St->Inset[0].U == U_AUTO && St->Inset[2].U == U_AUTO && St->Position == POS_ABSOLUTE) {
            LONG sx = F->Open ? F->X : F->Left;
            LONG cw = F->Right - F->Left;
            LONG xs = St->Inset[3].U != U_AUTO ? F->Left + Res(St->Inset[3], cw) : sx;
            if (St->Inset[3].U == U_AUTO && St->Inset[1].U != U_AUTO) xs = F->Left;
            ULONG first = C->L->Count;
            WNODE *saveLink = C->Link, *saveElem = C->Elem;
            LONG w;
            if (St->Width.U != U_AUTO || Replaced(n)) { LONG xo; if (Replaced(n)) EmitReplaced(C, n, 0, 0, cw, &w, FALSE); else BlockGeom(St, cw, &xo, &w); }
            else { LONG mn, mx; C->Depth++; Measure(C, n, &mn, &mx, cw); C->Depth--; w = MAX(MIN(mx, cw), MIN(mn, cw)); }
            if (St->Inset[3].U == U_AUTO && St->Inset[1].U != U_AUTO) xs = F->Right - Res(St->Inset[1], cw) - w;
            LayoutBlock(C, n, xs, 0, MAX(w, 1));
            C->Link = saveLink; C->Elem = saveElem;
            Shift(C, first, 0, F->Open ? -F->Asc : F->Y + F->Margin);
        } else QueueAbs(C, n, F->Open ? F->X : F->Left, F->Open ? F->Top : F->Y + F->Margin);
        return;
    }
    if (St->Float) {
        if (F->Open && F->First != C->L->Count) {
            if (F->DeferCount < ARRAYSIZE(F->Defer)) F->Defer[F->DeferCount++] = n;
            return;
        }
        if (F->Open) F->Open = FALSE;             /* an empty line: start it again beside the float */
        PlaceFloat(C, F, n);
        return;
    }
    if (Replaced(n)) {
        if (BlockLevel(St)) BlockChild(C, F, n);
        else InlineBox(C, F, n);
        return;
    }
    if (BlockLevel(St)) { BlockChild(C, F, n); return; }
    if (St->Display == D_INLINE_BLOCK) { InlineBox(C, F, n); return; }
    /* an inline element */
    if (n->Id || n->Tag == TAG_A) n->Y = (F->Open ? F->Top : F->Y + F->Margin) + 1;
    WNODE *saveLink = C->Link;
    WNODE *saveElem = C->Elem;
    C->Elem = n;
    ULONG saveBack = C->Back;
    if (n->Tag == TAG_A && WebAttr(n, "href")) C->Link = n;
    if (GetA(St->Background)) C->Back = St->Background;
    LONG cw = F->Right - F->Left;
    LONG lead = Res(St->Margin[3], cw) + Res(St->Padding[3], cw) + St->Border[3];
    LONG trail = Res(St->Margin[1], cw) + Res(St->Padding[1], cw) + St->Border[1];
    if (lead > 0) { if (F->Open) F->X += lead; else F->Indent += lead; }
    C->Depth++;
    for (WNODE *c = n->First; c; c = c->Next) FlowNode(C, F, c);
    C->Depth--;
    if (trail > 0 && F->Open) F->X += trail;
    C->Link = saveLink;
    C->Elem = saveElem;
    C->Back = saveBack;
}

/* ------------------------------------------------------------ the whole page */
VOID WebFreeLayout(WLAYOUT *L)
{
    if (L->Items) ExFreePool(L->Items);
    memset(L, 0, sizeof(*L));
}

VOID WebLayout(WDOC *D, WLAYOUT *L, LONG Width)
{
    LCTX *C = ExAllocatePoolZero(NonPagedPool, sizeof(LCTX), 'tyLW');
    if (!C) return;
    L->Count = 0;
    L->PinCount = 0;
    C->D = D;
    C->L = L;
    L->Width = Width;
    C->ViewW = Width;
    C->ViewH = D->ViewportHeight > 0 ? D->ViewportHeight : 600;
    LONG h = 0;
    if (D->Root && D->Root->Style) h = LayoutBlock(C, D->Root, 0, 0, Width);
    /* fixed boxes: placed against the window at the top of the page */
    for (ULONG i = 0; i < C->FixedCount; i++) {
        ULONG from = L->Count;
        PlaceAbs(C, C->Fixed[i].N, C->Fixed[i].X, C->Fixed[i].Y, 0, 0, Width, C->ViewH);
        if (L->Count > from && L->PinCount < WEB_MAX_PINS) {     /* Milestone 31: they stay put as the page scrolls */
            WPIN *p = &L->Pins[L->PinCount++];
            memset(p, 0, sizeof(*p));
            p->From = from; p->To = L->Count;
            p->Kind = PIN_FIXED;
        }
    }
    LONG fb = FloatsBottom(C, 3);
    L->Height = MAX(h + C->Escape, fb) + 8;
    L->Background = GetA(D->BodyBackground) ? D->BodyBackground | 0xFF000000u : RGB(255, 255, 255);
    ExFreePool(C);
}

/* ------------------------------------------------------------ painting */
static PAPXIMAGE ScaleImage(WIMG *im, LONG DW, LONG DH)
{
    PAPXIMAGE o = ExAllocatePoolWithTag(NonPagedPool, sizeof(APXIMAGE) + (SIZE_T)DW * DH * 4, 'gmIW');
    if (!o) return NULL;
    o->Width = DW; o->Height = DH; o->HotX = o->HotY = 0;
    o->Bits = (PULONG)(o + 1);
    LONG SW = im->Width, SH = im->Height;
    const ULONG *Src = im->Pixels;
    for (LONG y = 0; y < DH; y++) {
        PULONG row = o->Bits + y * DW;
        LONG y0 = y * SH / DH, y1 = MAX(y0 + 1, (y + 1) * SH / DH);
        LONG sy = MAX(1, (y1 - y0) / 3);
        for (LONG x = 0; x < DW; x++) {
            LONG x0 = x * SW / DW, x1 = MAX(x0 + 1, (x + 1) * SW / DW);
            LONG sx = MAX(1, (x1 - x0) / 3);
            ULONG a = 0, r = 0, g = 0, b = 0, n = 0;
            for (LONG yy = y0; yy < y1; yy += sy)
                for (LONG xx = x0; xx < x1; xx += sx) {
                    ULONG c = Src[yy * SW + xx];
                    ULONG ca = GetA(c);
                    a += ca; r += GetR(c) * ca / 255; g += GetG(c) * ca / 255; b += GetB(c) * ca / 255; n++;
                }
            row[x] = ARGB(a / n, r / n, g / n, b / n);
        }
    }
    return o;
}

static VOID DrawBox(PSURFACE S, RECT r, ULONG Fill, ULONG Edge);

/* a form control the page gave its own background, corners or border (Milestone 31) */
static VOID StyledBox(PSURFACE S, DITEM *it, RECT r, BOOLEAN Hot, BOOLEAN Focus)
{
    LONG rad = MIN((LONG)it->Radius, MIN(it->W, it->H) / 2);
    if (GetA(it->Shadow)) {
        RECT sr = { r.left + it->ShadowX, r.top + it->ShadowY + 1, r.right + it->ShadowX, r.bottom + it->ShadowY + 1 };
        GdiRoundRect(S, sr, rad, (it->Shadow & 0xFFFFFF) | 0x50000000u, (it->Shadow & 0xFFFFFF) | 0x50000000u);
    }
    if (GetA(it->Back)) GdiRoundRect(S, r, rad, it->Back, it->Back);
    else if (!it->Grad) GdiRoundRect(S, r, rad, RGB(255, 255, 255), RGB(255, 255, 255));
    if (it->Grad) GdiGradient(S, r, rad, it->Grad);
    if (Hot) GdiRoundRect(S, r, rad, ARGB(40, 255, 255, 255), ARGB(40, 255, 255, 255));
    if (Focus) { GdiRoundFrame(S, r, rad, RGB(0, 120, 215)); GdiRoundFrame(S, InflateRectR(r, -1), MAX(rad - 1, 0), ARGB(120, 0, 120, 215)); }
    else if (it->EdgeW) GdiRoundFrame(S, r, rad, it->Edge | 0xFF000000u);
}

static VOID DrawBox(PSURFACE S, RECT r, ULONG Fill, ULONG Edge)
{
    GdiFillRect(S, r, Fill);
    GdiFillRect(S, MakeRect(r.left, r.top, r.right - r.left, 1), Edge);
    GdiFillRect(S, MakeRect(r.left, r.bottom - 1, r.right - r.left, 1), Edge);
    GdiFillRect(S, MakeRect(r.left, r.top, 1, r.bottom - r.top), Edge);
    GdiFillRect(S, MakeRect(r.right - 1, r.top, 1, r.bottom - r.top), Edge);
}

/* ------------------------------------------------------------ fixed and sticky boxes (Milestone 31) */
/* the innermost pinned range an item is in, or -1 */
static int PinOwner(WLAYOUT *L, ULONG k)
{
    int best = -1;
    for (ULONG p = 0; p < L->PinCount; p++)
        if (k >= L->Pins[p].From && k < L->Pins[p].To && (best < 0 || L->Pins[p].From >= L->Pins[best].From)) best = (int)p;
    return best;
}

static LONG PinShift(WLAYOUT *L, WPIN *P, LONG ScrollY)
{
    if (P->Kind == PIN_FIXED) return ScrollY;
    if (P->From >= L->Count) return 0;
    LONG anchor = L->Items[P->From].Y;
    LONG y0 = anchor + P->Y0d;
    LONG cb = P->HaveCb ? anchor + P->CbD : L->Height;
    LONG off = ScrollY + P->Top - y0;
    off = MIN(off, cb - y0 - P->H);
    return MAX(off, 0);
}

/* how far an item is moved down the page by the fixed and sticky boxes it is in */
LONG WebItemShift(WLAYOUT *L, ULONG k, LONG ScrollY)
{
    LONG d = 0;
    for (ULONG p = 0; p < L->PinCount; p++)
        if (k >= L->Pins[p].From && k < L->Pins[p].To) d += PinShift(L, &L->Pins[p], ScrollY);
    return d;
}

static VOID PaintRange(WLAYOUT *L, PSURFACE S, RECT View, LONG ScrollY0, WNODE *Focus, BOOLEAN CaretOn, WNODE *Hot, int Pin)
{
    LONG vh = View.bottom - View.top;
    RECT clips[32];
    int depth = 0;
    RECT outer = S->Clip;
    ULONG from = Pin >= 0 ? L->Pins[Pin].From : 0, to = Pin >= 0 ? MIN(L->Pins[Pin].To, L->Count) : L->Count;
    for (ULONG k = from; k < to; k++) {
        DITEM *it = &L->Items[k];
        if (L->PinCount && PinOwner(L, k) != Pin) continue;
        LONG ScrollY = L->PinCount ? ScrollY0 - WebItemShift(L, k, ScrollY0) : ScrollY0;
        if (it->Kind == DI_CLIP) {                         /* overflow: hidden */
            if (depth < 32) clips[depth] = S->Clip;
            depth++;
            RECT r = MakeRect(View.left + it->X, View.top + it->Y - ScrollY, it->W, it->H), c = S->Clip, nc;
            if (!IntersectRect(&nc, &c, &r)) nc = (RECT){ 0, 0, 0, 0 };
            GdiSetClip(S, &nc);
            continue;
        }
        if (it->Kind == DI_UNCLIP) {
            if (depth > 0) { depth--; GdiSetClip(S, depth < 32 ? &clips[depth] : &outer); }
            continue;
        }
        if (S->Clip.right <= S->Clip.left) continue;
        LONG top = it->Y, bottom = it->Y + it->H;
        if (it->Kind == DI_TEXT && it->Font) { top = it->Y - it->Font->Ascent - 2; bottom = it->Y + it->Font->Descent + 3; }
        if (bottom < ScrollY || top > ScrollY + vh) continue;
        LONG sx = View.left + it->X, sy = View.top + it->Y - ScrollY;
        RECT r = MakeRect(sx, sy, it->W, it->H);
        switch (it->Kind) {
        case DI_RECT: {
            ULONG bt = it->Len & 255, br = (it->Len >> 8) & 255, bb = (it->Len >> 16) & 255, bl = it->Len >> 24;
            ULONG c = it->Color | 0xFF000000u;
            LONG rad = it->Style && it->W > 2 && it->H > 2 ? MIN((LONG)it->Style, MIN(it->W, it->H) / 2) : 0;
            if (GetA(it->Shadow) && it->W > 2 && it->H > 2) {       /* box-shadow: soft layers out from the box */
                LONG blur = MAX((LONG)it->ShadowBlur, 1), steps = MIN(blur, 12L);
                ULONG a = GetA(it->Shadow);
                for (LONG k = steps; k >= 1; k--) {
                    LONG grow = blur * k / steps / 2;
                    ULONG la = a * 2 / (ULONG)(steps + 2);
                    RECT sr = { r.left + it->ShadowX - grow, r.top + it->ShadowY - grow, r.right + it->ShadowX + grow, r.bottom + it->ShadowY + grow };
                    GdiRoundRect(S, sr, rad + grow, (it->Shadow & 0xFFFFFF) | (la << 24), (it->Shadow & 0xFFFFFF) | (la << 24));
                }
            }
            if (it->Grad) {                                       /* linear-/radial-gradient() */
                if (GetA(it->Back)) GdiRoundRect(S, r, rad, it->Back, it->Back);
                GdiGradient(S, r, rad, it->Grad);
                if (bt || br || bb || bl) GdiRoundFrame(S, r, rad, c);
                break;
            }
            if (rad) {                                            /* border-radius */
                if (GetA(it->Back)) GdiRoundRect(S, r, rad, it->Back, it->Back);
                if (bt || br || bb || bl) GdiRoundFrame(S, r, rad, c);
                break;
            }
            if (GetA(it->Back)) GdiFillRect(S, r, it->Back);
            if (bt) GdiFillRect(S, MakeRect(r.left, r.top, it->W, (LONG)bt), c);
            if (bb) GdiFillRect(S, MakeRect(r.left, r.bottom - (LONG)bb, it->W, (LONG)bb), c);
            if (bl) GdiFillRect(S, MakeRect(r.left, r.top, (LONG)bl, it->H), c);
            if (br) GdiFillRect(S, MakeRect(r.right - (LONG)br, r.top, (LONG)br, it->H), c);
            break;
        }
        case DI_TEXT: {
            ULONG c = it->Color | 0xFF000000u;
            FontDrawN(S, it->Font, sx, sy, it->Text, it->Len, c);
            if (it->Underline || (it->Link && it->Link == Hot))
                GdiFillRect(S, MakeRect(sx - it->Style, sy + MAX(1, it->Font->Descent / 2), it->W + it->Style, 1), c);
            if (it->Strike) GdiFillRect(S, MakeRect(sx, sy - it->Font->Ascent / 3, it->W, 1), c);
            break;
        }
        case DI_IMAGE: {
            WIMG *im = it->Node ? it->Node->Img : NULL;
            if (im && im->State == IMG_READY && im->Pixels && it->W > 0 && it->H > 0) {
                if (!im->Scaled || im->Scaled->Width != it->W || im->Scaled->Height != it->H) {
                    if (im->Scaled) ExFreePool(im->Scaled);
                    im->Scaled = ScaleImage(im, it->W, it->H);
                }
                if (im->Scaled) GdiDrawImage(S, im->Scaled, sx, sy, 255);
            } else {
                DrawBox(S, r, RGB(242, 242, 242), RGB(200, 200, 200));
            }
            if (it->Link && it->Link == Hot) {
                GdiFillRect(S, MakeRect(sx, sy + it->H - 2, it->W, 2), RGB(0, 102, 204));
            }
            break;
        }
        case DI_INPUT: {
            WNODE *n = it->Node;
            BOOLEAN focus = n == Focus;
            if (it->Styled) StyledBox(S, it, r, FALSE, focus);
            else DrawBox(S, r, RGB(255, 255, 255), focus ? RGB(0, 120, 215) : RGB(122, 122, 122));
            PCSTR v = n->Value ? n->Value : n->Tag == TAG_TEXTAREA ? "" : WebAttr(n, "value");
            ULONG vl = n->Value ? n->ValueLen : v ? (ULONG)strlen(v) : 0;
            ULONG col = it->Styled ? it->Color | 0xFF000000u : RGB(0, 0, 0);
            ULONG ink = col;
            if (!vl && !focus) { v = WebAttr(n, "placeholder"); vl = v ? (ULONG)strlen(v) : 0; col = RGB(130, 130, 130); }
            LONG ipad = it->Styled ? MAX((LONG)it->Radius / 2, 3) + 3 : 3;
            RECT clip = S->Clip, inner = MakeRect(r.left + ipad, r.top + 2, it->W - 2 * ipad, it->H - 4), ic;
            if (!IntersectRect(&ic, &clip, &inner)) break;
            GdiSetClip(S, &ic);
            PAPXFONT f = it->Font;
            BOOLEAN pw = n->Tag == TAG_INPUT && !_stricmp(InputType(n), "password");
            CHAR dots[128];
            if (pw && col == ink) { ULONG m = MIN(vl, 127u); memset(dots, '*', m); dots[m] = 0; v = dots; vl = m; }
            if (it->Style == 1) {
                /* a text area: simple wrapping by lines */
                LONG y = r.top + 3 + f->Ascent;
                ULONG i = 0;
                while (v && i < vl && y < r.bottom + f->LineHeight) {
                    ULONG j = i, lastSpace = 0;
                    while (j < vl && v[j] != '\n') {
                        if (FontMeasureN(f, v + i, j - i + 1) > it->W - 8) break;
                        if (v[j] == ' ') lastSpace = j;
                        j++;
                    }
                    if (j < vl && v[j] != '\n' && lastSpace > i) j = lastSpace + 1;
                    FontDrawN(S, f, r.left + 4, y, v + i, j - i, col);
                    if (focus && CaretOn && j >= vl) GdiFillRect(S, MakeRect(r.left + 4 + FontMeasureN(f, v + i, j - i), y - f->Ascent, 1, f->Ascent + f->Descent), RGB(0, 0, 0));
                    i = j < vl && v[j] == '\n' ? j + 1 : j;
                    y += f->LineHeight;
                }
                if (focus && CaretOn && (!v || !vl || v[vl - 1] == '\n'))
                    GdiFillRect(S, MakeRect(r.left + 4, y - f->Ascent - (vl ? 0 : 0), 1, f->Ascent + f->Descent), RGB(0, 0, 0));
            } else {
                LONG tw = v ? FontMeasureN(f, v, vl) : 0;
                LONG x = r.left + ipad + 1;
                if (tw > it->W - 2 * ipad - 4 && focus) x -= tw - (it->W - 2 * ipad - 4);
                LONG base = r.top + (it->H + f->Ascent - f->Descent) / 2;
                if (v) FontDrawN(S, f, x, base, v, vl, col);
                if (focus && CaretOn) GdiFillRect(S, MakeRect(x + (col == ink ? tw : 0), base - f->Ascent, 1, f->Ascent + f->Descent), ink);
            }
            GdiSetClip(S, &clip);
            break;
        }
        case DI_BUTTON: {
            BOOLEAN hot = it->Node == Hot;
            ULONG ink = RGB(0, 0, 0);
            if (it->Styled) { StyledBox(S, it, r, hot, FALSE); ink = it->Color | 0xFF000000u; }
            else {
                GdiGradientRect(S, r, hot ? RGB(236, 244, 252) : RGB(242, 242, 242), hot ? RGB(220, 236, 252) : RGB(222, 222, 222));
                DrawBox(S, r, 0, hot ? RGB(60, 127, 177) : RGB(160, 160, 160));
            }
            PAPXFONT f = it->Font;
            LONG base = r.top + (it->H + f->Ascent - f->Descent) / 2;
            if (it->Style == 1) {
                RECT clip = S->Clip, inner = MakeRect(r.left + 2, r.top, it->W - 22, it->H), ic;
                if (IntersectRect(&ic, &clip, &inner)) { GdiSetClip(S, &ic); FontDrawN(S, f, r.left + 6, base, it->Text, it->Len, ink); GdiSetClip(S, &clip); }
                LONG ax = r.right - 15, ay = r.top + it->H / 2 - 2;
                for (LONG i = 0; i < 4; i++) GdiFillRect(S, MakeRect(ax + i, ay + i, 7 - 2 * i, 1), RGB(60, 60, 60));
            } else {
                LONG tw = FontMeasureN(f, it->Text, it->Len);
                FontDrawN(S, f, r.left + (it->W - tw) / 2, base, it->Text, it->Len, ink);
            }
            break;
        }
        case DI_CHECK: {
            WNODE *n = it->Node;
            DrawBox(S, r, RGB(255, 255, 255), RGB(110, 110, 110));
            if (n->Checked) {
                if (it->Style == 1) GdiFillRect(S, MakeRect(sx + 4, sy + 4, 5, 5), RGB(30, 30, 30));
                else for (LONG i = 0; i < 3; i++) {
                    GdiLine(S, sx + 3, sy + 6 + i - 1, sx + 5, sy + 8 + i - 1, RGB(30, 30, 30));
                    GdiLine(S, sx + 5, sy + 8 + i - 1, sx + 10, sy + 3 + i - 1, RGB(30, 30, 30));
                }
            }
            break;
        }
        case DI_BULLET: {
            ULONG c = it->Color | 0xFF000000u;
            if (it->Style == LS_SQUARE) GdiFillRect(S, r, c);
            else if (it->Style == LS_CIRCLE) GdiRoundFrame(S, r, it->W / 2, c);
            else GdiRoundRect(S, r, it->W / 2, c, c);
            break;
        }
        }
    }
    GdiSetClip(S, &outer);
}

VOID WebPaint(WLAYOUT *L, PSURFACE S, RECT View, LONG ScrollY, WNODE *Focus, BOOLEAN CaretOn, WNODE *Hot)
{
    GdiFillRect(S, View, L->Background);
    L->PaintScroll = ScrollY;
    PaintRange(L, S, View, ScrollY, Focus, CaretOn, Hot, -1);
    /* sticky boxes over the page, then fixed ones over everything */
    for (int kind = PIN_STICKY; kind <= PIN_FIXED; kind++)
        for (ULONG p = 0; p < L->PinCount; p++)
            if (L->Pins[p].Kind == kind) PaintRange(L, S, View, ScrollY, Focus, CaretOn, Hot, (int)p);
}

/* the order to test items in for the mouse: fixed boxes, then sticky ones, then the page, each topmost first */
static BOOLEAN HitOrder(WLAYOUT *L, ULONG *Pos, ULONG *K)
{
    ULONG n = L->Count, passes = L->PinCount ? 3 : 1;
    while (*Pos < passes * n) {
        ULONG pass = *Pos / n, k = n - 1 - *Pos % n;
        (*Pos)++;
        if (!L->PinCount) { *K = k; return TRUE; }
        int owner = PinOwner(L, k);
        int kind = owner >= 0 ? L->Pins[owner].Kind : 0;
        if (kind == (pass == 0 ? PIN_FIXED : pass == 1 ? PIN_STICKY : 0)) { *K = k; return TRUE; }
    }
    return FALSE;
}

DITEM *WebHitTest(WLAYOUT *L, LONG X, LONG Y0)
{
    ULONG pos = 0, k;
    while (HitOrder(L, &pos, &k)) {
        DITEM *it = &L->Items[k];
        LONG Y = Y0 - (L->PinCount ? WebItemShift(L, k, L->PaintScroll) : 0);
        BOOLEAN control = it->Node && ((it->Kind != DI_IMAGE && it->Kind != DI_TEXT) || it->Node->Tag == TAG_INPUT);
        if (!it->Link && !control) continue;
        LONG top = it->Y, bottom = it->Y + it->H;
        if (it->Kind == DI_TEXT && it->Font) { top = it->Y - it->Font->Ascent - 1; bottom = it->Y + it->Font->Descent + 1; }
        if (X >= it->X && X < it->X + it->W && Y >= top && Y < bottom) return it;
    }
    return NULL;
}

/* Milestone 31: the innermost element at a point, for :hover */
WNODE *WebHitElement(WLAYOUT *L, LONG X, LONG Y0)
{
    ULONG pos = 0, k;
    while (HitOrder(L, &pos, &k)) {
        DITEM *it = &L->Items[k];
        LONG Y = Y0 - (L->PinCount ? WebItemShift(L, k, L->PaintScroll) : 0);
        if (it->Kind == DI_CLIP || it->Kind == DI_UNCLIP) continue;
        WNODE *e = it->Elem ? it->Elem : it->Node;
        if (!e) continue;
        LONG top = it->Y, bottom = it->Y + it->H;
        if (it->Kind == DI_TEXT && it->Font) { top = it->Y - it->Font->Ascent - 1; bottom = it->Y + it->Font->Descent + 1; }
        if (X >= it->X && X < it->X + it->W && Y >= top && Y < bottom) {
            /* a control's own node is deeper than the element its box was laid out in */
            if (it->Node && it->Kind != DI_TEXT) return it->Node;
            return e;
        }
    }
    return NULL;
}
