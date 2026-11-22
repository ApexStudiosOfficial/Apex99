/*
 * webhtml.c - Apex Thundershock's HTML parser: turns a page into a tree of WNODEs.
 *
 * It follows the spirit of the HTML5 rules rather than every letter: tags
 * that close themselves (<p> before a <div>, <li> before the next <li>, table
 * cells and rows), void elements, the raw text of <script>, <style>,
 * <textarea> and <title>, entities, and pages in windows-1252 (turned into
 * UTF-8 here, which is what everything after this works in).
 */
#include "web.h"

/* ------------------------------------------------------------ the arena */
#define ARENA_CHUNK (64 * 1024)

PVOID WebAlloc(WARENA *A, ULONG Size)
{
    Size = (Size + 7) & ~7u;
    if (!A->Chunk || A->Used + Size > A->Size) {
        ULONG n = MAX((ULONG)ARENA_CHUNK, Size);
        PUCHAR c = ExAllocatePoolWithTag(NonPagedPool, n, 'bewA');
        if (!c) return NULL;
        if (A->ChunkCount == A->ChunkCap) {
            ULONG cap = A->ChunkCap ? A->ChunkCap * 2 : 32;
            PVOID *l = ExAllocatePoolWithTag(NonPagedPool, cap * sizeof(PVOID), 'bewA');
            if (!l) { ExFreePool(c); return NULL; }
            if (A->Chunks) { memcpy(l, A->Chunks, A->ChunkCount * sizeof(PVOID)); ExFreePool(A->Chunks); }
            A->Chunks = l;
            A->ChunkCap = cap;
        }
        A->Chunks[A->ChunkCount++] = c;
        if (Size >= ARENA_CHUNK) {                  /* a big one: its own chunk, keep the current one */
            memset(c, 0, Size);
            return c;
        }
        A->Chunk = c;
        A->Size = n;
        A->Used = 0;
    }
    PVOID p = A->Chunk + A->Used;
    A->Used += Size;
    memset(p, 0, Size);
    return p;
}

PCHAR WebStrDup(WARENA *A, PCSTR S, ULONG Len)
{
    PCHAR p = WebAlloc(A, Len + 1);
    if (!p) return NULL;
    memcpy(p, S, Len);
    p[Len] = 0;
    return p;
}

VOID WebArenaFree(WARENA *A)
{
    for (ULONG i = 0; i < A->ChunkCount; i++) ExFreePool(A->Chunks[i]);
    if (A->Chunks) ExFreePool(A->Chunks);
    memset(A, 0, sizeof(*A));
}

/* ------------------------------------------------------------ tags */
static const PCSTR TagNames[TAG_COUNT] = {
    "", "html", "head", "body", "title", "meta", "link", "style", "script", "noscript",
    "base", "a", "img", "br", "hr", "p", "div", "span", "h1", "h2", "h3", "h4", "h5",
    "h6", "ul", "ol", "li", "dl", "dt", "dd", "table", "tr", "td", "th", "thead",
    "tbody", "tfoot", "caption", "form", "input", "button", "select", "option", "textarea",
    "label", "pre", "code", "b", "strong", "i", "em", "u", "font", "center", "blockquote",
    "svg", "iframe", "template", "small", "sup", "sub", "col", "colgroup", "wbr", "area",
    "embed", "param", "source", "track", "picture", "video", "audio", "canvas", "object",
    "map", "fieldset", "legend", "nav", "header", "footer", "section", "article", "aside",
    "main", "figure", "figcaption", "address", "details", "summary", "menu", "tt", "kbd",
    "samp", "s", "strike", "del", "ins", "big", "mark", "abbr", "cite", "q", "var",
};

USHORT WebTagId(PCSTR Name, ULONG Len)
{
    for (USHORT i = 1; i < TAG_COUNT; i++)
        if (strlen(TagNames[i]) == Len && !_strnicmp(TagNames[i], Name, Len)) return i;
    return TAG_UNKNOWN;
}

static BOOLEAN IsVoid(USHORT t)
{
    switch (t) {
    case TAG_AREA: case TAG_BASE: case TAG_BR: case TAG_COL: case TAG_EMBED: case TAG_HR: case TAG_IMG:
    case TAG_INPUT: case TAG_LINK: case TAG_META: case TAG_PARAM: case TAG_SOURCE: case TAG_TRACK: case TAG_WBR:
        return TRUE;
    }
    return FALSE;
}

/* opening one of these closes an open <p> */
static BOOLEAN ClosesP(USHORT t)
{
    switch (t) {
    case TAG_ADDRESS: case TAG_ARTICLE: case TAG_ASIDE: case TAG_BLOCKQUOTE: case TAG_DIV: case TAG_DL:
    case TAG_FIELDSET: case TAG_FOOTER: case TAG_FORM: case TAG_H1: case TAG_H2: case TAG_H3: case TAG_H4:
    case TAG_H5: case TAG_H6: case TAG_HEADER: case TAG_HR: case TAG_MENU: case TAG_NAV: case TAG_OL: case TAG_P:
    case TAG_PRE: case TAG_SECTION: case TAG_TABLE: case TAG_UL: case TAG_FIGURE: case TAG_MAIN: case TAG_DETAILS:
    case TAG_CENTER: case TAG_LI: case TAG_DD: case TAG_DT: case TAG_SUMMARY:
        return TRUE;
    }
    return FALSE;
}

static BOOLEAN InHead(USHORT t)
{
    return t == TAG_TITLE || t == TAG_META || t == TAG_LINK || t == TAG_STYLE || t == TAG_SCRIPT || t == TAG_BASE;
}

/* ------------------------------------------------------------ entities */
typedef struct { PCSTR Name; USHORT Cp; } ENTITY;
static const ENTITY Entities[] = {
    { "amp", '&' }, { "lt", '<' }, { "gt", '>' }, { "quot", '"' }, { "apos", '\'' }, { "nbsp", 0xA0 },
    { "copy", 0xA9 }, { "reg", 0xAE }, { "trade", 0x2122 }, { "hellip", 0x2026 }, { "mdash", 0x2014 },
    { "ndash", 0x2013 }, { "lsquo", 0x2018 }, { "rsquo", 0x2019 }, { "ldquo", 0x201C }, { "rdquo", 0x201D },
    { "sbquo", 0x201A }, { "bdquo", 0x201E }, { "bull", 0x2022 }, { "middot", 0xB7 }, { "laquo", 0xAB },
    { "raquo", 0xBB }, { "lsaquo", 0x2039 }, { "rsaquo", 0x203A }, { "times", 0xD7 }, { "divide", 0xF7 },
    { "deg", 0xB0 }, { "euro", 0x20AC }, { "pound", 0xA3 }, { "yen", 0xA5 }, { "cent", 0xA2 }, { "sect", 0xA7 },
    { "para", 0xB6 }, { "plusmn", 0xB1 }, { "frac12", 0xBD }, { "frac14", 0xBC }, { "frac34", 0xBE },
    { "sup1", 0xB9 }, { "sup2", 0xB2 }, { "sup3", 0xB3 }, { "iexcl", 0xA1 }, { "iquest", 0xBF }, { "acute", 0xB4 },
    { "uml", 0xA8 }, { "macr", 0xAF }, { "cedil", 0xB8 }, { "ordf", 0xAA }, { "ordm", 0xBA }, { "not", 0xAC },
    { "shy", 0xAD }, { "micro", 0xB5 }, { "curren", 0xA4 }, { "brvbar", 0xA6 }, { "dagger", 0x2020 },
    { "Dagger", 0x2021 }, { "permil", 0x2030 }, { "prime", 0x2032 }, { "Prime", 0x2033 }, { "larr", 0x2190 },
    { "uarr", 0x2191 }, { "rarr", 0x2192 }, { "darr", 0x2193 }, { "harr", 0x2194 }, { "crarr", 0x21B5 },
    { "lArr", 0x21D0 }, { "rArr", 0x21D2 }, { "hArr", 0x21D4 }, { "minus", 0x2212 }, { "le", 0x2264 },
    { "ge", 0x2265 }, { "ne", 0x2260 }, { "asymp", 0x2248 }, { "equiv", 0x2261 }, { "infin", 0x221E },
    { "sum", 0x2211 }, { "prod", 0x220F }, { "radic", 0x221A }, { "part", 0x2202 }, { "int", 0x222B },
    { "spades", 0x2660 }, { "clubs", 0x2663 }, { "hearts", 0x2665 }, { "diams", 0x2666 }, { "loz", 0x25CA },
    { "ensp", 0x2002 }, { "emsp", 0x2003 }, { "thinsp", 0x2009 }, { "zwnj", 0x200C }, { "zwj", 0x200D },
    { "lrm", 0x200E }, { "rlm", 0x200F }, { "oline", 0x203E }, { "frasl", 0x2044 }, { "fnof", 0x192 },
    { "circ", 0x2C6 }, { "tilde", 0x2DC }, { "alpha", 0x3B1 }, { "beta", 0x3B2 }, { "gamma", 0x3B3 },
    { "delta", 0x3B4 }, { "epsilon", 0x3B5 }, { "lambda", 0x3BB }, { "mu", 0x3BC }, { "pi", 0x3C0 },
    { "sigma", 0x3C3 }, { "omega", 0x3C9 }, { "theta", 0x3B8 }, { "phi", 0x3C6 }, { "Omega", 0x3A9 },
    { "Delta", 0x394 }, { "Sigma", 0x3A3 }, { "Pi", 0x3A0 }, { "check", 0x2713 }, { "star", 0x2606 },
    { "AElig", 0xC6 }, { "aelig", 0xE6 }, { "szlig", 0xDF }, { "eth", 0xF0 }, { "ETH", 0xD0 }, { "thorn", 0xFE },
    { "THORN", 0xDE }, { "oslash", 0xF8 }, { "Oslash", 0xD8 }, { "aring", 0xE5 }, { "Aring", 0xC5 },
    { "OElig", 0x152 }, { "oelig", 0x153 }, { "Scaron", 0x160 }, { "scaron", 0x161 }, { "Yuml", 0x178 },
};

/* the accented letters: &[aeiouyAEIOUY](acute|grave|circ|uml|tilde) and &[cC]cedil, &[nN]tilde */
static ULONG AccentEntity(PCSTR N, ULONG L)
{
    static const char base[] = "AEIOUYaeiouy";
    static const USHORT tab[12][5] = {           /* grave acute circ tilde uml */
        { 0xC0, 0xC1, 0xC2, 0xC3, 0xC4 }, { 0xC8, 0xC9, 0xCA, 0, 0xCB }, { 0xCC, 0xCD, 0xCE, 0, 0xCF },
        { 0xD2, 0xD3, 0xD4, 0xD5, 0xD6 }, { 0xD9, 0xDA, 0xDB, 0, 0xDC }, { 0, 0xDD, 0, 0, 0x178 },
        { 0xE0, 0xE1, 0xE2, 0xE3, 0xE4 }, { 0xE8, 0xE9, 0xEA, 0, 0xEB }, { 0xEC, 0xED, 0xEE, 0, 0xEF },
        { 0xF2, 0xF3, 0xF4, 0xF5, 0xF6 }, { 0xF9, 0xFA, 0xFB, 0, 0xFC }, { 0, 0xFD, 0, 0, 0xFF },
    };
    static const PCSTR kinds[5] = { "grave", "acute", "circ", "tilde", "uml" };
    if (L < 4) return 0;
    if (L == 6 && !strncmp(N + 1, "cedil", 5)) return N[0] == 'c' ? 0xE7 : N[0] == 'C' ? 0xC7 : 0;
    if (L == 6 && !strncmp(N + 1, "tilde", 5) && (N[0] == 'n' || N[0] == 'N')) return N[0] == 'n' ? 0xF1 : 0xD1;
    for (int b = 0; b < 12; b++) {
        if (N[0] != base[b]) continue;
        for (int k = 0; k < 5; k++)
            if (strlen(kinds[k]) == L - 1 && !strncmp(N + 1, kinds[k], L - 1)) return tab[b][k];
    }
    return 0;
}

static const USHORT Cp1252[32] = {
    0x20AC, 0x81, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x8D, 0x017D, 0x8F,
    0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x9D, 0x017E, 0x0178,
};

static ULONG PutUtf8(PCHAR o, ULONG c)
{
    if (c < 0x80) { o[0] = (CHAR)c; return 1; }
    if (c < 0x800) { o[0] = (CHAR)(0xC0 | (c >> 6)); o[1] = (CHAR)(0x80 | (c & 63)); return 2; }
    if (c < 0x10000) { o[0] = (CHAR)(0xE0 | (c >> 12)); o[1] = (CHAR)(0x80 | ((c >> 6) & 63)); o[2] = (CHAR)(0x80 | (c & 63)); return 3; }
    o[0] = (CHAR)(0xF0 | (c >> 18)); o[1] = (CHAR)(0x80 | ((c >> 12) & 63)); o[2] = (CHAR)(0x80 | ((c >> 6) & 63)); o[3] = (CHAR)(0x80 | (c & 63));
    return 4;
}

/* decode the entities in S[0..Len) into Out (never longer than the input + 4 per entity) */
static ULONG DecodeEntities(PCSTR S, ULONG Len, PCHAR Out)
{
    ULONG o = 0;
    for (ULONG i = 0; i < Len;) {
        if (S[i] != '&') { Out[o++] = S[i++]; continue; }
        ULONG j = i + 1, cp = 0;
        BOOLEAN ok = FALSE;
        if (j < Len && S[j] == '#') {
            j++;
            BOOLEAN hex = j < Len && (S[j] == 'x' || S[j] == 'X');
            if (hex) j++;
            ULONG start = j;
            while (j < Len && j - start < 8 && (hex ? isxdigit((UCHAR)S[j]) : isdigit((UCHAR)S[j]))) {
                cp = cp * (hex ? 16 : 10) + (ULONG)(isdigit((UCHAR)S[j]) ? S[j] - '0' : (S[j] | 32) - 'a' + 10);
                j++;
            }
            ok = j > start;
            if (cp >= 0x80 && cp < 0xA0) cp = Cp1252[cp - 0x80];
            if (!cp || cp > 0x10FFFF || (cp >= 0xD800 && cp < 0xE000)) cp = 0xFFFD;
        } else {
            ULONG start = j;
            while (j < Len && j - start < 10 && isalnum((UCHAR)S[j])) j++;
            ULONG n = j - start;
            if (n) {
                for (ULONG e = 0; e < ARRAYSIZE(Entities); e++)
                    if (strlen(Entities[e].Name) == n && !strncmp(Entities[e].Name, S + start, n)) { cp = Entities[e].Cp; ok = TRUE; break; }
                if (!ok && (cp = AccentEntity(S + start, n))) ok = TRUE;
            }
        }
        if (!ok) { Out[o++] = S[i++]; continue; }
        if (j < Len && S[j] == ';') j++;
        o += PutUtf8(Out + o, cp);
        i = j;
    }
    return o;
}

/* ------------------------------------------------------------ character sets */
static BOOLEAN ValidUtf8(PUCHAR s, ULONG n)
{
    for (ULONG i = 0; i < n;) {
        UCHAR c = s[i];
        ULONG k = c < 0x80 ? 0 : (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : 9;
        if (k == 9) return FALSE;
        if (i + k >= n && k) return TRUE;             /* cut off at the end: fine */
        for (ULONG m = 1; m <= k; m++) if ((s[i + m] & 0xC0) != 0x80) return FALSE;
        i += k + 1;
    }
    return TRUE;
}

/* windows-1252 (and latin-1) to UTF-8, in a new pool buffer */
static PUCHAR Latin1ToUtf8(PUCHAR s, ULONG n, PULONG OutLen)
{
    PUCHAR o = ExAllocatePoolWithTag(NonPagedPool, n * 3 + 1, 'bewA');
    if (!o) return NULL;
    ULONG k = 0;
    for (ULONG i = 0; i < n; i++) {
        ULONG c = s[i];
        if (c >= 0x80 && c < 0xA0) c = Cp1252[c - 0x80];
        k += PutUtf8((PCHAR)o + k, c);
    }
    o[k] = 0;
    *OutLen = k;
    return o;
}

static PCSTR FindCi(PCSTR Hay, ULONG HayLen, PCSTR Needle)
{
    ULONG n = (ULONG)strlen(Needle);
    for (ULONG i = 0; i + n <= HayLen; i++) if (!_strnicmp(Hay + i, Needle, n)) return Hay + i;
    return NULL;
}

/* "utf-8" unless the header or a <meta> in the first 2 KB says otherwise */
static BOOLEAN IsLatin1(PCSTR ContentType, PUCHAR Html, ULONG Length)
{
    PCSTR cs = ContentType ? FindCi(ContentType, (ULONG)strlen(ContentType), "charset=") : NULL;
    if (!cs) cs = FindCi((PCSTR)Html, MIN(Length, 2048u), "charset=");
    if (cs) {
        cs += 8;
        while (*cs == '"' || *cs == '\'' || *cs == ' ') cs++;
        if (!_strnicmp(cs, "utf-8", 5) || !_strnicmp(cs, "utf8", 4)) return FALSE;
        if (!_strnicmp(cs, "iso-8859", 8) || !_strnicmp(cs, "windows-125", 11) || !_strnicmp(cs, "latin", 5) ||
            !_strnicmp(cs, "us-ascii", 8) || !_strnicmp(cs, "ascii", 5)) return TRUE;
    }
    return !ValidUtf8(Html, Length);
}

/* ------------------------------------------------------------ the tree */
WNODE *WebNewElement(WDOC *D, PCSTR Name)
{
    WNODE *n = WebAlloc(&D->Arena, sizeof(WNODE));
    if (!n) return NULL;
    n->Type = N_ELEMENT;
    n->Name = Name;
    n->Tag = WebTagId(Name, (ULONG)strlen(Name));
    n->Order = D->NodeCount++;
    return n;
}

VOID WebAppend(WNODE *Parent, WNODE *Child)
{
    Child->Parent = Parent;
    Child->Prev = Parent->Last;
    if (Parent->Last) Parent->Last->Next = Child; else Parent->First = Child;
    Parent->Last = Child;
}

PCSTR WebAttr(WNODE *N, PCSTR Name)
{
    if (!N) return NULL;
    for (USHORT i = 0; i < N->AttrCount; i++) if (!strcmp(N->Attrs[i].Name, Name)) return N->Attrs[i].Value;
    return NULL;
}

/* the parser's state */
#define MAX_DEPTH 96
typedef struct {
    WDOC *D;
    WNODE *Stack[MAX_DEPTH];
    int Top;                                    /* Stack[Top] is the current node */
    int Overflow;                               /* elements opened past MAX_DEPTH (not pushed) */
    BOOLEAN InBody, InSvg;
    WNODE *Form;
    WNODE *SvgNode;                             /* Milestone 31: the outermost <svg> open, and where its source starts */
    ULONG SvgStart;
    PCSTR Src;
} PARSER;

static WNODE *Cur(PARSER *P) { return P->Stack[P->Top]; }

static VOID Push(PARSER *P, WNODE *N)
{
    WebAppend(Cur(P), N);
    if (P->Top + 1 < MAX_DEPTH) P->Stack[++P->Top] = N;
    else P->Overflow++;
}

static VOID PopTo(PARSER *P, int Index) { if (Index >= 1) P->Top = Index - 1; }

/* the nearest open element with this tag, stopping at a boundary; -1 if none */
static int FindOpen(PARSER *P, USHORT Tag, BOOLEAN TableScope)
{
    for (int i = P->Top; i >= 2; i--) {
        USHORT t = P->Stack[i]->Tag;
        if (t == Tag) return i;
        if (t == TAG_TABLE || (TableScope ? 0 : (t == TAG_TD || t == TAG_TH || t == TAG_CAPTION))) break;
        if (Tag == TAG_LI && (t == TAG_UL || t == TAG_OL)) break;
        if ((Tag == TAG_DT || Tag == TAG_DD) && t == TAG_DL) break;
        if ((Tag == TAG_TR) && (t == TAG_THEAD || t == TAG_TBODY || t == TAG_TFOOT)) break;
        if (t == TAG_BUTTON && Tag == TAG_P) break;
    }
    return -1;
}

static VOID EnsureBody(PARSER *P)
{
    if (P->InBody) return;
    P->InBody = TRUE;
    P->Top = 1;                                 /* back to <html> */
    if (!P->D->Body) {
        P->D->Body = WebNewElement(P->D, "body");
        WebAppend(P->D->Root, P->D->Body);
    }
    P->Stack[++P->Top] = P->D->Body;
}

static VOID AddText(PARSER *P, PCSTR S, ULONG Len, BOOLEAN Decode)
{
    if (!Len) return;
    if (!P->InBody) {
        BOOLEAN blank = TRUE;
        for (ULONG i = 0; i < Len; i++) if (!isspace((UCHAR)S[i])) { blank = FALSE; break; }
        if (blank) return;
        EnsureBody(P);
    }
    WDOC *D = P->D;
    WNODE *parent = Cur(P);
    /* text straight inside a table or row goes in front of it, as browsers do */
    if (parent->Tag == TAG_TABLE || parent->Tag == TAG_TR || parent->Tag == TAG_TBODY || parent->Tag == TAG_THEAD || parent->Tag == TAG_TFOOT) {
        BOOLEAN blank = TRUE;
        for (ULONG i = 0; i < Len; i++) if (!isspace((UCHAR)S[i])) { blank = FALSE; break; }
        if (blank) return;
    }
    PCHAR t = WebAlloc(&D->Arena, Len + 1);
    if (!t) return;
    ULONG n = Decode ? DecodeEntities(S, Len, t) : (memcpy(t, S, Len), Len);
    t[n] = 0;
    /* join with a text node just before it */
    if (parent->Last && parent->Last->Type == N_TEXT && parent->Last->TextLen + n < 65536) {
        WNODE *prev = parent->Last;
        PCHAR j = WebAlloc(&D->Arena, prev->TextLen + n + 1);
        if (j) {
            memcpy(j, prev->Text, prev->TextLen);
            memcpy(j + prev->TextLen, t, n + 1);
            prev->Text = j;
            prev->TextLen += n;
            return;
        }
    }
    WNODE *x = WebAlloc(&D->Arena, sizeof(WNODE));
    if (!x) return;
    x->Type = N_TEXT;
    x->Text = t;
    x->TextLen = n;
    x->Order = D->NodeCount++;
    WebAppend(parent, x);
}

static VOID CloseImplied(PARSER *P, USHORT Tag)
{
    int i;
    if (ClosesP(Tag) && (i = FindOpen(P, TAG_P, FALSE)) > 0) PopTo(P, i);
    switch (Tag) {
    case TAG_LI:
        if ((i = FindOpen(P, TAG_LI, FALSE)) > 0) PopTo(P, i);
        break;
    case TAG_DT: case TAG_DD:
        if ((i = FindOpen(P, TAG_DT, FALSE)) > 0) PopTo(P, i);
        if ((i = FindOpen(P, TAG_DD, FALSE)) > 0) PopTo(P, i);
        break;
    case TAG_OPTION:
        if (Cur(P)->Tag == TAG_OPTION) P->Top--;
        break;
    case TAG_A:
        if ((i = FindOpen(P, TAG_A, FALSE)) > 0) PopTo(P, i);
        break;
    case TAG_TR:
        if ((i = FindOpen(P, TAG_TR, TRUE)) > 0) PopTo(P, i);
        break;
    case TAG_TD: case TAG_TH:
        if ((i = FindOpen(P, TAG_TD, TRUE)) > 0) PopTo(P, i);
        else if ((i = FindOpen(P, TAG_TH, TRUE)) > 0) PopTo(P, i);
        break;
    case TAG_THEAD: case TAG_TBODY: case TAG_TFOOT:
        for (int k = P->Top; k >= 2; k--) {
            USHORT t = P->Stack[k]->Tag;
            if (t == TAG_TABLE) { P->Top = k; break; }
        }
        break;
    case TAG_H1: case TAG_H2: case TAG_H3: case TAG_H4: case TAG_H5: case TAG_H6: {
        USHORT t = Cur(P)->Tag;
        if (t >= TAG_H1 && t <= TAG_H6) P->Top--;
        break;
    }
    }
}

static VOID MetaRefresh(WDOC *D, PCSTR Content)
{
    if (!Content) return;
    LONG secs = 0;
    while (isdigit((UCHAR)*Content)) secs = secs * 10 + (*Content++ - '0');
    PCSTR u = FindCi(Content, (ULONG)strlen(Content), "url=");
    if (!u) return;
    u += 4;
    while (*u == '\'' || *u == '"' || *u == ' ') u++;
    CHAR link[HTTP_URL_MAX];
    ULONG n = 0;
    while (u[n] && u[n] != '\'' && u[n] != '"' && n < sizeof(link) - 1) { link[n] = u[n]; n++; }
    link[n] = 0;
    HttpResolveUrl(D->Url, link, D->Refresh, sizeof(D->Refresh));
    D->RefreshDelay = MIN(secs, 30);
}

static VOID StartTag(PARSER *P, WNODE *N, BOOLEAN SelfClosing)
{
    WDOC *D = P->D;
    USHORT t = N->Tag;
    if (t == TAG_HTML) {                         /* attributes only */
        return;
    }
    if (t == TAG_HEAD) return;
    if (t == TAG_BODY) {
        if (!P->InBody) {
            P->InBody = TRUE;
            P->Top = 1;
            if (!D->Body) { D->Body = N; WebAppend(D->Root, N); }
            P->Stack[++P->Top] = D->Body;
        } else if (D->Body && !D->Body->AttrCount) {
            D->Body->Attrs = N->Attrs;
            D->Body->AttrCount = N->AttrCount;
        }
        return;
    }
    if (!P->InBody && InHead(t)) {
        WebAppend(D->Head, N);
    } else {
        if (!P->InBody) EnsureBody(P);
        if (P->InSvg) {
            if (!SelfClosing) Push(P, N); else WebAppend(Cur(P), N);
            return;
        }
        CloseImplied(P, t);
        /* table cells without a row, rows without a table */
        if ((t == TAG_TD || t == TAG_TH) && Cur(P)->Tag != TAG_TR) {
            USHORT c = Cur(P)->Tag;
            if (c == TAG_TABLE || c == TAG_TBODY || c == TAG_THEAD || c == TAG_TFOOT) Push(P, WebNewElement(D, "tr"));
        }
        if (IsVoid(t) || (SelfClosing && t == TAG_UNKNOWN)) WebAppend(Cur(P), N);
        else {
            Push(P, N);
            if (t == TAG_SVG) P->InSvg = TRUE;
        }
    }
    if (t == TAG_FORM) P->Form = N;
    if (t == TAG_BASE) {
        PCSTR h = WebAttr(N, "href");
        if (h) { CHAR b[HTTP_URL_MAX]; HttpResolveUrl(D->Url, h, b, sizeof(b)); strcpy(D->Url, b); }
    }
    if (t == TAG_META) {
        PCSTR he = WebAttr(N, "http-equiv");
        if (he && !_stricmp(he, "refresh")) MetaRefresh(D, WebAttr(N, "content"));
    }
}

static VOID EndTag(PARSER *P, PCSTR Name, ULONG Len)
{
    USHORT t = WebTagId(Name, Len);
    if (t == TAG_HEAD) { return; }
    if (t == TAG_BODY || t == TAG_HTML) return;            /* stray text after </body> still goes in the body */
    if (P->Overflow) { P->Overflow--; return; }
    if (t == TAG_BR) { EnsureBody(P); WebAppend(Cur(P), WebNewElement(P->D, "br")); return; }
    if (t == TAG_P && FindOpen(P, TAG_P, FALSE) < 0) return;
    for (int i = P->Top; i >= 2; i--) {
        WNODE *n = P->Stack[i];
        BOOLEAN match = t ? n->Tag == t : (strlen(n->Name) == Len && !_strnicmp(n->Name, Name, Len));
        if (match) {
            if (n->Tag == TAG_SVG) P->InSvg = FALSE;
            if (n->Tag == TAG_FORM) P->Form = NULL;
            PopTo(P, i);
            return;
        }
        /* don't close past a table or cell for a tag that isn't open inside it */
        USHORT nt = n->Tag;
        if (!P->InSvg && (nt == TAG_TABLE || nt == TAG_TD || nt == TAG_TH) && t != TAG_TABLE && t != TAG_TR && t != TAG_TD &&
            t != TAG_TH && t != TAG_TBODY && t != TAG_THEAD && t != TAG_TFOOT) return;
    }
}

/* parse the attributes of a tag: S points just after the name; returns the position after '>' */
static ULONG ParseTag(PARSER *P, PCSTR S, ULONG Len, ULONG i, WNODE *N, BOOLEAN *SelfClosing)
{
    WATTR tmp[48];
    ULONG count = 0;
    *SelfClosing = FALSE;
    while (i < Len) {
        while (i < Len && (isspace((UCHAR)S[i]) || S[i] == '/')) {
            if (S[i] == '/' && i + 1 < Len && S[i + 1] == '>') *SelfClosing = TRUE;
            i++;
        }
        if (i >= Len) break;
        if (S[i] == '>') { i++; break; }
        ULONG ns = i;
        while (i < Len && !isspace((UCHAR)S[i]) && S[i] != '=' && S[i] != '>' && (S[i] != '/' || i == ns)) i++;
        ULONG nl = i - ns;
        while (i < Len && isspace((UCHAR)S[i])) i++;
        PCSTR v = "";
        ULONG vl = 0;
        BOOLEAN has = FALSE;
        if (i < Len && S[i] == '=') {
            i++;
            while (i < Len && isspace((UCHAR)S[i])) i++;
            has = TRUE;
            if (i < Len && (S[i] == '"' || S[i] == '\'')) {
                CHAR q = S[i++];
                ULONG vs = i;
                while (i < Len && S[i] != q) i++;
                v = S + vs; vl = i - vs;
                if (i < Len) i++;
            } else {
                ULONG vs = i;
                while (i < Len && !isspace((UCHAR)S[i]) && S[i] != '>') i++;
                v = S + vs; vl = i - vs;
            }
        }
        if (!nl || count >= ARRAYSIZE(tmp)) continue;
        PCHAR name = WebStrDup(&P->D->Arena, S + ns, nl);
        if (!name) continue;
        for (PCHAR c = name; *c; c++) *c = (CHAR)tolower((UCHAR)*c);
        BOOLEAN dup = FALSE;
        for (ULONG k = 0; k < count; k++) if (!strcmp(tmp[k].Name, name)) dup = TRUE;
        if (dup) continue;
        PCHAR val = WebAlloc(&P->D->Arena, vl + 1);
        if (!val) continue;
        ULONG n = has ? DecodeEntities(v, vl, val) : 0;
        val[n] = 0;
        tmp[count].Name = name;
        tmp[count].Value = val;
        count++;
    }
    if (count) {
        N->Attrs = WebAlloc(&P->D->Arena, sizeof(WATTR) * count);
        if (N->Attrs) {
            memcpy(N->Attrs, tmp, sizeof(WATTR) * count);
            N->AttrCount = (USHORT)count;
        }
    }
    N->Id = WebAttr(N, "id");
    N->Class = WebAttr(N, "class");
    return i;
}

/* the end of raw text (</script ...) */
static ULONG FindRawEnd(PCSTR S, ULONG Len, ULONG i, PCSTR Name)
{
    ULONG nl = (ULONG)strlen(Name);
    for (; i + 2 + nl <= Len; i++)
        if (S[i] == '<' && S[i + 1] == '/' && !_strnicmp(S + i + 2, Name, nl) &&
            (i + 2 + nl == Len || !isalnum((UCHAR)S[i + 2 + nl]))) return i;
    return Len;
}

static VOID Parse(PARSER *P, PCSTR S, ULONG Len)
{
    WDOC *D = P->D;
    ULONG i = 0, text = 0;
    while (i < Len) {
        if (S[i] != '<') { i++; continue; }
        /* what follows '<' decides if it's markup */
        CHAR c = i + 1 < Len ? S[i + 1] : 0;
        if (!(isalpha((UCHAR)c) || c == '/' || c == '!' || c == '?')) { i++; continue; }
        AddText(P, S + text, i - text, TRUE);
        if (c == '!' && i + 3 < Len && S[i + 2] == '-' && S[i + 3] == '-') {           /* comment */
            ULONG j = i + 4;
            while (j + 2 < Len && !(S[j] == '-' && S[j + 1] == '-' && S[j + 2] == '>')) j++;
            i = text = MIN(j + 3, Len);
            continue;
        }
        if (c == '!' || c == '?') {                                                    /* doctype, CDATA, PI */
            if (i + 9 < Len && !_strnicmp(S + i, "<!doctype", 9)) {
                /* <!DOCTYPE html> (or a strict/transitional one with its address) is standards mode */
                ULONG j = i + 9;
                while (j < Len && S[j] != '>') j++;
                BOOLEAN html5 = j - i < 20, strict = FindCi(S + i, j - i, "strict.dtd") || FindCi(S + i, j - i, "xhtml");
                if (html5 || strict || FindCi(S + i, j - i, "loose.dtd")) P->D->Quirks = FALSE;
            }
            if (i + 8 < Len && !strncmp(S + i, "<![CDATA[", 9)) {
                ULONG j = i + 9;
                while (j + 2 < Len && !(S[j] == ']' && S[j + 1] == ']' && S[j + 2] == '>')) j++;
                i = text = MIN(j + 3, Len);
                continue;
            }
            while (i < Len && S[i] != '>') i++;
            i = text = MIN(i + 1, Len);
            continue;
        }
        if (c == '/') {                                                                /* end tag */
            ULONG ns = i + 2, j = ns;
            while (j < Len && !isspace((UCHAR)S[j]) && S[j] != '>' && S[j] != '/') j++;
            ULONG nl = j - ns;
            while (j < Len && S[j] != '>') j++;
            if (nl) {
                WNODE *svg = P->SvgNode;
                EndTag(P, S + ns, nl);
                if (svg && !P->InSvg) {
                    /* inline SVG (Milestone 31): its source, to draw as a picture */
                    ULONG e = MIN(j + 1, Len);
                    svg->Value = WebStrDup(&D->Arena, S + P->SvgStart, e - P->SvgStart);
                    svg->ValueLen = svg->Value ? e - P->SvgStart : 0;
                    P->SvgNode = NULL;
                }
            }
            i = text = MIN(j + 1, Len);
            continue;
        }
        /* a start tag */
        ULONG ns = i + 1, j = ns;
        while (j < Len && !isspace((UCHAR)S[j]) && S[j] != '>' && S[j] != '/') j++;
        ULONG nl = MIN(j - ns, 31u);
        CHAR name[32];
        for (ULONG k = 0; k < nl; k++) name[k] = (CHAR)tolower((UCHAR)S[ns + k]);
        name[nl] = 0;
        USHORT tag = WebTagId(name, nl);
        WNODE *n = WebAlloc(&D->Arena, sizeof(WNODE));
        if (!n) return;
        n->Type = N_ELEMENT;
        n->Tag = tag;
        n->Name = tag ? TagNames[tag] : WebStrDup(&D->Arena, name, nl);
        n->Order = D->NodeCount++;
        BOOLEAN self;
        ULONG tagStart = i;
        BOOLEAN wasSvg = P->InSvg;
        i = text = ParseTag(P, S, Len, j, n, &self);
        StartTag(P, n, self);
        if (tag == TAG_SVG && !wasSvg && P->InSvg) { P->SvgNode = n; P->SvgStart = tagStart; }
        /* raw text */
        if (!P->InSvg && (tag == TAG_SCRIPT || tag == TAG_STYLE || tag == TAG_TEXTAREA || tag == TAG_TITLE || tag == TAG_TEMPLATE)) {
            ULONG e = FindRawEnd(S, Len, i, n->Name);
            if (tag == TAG_STYLE || tag == TAG_SCRIPT) {
                n->Value = WebStrDup(&D->Arena, S + i, e - i);
                n->ValueLen = e - i;
            } else if (tag == TAG_TEXTAREA || tag == TAG_TITLE) {
                PCHAR v = WebAlloc(&D->Arena, e - i + 1);
                if (v) {
                    ULONG k = i;
                    if (tag == TAG_TEXTAREA && k < e && S[k] == '\n') k++;
                    ULONG m = DecodeEntities(S + k, e - k, v);
                    v[m] = 0;
                    n->Value = v;
                    n->ValueLen = m;
                    n->ValueCap = m + 1;
                }
                if (tag == TAG_TITLE && !D->Title[0] && v) {
                    /* collapse spaces */
                    ULONG o = 0;
                    BOOLEAN sp = TRUE;
                    for (PCSTR q = v; *q && o < sizeof(D->Title) - 1; q++) {
                        if (isspace((UCHAR)*q)) { if (!sp) D->Title[o++] = ' '; sp = TRUE; }
                        else { D->Title[o++] = *q; sp = FALSE; }
                    }
                    while (o && D->Title[o - 1] == ' ') o--;
                    D->Title[o] = 0;
                }
            }
            /* close it */
            if (Cur(P) == n) P->Top--;
            ULONG k = e;
            while (k < Len && S[k] != '>') k++;
            i = text = MIN(k + 1, Len);
        }
    }
    AddText(P, S + text, Len - text, TRUE);
}

WDOC *WebParseHtml(PCSTR Url, PCSTR ContentType, PUCHAR Html, ULONG Length)
{
    WDOC *D = ExAllocatePoolZero(NonPagedPool, sizeof(WDOC), 'bewA');
    if (!D) return NULL;
    strncpy(D->Url, Url, sizeof(D->Url) - 1);
    D->RefreshDelay = -1;
    PUCHAR conv = NULL;
    if (Length >= 3 && Html[0] == 0xEF && Html[1] == 0xBB && Html[2] == 0xBF) { Html += 3; Length -= 3; }
    else if (IsLatin1(ContentType, Html, Length)) {
        ULONG n;
        conv = Latin1ToUtf8(Html, Length, &n);
        if (conv) { Html = conv; Length = n; }
    }
    D->Quirks = TRUE;
    D->Root = WebNewElement(D, "html");
    D->Head = WebNewElement(D, "head");
    if (!D->Root || !D->Head) { if (conv) ExFreePool(conv); WebFreeDocument(D); return NULL; }
    WebAppend(D->Root, D->Head);
    PARSER *P = ExAllocatePoolZero(NonPagedPool, sizeof(PARSER), 'bewA');
    if (P) {
        P->D = D;
        P->Stack[0] = D->Root;              /* a sentinel: never popped */
        P->Stack[1] = D->Root;
        P->Top = 1;
        Parse(P, (PCSTR)Html, Length);
        EnsureBody(P);
        ExFreePool(P);
    }
    if (conv) ExFreePool(conv);
    if (!D->Body) { D->Body = WebNewElement(D, "body"); if (D->Body) WebAppend(D->Root, D->Body); }
    return D;
}

VOID WebFreeDocument(WDOC *D)
{
    if (!D) return;
    WebJsFree(D);
    for (WIMG *i = D->Images, *next; i; i = next) {
        next = i->Next;
        if (i->Data) ExFreePool(i->Data);
        if (i->Pixels) ShCodecFree(i->Pixels);
        if (i->Scaled) ExFreePool(i->Scaled);
        ExFreePool(i);
    }
    WebArenaFree(&D->Arena);
    ExFreePool(D);
}

/* every <img> (and <input type=image>) gets a WIMG, one per distinct address */
static VOID CollectImg(WDOC *D, WNODE *n)
{
    for (; n; n = n->Next) {
        if (n->Type != N_ELEMENT) continue;
        if (n->Style && n->Style->Display == D_NONE) continue;
        PCSTR src = NULL;
        if (n->Tag == TAG_IMG) {
            src = WebAttr(n, "src");
            if (!src || !*src || !strncmp(src, "data:", 5)) {
                /* lazy-loading pages keep the real address elsewhere */
                PCSTR alt = WebAttr(n, "data-src");
                if (!alt) alt = WebAttr(n, "data-original");
                if (!alt) alt = WebAttr(n, "data-lazy-src");
                if (alt) src = alt;
            }
            if (!src || !*src || !strncmp(src, "data:", 5)) {
                /* srcset="a.jpg 1x, b.jpg 2x" (or a <picture>'s <source>): the first one */
                PCSTR set = WebAttr(n, "srcset");
                if (!set) set = WebAttr(n, "data-srcset");
                if (!set && n->Parent && n->Parent->Tag == TAG_PICTURE)
                    for (WNODE *c = n->Parent->First; c && !set; c = c->Next)
                        if (c->Type == N_ELEMENT && c->Tag == TAG_SOURCE) set = WebAttr(c, "srcset");
                if (set) {
                    while (*set == ' ') set++;
                    ULONG k = 0;
                    while (set[k] && set[k] != ' ' && set[k] != ',') k++;
                    if (k && strncmp(set, "data:", 5)) src = WebStrDup(&D->Arena, set, k);
                }
            }
            if (src && !strncmp(src, "data:", 5)) src = NULL;
        } else if (n->Tag == TAG_INPUT) {
            PCSTR t = WebAttr(n, "type");
            if (t && !_stricmp(t, "image")) src = WebAttr(n, "src");
        } else if (n->Tag == TAG_SVG && n->Value && n->ValueLen && !n->Img && D->ImageCount < 120) {
            /* inline SVG (Milestone 31): a picture whose file is already here */
            WIMG *m = ExAllocatePoolZero(NonPagedPool, sizeof(WIMG), 'gmIW');
            if (m) m->Data = ExAllocatePoolWithTag(NonPagedPool, n->ValueLen + 1, 'gmIW');
            if (m && m->Data) {
                memcpy(m->Data, n->Value, n->ValueLen);
                m->Data[n->ValueLen] = 0;
                m->DataLen = n->ValueLen;
                strcpy(m->Url, "inline:svg");
                m->State = IMG_LOADING;
                WIMG **pp = &D->Images;
                while (*pp) pp = &(*pp)->Next;
                *pp = m;
                D->ImageCount++;
                n->Img = m;
            } else if (m) ExFreePool(m);
            continue;
        }
        if (src && *src && D->ImageCount < 120) {
            CHAR url[HTTP_URL_MAX];
            HttpResolveUrl(D->Url, src, url, sizeof(url));
            if (!strncmp(url, "http", 4)) {
                WIMG *m = NULL;
                for (WIMG *i = D->Images; i; i = i->Next) if (!strcmp(i->Url, url)) { m = i; break; }
                if (!m) {
                    m = ExAllocatePoolZero(NonPagedPool, sizeof(WIMG), 'gmIW');
                    if (m) {
                        strcpy(m->Url, url);
                        /* keep them in page order */
                        WIMG **pp = &D->Images;
                        while (*pp) pp = &(*pp)->Next;
                        *pp = m;
                        D->ImageCount++;
                    }
                }
                n->Img = m;
            }
        }
        if (n->First) CollectImg(D, n->First);
    }
}

VOID WebCollectImages(WDOC *D)
{
    if (D->Body) CollectImg(D, D->Body->First);
}
