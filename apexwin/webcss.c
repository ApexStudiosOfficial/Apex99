/*
 * webcss.c - Apex Thundershock's style sheets: parses CSS (the browser's own
 * sheet, <style>, <link rel=stylesheet>, style="" attributes and the old
 * presentational attributes like bgcolor) and works out every element's
 * style - selectors with combinators, specificity, !important, simple
 * @media queries and var() custom properties.
 *
 * Flex and grid containers, positioned boxes, box-sizing, rounded corners and
 * translate() are styled here and laid out by weblayout.c.
 */
#include "web.h"

/* ------------------------------------------------------------ properties */
enum {
    P_NONE, P_CUSTOM, P_DISPLAY, P_COLOR, P_BACKGROUND, P_BACKGROUND_COLOR, P_FONT, P_FONT_SIZE, P_FONT_WEIGHT,
    P_FONT_STYLE, P_FONT_FAMILY, P_TEXT_ALIGN, P_TEXT_DECORATION, P_WHITE_SPACE, P_MARGIN, P_MARGIN_TOP,
    P_MARGIN_RIGHT, P_MARGIN_BOTTOM, P_MARGIN_LEFT, P_PADDING, P_PADDING_TOP, P_PADDING_RIGHT, P_PADDING_BOTTOM,
    P_PADDING_LEFT, P_BORDER, P_BORDER_TOP, P_BORDER_RIGHT, P_BORDER_BOTTOM, P_BORDER_LEFT, P_BORDER_WIDTH,
    P_BORDER_COLOR, P_BORDER_STYLE, P_WIDTH, P_MAX_WIDTH, P_MIN_WIDTH, P_HEIGHT, P_FLOAT, P_LIST_STYLE,
    P_LIST_STYLE_TYPE, P_VERTICAL_ALIGN, P_VISIBILITY, P_LINE_HEIGHT, P_TEXT_TRANSFORM, P_POSITION,
    P_MARGIN_INLINE, P_PADDING_INLINE, P_MARGIN_BLOCK, P_PADDING_BLOCK, P_CLIP, P_OPACITY, P_CLEAR, P_OVERFLOW, P_BORDER_COLLAPSE,
    P_FLEX_DIRECTION, P_FLEX_WRAP, P_FLEX_FLOW, P_JUSTIFY_CONTENT, P_ALIGN_ITEMS, P_ALIGN_SELF, P_FLEX, P_FLEX_GROW,
    P_FLEX_SHRINK, P_FLEX_BASIS, P_ORDER, P_GAP, P_ROW_GAP, P_COLUMN_GAP, P_GRID_GAP, P_GRID_ROW_GAP, P_GRID_COLUMN_GAP,
    P_GRID_TEMPLATE_COLUMNS, P_GRID_COLUMN, P_GRID_COLUMN_START, P_GRID_COLUMN_END, P_TOP, P_RIGHT, P_BOTTOM, P_LEFT, P_INSET,
    P_MAX_HEIGHT, P_MIN_HEIGHT, P_BOX_SIZING, P_BORDER_RADIUS, P_TRANSFORM, P_CLIP_PATH, P_PLACE_ITEMS, P_BOX_SHADOW, P_BACKGROUND_IMAGE, P_COUNT
};
static const PCSTR PropNames[P_COUNT] = {
    "", "", "display", "color", "background", "background-color", "font", "font-size", "font-weight",
    "font-style", "font-family", "text-align", "text-decoration", "white-space", "margin", "margin-top",
    "margin-right", "margin-bottom", "margin-left", "padding", "padding-top", "padding-right", "padding-bottom",
    "padding-left", "border", "border-top", "border-right", "border-bottom", "border-left", "border-width",
    "border-color", "border-style", "width", "max-width", "min-width", "height", "float", "list-style",
    "list-style-type", "vertical-align", "visibility", "line-height", "text-transform", "position",
    "margin-inline", "padding-inline", "margin-block", "padding-block", "clip", "opacity", "clear", "overflow", "border-collapse",
    "flex-direction", "flex-wrap", "flex-flow", "justify-content", "align-items", "align-self", "flex", "flex-grow",
    "flex-shrink", "flex-basis", "order", "gap", "row-gap", "column-gap", "grid-gap", "grid-row-gap", "grid-column-gap",
    "grid-template-columns", "grid-column", "grid-column-start", "grid-column-end", "top", "right", "bottom", "left", "inset",
    "max-height", "min-height", "box-sizing", "border-radius", "transform", "clip-path", "place-items",
    "box-shadow", "background-image",
};

typedef struct { UCHAR Prop; BOOLEAN Important; PCSTR Name; PCSTR Value; } WDECL;

/* ------------------------------------------------------------ selectors */
#define MAX_CLASSES 4
#define MAX_ATTRS 2
#define MAX_PARTS 8
enum { PS_FIRST_CHILD = 1, PS_LAST_CHILD = 2, PS_LINK = 4, PS_ROOT = 8, PS_NEVER = 16, PS_EMPTY = 32, PS_ONLY_CHILD = 64, PS_CHECKED = 128,
       PS_HOVER = 0x100, PS_FOCUS = 0x200, PS_FOCUS_WITHIN = 0x400 };   /* the last three: Milestone 31 */
enum { AO_HAS, AO_EQ, AO_WORD, AO_PREFIX, AO_SUFFIX, AO_SUBSTR, AO_DASH };
typedef struct {
    PCSTR Tag;                  /* NULL = any */
    PCSTR Id;
    PCSTR Classes[MAX_CLASSES];
    UCHAR ClassCount;
    struct { PCSTR Name, Value; UCHAR Op; } Attrs[MAX_ATTRS];
    UCHAR AttrCount;
    USHORT Pseudo;
    UCHAR Comb;                 /* how this part relates to the one on its left */
    struct _WCOMPOUND *Not;     /* :not(one simple compound) */
    /* :nth-child(An+B) and its family (Milestone 30): which, and A and B */
    UCHAR Nth;                  /* NTH_* */
    SHORT NthA, NthB;
} WCOMPOUND;
enum { NTH_NONE, NTH_CHILD, NTH_LAST_CHILD, NTH_OF_TYPE, NTH_LAST_OF_TYPE };

typedef struct _WRULE {
    struct _WRULE *Next;        /* in its bucket */
    WCOMPOUND *Parts;
    UCHAR PartCount;
    ULONG Spec, Order;
    WDECL *Decls;
    USHORT DeclCount;
    ULONG Stamp;                /* the last node it was checked against */
} WRULE;

#define BUCKETS 512
struct _WSHEET {
    WRULE *Buckets[BUCKETS];
    WRULE *Universal;
    ULONG RuleCount;
};

static ULONG HashStr(CHAR Kind, PCSTR S, ULONG Len)
{
    ULONG h = 2166136261u ^ (UCHAR)Kind;
    for (ULONG i = 0; i < Len; i++) { h ^= (UCHAR)tolower((UCHAR)S[i]); h *= 16777619u; }
    return h % BUCKETS;
}

/* ------------------------------------------------------------ colours */
typedef struct { PCSTR Name; ULONG Rgb; } NAMED_COLOR;
static const NAMED_COLOR Colors[] = {
    { "black", 0x000000 }, { "white", 0xFFFFFF }, { "red", 0xFF0000 }, { "green", 0x008000 }, { "blue", 0x0000FF },
    { "yellow", 0xFFFF00 }, { "gray", 0x808080 }, { "grey", 0x808080 }, { "silver", 0xC0C0C0 }, { "maroon", 0x800000 },
    { "navy", 0x000080 }, { "purple", 0x800080 }, { "teal", 0x008080 }, { "olive", 0x808000 }, { "lime", 0x00FF00 },
    { "aqua", 0x00FFFF }, { "cyan", 0x00FFFF }, { "fuchsia", 0xFF00FF }, { "magenta", 0xFF00FF }, { "orange", 0xFFA500 },
    { "pink", 0xFFC0CB }, { "brown", 0xA52A2A }, { "gold", 0xFFD700 }, { "darkgray", 0xA9A9A9 }, { "darkgrey", 0xA9A9A9 },
    { "lightgray", 0xD3D3D3 }, { "lightgrey", 0xD3D3D3 }, { "darkblue", 0x00008B }, { "darkred", 0x8B0000 },
    { "darkgreen", 0x006400 }, { "lightblue", 0xADD8E6 }, { "lightgreen", 0x90EE90 }, { "lightyellow", 0xFFFFE0 },
    { "whitesmoke", 0xF5F5F5 }, { "gainsboro", 0xDCDCDC }, { "dimgray", 0x696969 }, { "dimgrey", 0x696969 },
    { "beige", 0xF5F5DC }, { "ivory", 0xFFFFF0 }, { "khaki", 0xF0E68C }, { "lavender", 0xE6E6FA }, { "linen", 0xFAF0E6 },
    { "orangered", 0xFF4500 }, { "tomato", 0xFF6347 }, { "coral", 0xFF7F50 }, { "salmon", 0xFA8072 }, { "crimson", 0xDC143C },
    { "indigo", 0x4B0082 }, { "violet", 0xEE82EE }, { "steelblue", 0x4682B4 }, { "royalblue", 0x4169E1 },
    { "dodgerblue", 0x1E90FF }, { "skyblue", 0x87CEEB }, { "slategray", 0x708090 }, { "slategrey", 0x708090 },
    { "darkslategray", 0x2F4F4F }, { "aliceblue", 0xF0F8FF }, { "ghostwhite", 0xF8F8FF }, { "snow", 0xFFFAFA },
    { "honeydew", 0xF0FFF0 }, { "azure", 0xF0FFFF }, { "mintcream", 0xF5FFFA }, { "seashell", 0xFFF5EE },
    { "oldlace", 0xFDF5E6 }, { "floralwhite", 0xFFFAF0 }, { "cornsilk", 0xFFF8DC }, { "lemonchiffon", 0xFFFACD },
    { "wheat", 0xF5DEB3 }, { "tan", 0xD2B48C }, { "chocolate", 0xD2691E }, { "firebrick", 0xB22222 },
    { "forestgreen", 0x228B22 }, { "seagreen", 0x2E8B57 }, { "darkorange", 0xFF8C00 }, { "midnightblue", 0x191970 },
    { "cornflowerblue", 0x6495ED }, { "darkcyan", 0x008B8B }, { "lightslategray", 0x778899 }, { "turquoise", 0x40E0D0 },
    { "goldenrod", 0xDAA520 }, { "darkgoldenrod", 0xB8860B }, { "plum", 0xDDA0DD }, { "orchid", 0xDA70D6 },
    { "sienna", 0xA0522D }, { "peru", 0xCD853F }, { "rosybrown", 0xBC8F8F }, { "mistyrose", 0xFFE4E1 },
    { "papayawhip", 0xFFEFD5 }, { "moccasin", 0xFFE4B5 }, { "peachpuff", 0xFFDAB9 }, { "lightcyan", 0xE0FFFF },
    { "lightpink", 0xFFB6C1 }, { "hotpink", 0xFF69B4 }, { "deeppink", 0xFF1493 }, { "darkviolet", 0x9400D3 },
    { "rebeccapurple", 0x663399 }, { "yellowgreen", 0x9ACD32 }, { "limegreen", 0x32CD32 }, { "olivedrab", 0x6B8E23 },
    { "cadetblue", 0x5F9EA0 }, { "powderblue", 0xB0E0E6 }, { "lightsteelblue", 0xB0C4DE }, { "deepskyblue", 0x00BFFF },
    { "mediumblue", 0x0000CD }, { "darkslateblue", 0x483D8B }, { "slateblue", 0x6A5ACD }, { "darkolivegreen", 0x556B2F },
    { "lightcoral", 0xF08080 }, { "indianred", 0xCD5C5C }, { "darkkhaki", 0xBDB76B }, { "palegreen", 0x98FB98 },
    { "springgreen", 0x00FF7F }, { "aquamarine", 0x7FFFD4 }, { "lightseagreen", 0x20B2AA }, { "darkseagreen", 0x8FBC8F },
    { "mediumseagreen", 0x3CB371 }, { "lightsalmon", 0xFFA07A }, { "darksalmon", 0xE9967A }, { "blanchedalmond", 0xFFEBCD },
    { "bisque", 0xFFE4C4 }, { "navajowhite", 0xFFDEAD }, { "burlywood", 0xDEB887 }, { "saddlebrown", 0x8B4513 },
    { "thistle", 0xD8BFD8 }, { "mediumpurple", 0x9370DB }, { "darkmagenta", 0x8B008B }, { "mediumorchid", 0xBA55D3 },
    { "palevioletred", 0xDB7093 }, { "mediumvioletred", 0xC71585 }, { "lawngreen", 0x7CFC00 }, { "chartreuse", 0x7FFF00 },
    { "greenyellow", 0xADFF2F }, { "palegoldenrod", 0xEEE8AA }, { "lightgoldenrodyellow", 0xFAFAD2 },
};

static LONG ParseNum(PCSTR *S, PCSTR E, BOOLEAN *Ok)        /* in 1/256 */
{
    PCSTR s = *S;
    BOOLEAN neg = FALSE;
    if (s < E && (*s == '-' || *s == '+')) { neg = *s == '-'; s++; }
    LONG v = 0, frac = 0, div = 1;
    BOOLEAN any = FALSE;
    while (s < E && isdigit((UCHAR)*s)) { if (v < 1000000) v = v * 10 + (*s - '0'); s++; any = TRUE; }
    if (s < E && *s == '.') {
        s++;
        while (s < E && isdigit((UCHAR)*s)) { if (div < 100000) { frac = frac * 10 + (*s - '0'); div *= 10; } s++; any = TRUE; }
    }
    /* an exponent: 1e3 (rare) */
    if (any && s + 1 < E && (*s == 'e' || *s == 'E') && (isdigit((UCHAR)s[1]) || s[1] == '-')) {
        s++;
        BOOLEAN en = *s == '-';
        if (*s == '-' || *s == '+') s++;
        LONG e = 0;
        while (s < E && isdigit((UCHAR)*s)) e = e * 10 + (*s++ - '0');
        while (e-- > 0) { if (en) { v /= 10; } else if (v < 100000) v *= 10; }
    }
    *Ok = any;
    *S = s;
    LONG r = v * 256 + frac * 256 / div;
    return neg ? -r : r;
}

static ULONG Hsl(LONG H, LONG S, LONG L)       /* H degrees, S and L 0..1000 */
{
    H = ((H % 360) + 360) % 360;
    LONG c = (1000 - (2 * L - 1000 < 0 ? 1000 - 2 * L : 2 * L - 1000)) * S / 1000;
    LONG hp = H * 1000 / 60;
    LONG m2 = hp % 2000 - 1000;
    LONG x = c * (1000 - (m2 < 0 ? -m2 : m2)) / 1000;
    LONG r = 0, g = 0, b = 0;
    switch (H / 60) {
    case 0: r = c; g = x; break;
    case 1: r = x; g = c; break;
    case 2: g = c; b = x; break;
    case 3: g = x; b = c; break;
    case 4: r = x; b = c; break;
    default: r = c; b = x; break;
    }
    LONG m = L - c / 2;
    return RGB(CLAMP((r + m) * 255 / 1000, 0, 255), CLAMP((g + m) * 255 / 1000, 0, 255), CLAMP((b + m) * 255 / 1000, 0, 255));
}

ULONG WebParseColor(PCSTR S, ULONG Len, BOOLEAN *Ok)
{
    *Ok = FALSE;
    PCSTR e = S + Len;
    while (S < e && isspace((UCHAR)*S)) S++;
    while (e > S && isspace((UCHAR)e[-1])) e--;
    ULONG n = (ULONG)(e - S);
    if (!n) return 0;
    if (*S == '#') {
        ULONG v = 0, d = n - 1;
        for (ULONG i = 1; i < n; i++) {
            if (!isxdigit((UCHAR)S[i])) return 0;
            v = v * 16 + (ULONG)(isdigit((UCHAR)S[i]) ? S[i] - '0' : (S[i] | 32) - 'a' + 10);
        }
        *Ok = TRUE;
        if (d == 3) return RGB(((v >> 8) & 15) * 17, ((v >> 4) & 15) * 17, (v & 15) * 17);
        if (d == 4) return ARGB((v & 15) * 17, ((v >> 12) & 15) * 17, ((v >> 8) & 15) * 17, ((v >> 4) & 15) * 17);
        if (d == 6) return 0xFF000000u | v;
        if (d == 8) return (v >> 8) | ((v & 255) << 24);
        *Ok = FALSE;
        return 0;
    }
    if (n > 4 && (!_strnicmp(S, "rgb", 3) || !_strnicmp(S, "hsl", 3))) {
        BOOLEAN hsl = (S[0] | 32) == 'h';
        PCSTR p = S;
        while (p < e && *p != '(') p++;
        if (p >= e) return 0;
        p++;
        LONG v[4] = { 0, 0, 0, 255 * 256 };
        int k = 0;
        while (p < e && k < 4) {
            while (p < e && (isspace((UCHAR)*p) || *p == ',' || *p == '/')) p++;
            if (p >= e || *p == ')') break;
            BOOLEAN ok;
            LONG x = ParseNum(&p, e, &ok);
            if (!ok) return 0;
            BOOLEAN pct = p < e && *p == '%';
            if (pct) p++;
            while (p < e && isalpha((UCHAR)*p)) p++;     /* deg */
            if (k == 3) x = pct ? x * 255 / 100 : x * 255;          /* alpha 0..1 */
            else if (!hsl && pct) x = x * 255 / 100;
            else if (hsl && k > 0) x = x * 10;                      /* percent -> 0..1000 (x256) */
            v[k++] = x;
        }
        if (k < 3) return 0;
        *Ok = TRUE;
        ULONG a = (ULONG)CLAMP(v[3] / 256, 0, 255);
        if (hsl) return (Hsl(v[0] / 256, CLAMP(v[1] / 256, 0, 1000), CLAMP(v[2] / 256, 0, 1000)) & 0xFFFFFF) | (a << 24);
        return ARGB(a, CLAMP(v[0] / 256, 0, 255), CLAMP(v[1] / 256, 0, 255), CLAMP(v[2] / 256, 0, 255));
    }
    if (n == 11 && !_strnicmp(S, "transparent", 11)) { *Ok = TRUE; return 0; }
    for (ULONG i = 0; i < ARRAYSIZE(Colors); i++)
        if (strlen(Colors[i].Name) == n && !_strnicmp(Colors[i].Name, S, n)) { *Ok = TRUE; return 0xFF000000u | Colors[i].Rgb; }
    /* old pages: bgcolor="ffffff" */
    if (n == 6) {
        ULONG v = 0;
        for (ULONG i = 0; i < 6; i++) {
            if (!isxdigit((UCHAR)S[i])) return 0;
            v = v * 16 + (ULONG)(isdigit((UCHAR)S[i]) ? S[i] - '0' : (S[i] | 32) - 'a' + 10);
        }
        *Ok = TRUE;
        return 0xFF000000u | v;
    }
    return 0;
}

/* ------------------------------------------------------------ the CSS parser */
typedef struct {
    WDOC *D;
    WSHEET *Sheet;
    ULONG Order;
} CSSCTX;

static PCSTR SkipWs(PCSTR s, PCSTR e) { while (s < e && isspace((UCHAR)*s)) s++; return s; }

/* the matching close brace (or e) */
static PCSTR BlockEnd(PCSTR s, PCSTR e)
{
    int depth = 0;
    for (; s < e; s++) {
        if (*s == '"' || *s == '\'') { CHAR q = *s++; while (s < e && *s != q) { if (*s == '\\') s++; s++; } continue; }
        if (*s == '{') depth++;
        else if (*s == '}') { if (--depth <= 0) return s; }
    }
    return e;
}

static BOOLEAN IdentChar(CHAR c) { return isalnum((UCHAR)c) || c == '-' || c == '_' || (UCHAR)c >= 0x80 || c == '\\'; }

static PCSTR Ident(CSSCTX *C, PCSTR *S, PCSTR E)
{
    PCSTR s = *S, st = s;
    CHAR buf[128];
    ULONG n = 0;
    while (s < E && IdentChar(*s)) {
        if (*s == '\\' && s + 1 < E) { s++; }           /* an escaped character: keep it as is */
        if (n < sizeof(buf) - 1) buf[n++] = *s;
        s++;
    }
    *S = s;
    if (s == st) return NULL;
    return WebStrDup(&C->D->Arena, buf, n);
}

static BOOLEAN ParseCompound(CSSCTX *C, PCSTR *S, PCSTR E, WCOMPOUND *P, ULONG *Spec);

/* :pseudo-classes; returns FALSE when the selector should be dropped (pseudo-elements) */
/* An+B: "2n+1", "odd", "even", "3", "-n+3", "n" */
static BOOLEAN ParseNth(PCSTR s, PCSTR e, LONG *A, LONG *B)
{
    CHAR t[32];
    ULONG n = 0;
    for (; s < e && n < sizeof(t) - 1; s++) if (!isspace((UCHAR)*s)) t[n++] = (CHAR)tolower((UCHAR)*s);
    t[n] = 0;
    if (!strcmp(t, "odd")) { *A = 2; *B = 1; return TRUE; }
    if (!strcmp(t, "even")) { *A = 2; *B = 0; return TRUE; }
    PCSTR p = t;
    LONG sign = 1, v = 0;
    BOOLEAN digits = FALSE;
    if (*p == '+' || *p == '-') { sign = *p == '-' ? -1 : 1; p++; }
    while (*p >= '0' && *p <= '9') { v = v * 10 + (*p++ - '0'); digits = TRUE; }
    if (*p == 'n') {
        *A = sign * (digits ? v : 1);
        p++;
        *B = 0;
        if (!*p) return TRUE;
        LONG bs = *p == '-' ? -1 : *p == '+' ? 1 : 0;
        if (!bs) return FALSE;
        p++;
        LONG bv = 0;
        BOOLEAN bd = FALSE;
        while (*p >= '0' && *p <= '9') { bv = bv * 10 + (*p++ - '0'); bd = TRUE; }
        *B = bs * bv;
        return bd && !*p;
    }
    if (!digits || *p) return FALSE;
    *A = 0;
    *B = sign * v;
    return TRUE;
}

static BOOLEAN ParsePseudo(CSSCTX *C, PCSTR *S, PCSTR E, WCOMPOUND *P, ULONG *Spec)
{
    PCSTR s = *S;
    BOOLEAN element = s < E && *s == ':';
    if (element) s++;
    PCSTR name = Ident(C, &s, E);
    if (!name) return FALSE;
    PCSTR arg = NULL, argEnd = NULL;
    if (s < E && *s == '(') {
        int depth = 0;
        arg = s + 1;
        for (; s < E; s++) { if (*s == '(') depth++; else if (*s == ')' && --depth == 0) break; }
        argEnd = s;
        if (s < E) s++;
    }
    *S = s;
    if (element || !_stricmp(name, "before") || !_stricmp(name, "after") || !_stricmp(name, "first-line") ||
        !_stricmp(name, "first-letter") || !_stricmp(name, "selection") || !_stricmp(name, "placeholder") ||
        !_stricmp(name, "marker")) return FALSE;
    *Spec += 100;
    /* :nth-child(2n+1), odd, even, 3, -n+3; :nth-last-child, :nth-of-type, :nth-last-of-type;
       :first-of-type and :last-of-type as nth-of-type(1) (Milestone 30) */
    int nth = !_stricmp(name, "nth-child") ? NTH_CHILD : !_stricmp(name, "nth-last-child") ? NTH_LAST_CHILD :
              !_stricmp(name, "nth-of-type") || !_stricmp(name, "first-of-type") ? NTH_OF_TYPE :
              !_stricmp(name, "nth-last-of-type") || !_stricmp(name, "last-of-type") ? NTH_LAST_OF_TYPE : NTH_NONE;
    if (nth && !P->Nth) {
        LONG a = 0, b = 1;
        if (!_stricmp(name, "first-of-type") || !_stricmp(name, "last-of-type")) { a = 0; b = 1; }
        else if (!arg || !ParseNth(arg, argEnd, &a, &b)) { P->Pseudo |= PS_NEVER; return TRUE; }
        P->Nth = (UCHAR)nth;
        P->NthA = (SHORT)a;
        P->NthB = (SHORT)b;
        return TRUE;
    }
    if (!_stricmp(name, "first-child")) P->Pseudo |= PS_FIRST_CHILD;
    else if (!_stricmp(name, "last-child")) P->Pseudo |= PS_LAST_CHILD;
    else if (!_stricmp(name, "only-child")) P->Pseudo |= PS_ONLY_CHILD;
    else if (!_stricmp(name, "link") || !_stricmp(name, "any-link")) P->Pseudo |= PS_LINK;
    else if (!_stricmp(name, "root")) P->Pseudo |= PS_ROOT;
    else if (!_stricmp(name, "empty")) P->Pseudo |= PS_EMPTY;
    else if (!_stricmp(name, "checked")) P->Pseudo |= PS_CHECKED;
    else if (!_stricmp(name, "hover")) P->Pseudo |= PS_HOVER;
    else if (!_stricmp(name, "focus") || !_stricmp(name, "focus-visible")) P->Pseudo |= PS_FOCUS;
    else if (!_stricmp(name, "focus-within")) P->Pseudo |= PS_FOCUS_WITHIN;
    else if (!_stricmp(name, "visited") || !_stricmp(name, "active") || !_stricmp(name, "disabled")) P->Pseudo |= PS_NEVER;
    else if (!_stricmp(name, "enabled") || !_stricmp(name, "scope")) { }
    else if (!_stricmp(name, "not") && arg) {
        WCOMPOUND *n = WebAlloc(&C->D->Arena, sizeof(WCOMPOUND));
        PCSTR a = SkipWs(arg, argEnd);
        ULONG sp = 0;
        if (n && ParseCompound(C, &a, argEnd, n, &sp) && SkipWs(a, argEnd) == argEnd) P->Not = (struct _WCOMPOUND *)n;
        else P->Pseudo |= PS_NEVER;
    } else if (!_stricmp(name, "is") || !_stricmp(name, "where") || !_stricmp(name, "matches")) {
        /* only a single simple compound inside, else give up */
        WCOMPOUND n;
        memset(&n, 0, sizeof(n));
        PCSTR a = SkipWs(arg ? arg : "", argEnd ? argEnd : "");
        ULONG sp = 0;
        if (arg && ParseCompound(C, &a, argEnd, &n, &sp) && SkipWs(a, argEnd) == argEnd) {
            if (!P->Tag) P->Tag = n.Tag;
            for (int i = 0; i < n.ClassCount && P->ClassCount < MAX_CLASSES; i++) P->Classes[P->ClassCount++] = n.Classes[i];
            if (!P->Id) P->Id = n.Id;
        } else P->Pseudo |= PS_NEVER;
    } else P->Pseudo |= PS_NEVER;                  /* :hover, :focus, :visited, :nth-child ... */
    return TRUE;
}

static BOOLEAN ParseCompound(CSSCTX *C, PCSTR *S, PCSTR E, WCOMPOUND *P, ULONG *Spec)
{
    PCSTR s = *S;
    BOOLEAN any = FALSE;
    if (s < E && *s == '*') { s++; any = TRUE; }
    else if (s < E && IdentChar(*s)) {
        PCSTR t = Ident(C, &s, E);
        if (t) { for (PCHAR c = (PCHAR)t; *c; c++) *c = (CHAR)tolower((UCHAR)*c); P->Tag = t; *Spec += 1; any = TRUE; }
    }
    while (s < E) {
        if (*s == '#') {
            s++;
            P->Id = Ident(C, &s, E);
            if (!P->Id) return FALSE;
            *Spec += 10000;
        } else if (*s == '.') {
            s++;
            PCSTR c = Ident(C, &s, E);
            if (!c) return FALSE;
            if (P->ClassCount < MAX_CLASSES) P->Classes[P->ClassCount++] = c;
            *Spec += 100;
        } else if (*s == '[') {
            s++;
            s = SkipWs(s, E);
            PCSTR n = Ident(C, &s, E);
            if (!n) return FALSE;
            for (PCHAR c = (PCHAR)n; *c; c++) *c = (CHAR)tolower((UCHAR)*c);
            s = SkipWs(s, E);
            UCHAR op = AO_HAS;
            PCSTR v = NULL;
            if (s < E && *s != ']') {
                switch (*s) {
                case '=': op = AO_EQ; break;
                case '~': op = AO_WORD; s++; break;
                case '^': op = AO_PREFIX; s++; break;
                case '$': op = AO_SUFFIX; s++; break;
                case '*': op = AO_SUBSTR; s++; break;
                case '|': op = AO_DASH; s++; break;
                default: return FALSE;
                }
                if (s >= E || *s != '=') return FALSE;
                s = SkipWs(s + 1, E);
                if (s < E && (*s == '"' || *s == '\'')) {
                    CHAR q = *s++;
                    PCSTR vs = s;
                    while (s < E && *s != q) s++;
                    v = WebStrDup(&C->D->Arena, vs, (ULONG)(s - vs));
                    if (s < E) s++;
                } else v = Ident(C, &s, E);
                s = SkipWs(s, E);
                while (s < E && *s != ']') s++;     /* flags like " i" */
            }
            if (s >= E) return FALSE;
            s++;
            if (P->AttrCount < MAX_ATTRS) {
                P->Attrs[P->AttrCount].Name = n;
                P->Attrs[P->AttrCount].Value = v ? v : "";
                P->Attrs[P->AttrCount].Op = op;
                P->AttrCount++;
            } else P->Pseudo |= PS_NEVER;
            *Spec += 100;
        } else if (*s == ':') {
            s++;
            if (!ParsePseudo(C, &s, E, P, Spec)) return FALSE;
        } else break;
        any = TRUE;
    }
    *S = s;
    return any;
}

/* one selector of a comma list; NULL when it isn't one we understand */
static WRULE *ParseSelector(CSSCTX *C, PCSTR s, PCSTR e)
{
    WCOMPOUND parts[MAX_PARTS];
    int count = 0;
    ULONG spec = 0;
    UCHAR comb = 0;
    s = SkipWs(s, e);
    while (s < e) {
        if (count == MAX_PARTS) return NULL;
        memset(&parts[count], 0, sizeof(WCOMPOUND));
        if (!ParseCompound(C, &s, e, &parts[count], &spec)) return NULL;
        parts[count].Comb = comb;
        count++;
        PCSTR before = s;
        s = SkipWs(s, e);
        if (s >= e) break;
        if (*s == '>' || *s == '+' || *s == '~') { comb = (UCHAR)*s; s = SkipWs(s + 1, e); }
        else if (s > before) comb = ' ';
        else return NULL;
    }
    if (!count) return NULL;
    WRULE *r = WebAlloc(&C->D->Arena, sizeof(WRULE));
    WCOMPOUND *p = WebAlloc(&C->D->Arena, sizeof(WCOMPOUND) * count);
    if (!r || !p) return NULL;
    memcpy(p, parts, sizeof(WCOMPOUND) * count);
    r->Parts = p;
    r->PartCount = (UCHAR)count;
    r->Spec = spec;
    return r;
}

static VOID AddRule(WSHEET *Sh, WRULE *R)
{
    WCOMPOUND *k = &R->Parts[R->PartCount - 1];
    if (k->Pseudo & PS_NEVER) return;
    WRULE **b;
    if (k->Id) b = &Sh->Buckets[HashStr('#', k->Id, (ULONG)strlen(k->Id))];
    else if (k->ClassCount) b = &Sh->Buckets[HashStr('.', k->Classes[0], (ULONG)strlen(k->Classes[0]))];
    else if (k->Tag) b = &Sh->Buckets[HashStr('t', k->Tag, (ULONG)strlen(k->Tag))];
    else b = &Sh->Universal;
    R->Next = *b;
    *b = R;
    Sh->RuleCount++;
}

static UCHAR PropId(PCSTR S, ULONG N)
{
    for (UCHAR i = 2; i < P_COUNT; i++) if (strlen(PropNames[i]) == N && !_strnicmp(PropNames[i], S, N)) return i;
    return P_NONE;
}

/* "a: b; c: d !important" */
static ULONG ParseDecls(CSSCTX *C, PCSTR s, PCSTR e, WDECL *Out, ULONG Max)
{
    ULONG count = 0;
    while (s < e && count < Max) {
        s = SkipWs(s, e);
        PCSTR ns = s;
        while (s < e && *s != ':' && *s != ';') s++;
        if (s >= e || *s == ';') { s++; continue; }
        PCSTR ne = s;
        while (ne > ns && isspace((UCHAR)ne[-1])) ne--;
        s++;
        PCSTR vs = s;
        int depth = 0;
        while (s < e) {
            if (*s == '"' || *s == '\'') { CHAR q = *s++; while (s < e && *s != q) { if (*s == '\\') s++; s++; } if (s < e) s++; continue; }
            if (*s == '(') depth++;
            else if (*s == ')') depth--;
            else if (*s == ';' && depth <= 0) break;
            s++;
        }
        PCSTR ve = s;
        if (s < e) s++;
        vs = SkipWs(vs, ve);
        while (ve > vs && isspace((UCHAR)ve[-1])) ve--;
        BOOLEAN imp = FALSE;
        if (ve - vs >= 10 && !_strnicmp(ve - 9, "important", 9)) {
            PCSTR b = ve - 9;
            while (b > vs && isspace((UCHAR)b[-1])) b--;
            if (b > vs && b[-1] == '!') { imp = TRUE; ve = b - 1; while (ve > vs && isspace((UCHAR)ve[-1])) ve--; }
        }
        ULONG nl = (ULONG)(ne - ns);
        if (!nl) continue;
        UCHAR id = nl > 2 && ns[0] == '-' && ns[1] == '-' ? P_CUSTOM : PropId(ns, nl);
        if (id == P_NONE) continue;
        Out[count].Prop = id;
        Out[count].Important = imp;
        Out[count].Name = id == P_CUSTOM ? WebStrDup(&C->D->Arena, ns, nl) : NULL;
        Out[count].Value = WebStrDup(&C->D->Arena, vs, (ULONG)(ve - vs));
        if (Out[count].Value) count++;
    }
    return count;
}

/* "screen and (max-width: 600px), print" */
static BOOLEAN MediaMatches(CSSCTX *C, PCSTR s, PCSTR e)
{
    LONG vw = C->D->ViewportWidth ? C->D->ViewportWidth : 1024;
    while (s < e) {
        PCSTR q = s;
        int depth = 0;
        while (q < e && (*q != ',' || depth)) { if (*q == '(') depth++; else if (*q == ')') depth--; q++; }
        /* one query: s..q */
        BOOLEAN ok = TRUE, not = FALSE;
        PCSTR p = SkipWs(s, q);
        if (q - p >= 3 && !_strnicmp(p, "not", 3) && isspace((UCHAR)p[3])) { not = TRUE; p += 4; }
        if (q - p >= 4 && !_strnicmp(p, "only", 4)) p += 4;
        p = SkipWs(p, q);
        if (q - p >= 5 && !_strnicmp(p, "print", 5)) ok = FALSE;
        else if (q - p >= 6 && !_strnicmp(p, "speech", 6)) ok = FALSE;
        for (PCSTR f = p; f < q && ok; f++) {
            if (*f != '(') continue;
            PCSTR fe = f;
            while (fe < q && *fe != ')') fe++;
            PCSTR colon = f;
            while (colon < fe && *colon != ':') colon++;
            PCSTR name = SkipWs(f + 1, colon), ne = colon;
            while (ne > name && isspace((UCHAR)ne[-1])) ne--;
            ULONG nl = (ULONG)(ne - name);
            PCSTR v = SkipWs(colon + 1, fe);
            BOOLEAN okn;
            LONG num = colon < fe ? ParseNum(&v, fe, &okn) / 256 : 0;
            if (colon < fe && v + 1 < fe && (v[0] | 32) == 'e' && (v[1] | 32) == 'm') num *= 16;
            if (nl == 9 && !_strnicmp(name, "max-width", 9)) ok = vw <= num;
            else if (nl == 9 && !_strnicmp(name, "min-width", 9)) ok = vw >= num;
            else if (nl == 20 && !_strnicmp(name, "prefers-color-scheme", 20)) ok = colon < fe && !_strnicmp(SkipWs(colon + 1, fe), "light", 5);
            else if (nl == 22 && !_strnicmp(name, "prefers-reduced-motion", 22)) ok = TRUE;
            else if (nl == 5 && !_strnicmp(name, "hover", 5)) ok = colon < fe && !_strnicmp(SkipWs(colon + 1, fe), "hover", 5);
            else if (nl == 7 && !_strnicmp(name, "pointer", 7)) ok = colon < fe && !_strnicmp(SkipWs(colon + 1, fe), "fine", 4);
            else if (nl == 10 && !_strnicmp(name, "max-height", 10)) ok = 600 <= num;
            else if (nl == 10 && !_strnicmp(name, "min-height", 10)) ok = 600 >= num;
            else if (nl == 11 && !_strnicmp(name, "orientation", 11)) ok = !_strnicmp(SkipWs(colon + 1, fe), "landscape", 9);
            else if (nl >= 18 && !_strnicmp(name, "-webkit-min-device", 18)) ok = FALSE;
            else if (nl >= 14 && !_strnicmp(name, "min-resolution", 14)) ok = FALSE;
            f = fe;
        }
        if (not) ok = !ok;
        if (ok) return TRUE;
        s = q < e ? q + 1 : e;
    }
    return FALSE;
}

static VOID ParseSheet(CSSCTX *C, PCSTR s, PCSTR e, int Depth)
{
    WDECL decls[96];
    while (s < e) {
        s = SkipWs(s, e);
        if (s >= e) break;
        if (*s == '}' || *s == ';') { s++; continue; }
        if (*s == '<' && e - s >= 4 && !strncmp(s, "<!--", 4)) { s += 4; continue; }
        if (*s == '-' && e - s >= 3 && !strncmp(s, "-->", 3)) { s += 3; continue; }
        if (*s == '@') {
            PCSTR ns = ++s;
            while (s < e && IdentChar(*s)) s++;
            ULONG nl = (ULONG)(s - ns);
            PCSTR pre = s;
            while (s < e && *s != '{' && *s != ';') s++;
            if (s >= e) return;
            if (*s == ';') { s++; continue; }
            PCSTR be = BlockEnd(s, e);
            if (Depth < 4 && ((nl == 5 && !_strnicmp(ns, "media", 5) && MediaMatches(C, pre, s)) ||
                              (nl == 8 && !_strnicmp(ns, "supports", 8)) || (nl == 5 && !_strnicmp(ns, "layer", 5)) ||
                              (nl == 9 && !_strnicmp(ns, "container", 9) && FALSE)))
                ParseSheet(C, s + 1, be, Depth + 1);
            s = be < e ? be + 1 : e;
            continue;
        }
        PCSTR ss = s;
        while (s < e && *s != '{') {
            if (*s == '"' || *s == '\'') { CHAR q = *s++; while (s < e && *s != q) s++; }
            if (s < e) s++;
        }
        if (s >= e) return;
        PCSTR se = s;
        PCSTR be = BlockEnd(s, e);
        ULONG n = ParseDecls(C, s + 1, be, decls, ARRAYSIZE(decls));
        s = be < e ? be + 1 : e;
        if (!n) continue;
        WDECL *d = WebAlloc(&C->D->Arena, sizeof(WDECL) * n);
        if (!d) return;
        memcpy(d, decls, sizeof(WDECL) * n);
        /* the selectors, split on commas outside parentheses */
        PCSTR p = ss;
        while (p < se) {
            PCSTR q = p;
            int depth = 0;
            while (q < se && (*q != ',' || depth)) { if (*q == '(' || *q == '[') depth++; else if (*q == ')' || *q == ']') depth--; q++; }
            WRULE *r = ParseSelector(C, p, q);
            if (r) {
                r->Decls = d;
                r->DeclCount = (USHORT)n;
                r->Order = C->Order++;
                AddRule(C->Sheet, r);
                /* rules that depend on the mouse or the focus: the browser restyles when those change */
                for (int k = 0; k < r->PartCount; k++) {
                    if ((r->Parts[k].Pseudo & PS_HOVER) && C->D->HoverCount < WEB_MAX_HOVER)
                        C->D->HoverParts[C->D->HoverCount++] = &r->Parts[k];
                    if (r->Parts[k].Pseudo & (PS_FOCUS | PS_FOCUS_WITHIN)) C->D->UsesFocus = TRUE;
                }
            }
            p = q + 1;
        }
    }
}

/* without comments */
VOID WebSheetAdd(WDOC *D, PCSTR Css, ULONG Length, PCSTR BaseUrl)
{
    UNREFERENCED_PARAMETER(BaseUrl);
    if (!D->Sheet) { D->Sheet = WebAlloc(&D->Arena, sizeof(WSHEET)); if (!D->Sheet) return; }
    PCHAR buf = ExAllocatePoolWithTag(NonPagedPool, Length + 1, 'ssCW');
    if (!buf) return;
    ULONG o = 0;
    for (ULONG i = 0; i < Length;) {
        if (Css[i] == '/' && i + 1 < Length && Css[i + 1] == '*') {
            i += 2;
            while (i + 1 < Length && !(Css[i] == '*' && Css[i + 1] == '/')) i++;
            i += 2;
            buf[o++] = ' ';
            continue;
        }
        if (Css[i] == '"' || Css[i] == '\'') {           /* strings are copied whole */
            CHAR q = Css[i];
            buf[o++] = Css[i++];
            while (i < Length && Css[i] != q && Css[i] != '\n') { if (Css[i] == '\\' && i + 1 < Length) buf[o++] = Css[i++]; buf[o++] = Css[i++]; }
            if (i < Length) buf[o++] = Css[i++];
            continue;
        }
        buf[o++] = Css[i++];
    }
    buf[o] = 0;
    static ULONG order;                 /* rules keep their order across sheets */
    CSSCTX c = { D, D->Sheet, 0 };
    c.Order = order;
    ParseSheet(&c, buf, buf + o, 0);
    order = c.Order;
    ExFreePool(buf);
}

/* ------------------------------------------------------------ the browser's own style sheet */
static const char UaSheet[] =
    "html,body,div,p,h1,h2,h3,h4,h5,h6,ul,ol,dl,dt,dd,pre,blockquote,form,fieldset,address,center,hr,"
    "nav,header,footer,section,article,aside,main,figure,figcaption,details,summary,menu,legend,table,caption,"
    "noscript,dir,listing,xmp,plaintext,hgroup,search,optgroup{display:block}"
    "head,script,style,title,meta,link,template,base,param,datalist,area,map,svg *,iframe,embed,object,video,audio,canvas,"
    "source,track,select option,dialog,noembed,noframes,rp,frame,frameset{display:none}"
    "svg{display:inline-block}"
    "li{display:list-item}"
    "table{display:table;border-spacing:2px}tr{display:table-row}td,th{display:table-cell;padding:1px}"
    "thead,tbody,tfoot{display:table-row-group}caption{display:table-caption;text-align:center}col,colgroup{display:none}"
    "body{margin:8px;color:#000;font-family:serif;font-size:16px}"
    "p,dl,blockquote,figure,pre,menu,fieldset{margin:1em 0}ul,ol{margin:1em 0;padding-left:40px}"
    "ul ul,ul ol,ol ul,ol ol{margin:0}"
    "ul{list-style-type:disc}ol{list-style-type:decimal}ul ul{list-style-type:circle}ul ul ul{list-style-type:square}"
    "dd{margin-left:40px}blockquote,figure{margin-left:40px;margin-right:40px}"
    "h1{font-size:2em;margin:.67em 0;font-weight:bold}h2{font-size:1.5em;margin:.83em 0;font-weight:bold}"
    "h3{font-size:1.17em;margin:1em 0;font-weight:bold}h4{margin:1.33em 0;font-weight:bold}"
    "h5{font-size:.83em;margin:1.67em 0;font-weight:bold}h6{font-size:.67em;margin:2.33em 0;font-weight:bold}"
    "b,strong,th,dt,legend{font-weight:bold}th{text-align:center}i,em,cite,var,dfn,address{font-style:italic}"
    "u,ins{text-decoration:underline}s,strike,del{text-decoration:line-through}"
    "pre,code,tt,kbd,samp,listing,xmp,plaintext{font-family:monospace}pre,listing,xmp,plaintext{white-space:pre}"
    "pre{font-size:13px}code,tt,kbd,samp{font-size:.87em}"
    "small,sub,sup{font-size:.83em}big{font-size:1.17em}"
    "a:link{color:#0645ad;text-decoration:underline}"
    "center{text-align:center}"
    "hr{border:1px solid #a0a0a0;margin:.5em 0}"
    "mark{background:#ff0;color:#000}"
    "fieldset{border:2px groove #c0c0c0;padding:.35em .75em .6em;margin-left:2px;margin-right:2px}"
    "input,button,select,textarea{display:inline-block;font-family:sans-serif;font-size:13px}"
    "input[type=hidden]{display:none}"
    "textarea{white-space:pre-wrap}"
    "nobr{white-space:nowrap}"
    "img{display:inline-block}"
    "[hidden]{display:none}"
    "summary{font-weight:bold}"
    "abbr{text-decoration:none}"
    "q{font-style:normal}"
    "figcaption{font-size:.9em}";

/* ------------------------------------------------------------ matching */
static BOOLEAN HasWord(PCSTR List, PCSTR Word)
{
    if (!List) return FALSE;
    ULONG wl = (ULONG)strlen(Word);
    for (PCSTR p = List; *p;) {
        while (*p && isspace((UCHAR)*p)) p++;
        PCSTR s = p;
        while (*p && !isspace((UCHAR)*p)) p++;
        if ((ULONG)(p - s) == wl && !strncmp(s, Word, wl)) return TRUE;
    }
    return FALSE;
}

static WNODE *PrevElement(WNODE *n) { for (n = n->Prev; n; n = n->Prev) if (n->Type == N_ELEMENT) return n; return NULL; }
static WNODE *NextElement(WNODE *n) { for (n = n->Next; n; n = n->Next) if (n->Type == N_ELEMENT) return n; return NULL; }

/* where n is among its siblings, 1-based: counting from the end, or only its own tag */
static LONG NthIndex(WNODE *n, int Kind)
{
    LONG i = 1;
    BOOLEAN last = Kind == NTH_LAST_CHILD || Kind == NTH_LAST_OF_TYPE, type = Kind == NTH_OF_TYPE || Kind == NTH_LAST_OF_TYPE;
    for (WNODE *s = last ? NextElement(n) : PrevElement(n); s; s = last ? NextElement(s) : PrevElement(s))
        if (!type || !strcmp(s->Name, n->Name)) i++;
    return i;
}
static BOOLEAN NthMatches(LONG A, LONG B, LONG I)
{
    if (!A) return I == B;
    LONG d = I - B;                                  /* I = A*k + B for some k >= 0 */
    return d % A == 0 && d / A >= 0;
}

/* is Inner the node At or inside it? */
static BOOLEAN IsWithin(WNODE *Inner, WNODE *At)
{
    for (; Inner; Inner = Inner->Parent) if (Inner == At) return TRUE;
    return FALSE;
}

static BOOLEAN MatchCompound(WDOC *D, WNODE *n, WCOMPOUND *c)
{
    if (c->Tag && strcmp(c->Tag, n->Name)) return FALSE;
    if (c->Id && (!n->Id || strcmp(c->Id, n->Id))) return FALSE;
    for (int i = 0; i < c->ClassCount; i++) if (!HasWord(n->Class, c->Classes[i])) return FALSE;
    for (int i = 0; i < c->AttrCount; i++) {
        PCSTR v = WebAttr(n, c->Attrs[i].Name), w = c->Attrs[i].Value;
        if (!v) return FALSE;
        ULONG vl = (ULONG)strlen(v), wl = (ULONG)strlen(w);
        switch (c->Attrs[i].Op) {
        case AO_EQ: if (_stricmp(v, w) && strcmp(v, w)) return FALSE; break;
        case AO_WORD: if (!HasWord(v, w)) return FALSE; break;
        case AO_PREFIX: if (!wl || strncmp(v, w, wl)) return FALSE; break;
        case AO_SUFFIX: if (!wl || vl < wl || strcmp(v + vl - wl, w)) return FALSE; break;
        case AO_SUBSTR: if (!wl || !strstr(v, w)) return FALSE; break;
        case AO_DASH: if (strncmp(v, w, wl) || (v[wl] && v[wl] != '-')) return FALSE; break;
        }
    }
    if (c->Pseudo) {
        if (c->Pseudo & PS_NEVER) return FALSE;
        if ((c->Pseudo & (PS_FIRST_CHILD | PS_ONLY_CHILD)) && PrevElement(n)) return FALSE;
        if ((c->Pseudo & (PS_LAST_CHILD | PS_ONLY_CHILD)) && NextElement(n)) return FALSE;
        if ((c->Pseudo & PS_LINK) && (n->Tag != TAG_A || !WebAttr(n, "href"))) return FALSE;
        if ((c->Pseudo & PS_ROOT) && n != D->Root) return FALSE;
        if ((c->Pseudo & PS_EMPTY) && n->First) return FALSE;
        if ((c->Pseudo & PS_CHECKED) && !n->Checked) return FALSE;
        if ((c->Pseudo & PS_HOVER) && !IsWithin(D->Hover, n)) return FALSE;
        if ((c->Pseudo & PS_FOCUS) && (!D->Focus || n != D->Focus)) return FALSE;
        if ((c->Pseudo & PS_FOCUS_WITHIN) && !IsWithin(D->Focus, n)) return FALSE;
    }
    if (c->Nth && !NthMatches(c->NthA, c->NthB, NthIndex(n, c->Nth))) return FALSE;
    if (c->Not && MatchCompound(D, n, (WCOMPOUND *)c->Not)) return FALSE;
    return TRUE;
}

static BOOLEAN MatchFrom(WDOC *D, WNODE *n, WRULE *r, int idx, int Budget)
{
    if (!MatchCompound(D, n, &r->Parts[idx])) return FALSE;
    if (idx == 0) return TRUE;
    UCHAR comb = r->Parts[idx].Comb;
    WNODE *p;
    switch (comb) {
    case '>': p = n->Parent; return p && p->Type == N_ELEMENT && MatchFrom(D, p, r, idx - 1, Budget);
    case '+': p = PrevElement(n); return p && MatchFrom(D, p, r, idx - 1, Budget);
    case '~':
        for (p = PrevElement(n); p; p = PrevElement(p)) if (MatchFrom(D, p, r, idx - 1, Budget)) return TRUE;
        return FALSE;
    default:
        for (p = n->Parent; p && Budget-- > 0; p = p->Parent) if (MatchFrom(D, p, r, idx - 1, Budget)) return TRUE;
        return FALSE;
    }
}

/* ------------------------------------------------------------ values */
static LONG Vw;                                 /* the viewport, for vw units */
static BOOLEAN Modern = TRUE;                  /* WOPT_NO_MODERN clears it */

/* calc() (Milestone 30): + - * / over lengths and percentages, nested brackets; the result is a
   percentage plus pixels. Values are x256 fixed point. */
typedef struct { LONG Pct, Px; BOOLEAN Num; } CALCV;
static LONG UnitPx(LONG v, PCSTR *P, PCSTR e, LONG Em, BOOLEAN *Pct, BOOLEAN *Num)
{
    PCSTR p = *P;
    *Pct = *Num = FALSE;
    static const struct { PCSTR U; LONG Mul, Div; } units[] = {
        { "rem", 16, 1 }, { "px", 1, 1 }, { "pt", 4, 3 }, { "pc", 16, 1 }, { "in", 96, 1 }, { "cm", 9600, 254 }, { "mm", 960, 254 } };
    if (p < e && *p == '%') { *P = p + 1; *Pct = TRUE; return v; }
    for (ULONG i = 0; i < ARRAYSIZE(units); i++) {
        ULONG l = (ULONG)strlen(units[i].U);
        if ((ULONG)(e - p) >= l && !_strnicmp(p, units[i].U, l)) { *P = p + l; return v * units[i].Mul / units[i].Div; }
    }
    if (e - p >= 2 && !_strnicmp(p, "em", 2)) { *P = p + 2; return v * Em; }
    if (e - p >= 2 && (!_strnicmp(p, "ex", 2) || !_strnicmp(p, "ch", 2))) { *P = p + 2; return v * Em / 2; }
    if (e - p >= 2 && !_strnicmp(p, "vw", 2)) { *P = p + 2; return v * Vw / 100; }
    if (e - p >= 2 && !_strnicmp(p, "vh", 2)) { *P = p + 2; return v * 6; }
    *Num = TRUE;
    return v;
}
static BOOLEAN CalcSum(PCSTR *P, PCSTR e, LONG Em, CALCV *Out, int Depth);
static BOOLEAN CalcFactor(PCSTR *P, PCSTR e, LONG Em, CALCV *Out, int Depth)
{
    PCSTR p = SkipWs(*P, e);
    if (Depth > 8) return FALSE;
    if (e - p >= 5 && !_strnicmp(p, "calc(", 5)) p += 4;
    if (p < e && *p == '(') {
        p++;
        if (!CalcSum(&p, e, Em, Out, Depth + 1)) return FALSE;
        p = SkipWs(p, e);
        if (p >= e || *p != ')') return FALSE;
        *P = p + 1;
        return TRUE;
    }
    BOOLEAN ok, pct, num;
    LONG v = ParseNum(&p, e, &ok);
    if (!ok) return FALSE;
    LONG x = UnitPx(v, &p, e, Em, &pct, &num);
    Out->Pct = pct ? x : 0;
    Out->Px = pct || num ? 0 : x;
    if (num) Out->Px = x;
    Out->Num = num;
    *P = p;
    return TRUE;
}
static BOOLEAN CalcProduct(PCSTR *P, PCSTR e, LONG Em, CALCV *Out, int Depth)
{
    if (!CalcFactor(P, e, Em, Out, Depth)) return FALSE;
    for (;;) {
        PCSTR p = SkipWs(*P, e);
        if (p >= e || (*p != '*' && *p != '/')) return TRUE;
        CHAR op = *p++;
        CALCV r;
        if (!CalcFactor(&p, e, Em, &r, Depth)) return FALSE;
        if (op == '*') {
            if (r.Num) { Out->Pct = Out->Pct * r.Px / 256; Out->Px = Out->Px * r.Px / 256; }
            else if (Out->Num) { LONG k = Out->Px; *Out = r; Out->Pct = Out->Pct * k / 256; Out->Px = Out->Px * k / 256; }
            else return FALSE;
        } else {
            if (!r.Num || !r.Px) return FALSE;
            Out->Pct = Out->Pct * 256 / r.Px;
            Out->Px = Out->Px * 256 / r.Px;
        }
        *P = p;
    }
}
static BOOLEAN CalcSum(PCSTR *P, PCSTR e, LONG Em, CALCV *Out, int Depth)
{
    if (!CalcProduct(P, e, Em, Out, Depth)) return FALSE;
    for (;;) {
        PCSTR p = SkipWs(*P, e);
        if (p >= e || (*p != '+' && *p != '-')) return TRUE;
        CHAR op = *p++;
        CALCV r;
        if (!CalcProduct(&p, e, Em, &r, Depth)) return FALSE;
        LONG k = op == '-' ? -1 : 1;
        Out->Pct += k * r.Pct;
        Out->Px += k * r.Px;
        Out->Num = Out->Num && r.Num;
        *P = p;
    }
}

/* a length in pixels: em relative to Em; percentages come back as U_PCT */
static BOOLEAN ParseLen(PCSTR s, PCSTR e, LONG Em, WLEN *Out)
{
    s = SkipWs(s, e);
    Out->Px = 0;
    if (e - s >= 4 && !_strnicmp(s, "auto", 4)) { Out->U = U_AUTO; Out->V = 0; return TRUE; }
    if (e - s >= 5 && !_strnicmp(s, "calc(", 5)) {
        PCSTR p = s;
        CALCV v;
        if (CalcFactor(&p, e, Em, &v, 0)) {
            if (v.Pct) { Out->U = U_PCT; Out->V = (SHORT)CLAMP(v.Pct / 256, -1000, 1000); Out->Px = (SHORT)CLAMP(v.Px / 256, -10000, 10000); }
            else { Out->U = U_PX; Out->V = (SHORT)CLAMP(v.Px / 256, -10000, 10000); }
            return TRUE;
        }
        s += 5;                                       /* something calc can't do: the first term, as before */
        s = SkipWs(s, e);
    }
    if (e - s >= 4 && (!_strnicmp(s, "min(", 4) || !_strnicmp(s, "max(", 4))) s += 4;
    if (e - s >= 6 && !_strnicmp(s, "clamp(", 6)) {
        /* clamp(min, preferred, max): use the max */
        int commas = 0;
        PCSTR p = s + 6;
        while (p < e && commas < 2) { if (*p == ',') commas++; p++; }
        s = p;
    }
    BOOLEAN ok;
    PCSTR p = s;
    LONG v = ParseNum(&p, e, &ok);
    if (!ok) return FALSE;
    LONG px;
    if (p < e && *p == '%') { Out->U = U_PCT; Out->V = (SHORT)CLAMP(v / 256, -1000, 1000); return TRUE; }
    if (e - p >= 3 && !_strnicmp(p, "rem", 3)) px = v * 16 / 256;
    else if (e - p >= 2 && !_strnicmp(p, "em", 2)) px = v * Em / 256;
    else if (e - p >= 2 && !_strnicmp(p, "ex", 2)) px = v * Em / 512;
    else if (e - p >= 2 && !_strnicmp(p, "ch", 2)) px = v * Em / 512;
    else if (e - p >= 2 && !_strnicmp(p, "pt", 2)) px = v * 4 / 3 / 256;
    else if (e - p >= 2 && !_strnicmp(p, "pc", 2)) px = v * 16 / 256;
    else if (e - p >= 2 && !_strnicmp(p, "in", 2)) px = v * 96 / 256;
    else if (e - p >= 2 && !_strnicmp(p, "cm", 2)) px = v * 96 * 100 / 254 / 256;
    else if (e - p >= 2 && !_strnicmp(p, "mm", 2)) px = v * 96 * 10 / 254 / 256;
    else if (e - p >= 2 && !_strnicmp(p, "vw", 2)) px = v * Vw / 100 / 256;
    else if (e - p >= 2 && !_strnicmp(p, "vh", 2)) px = v * 600 / 100 / 256;
    else if (e - p >= 2 && !_strnicmp(p, "px", 2)) px = v / 256;
    else if (p == e || isspace((UCHAR)*p) || *p == ',' || *p == ')') px = v / 256;       /* unitless (0, or old pages) */
    else return FALSE;
    Out->U = U_PX;
    Out->V = (SHORT)CLAMP(px, -10000, 10000);
    return TRUE;
}

/* split a value into space-separated tokens (keeping parentheses together) */
static ULONG Tokens(PCSTR s, PCSTR e, PCSTR *Start, PCSTR *End, ULONG Max)
{
    ULONG n = 0;
    while (s < e && n < Max) {
        s = SkipWs(s, e);
        if (s >= e) break;
        PCSTR t = s;
        int depth = 0;
        while (s < e && (depth || !isspace((UCHAR)*s))) {
            if (*s == '(') depth++; else if (*s == ')') depth--;
            if (*s == ',' && !depth) break;
            s++;
        }
        if (s == t) { s++; continue; }       /* a lone comma */
        Start[n] = t; End[n] = s; n++;
    }
    return n;
}

static BOOLEAN Is(PCSTR s, PCSTR e, PCSTR Word)
{
    ULONG n = (ULONG)strlen(Word);
    s = SkipWs(s, e);
    while (e > s && isspace((UCHAR)e[-1])) e--;
    return (ULONG)(e - s) == n && !_strnicmp(s, Word, n);
}

static LONG FontSizeOf(PCSTR s, PCSTR e, LONG Parent)
{
    static const struct { PCSTR N; LONG Px; } kw[] = {
        { "xx-small", 9 }, { "x-small", 10 }, { "small", 13 }, { "medium", 16 }, { "large", 18 }, { "x-large", 24 },
        { "xx-large", 32 }, { "xxx-large", 48 },
    };
    for (ULONG i = 0; i < ARRAYSIZE(kw); i++) if (Is(s, e, kw[i].N)) return kw[i].Px;
    if (Is(s, e, "smaller")) return Parent * 5 / 6;
    if (Is(s, e, "larger")) return Parent * 6 / 5;
    WLEN l;
    if (!ParseLen(s, e, Parent, &l)) return 0;
    if (l.U == U_PCT) return Parent * l.V / 100 + l.Px;
    if (l.U == U_PX) return l.V;
    return 0;
}

/* var(--name, fallback) */
static PCSTR LookupVar(WSTYLE *St, PCSTR Name, ULONG Len)
{
    for (WVAR *v = St->Vars; v; v = v->Next) if (strlen(v->Name) == Len && !strncmp(v->Name, Name, Len)) return v->Value;
    return NULL;
}

static PCSTR Substitute(WDOC *D, WSTYLE *St, PCSTR V, int Depth)
{
    PCSTR p = strstr(V, "var(");
    if (!p || Depth > 4) return V;
    CHAR out[512];
    ULONG o = 0;
    PCSTR s = V;
    while ((p = strstr(s, "var(")) != NULL) {
        ULONG pre = (ULONG)(p - s);
        if (o + pre >= sizeof(out)) return V;
        memcpy(out + o, s, pre); o += pre;
        PCSTR a = p + 4;
        int depth = 1;
        PCSTR q = a, comma = NULL;
        while (*q && depth) { if (*q == '(') depth++; else if (*q == ')') depth--; else if (*q == ',' && depth == 1 && !comma) comma = q; if (depth) q++; }
        PCSTR ns = SkipWs(a, q), ne = comma ? comma : q;
        while (ne > ns && isspace((UCHAR)ne[-1])) ne--;
        PCSTR val = LookupVar(St, ns, (ULONG)(ne - ns));
        CHAR fb[256];
        if (!val && comma) {
            ULONG fl = MIN((ULONG)(q - comma - 1), (ULONG)sizeof(fb) - 1);
            memcpy(fb, comma + 1, fl); fb[fl] = 0;
            val = fb;
        }
        if (!val) return NULL;                    /* invalid at computed-value time: ignore the declaration */
        val = Substitute(D, St, val, Depth + 1);
        if (!val) return NULL;
        ULONG vl = (ULONG)strlen(val);
        if (o + vl >= sizeof(out)) return V;
        memcpy(out + o, val, vl); o += vl;
        s = *q ? q + 1 : q;
    }
    ULONG rest = (ULONG)strlen(s);
    if (o + rest >= sizeof(out)) return V;
    memcpy(out + o, s, rest + 1);
    o += rest;
    return WebStrDup(&D->Arena, out, o);
}

static VOID SetBorderSide(WSTYLE *St, int Side, PCSTR s, PCSTR e)
{
    PCSTR ts[6], te[6];
    ULONG n = Tokens(s, e, ts, te, 6);
    LONG w = -1;
    BOOLEAN none = FALSE;
    for (ULONG i = 0; i < n; i++) {
        BOOLEAN ok;
        ULONG c = WebParseColor(ts[i], (ULONG)(te[i] - ts[i]), &ok);
        WLEN l;
        if (Is(ts[i], te[i], "none") || Is(ts[i], te[i], "hidden")) none = TRUE;
        else if (Is(ts[i], te[i], "thin")) w = 1;
        else if (Is(ts[i], te[i], "medium")) w = 3;
        else if (Is(ts[i], te[i], "thick")) w = 5;
        else if (ok) St->BorderColor = c;
        else if (ParseLen(ts[i], te[i], St->FontSize, &l) && l.U == U_PX) w = l.V;
        else if (w < 0) w = 3;                    /* a style word (solid): medium */
    }
    if (n == 1 && Is(s, e, "0")) w = 0;
    if (none) w = 0;
    if (w >= 0) St->Border[Side] = (SHORT)MIN(w, 20);
}

static VOID SetBox(WSTYLE *St, WLEN *Box, PCSTR s, PCSTR e)
{
    PCSTR ts[4], te[4];
    ULONG n = Tokens(s, e, ts, te, 4);
    WLEN v[4];
    for (ULONG i = 0; i < n; i++) if (!ParseLen(ts[i], te[i], St->FontSize, &v[i])) return;
    if (n == 1) Box[0] = Box[1] = Box[2] = Box[3] = v[0];
    else if (n == 2) { Box[0] = Box[2] = v[0]; Box[1] = Box[3] = v[1]; }
    else if (n == 3) { Box[0] = v[0]; Box[1] = Box[3] = v[1]; Box[2] = v[2]; }
    else if (n == 4) { Box[0] = v[0]; Box[1] = v[1]; Box[2] = v[2]; Box[3] = v[3]; }
}

static VOID SetFamily(WSTYLE *St, PCSTR s, PCSTR e)
{
    /* the first family we recognise wins */
    for (PCSTR p = s; p < e;) {
        PCSTR q = p;
        while (q < e && *q != ',') q++;
        PCSTR a = SkipWs(p, q), b = q;
        while (b > a && (isspace((UCHAR)b[-1]) || b[-1] == '"' || b[-1] == '\'')) b--;
        while (a < b && (*a == '"' || *a == '\'')) a++;
        ULONG n = (ULONG)(b - a);
        CHAR f[40];
        n = MIN(n, (ULONG)sizeof(f) - 1);
        for (ULONG i = 0; i < n; i++) f[i] = (CHAR)tolower((UCHAR)a[i]);
        f[n] = 0;
        if (strstr(f, "mono") || strstr(f, "courier") || strstr(f, "consol") || strstr(f, "menlo") || strstr(f, "code")) { St->Family = FF_MONO; return; }
        if (!strcmp(f, "serif") || strstr(f, "times") || strstr(f, "georgia") || strstr(f, "garamond") || strstr(f, "palatino") ||
            strstr(f, "cambria") || strstr(f, "book") || strstr(f, "linux libertine") || strstr(f, "merriweather")) { St->Family = FF_SERIF; return; }
        if (strstr(f, "sans") || strstr(f, "arial") || strstr(f, "helvetica") || strstr(f, "verdana") || strstr(f, "tahoma") ||
            strstr(f, "segoe") || strstr(f, "roboto") || strstr(f, "system-ui") || strstr(f, "apple") || strstr(f, "inter") ||
            strstr(f, "lato") || strstr(f, "ubuntu") || strstr(f, "trebuchet") || strstr(f, "geneva") || strstr(f, "noto") ||
            strstr(f, "open") || strstr(f, "gill") || strstr(f, "lucida") || strstr(f, "calibri")) { St->Family = FF_SANS; return; }
        p = q + 1;
    }
}

static BOOLEAN BoldWord(PCSTR s, PCSTR e, BOOLEAN Parent, BOOLEAN *Out)
{
    if (Is(s, e, "bold") || Is(s, e, "bolder")) { *Out = TRUE; return TRUE; }
    if (Is(s, e, "normal") || Is(s, e, "lighter")) { *Out = FALSE; return TRUE; }
    PCSTR p = SkipWs(s, e);
    if (p < e && isdigit((UCHAR)*p)) {
        LONG w = 0;
        while (p < e && isdigit((UCHAR)*p)) w = w * 10 + (*p++ - '0');
        *Out = w >= 600;
        return TRUE;
    }
    UNREFERENCED_PARAMETER(Parent);
    return FALSE;
}

static BOOLEAN AllDigits(PCSTR s, PCSTR e) { for (; s < e; s++) if (!isdigit((UCHAR)*s)) return FALSE; return TRUE; }

/* ------------------------------------------------------------ flex, grid and positioning */
static UCHAR JustifyOf(PCSTR s, PCSTR e)
{
    if (Is(s, e, "flex-end") || Is(s, e, "end") || Is(s, e, "right")) return JC_END;
    if (Is(s, e, "center")) return JC_CENTER;
    if (Is(s, e, "space-between")) return JC_BETWEEN;
    if (Is(s, e, "space-around")) return JC_AROUND;
    if (Is(s, e, "space-evenly")) return JC_EVENLY;
    return JC_START;
}

static UCHAR AlignOf(PCSTR s, PCSTR e)
{
    if (Is(s, e, "flex-start") || Is(s, e, "start") || Is(s, e, "self-start")) return AI_START;
    if (Is(s, e, "flex-end") || Is(s, e, "end") || Is(s, e, "self-end")) return AI_END;
    if (Is(s, e, "center")) return AI_CENTER;
    if (Is(s, e, "baseline") || Is(s, e, "first baseline") || Is(s, e, "last baseline")) return AI_BASELINE;
    return AI_STRETCH;                                   /* stretch, normal */
}

static BOOLEAN NumberOf(PCSTR s, PCSTR e, LONG *V)  /* a plain number, x100 */
{
    BOOLEAN ok;
    s = SkipWs(s, e);
    LONG v = ParseNum(&s, e, &ok);
    if (!ok || SkipWs(s, e) != e) return FALSE;
    *V = v * 100 / 256;
    return TRUE;
}

/* one grid track: 200px, 1fr, 25%, auto, min-content, minmax(200px, 1fr) */
static BOOLEAN TrackOf(WSTYLE *St, PCSTR s, PCSTR e, WLEN *T)
{
    s = SkipWs(s, e);
    while (e > s && isspace((UCHAR)e[-1])) e--;
    if (e - s > 2 && !_strnicmp(e - 2, "fr", 2)) {
        BOOLEAN ok;
        PCSTR q = s;
        LONG v = ParseNum(&q, e, &ok);
        if (!ok) return FALSE;
        T->U = U_FR; T->V = (SHORT)CLAMP(v * 100 / 256, 1, 10000);
        return TRUE;
    }
    if (e - s > 7 && !_strnicmp(s, "minmax(", 7)) {
        PCSTR a = s + 7, c = a;
        while (c < e && *c != ',') c++;
        WLEN lo;
        if (c >= e) return FALSE;
        if (!ParseLen(a, c, St->FontSize, &lo) || lo.U != U_PX) lo.V = 0;
        PCSTR b = SkipWs(c + 1, e);
        if (b < e && strstr(b, "fr")) { T->U = U_MINMAX; T->V = lo.V; return TRUE; }
        return ParseLen(b, e - 1, St->FontSize, T);       /* minmax(a, 300px): the larger one */
    }
    if (Is(s, e, "auto") || Is(s, e, "min-content") || Is(s, e, "max-content") || (e - s > 12 && !_strnicmp(s, "fit-content(", 12))) {
        T->U = U_AUTO; T->V = 0;
        return TRUE;
    }
    return ParseLen(s, e, St->FontSize, T) && T->U != U_AUTO;
}

static VOID GridColumns(WSTYLE *St, PCSTR s, PCSTR e)
{
    St->TrackCount = 0;
    St->AutoFill = FALSE;
    if (Is(s, e, "none")) return;
    PCSTR ts[WGRID_TRACKS], te[WGRID_TRACKS];
    ULONG n = Tokens(s, e, ts, te, WGRID_TRACKS);
    for (ULONG i = 0; i < n && St->TrackCount < WGRID_TRACKS; i++) {
        if (*ts[i] == '[') continue;                                     /* [line names] */
        if (te[i] - ts[i] > 7 && !_strnicmp(ts[i], "repeat(", 7)) {
            PCSTR a = ts[i] + 7, c = a, end = te[i] - 1;
            while (c < end && *c != ',') c++;
            if (c >= end) continue;
            PCSTR is[8], ie[8];
            ULONG k = Tokens(c + 1, end, is, ie, 8);
            if (Is(a, c, "auto-fill") || Is(a, c, "auto-fit")) {
                if (k && TrackOf(St, is[0], ie[0], &St->Track[0])) { St->TrackCount = 1; St->AutoFill = TRUE; }
                return;
            }
            LONG times;
            if (!NumberOf(a, c, &times)) continue;
            times /= 100;
            for (LONG t = 0; t < CLAMP(times, 1, WGRID_TRACKS); t++)
                for (ULONG j = 0; j < k && St->TrackCount < WGRID_TRACKS; j++)
                    if (*is[j] != '[' && TrackOf(St, is[j], ie[j], &St->Track[St->TrackCount])) St->TrackCount++;
            continue;
        }
        if (TrackOf(St, ts[i], te[i], &St->Track[St->TrackCount])) St->TrackCount++;
    }
}

/* grid-column: 2 / span 3, 1 / -1, span 2 */
static VOID GridLine(PCSTR s, PCSTR e, SHORT *Line, SHORT *Span)
{
    s = SkipWs(s, e);
    LONG v;
    if (e - s > 5 && !_strnicmp(s, "span ", 5)) { if (NumberOf(s + 5, e, &v)) *Span = (SHORT)CLAMP(v / 100, 1, WGRID_TRACKS); return; }
    if (NumberOf(s, e, &v)) *Line = (SHORT)CLAMP(v / 100, -WGRID_TRACKS - 1, WGRID_TRACKS + 1);
}

static VOID GridColumn(WSTYLE *St, PCSTR s, PCSTR e)
{
    PCSTR slash = s;
    while (slash < e && *slash != '/') slash++;
    St->ColStart = St->ColEnd = 0;
    St->ColSpan = 0;
    GridLine(s, slash, &St->ColStart, &St->ColSpan);
    if (slash < e) {
        SHORT span2 = 0;
        GridLine(slash + 1, e, &St->ColEnd, &span2);
        if (span2) St->ColSpan = span2;
    }
}

static VOID Gap(WSTYLE *St, PCSTR s, PCSTR e, BOOLEAN Row, BOOLEAN Col)
{
    PCSTR ts[2], te[2];
    ULONG n = Tokens(s, e, ts, te, 2);
    WLEN a, b;
    if (!n || !ParseLen(ts[0], te[0], St->FontSize, &a) || a.U != U_PX) return;
    b = a;
    if (n > 1 && (!ParseLen(ts[1], te[1], St->FontSize, &b) || b.U != U_PX)) b = a;
    if (Row) St->RowGap = (SHORT)CLAMP(a.V, 0, 400);
    if (Col) St->ColGap = (SHORT)CLAMP(Row && n > 1 ? b.V : a.V, 0, 400);
}

static VOID ApplyBox(WSTYLE *St, UCHAR p, PCSTR s, PCSTR e, PCSTR val)
{
    WLEN l;
    LONG v;
    switch (p) {
    case P_FLEX_DIRECTION:
        St->FlexDir = Is(s, e, "row-reverse") ? 1 : Is(s, e, "column") ? 2 : Is(s, e, "column-reverse") ? 3 : 0;
        break;
    case P_FLEX_WRAP: St->FlexWrap = Is(s, e, "wrap") || Is(s, e, "wrap-reverse"); break;
    case P_FLEX_FLOW: {
        PCSTR ts[2], te[2];
        ULONG n = Tokens(s, e, ts, te, 2);
        for (ULONG i = 0; i < n; i++) {
            if (Is(ts[i], te[i], "wrap") || Is(ts[i], te[i], "wrap-reverse")) St->FlexWrap = TRUE;
            else if (Is(ts[i], te[i], "nowrap")) St->FlexWrap = FALSE;
            else ApplyBox(St, P_FLEX_DIRECTION, ts[i], te[i], val);
        }
        break;
    }
    case P_JUSTIFY_CONTENT: St->Justify = JustifyOf(s, e); break;
    case P_ALIGN_ITEMS: St->AlignItems = AlignOf(s, e); break;
    case P_PLACE_ITEMS: { PCSTR ts[1], te[1]; if (Tokens(s, e, ts, te, 1)) St->AlignItems = AlignOf(ts[0], te[0]); break; }
    case P_ALIGN_SELF: St->AlignSelf = Is(s, e, "auto") ? 0 : (UCHAR)(AlignOf(s, e) + 1); break;
    case P_FLEX_GROW: if (NumberOf(s, e, &v)) St->Grow = (SHORT)CLAMP(v, 0, 30000); break;
    case P_FLEX_SHRINK: if (NumberOf(s, e, &v)) St->Shrink = (SHORT)CLAMP(v, 0, 30000); break;
    case P_FLEX_BASIS: if (Is(s, e, "content")) St->Basis.U = U_AUTO; else if (ParseLen(s, e, St->FontSize, &l)) St->Basis = l; break;
    case P_ORDER: if (NumberOf(s, e, &v)) St->Order = (SHORT)CLAMP(v / 100, -1000, 1000); break;
    case P_FLEX: {
        if (Is(s, e, "none")) { St->Grow = 0; St->Shrink = 0; St->Basis.U = U_AUTO; break; }
        if (Is(s, e, "auto")) { St->Grow = 100; St->Shrink = 100; St->Basis.U = U_AUTO; break; }
        PCSTR ts[3], te[3];
        ULONG n = Tokens(s, e, ts, te, 3), nums = 0;
        BOOLEAN basis = FALSE;
        for (ULONG i = 0; i < n; i++) {
            if (NumberOf(ts[i], te[i], &v) && nums < 2) {
                if (nums++ == 0) St->Grow = (SHORT)CLAMP(v, 0, 30000); else St->Shrink = (SHORT)CLAMP(v, 0, 30000);
            } else if (ParseLen(ts[i], te[i], St->FontSize, &l)) { St->Basis = l; basis = TRUE; }
        }
        if (nums == 1) St->Shrink = 100;
        if (nums && !basis) { St->Basis.U = U_PX; St->Basis.V = 0; }    /* flex: 1 = 1 1 0% */
        if (!nums && basis) { St->Grow = 100; St->Shrink = 100; }
        break;
    }
    case P_GAP: case P_GRID_GAP: Gap(St, s, e, TRUE, TRUE); break;
    case P_ROW_GAP: case P_GRID_ROW_GAP: Gap(St, s, e, TRUE, FALSE); break;
    case P_COLUMN_GAP: case P_GRID_COLUMN_GAP: Gap(St, s, e, FALSE, TRUE); break;
    case P_GRID_TEMPLATE_COLUMNS: GridColumns(St, s, e); break;
    case P_GRID_COLUMN: GridColumn(St, s, e); break;
    case P_GRID_COLUMN_START: { SHORT sp = 0; GridLine(s, e, &St->ColStart, &sp); if (sp) St->ColSpan = sp; break; }
    case P_GRID_COLUMN_END: { SHORT sp = 0; GridLine(s, e, &St->ColEnd, &sp); if (sp) St->ColSpan = sp; break; }
    case P_TOP: case P_RIGHT: case P_BOTTOM: case P_LEFT:
        if (ParseLen(s, e, St->FontSize, &l)) St->Inset[p - P_TOP] = l;
        break;
    case P_INSET: SetBox(St, St->Inset, s, e); break;
    case P_MAX_HEIGHT: if (Is(s, e, "none")) St->MaxHeight.U = U_AUTO; else if (ParseLen(s, e, St->FontSize, &l)) St->MaxHeight = l; break;
    case P_MIN_HEIGHT: if (ParseLen(s, e, St->FontSize, &l)) St->MinHeight = l; break;
    case P_BOX_SIZING: St->BorderBox = Is(s, e, "border-box"); break;
    case P_BORDER_RADIUS: {
        PCSTR ts[1], te[1];
        if (Tokens(s, e, ts, te, 1) && ParseLen(ts[0], te[0], St->FontSize, &l))
            St->Radius = (UCHAR)(l.U == U_PX ? CLAMP(l.V, 0, 255) : l.U == U_PCT && l.V >= 50 ? 255 : 0);
        break;
    }
    case P_BOX_SHADOW: {
        /* the first shadow (Milestone 30): x y [blur [spread]] colour; inset ones aren't drawn */
        St->Shadow = 0;
        if (Is(s, e, "none")) break;
        PCSTR ts[8], te[8];
        ULONG n = Tokens(s, e, ts, te, 8), lens = 0;
        LONG v[3] = { 0, 0, 0 };
        ULONG col = 0x40000000, c;
        BOOLEAN ok;
        for (ULONG i = 0; i < n; i++) {
            if (Is(ts[i], te[i], "inset")) { lens = 99; break; }
            WLEN wl;
            if (lens < 3 && ParseLen(ts[i], te[i], St->FontSize, &wl) && wl.U == U_PX) { v[lens++] = wl.V; continue; }
            c = WebParseColor(ts[i], (ULONG)(te[i] - ts[i]), &ok);
            if (ok) col = c;
        }
        if (lens >= 2 && lens < 99 && GetA(col)) {
            St->Shadow = col;
            St->ShadowX = (CHAR)CLAMP(v[0], -60, 60);
            St->ShadowY = (CHAR)CLAMP(v[1], -60, 60);
            St->ShadowBlur = (UCHAR)CLAMP(v[2], 0, 60);
        }
        break;
    }
    case P_TRANSFORM: {
        St->TransX = St->TransY = 0;
        St->TransXPct = St->TransYPct = FALSE;
        PCSTR t = strstr(val, "translate");
        if (!t) break;
        PCSTR a = t + 9;
        UCHAR axis = 0;                                    /* 0 both, 1 X, 2 Y */
        if (*a == 'X' || *a == 'x') { axis = 1; a++; } else if (*a == 'Y' || *a == 'y') { axis = 2; a++; }
        if (*a == '3' && a[1] == 'd') a += 2;
        if (*a != '(') break;
        a++;
        PCSTR c = a;
        while (*c && *c != ',' && *c != ')') c++;
        WLEN x = { 0, U_PX }, y = { 0, U_PX };
        if (!ParseLen(a, c, St->FontSize, axis == 2 ? &y : &x)) break;
        if (axis == 0 && *c == ',') {
            PCSTR d = c + 1, f = d;
            while (*f && *f != ',' && *f != ')') f++;
            ParseLen(d, f, St->FontSize, &y);
        }
        St->TransX = x.U == U_AUTO ? 0 : x.V; St->TransXPct = x.U == U_PCT;
        St->TransY = y.U == U_AUTO ? 0 : y.V; St->TransYPct = y.U == U_PCT;
        break;
    }
    }
}

/* apply one declaration */
/*
 * linear-gradient(), radial-gradient() and their repeating- and -webkit- forms (Milestone 31): any number
 * of colour stops with positions in % or px, a direction as an angle or "to <side> [<side>]", and for
 * radial ones "circle" or an ellipse.
 */
static BOOLEAN Gradient(WDOC *D, WSTYLE *St, PCSTR s, PCSTR e)
{
    BOOLEAN rep = FALSE, webkit = FALSE;
    if (e - s > 10 && !_strnicmp(s, "repeating-", 10)) { rep = TRUE; s += 10; }
    if (e - s > 8 && !_strnicmp(s, "-webkit-", 8)) { webkit = TRUE; s += 8; }
    else if (e - s > 5 && !_strnicmp(s, "-moz-", 5)) { webkit = TRUE; s += 5; }
    UCHAR radial;
    if (e - s > 16 && !_strnicmp(s, "linear-gradient(", 16)) { radial = 0; s += 16; }
    else if (e - s > 16 && !_strnicmp(s, "radial-gradient(", 16)) { radial = 1; s += 16; }
    else return FALSE;
    if (e > s && e[-1] == ')') e--;
    GDI_GRADIENT g;
    memset(&g, 0, sizeof(g));
    g.Radial = radial;
    g.Repeat = rep;
    g.Angle = 180;
    /* split on the top-level commas */
    PCSTR seg = s;
    BOOLEAN firstSeg = TRUE;
    while (seg <= e) {
        PCSTR q = seg;
        int depth = 0;
        while (q < e && (depth || *q != ',')) { if (*q == '(') depth++; else if (*q == ')') depth--; q++; }
        PCSTR ts[6], te[6];
        ULONG n = Tokens(seg, q, ts, te, 6);
        BOOLEAN ok;
        ULONG col = n ? WebParseColor(ts[0], (ULONG)(te[0] - ts[0]), &ok) : 0;
        if (n && !ok && n >= 2) {                     /* "50% red" (old order) */
            ULONG c2 = WebParseColor(ts[n - 1], (ULONG)(te[n - 1] - ts[n - 1]), &ok);
            if (ok) {
                PCSTR t0 = ts[0], t1 = te[0];
                ts[0] = ts[n - 1]; te[0] = te[n - 1]; ts[n - 1] = t0; te[n - 1] = t1;
                col = c2;
            }
        }
        if (n && ok) {
            /* a colour stop, with up to two positions (the second makes a hard stop) */
            for (ULONG k = 0; k < (n > 1 ? n - 1 : 1) && g.Count < GDI_GRAD_STOPS; k++) {
                g.Color[g.Count] = col;
                g.Pos[g.Count] = -1;
                if (n > 1) {
                    PCSTR p = ts[k + 1];
                    LONG v = ParseNum(&p, te[k + 1], &ok);
                    if (ok) {
                        if (p < te[k + 1] && *p == '%') g.Pos[g.Count] = (SHORT)CLAMP(v * 10 / 256, -4000, 4000);
                        else {
                            WLEN l;
                            if (ParseLen(ts[k + 1], te[k + 1], St->FontSize, &l) && l.U == U_PX) {
                                g.Pos[g.Count] = (SHORT)CLAMP(l.V, 0, 30000);
                                g.PosPx |= (USHORT)(1u << g.Count);
                            }
                        }
                    }
                }
                g.Count++;
            }
        } else if (n && firstSeg) {
            /* the direction or shape */
            LONG dx = 0, dy = 0;
            BOOLEAN to = FALSE, any = FALSE;
            for (ULONG k = 0; k < n; k++) {
                if (Is(ts[k], te[k], "to")) to = TRUE;
                else if (Is(ts[k], te[k], "right")) { dx = 1; any = TRUE; }
                else if (Is(ts[k], te[k], "left")) { dx = -1; any = TRUE; }
                else if (Is(ts[k], te[k], "top")) { dy = -1; any = TRUE; }
                else if (Is(ts[k], te[k], "bottom")) { dy = 1; any = TRUE; }
                else if (Is(ts[k], te[k], "circle")) g.Radial = 2;
                else {
                    PCSTR p = ts[k];
                    LONG v = ParseNum(&p, te[k], &ok);
                    if (ok && te[k] - p >= 3 && !_strnicmp(p, "deg", 3)) g.Angle = (SHORT)((v / 256) % 360);
                    else if (ok && te[k] - p >= 4 && !_strnicmp(p, "turn", 4)) g.Angle = (SHORT)((v * 360 / 256) % 360);
                    else if (ok && te[k] - p >= 3 && !_strnicmp(p, "rad", 3)) g.Angle = (SHORT)((v * 57 / 256) % 360);
                }
            }
            if (any) {
                /* the old -webkit- syntax names where it starts, not where it goes */
                if (webkit && !to) { dx = -dx; dy = -dy; }
                g.Angle = (SHORT)(dx == 0 ? (dy < 0 ? 0 : 180)
                        : dy == 0 ? (dx > 0 ? 90 : 270)
                        : dx > 0 ? (dy < 0 ? 45 : 135) : (dy < 0 ? 315 : 225));
            } else if (webkit && !radial) {
                g.Angle = (SHORT)(90 - g.Angle);        /* -webkit- angles: 0deg pointed right */
            }
        }
        firstSeg = FALSE;
        seg = q + 1;
    }
    if (!g.Count) return FALSE;
    while (g.Angle < 0) g.Angle += 360;
    GDI_GRADIENT *out = WebAlloc(&D->Arena, sizeof(GDI_GRADIENT));
    if (!out) return FALSE;
    *out = g;
    St->Grad = g.Count >= 2 ? out : NULL;
    if (g.Count == 1) St->Background = g.Color[0];
    return TRUE;
}

static VOID Apply(WDOC *D, WNODE *N, WSTYLE *St, WSTYLE *Parent, WDECL *Dc, int Pass)
{
    UCHAR p = Dc->Prop;
    BOOLEAN early = p == P_FONT_SIZE || p == P_FONT || p == P_CUSTOM;
    if ((Pass == 0) != early) return;
    if (p == P_CUSTOM) {
        WVAR *v = WebAlloc(&D->Arena, sizeof(WVAR));
        if (!v) return;
        v->Name = Dc->Name;
        v->Value = Dc->Value;
        v->Next = St->Vars;
        St->Vars = v;
        return;
    }
    PCSTR val = Dc->Value;
    if (strstr(val, "var(")) { val = Substitute(D, St, val, 0); if (!val) return; }
    PCSTR s = val, e = val + strlen(val);
    if (Is(s, e, "inherit") && Parent) {
        switch (p) {
        case P_COLOR: St->Color = Parent->Color; break;
        case P_FONT_SIZE: St->FontSize = Parent->FontSize; break;
        case P_BACKGROUND: case P_BACKGROUND_COLOR: St->Background = Parent->Background; break;
        case P_TEXT_ALIGN: St->TextAlign = Parent->TextAlign; break;
        }
        return;
    }
    if (Is(s, e, "initial") || Is(s, e, "unset") || Is(s, e, "revert")) return;
    BOOLEAN ok;
    ULONG c;
    WLEN l;
    switch (p) {
    case P_DISPLAY:
        if (Is(s, e, "none")) St->Display = D_NONE;
        else if (Is(s, e, "inline")) St->Display = D_INLINE;
        else if (Is(s, e, "inline-block") || Is(s, e, "inline-flex") || Is(s, e, "inline-grid") || Is(s, e, "inline-table")) St->Display = D_INLINE_BLOCK;
        else if (Is(s, e, "flex") || Is(s, e, "-webkit-box") || Is(s, e, "-ms-flexbox") || Is(s, e, "-webkit-flex")) St->Display = D_BLOCK;
        else if (Is(s, e, "grid") || Is(s, e, "-ms-grid")) St->Display = D_BLOCK;
        else if (Is(s, e, "list-item")) St->Display = D_LIST_ITEM;
        else if (Is(s, e, "table")) St->Display = D_TABLE;
        else if (Is(s, e, "table-row")) St->Display = D_ROW;
        else if (Is(s, e, "table-cell")) St->Display = D_CELL;
        else if (Is(s, e, "table-row-group") || Is(s, e, "table-header-group") || Is(s, e, "table-footer-group")) St->Display = D_ROW_GROUP;
        else if (Is(s, e, "table-caption")) St->Display = D_CAPTION;
        else if (Is(s, e, "contents")) St->Display = N->Tag == TAG_UNKNOWN || N->Tag == TAG_SPAN ? D_INLINE : D_BLOCK;
        else St->Display = D_BLOCK;               /* block, flow-root ... */
        St->Inner = Is(s, e, "flex") || Is(s, e, "inline-flex") || Is(s, e, "-webkit-box") || Is(s, e, "-ms-flexbox") ||
                    Is(s, e, "-webkit-flex") ? IN_FLEX : Is(s, e, "grid") || Is(s, e, "inline-grid") || Is(s, e, "-ms-grid") ? IN_GRID : IN_FLOW;
        if (!Modern) St->Inner = IN_FLOW;        /* Thundershock Options: modern web standards off */
        break;
    case P_POSITION:
        St->Position = Is(s, e, "relative") ? POS_RELATIVE : Is(s, e, "absolute") ? POS_ABSOLUTE : Is(s, e, "fixed") ? POS_FIXED :
                       Is(s, e, "sticky") || Is(s, e, "-webkit-sticky") ? POS_STICKY : POS_STATIC;
        if (!Modern && (St->Position == POS_STICKY || St->Position == POS_FIXED)) St->Position = POS_STATIC;
        break;
    case P_CLIP_PATH:
        if (strstr(val, "inset(50%") || strstr(val, "inset(100%") || strstr(val, "circle(0")) St->Hidden = 2;
        break;
    default:
        ApplyBox(St, p, s, e, val);
        break;
    case P_CLIP:
        if (strstr(val, "rect(0") || strstr(val, "rect(1px")) St->Hidden = 2;
        break;
    case P_OPACITY:
        if (Is(s, e, "0")) St->Hidden = 1;
        break;
    case P_VISIBILITY:
        St->Hidden = Is(s, e, "hidden") || Is(s, e, "collapse") ? 1 : 0;
        break;
    case P_COLOR:
        if (Is(s, e, "currentcolor")) break;
        c = WebParseColor(s, (ULONG)(e - s), &ok);
        if (ok && GetA(c)) St->Color = c | 0xFF000000u;
        break;
    case P_BACKGROUND: case P_BACKGROUND_COLOR: case P_BACKGROUND_IMAGE: {
        if (Is(s, e, "none")) { if (p != P_BACKGROUND_IMAGE) St->Background = 0; St->Grad = NULL; break; }
        PCSTR ts[8], te[8];
        ULONG n = Tokens(s, e, ts, te, 8);
        BOOLEAN grad = FALSE;
        if (p == P_BACKGROUND) St->Grad = NULL;
        for (ULONG i = 0; i < n; i++) {
            if (!_strnicmp(ts[i], "url(", 4)) continue;
            if (!grad && Gradient(D, St, ts[i], te[i])) { grad = TRUE; continue; }
            c = WebParseColor(ts[i], (ULONG)(te[i] - ts[i]), &ok);
            if (ok) St->Background = c;
        }
        break;
    }
    case P_FONT_SIZE: {
        LONG fs = FontSizeOf(s, e, Parent ? Parent->FontSize : 16);
        if (fs > 0) St->FontSize = (SHORT)CLAMP(fs, 6, 72);
        break;
    }
    case P_FONT: {
        PCSTR ts[10], te[10];
        ULONG n = Tokens(s, e, ts, te, 10);
        for (ULONG i = 0; i < n; i++) {
            BOOLEAN b;
            if (Is(ts[i], te[i], "italic") || Is(ts[i], te[i], "oblique")) St->Italic = TRUE;
            else if ((!isdigit((UCHAR)*ts[i]) || AllDigits(ts[i], te[i])) && BoldWord(ts[i], te[i], St->Bold, &b)) St->Bold = b;
            else if (Is(ts[i], te[i], "small-caps")) { }
            else {
                /* size[/line-height] then the families */
                PCSTR slash = ts[i];
                while (slash < te[i] && *slash != '/') slash++;
                LONG fs = FontSizeOf(ts[i], slash, Parent ? Parent->FontSize : 16);
                if (fs > 0) {
                    St->FontSize = (SHORT)CLAMP(fs, 6, 72);
                    if (slash < te[i]) {
                        BOOLEAN okn;
                        PCSTR q = slash + 1;
                        LONG v = ParseNum(&q, te[i], &okn);
                        if (okn) St->LineHeight = (SHORT)(q == te[i] ? v * St->FontSize / 256 : (ParseLen(slash + 1, te[i], St->FontSize, &l) && l.U == U_PX ? l.V : 0));
                    }
                    if (i + 1 < n) SetFamily(St, ts[i + 1], e);
                    break;
                }
            }
        }
        break;
    }
    case P_FONT_WEIGHT: { BOOLEAN b; if (BoldWord(s, e, St->Bold, &b)) St->Bold = b; break; }
    case P_FONT_STYLE: St->Italic = Is(s, e, "italic") || Is(s, e, "oblique"); break;
    case P_FONT_FAMILY: SetFamily(St, s, e); break;
    case P_TEXT_ALIGN:
        if (Is(s, e, "center") || Is(s, e, "-webkit-center") || Is(s, e, "-moz-center")) St->TextAlign = TA_CENTER;
        else if (Is(s, e, "right") || Is(s, e, "end")) St->TextAlign = TA_RIGHT;
        else St->TextAlign = TA_LEFT;
        break;
    case P_TEXT_DECORATION:
        St->Underline = strstr(val, "underline") != NULL;
        St->Strike = strstr(val, "line-through") != NULL;
        break;
    case P_WHITE_SPACE:
        if (Is(s, e, "pre")) St->WhiteSpace = WS_PRE;
        else if (Is(s, e, "nowrap")) St->WhiteSpace = WS_NOWRAP;
        else if (Is(s, e, "pre-wrap") || Is(s, e, "pre-line") || Is(s, e, "break-spaces")) St->WhiteSpace = WS_PRE_WRAP;
        else St->WhiteSpace = WS_NORMAL;
        break;
    case P_MARGIN: SetBox(St, St->Margin, s, e); break;
    case P_PADDING: SetBox(St, St->Padding, s, e); break;
    case P_MARGIN_TOP: case P_MARGIN_RIGHT: case P_MARGIN_BOTTOM: case P_MARGIN_LEFT:
        if (ParseLen(s, e, St->FontSize, &l)) St->Margin[p - P_MARGIN_TOP] = l;
        break;
    case P_PADDING_TOP: case P_PADDING_RIGHT: case P_PADDING_BOTTOM: case P_PADDING_LEFT:
        if (ParseLen(s, e, St->FontSize, &l) && l.U != U_AUTO) St->Padding[p - P_PADDING_TOP] = l;
        break;
    case P_MARGIN_INLINE: case P_PADDING_INLINE: case P_MARGIN_BLOCK: case P_PADDING_BLOCK: {
        WLEN box[4] = { 0 };
        WLEN *t = p == P_MARGIN_INLINE || p == P_MARGIN_BLOCK ? St->Margin : St->Padding;
        PCSTR ts[2], te[2];
        ULONG n = Tokens(s, e, ts, te, 2);
        if (!n || !ParseLen(ts[0], te[0], St->FontSize, &box[0])) break;
        box[1] = box[0];
        if (n > 1) ParseLen(ts[1], te[1], St->FontSize, &box[1]);
        if (p == P_MARGIN_INLINE || p == P_PADDING_INLINE) { t[3] = box[0]; t[1] = box[1]; }
        else { t[0] = box[0]; t[2] = box[1]; }
        break;
    }
    case P_BORDER: for (int i = 0; i < 4; i++) SetBorderSide(St, i, s, e); break;
    case P_BORDER_TOP: case P_BORDER_RIGHT: case P_BORDER_BOTTOM: case P_BORDER_LEFT:
        SetBorderSide(St, p - P_BORDER_TOP, s, e);
        break;
    case P_BORDER_WIDTH: {
        WLEN box[4] = { 0 };
        SetBox(St, box, s, e);
        for (int i = 0; i < 4; i++) if (box[i].U == U_PX) St->Border[i] = (SHORT)MIN(box[i].V, 20);
        break;
    }
    case P_BORDER_STYLE:
        if (Is(s, e, "none") || Is(s, e, "hidden")) for (int i = 0; i < 4; i++) St->Border[i] = 0;
        break;
    case P_BORDER_COLOR: {
        PCSTR ts[1], te[1];
        if (Tokens(s, e, ts, te, 1)) { c = WebParseColor(ts[0], (ULONG)(te[0] - ts[0]), &ok); if (ok) St->BorderColor = c; }
        break;
    }
    case P_WIDTH: if (ParseLen(s, e, St->FontSize, &l)) St->Width = l; break;
    case P_MAX_WIDTH: if (Is(s, e, "none")) St->MaxWidth.U = U_AUTO; else if (ParseLen(s, e, St->FontSize, &l)) St->MaxWidth = l; break;
    case P_MIN_WIDTH: if (ParseLen(s, e, St->FontSize, &l)) St->MinWidth = l; break;
    case P_HEIGHT: if (ParseLen(s, e, St->FontSize, &l)) St->Height = l; break;
    case P_FLOAT: St->Float = Is(s, e, "left") ? 1 : Is(s, e, "right") ? 2 : 0; break;
    case P_LIST_STYLE: case P_LIST_STYLE_TYPE:
        if (strstr(val, "none")) St->ListStyle = LS_NONE;
        else if (strstr(val, "decimal")) St->ListStyle = LS_DECIMAL;
        else if (strstr(val, "circle")) St->ListStyle = LS_CIRCLE;
        else if (strstr(val, "square")) St->ListStyle = LS_SQUARE;
        else if (strstr(val, "disc")) St->ListStyle = LS_DISC;
        else if (strstr(val, "alpha") || strstr(val, "latin")) St->ListStyle = LS_ALPHA;
        else if (strstr(val, "roman")) St->ListStyle = LS_ROMAN;
        break;
    case P_VERTICAL_ALIGN:
        St->VAlign = Is(s, e, "middle") ? VA_MIDDLE : Is(s, e, "bottom") || Is(s, e, "text-bottom") ? VA_BOTTOM :
                     Is(s, e, "top") || Is(s, e, "text-top") ? VA_TOP : Is(s, e, "baseline") ? VA_BASELINE : St->VAlign;
        break;
    case P_CLEAR:
        St->Clear = Is(s, e, "left") ? 1 : Is(s, e, "right") ? 2 : Is(s, e, "both") ? 3 : 0;
        break;
    case P_BORDER_COLLAPSE:
        St->Collapse = Is(s, e, "collapse");
        break;
    case P_OVERFLOW:
        St->Overflow = !Is(s, e, "visible");
        break;
    case P_LINE_HEIGHT:
        if (Is(s, e, "normal")) St->LineHeight = 0;
        else {
            PCSTR q = SkipWs(s, e);
            BOOLEAN okn;
            LONG v = ParseNum(&q, e, &okn);
            if (!okn) break;
            if (SkipWs(q, e) == e) St->LineHeight = (SHORT)CLAMP(v * St->FontSize / 256, 0, 200);
            else if (ParseLen(s, e, St->FontSize, &l)) St->LineHeight = (SHORT)(l.U == U_PCT ? St->FontSize * l.V / 100 : l.U == U_PX ? l.V : 0);
        }
        break;
    case P_TEXT_TRANSFORM:
        St->Transform = Is(s, e, "uppercase") ? 1 : Is(s, e, "lowercase") ? 2 : Is(s, e, "capitalize") ? 3 : 0;
        break;
    }
}

/* ------------------------------------------------------------ presentational attributes */
static VOID AttrLen(PCSTR v, WLEN *Out)
{
    if (!v) return;
    LONG n = 0;
    PCSTR p = v;
    while (*p == ' ') p++;
    if (!isdigit((UCHAR)*p)) return;
    while (isdigit((UCHAR)*p)) n = n * 10 + (*p++ - '0');
    if (*p == '%') { Out->U = U_PCT; Out->V = (SHORT)MIN(n, 100); }
    else { Out->U = U_PX; Out->V = (SHORT)MIN(n, 4000); }
}

static VOID Presentational(WNODE *N, WSTYLE *St)
{
    PCSTR v;
    BOOLEAN ok;
    ULONG c;
    if ((v = WebAttr(N, "bgcolor")) && (c = WebParseColor(v, (ULONG)strlen(v), &ok), ok)) St->Background = c;
    if (N->Tag == TAG_FONT) {
        if ((v = WebAttr(N, "color")) && (c = WebParseColor(v, (ULONG)strlen(v), &ok), ok)) St->Color = c | 0xFF000000u;
        if ((v = WebAttr(N, "size"))) {
            static const SHORT sizes[8] = { 10, 10, 13, 16, 18, 24, 32, 48 };
            LONG n = 0;
            BOOLEAN rel = *v == '+' || *v == '-', neg = *v == '-';
            PCSTR p = rel ? v + 1 : v;
            while (isdigit((UCHAR)*p)) n = n * 10 + (*p++ - '0');
            if (rel) n = 3 + (neg ? -n : n);
            St->FontSize = sizes[CLAMP(n, 1, 7)];
        }
        if ((v = WebAttr(N, "face"))) SetFamily(St, v, v + strlen(v));
    }
    if (N->Tag == TAG_BODY && (v = WebAttr(N, "text")) && (c = WebParseColor(v, (ULONG)strlen(v), &ok), ok)) St->Color = c | 0xFF000000u;
    if ((v = WebAttr(N, "align"))) {
        BOOLEAN center = !_stricmp(v, "center") || !_stricmp(v, "middle");
        if (N->Tag == TAG_TABLE || N->Tag == TAG_IMG) {
            if (center && N->Tag == TAG_TABLE) { St->Margin[1].U = St->Margin[3].U = U_AUTO; }
            else if (!_stricmp(v, "left")) St->Float = 1;
            else if (!_stricmp(v, "right")) St->Float = 2;
        } else St->TextAlign = center ? TA_CENTER : !_stricmp(v, "right") ? TA_RIGHT : TA_LEFT;
    }
    if ((v = WebAttr(N, "valign"))) St->VAlign = !_stricmp(v, "middle") || !_stricmp(v, "center") ? VA_MIDDLE : !_stricmp(v, "bottom") ? VA_BOTTOM :
                                                 !_stricmp(v, "top") ? VA_TOP : VA_BASELINE;
    if (N->Tag == TAG_BR && (v = WebAttr(N, "clear"))) St->Clear = 3;
    if (N->Tag == TAG_TD || N->Tag == TAG_TH) {
        if (WebAttr(N, "nowrap")) St->WhiteSpace = WS_NOWRAP;
    }
    if (N->Tag == TAG_TABLE || N->Tag == TAG_TD || N->Tag == TAG_TH || N->Tag == TAG_IMG || N->Tag == TAG_HR || N->Tag == TAG_COL ||
        N->Tag == TAG_IFRAME || N->Tag == TAG_INPUT || N->Tag == TAG_CANVAS || N->Tag == TAG_VIDEO || N->Tag == TAG_SVG) {
        AttrLen(WebAttr(N, "width"), &St->Width);
        AttrLen(WebAttr(N, "height"), &St->Height);
    }
    if ((N->Tag == TAG_TABLE || N->Tag == TAG_IMG) && (v = WebAttr(N, "border"))) {
        LONG b = *v ? 0 : 1;
        while (isdigit((UCHAR)*v)) b = b * 10 + (*v++ - '0');
        for (int i = 0; i < 4; i++) St->Border[i] = (SHORT)MIN(b, 10);
        St->BorderColor = N->Tag == TAG_TABLE ? RGB(128, 128, 128) : St->Color;
    }
    if (N->Tag == TAG_IMG && ((v = WebAttr(N, "hspace")) || (v = WebAttr(N, "vspace")))) { }
    if (N->Tag == TAG_HR && (v = WebAttr(N, "noshade"))) St->BorderColor = RGB(128, 128, 128);
    if (N->Tag == TAG_UL || N->Tag == TAG_OL || N->Tag == TAG_LI) {
        if ((v = WebAttr(N, "type"))) {
            if (!_stricmp(v, "disc")) St->ListStyle = LS_DISC;
            else if (!_stricmp(v, "circle")) St->ListStyle = LS_CIRCLE;
            else if (!_stricmp(v, "square")) St->ListStyle = LS_SQUARE;
            else if (*v == '1') St->ListStyle = LS_DECIMAL;
            else if (*v == 'a' || *v == 'A') St->ListStyle = LS_ALPHA;
            else if (*v == 'i' || *v == 'I') St->ListStyle = LS_ROMAN;
        }
    }
}

/* table cells take their padding and borders from the table's attributes */
static VOID CellFromTable(WNODE *Cell, WSTYLE *St)
{
    WNODE *t = Cell->Parent;
    while (t && t->Tag != TAG_TABLE) t = t->Parent;
    if (!t) return;
    PCSTR v = WebAttr(t, "cellpadding");
    if (v) {
        LONG p = 0;
        while (isdigit((UCHAR)*v)) p = p * 10 + (*v++ - '0');
        for (int i = 0; i < 4; i++) { St->Padding[i].U = U_PX; St->Padding[i].V = (SHORT)MIN(p, 40); }
    }
    v = WebAttr(t, "border");
    if (v && *v != '0') {
        for (int i = 0; i < 4; i++) St->Border[i] = 1;
        St->BorderColor = RGB(160, 160, 160);
    }
}

/* ------------------------------------------------------------ the cascade */
typedef struct { WDECL *D; ULONG Spec, Order; } MATCH;
#define MAX_MATCH 512

typedef struct {
    WDOC *D;
    MATCH *M;
    ULONG Stamp;
    WDECL *Inline;
} CASCADE;

static VOID Collect(CASCADE *C, WRULE *r, WNODE *n, ULONG *Count)
{
    for (; r; r = r->Next) {
        if (r->Stamp == C->Stamp) continue;
        r->Stamp = C->Stamp;
        if (!MatchFrom(C->D, n, r, r->PartCount - 1, 64)) continue;
        for (USHORT k = 0; k < r->DeclCount && *Count < MAX_MATCH; k++) {
            C->M[*Count].D = &r->Decls[k];
            C->M[*Count].Spec = r->Spec;
            C->M[*Count].Order = r->Order * 128 + k;
            (*Count)++;
        }
    }
}

static int CompareMatch(const MATCH *a, const MATCH *b)
{
    if (a->D->Important != b->D->Important) return a->D->Important ? 1 : -1;
    if (a->Spec != b->Spec) return a->Spec < b->Spec ? -1 : 1;
    return a->Order < b->Order ? -1 : a->Order > b->Order ? 1 : 0;
}

static VOID SortMatches(MATCH *m, ULONG n)
{
    /* shell sort: there can be a few hundred */
    for (ULONG gap = n / 2; gap; gap /= 2)
        for (ULONG i = gap; i < n; i++) {
            MATCH t = m[i];
            ULONG j = i;
            while (j >= gap && CompareMatch(&m[j - gap], &t) > 0) { m[j] = m[j - gap]; j -= gap; }
            m[j] = t;
        }
}

static VOID InheritFrom(WSTYLE *St, WSTYLE *P)
{
    St->Color = P->Color;
    St->Family = P->Family;
    St->FontSize = P->FontSize;
    St->Bold = P->Bold;
    St->Italic = P->Italic;
    St->TextAlign = P->TextAlign;
    St->WhiteSpace = P->WhiteSpace;
    St->LineHeight = P->LineHeight;
    St->ListStyle = P->ListStyle;
    St->Transform = P->Transform;
    St->Underline = P->Underline;
    St->Strike = P->Strike;
    St->Hidden = P->Hidden == 1 ? 1 : 0;
    St->Vars = P->Vars;
}

static ULONG CssStamp;
static VOID StyleNode(CASCADE *C, WNODE *n, WSTYLE *Parent)
{
    WDOC *D = C->D;
    WSTYLE *St = WebAlloc(&D->Arena, sizeof(WSTYLE));
    if (!St) return;
    n->Style = St;
    if (Parent) InheritFrom(St, Parent);
    else { St->Color = RGB(0, 0, 0); St->FontSize = 16; St->Family = FF_SERIF; }
    St->Display = D_INLINE;
    St->BorderColor = St->Color;
    St->MaxWidth.U = U_AUTO;
    St->Width.U = St->Height.U = St->MinWidth.U = U_AUTO;
    St->MaxHeight.U = St->MinHeight.U = St->Basis.U = U_AUTO;
    for (int i = 0; i < 4; i++) St->Inset[i].U = U_AUTO;
    St->Shrink = 100;
    for (int i = 0; i < 4; i++) { St->Margin[i].U = U_PX; St->Padding[i].U = U_PX; }

    Presentational(n, St);
    if (n->Tag == TAG_TD || n->Tag == TAG_TH) CellFromTable(n, St);

    /* the matching rules */
    ULONG count = 0;
    C->Stamp = ++CssStamp;            /* never repeats, even across restyles */
    WSHEET *sh = D->Sheet;
    if (sh) {
        if (n->Id) Collect(C, sh->Buckets[HashStr('#', n->Id, (ULONG)strlen(n->Id))], n, &count);
        if (n->Class) {
            for (PCSTR p = n->Class; *p;) {
                while (*p && isspace((UCHAR)*p)) p++;
                PCSTR s = p;
                while (*p && !isspace((UCHAR)*p)) p++;
                if (p > s) Collect(C, sh->Buckets[HashStr('.', s, (ULONG)(p - s))], n, &count);
            }
        }
        Collect(C, sh->Buckets[HashStr('t', n->Name, (ULONG)strlen(n->Name))], n, &count);
        Collect(C, sh->Universal, n, &count);
    }
    /* style="" */
    PCSTR inl = D->Options & WOPT_NO_CSS ? NULL : WebAttr(n, "style");
    WDECL *idecl;
    ULONG icount = 0;
    if (inl && *inl && (idecl = WebAlloc(&D->Arena, sizeof(WDECL) * 32)) != NULL) {
        CSSCTX cc = { D, NULL, 0 };
        icount = ParseDecls(&cc, inl, inl + strlen(inl), idecl, 32);
        for (ULONG i = 0; i < icount && count < MAX_MATCH; i++) {
            C->M[count].D = &idecl[i];
            C->M[count].Spec = 1000000;
            C->M[count].Order = i;
            count++;
        }
    }
    SortMatches(C->M, count);
    for (int pass = 0; pass < 2; pass++)
        for (ULONG i = 0; i < count; i++) Apply(D, n, St, Parent, C->M[i].D, pass);

    /* fix-ups */
    if ((St->Position == POS_ABSOLUTE || St->Position == POS_FIXED) && St->Width.U == U_PX && St->Width.V <= 1 &&
        St->Height.U == U_PX && St->Height.V <= 1) St->Hidden = 2;            /* screen-reader-only text */
    if (St->Hidden == 2) St->Display = D_NONE;
    if (St->Display == D_NONE) return;
    if (n->Tag == TAG_INPUT) {
        PCSTR t = WebAttr(n, "type");
        if (t && !_stricmp(t, "hidden")) { St->Display = D_NONE; return; }
        if (t && (!_stricmp(t, "checkbox") || !_stricmp(t, "radio")) && WebAttr(n, "checked")) n->Checked = TRUE;
    }
    if (St->Float && (St->Display == D_INLINE)) St->Display = D_BLOCK;
    /* a <table> made a block or inline-block (Material for MkDocs, GitHub's markdown) still lays out as a
       table: browsers put an anonymous table inside it (Milestone 33) */
    if (n->Tag == TAG_TABLE && (St->Display == D_BLOCK || St->Display == D_INLINE_BLOCK)) St->Display = D_TABLE;
    if (n->Tag == TAG_BODY && !D->BodyBackground && GetA(St->Background)) D->BodyBackground = St->Background;
    if (n->Tag == TAG_HTML && GetA(St->Background)) D->BodyBackground = St->Background;
    for (WNODE *c = n->First; c; c = c->Next) if (c->Type == N_ELEMENT) StyleNode(C, c, St);
}

/* the <link rel=stylesheet>s in the head (and body) */
static VOID FindLinks(WNODE *n, WNODE **Out, ULONG *Count, ULONG Max)
{
    for (; n && *Count < Max; n = n->Next) {
        if (n->Type != N_ELEMENT) continue;
        if (n->Tag == TAG_LINK) {
            PCSTR rel = WebAttr(n, "rel"), href = WebAttr(n, "href"), media = WebAttr(n, "media");
            if (rel && href && HasWord(rel, "stylesheet") && !HasWord(rel, "alternate") &&
                (!media || strstr(media, "screen") || strstr(media, "all") || !strstr(media, "print")))
                Out[(*Count)++] = n;
        }
        if (n->First) FindLinks(n->First, Out, Count, Max);
    }
}

ULONG WebStyleLinks(WDOC *D, WNODE **Out, ULONG Max)
{
    ULONG n = 0;
    FindLinks(D->Root, Out, &n, Max);
    return n;
}

/* every sheet in document order: <style> text, and <link>s the worker fetched into Value */
static VOID AddSheets(WDOC *D, WNODE *n)
{
    for (; n; n = n->Next) {
        if (n->Type != N_ELEMENT) continue;
        if ((n->Tag == TAG_STYLE || n->Tag == TAG_LINK) && n->Value) {
            PCSTR media = WebAttr(n, "media");
            BOOLEAN ok = TRUE;
            if (media && n->Tag == TAG_STYLE) {
                CSSCTX c = { D, D->Sheet, 0 };
                ok = MediaMatches(&c, media, media + strlen(media));
            }
            if (ok) WebSheetAdd(D, n->Value, n->ValueLen, D->Url);
        }
        if (n->First) AddSheets(D, n->First);
    }
}

VOID WebComputeStyles(WDOC *D)
{
    Vw = D->ViewportWidth ? D->ViewportWidth : 1024;
    Modern = !(D->Options & WOPT_NO_MODERN);
    if (!D->Styled) {
        WebSheetAdd(D, UaSheet, sizeof(UaSheet) - 1, NULL);
        if (D->Quirks) {
            static const char quirks[] = "table{text-align:left;font-size:16px;font-weight:normal;font-style:normal;white-space:normal;line-height:normal}"
                                         "body{margin:8px}form{margin-bottom:1em}";
            WebSheetAdd(D, quirks, sizeof(quirks) - 1, NULL);
        }
        if (!(D->Options & WOPT_NO_CSS)) AddSheets(D, D->Root);
        D->Styled = TRUE;
    }
    CASCADE c = { D, NULL, 0, NULL };
    c.M = ExAllocatePoolWithTag(NonPagedPool, sizeof(MATCH) * MAX_MATCH, 'ssCW');
    if (!c.M) return;
    /* clear the stamps (rules are fresh, but be safe) */
    StyleNode(&c, D->Root, NULL);
    ExFreePool(c.M);
    /* text nodes take their parent's style */
}

/*
 * Milestone 31: does moving the mouse from Old to New (the innermost elements under it) change which
 * :hover rules apply? Only the elements entered or left can start or stop matching.
 */
BOOLEAN WebHoverMatters(WDOC *D, WNODE *Old, WNODE *New)
{
    if (!D || !D->HoverCount) return FALSE;
    for (int pass = 0; pass < 2; pass++) {
        for (WNODE *n = pass ? New : Old; n; n = n->Parent) {
            if (n->Type != N_ELEMENT) continue;
            if (IsWithin(pass ? Old : New, n)) break;     /* the rest of the chain is shared */
            for (ULONG k = 0; k < D->HoverCount; k++) {
                WCOMPOUND c = *(WCOMPOUND *)D->HoverParts[k];
                c.Pseudo &= (USHORT)~PS_HOVER;
                if (MatchCompound(D, n, &c)) return TRUE;
            }
        }
    }
    return FALSE;
}
