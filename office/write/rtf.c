/*
 * rtf.c - Rich Text Format, Apex Write's file format (WordPad's too, and one
 * Word opens). Saving writes fonts, sizes, bold/italic/underline/strike,
 * colours, highlights, alignment, indents and bullet/number lists; loading
 * reads those back from Apex Write, WordPad, Word and LibreOffice files and
 * skips what it doesn't know (pictures, tables become plain paragraphs).
 */
#include "write.h"

/* ------------------------------------------------------------ the document buffer */
CSTYLE Styles[1024];
ULONG StyleCount;
const CSTYLE DefaultStyle = { DF_DEFAULT, 11, FALSE, FALSE, FALSE, FALSE, 0, 0 };

USHORT WStyleId(const CSTYLE *S)
{
    for (ULONG i = 0; i < StyleCount; i++) if (!memcmp(&Styles[i], S, sizeof(CSTYLE))) return (USHORT)i;
    if (StyleCount < ARRAYSIZE(Styles)) { Styles[StyleCount] = *S; return (USHORT)StyleCount++; }
    return 0;
}

static BOOLEAN Grow(WDOC *D, ULONG Need)
{
    if (Need <= D->Cap) return TRUE;
    ULONG cap = MAX(Need + 1024, D->Cap * 2);
    PCHAR t = ExAllocatePoolWithTag(NonPagedPool, cap + 1, 'cdWA');
    PUSHORT s = ExAllocatePoolWithTag(NonPagedPool, cap * 2, 'cdWA');
    PUCHAR p = ExAllocatePoolWithTag(NonPagedPool, cap, 'cdWA');
    if (!t || !s || !p) { if (t) ExFreePool(t); if (s) ExFreePool(s); if (p) ExFreePool(p); return FALSE; }
    if (D->Text) {
        memcpy(t, D->Text, D->Len); memcpy(s, D->Style, D->Len * 2); memcpy(p, D->Para, D->Len);
        ExFreePool(D->Text); ExFreePool(D->Style); ExFreePool(D->Para);
    }
    D->Text = t; D->Style = s; D->Para = p; D->Cap = cap;
    return TRUE;
}

BOOLEAN WDocInit(WDOC *D)
{
    memset(D, 0, sizeof(*D));
    if (!Grow(D, 1024)) return FALSE;
    D->Text[0] = '\n';
    D->Style[0] = WStyleId(&DefaultStyle);
    D->Para[0] = 0;
    D->Len = 1;
    D->Text[1] = 0;
    return TRUE;
}

VOID WDocFree(WDOC *D)
{
    if (D->Text) { ExFreePool(D->Text); ExFreePool(D->Style); ExFreePool(D->Para); }
    memset(D, 0, sizeof(*D));
}

BOOLEAN WDocInsert(WDOC *D, ULONG At, PCSTR Text, ULONG Len, USHORT Style, UCHAR Para)
{
    if (!Len) return TRUE;
    if (!Grow(D, D->Len + Len)) return FALSE;
    memmove(D->Text + At + Len, D->Text + At, D->Len - At);
    memmove(D->Style + At + Len, D->Style + At, (D->Len - At) * 2);
    memmove(D->Para + At + Len, D->Para + At, D->Len - At);
    memcpy(D->Text + At, Text, Len);
    for (ULONG i = 0; i < Len; i++) { D->Style[At + i] = Style; D->Para[At + i] = Para; }
    D->Len += Len;
    D->Text[D->Len] = 0;
    return TRUE;
}

VOID WDocDelete(WDOC *D, ULONG At, ULONG Len)
{
    if (At >= D->Len) return;
    Len = MIN(Len, D->Len - At);
    memmove(D->Text + At, D->Text + At + Len, D->Len - At - Len);
    memmove(D->Style + At, D->Style + At + Len, (D->Len - At - Len) * 2);
    memmove(D->Para + At, D->Para + At + Len, D->Len - At - Len);
    D->Len -= Len;
    D->Text[D->Len] = 0;
}

/* ------------------------------------------------------------ saving */
#define SYMBOL_FONT DF_COUNT          /* \f20: the bullets' Symbol font */
#define FAMILY_SYMBOL 0xFF

static VOID PutText(OFC_BUF *B, PCSTR s, ULONG n)
{
    for (ULONG i = 0; i < n;) {
        UCHAR c = (UCHAR)s[i];
        if (c == '\\' || c == '{' || c == '}') { CHAR e[3] = { '\\', (CHAR)c, 0 }; OfcPuts(B, e); i++; }
        else if (c == '\t') { OfcPuts(B, "\\tab "); i++; }
        else if (c == '\f') { OfcPuts(B, "\\page "); i++; }
        else if (c < 0x80) { OfcPut(B, (PCSTR)&s[i], 1); i++; }
        else {
            ULONG next, cp = OfcDecode(s, i, n, &next);
            /* Windows-1252 where it can, \u for the rest */
            static const USHORT w[32] = { 0x20AC, 0, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0, 0x017D, 0,
                                          0, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0, 0x017E, 0x0178 };
            LONG byte = -1;
            if (cp >= 0xA0 && cp < 0x100) byte = (LONG)cp;
            else for (int k = 0; k < 32; k++) if (w[k] && w[k] == cp) byte = 0x80 + k;
            if (byte >= 0) OfcPrintf(B, "\\'%02x", byte);
            else OfcPrintf(B, "\\u%d?", cp > 32767 ? (int)cp - 65536 : (int)cp);
            i = next;
        }
    }
}

BOOLEAN RtfSave(WDOC *D, OFC_BUF *B)
{
    /* the colour table: every colour used */
    ULONG colors[256];
    ULONG nc = 0;
    for (ULONG i = 0; i < StyleCount; i++) {
        ULONG c2[2] = { Styles[i].Color, Styles[i].Back };
        for (int k = 0; k < 2; k++) {
            if (!c2[k]) continue;
            ULONG c = c2[k] & 0xFFFFFF, j = 0;
            while (j < nc && colors[j] != c) j++;
            if (j == nc && nc < 255) colors[nc++] = c;
        }
    }
    OfcPuts(B, "{\\rtf1\\ansi\\ansicpg1252\\deff0\\deflang1033{\\fonttbl");
    /* each family by the Office font it stands in for, with its own name as the alternative */
    static const PCSTR kinds[3] = { "swiss", "roman", "modern" };
    for (int f = 0; f < DF_COUNT; f++)
        OfcPrintf(B, "{\\f%d\\f%s\\fcharset0 %s{\\*\\falt %s};}", f, kinds[OfcFamilies[f].Generic], OfcFamilies[f].Stands, OfcFamilies[f].Name);
    OfcPrintf(B, "{\\f%d\\fnil\\fcharset2 Symbol;}}\r\n{\\colortbl ;", SYMBOL_FONT);
    for (ULONG j = 0; j < nc; j++) OfcPrintf(B, "\\red%u\\green%u\\blue%u;", (colors[j] >> 16) & 255, (colors[j] >> 8) & 255, colors[j] & 255);
    OfcPuts(B, "}\r\n{\\*\\generator Apex Write 2.0;}\\viewkind4\\uc1\r\n");
    ULONG i = 0;
    LONG number = 0;
    while (i < D->Len) {
        ULONG e = i;
        while (e < D->Len && D->Text[e] != '\n') e++;
        UCHAR pa = e < D->Len ? D->Para[e] : 0;
        static const PCSTR al[4] = { "\\ql", "\\qc", "\\qr", "\\qj" };
        LONG li = PA_INDENT(pa) * 720;
        OfcPrintf(B, "\\pard%s", al[PA_ALIGN(pa)]);
        if (PA_LIST(pa) == 1) {
            OfcPrintf(B, "{\\pntext\\f%d\\'B7\\tab}{\\*\\pn\\pnlvlblt\\pnf%d\\pnindent360{\\pntxtb\\'B7}}\\fi-360\\li%ld", SYMBOL_FONT, SYMBOL_FONT, li + 720);
            number = 0;
        } else if (PA_LIST(pa) == 2) {
            number++;
            OfcPrintf(B, "{\\pntext\\f0 %ld.\\tab}{\\*\\pn\\pnlvlbody\\pnf0\\pnindent360\\pnstart1\\pndec{\\pntxta.}}\\fi-360\\li%ld", number, li + 720);
        } else {
            number = 0;
            if (li) OfcPrintf(B, "\\li%ld", li);
        }
        OfcPuts(B, "\\sa120\\sl276\\slmult1");
        /* runs */
        LONG prev = -1;
        for (ULONG k = i; k < e;) {
            ULONG r = k;
            while (r < e && D->Style[r] == D->Style[k]) r++;
            const CSTYLE *s = &Styles[D->Style[k]];
            if ((LONG)D->Style[k] != prev) {
                LONG cf = 0, hl = 0;
                for (ULONG j = 0; j < nc; j++) { if (s->Color && colors[j] == (s->Color & 0xFFFFFF)) cf = (LONG)j + 1; if (s->Back && colors[j] == (s->Back & 0xFFFFFF)) hl = (LONG)j + 1; }
                OfcPrintf(B, "\\plain\\f%u\\fs%u%s%s%s%s\\cf%ld", s->Family, s->Size * 2, s->Bold ? "\\b" : "", s->Italic ? "\\i" : "",
                          s->Underline ? "\\ul" : "", s->Strike ? "\\strike" : "", cf);
                if (hl) OfcPrintf(B, "\\highlight%ld\\cb%ld", hl, hl);
                OfcPuts(B, " ");
                prev = D->Style[k];
            }
            PutText(B, D->Text + k, r - k);
            k = r;
        }
        i = e + 1;
        /* the last paragraph has no \par, like WordPad */
        OfcPuts(B, i < D->Len ? "\\par\r\n" : "\r\n");
    }
    OfcPuts(B, "}\r\n");
    return !B->Failed;
}

/* ------------------------------------------------------------ loading */
typedef struct { CSTYLE S; UCHAR Align, List, Indent; BOOLEAN Skip; LONG Uc; } RSTATE;

typedef struct {
    WDOC *D;
    UCHAR FontFamily[64];
    ULONG Colors[64];
    ULONG ColorCount;
    RSTATE Stack[64];
    int Top;
    LONG SkipBytes;                     /* after \u: the fallback characters to skip */
} RTF;

static UCHAR FamilyFor(PCSTR Name, PCSTR Kind)
{
    CHAR n[64];
    ULONG k = 0;
    for (; Name[k] && k < sizeof(n) - 1; k++) n[k] = (CHAR)tolower_(Name[k]);
    n[k] = 0;
    if (strstr(n, "symbol") || strstr(n, "wingding")) return FAMILY_SYMBOL;
    int f = OfcFamilyByName(n);
    if (f >= 0) return (UCHAR)f;
    if (strstr(n, "serif") && !strstr(n, "sans")) return DF_ROMAN;
    if (Kind && !strcmp(Kind, "roman")) return DF_ROMAN;
    if (Kind && !strcmp(Kind, "modern")) return DF_TYPEWRITER;
    return DF_GROTESK;
}

static VOID Emit(RTF *R, PCSTR Text, ULONG Len)
{
    RSTATE *st = &R->Stack[R->Top];
    if (st->Skip) return;
    if (R->SkipBytes > 0) { ULONG n = MIN((ULONG)R->SkipBytes, Len); R->SkipBytes -= (LONG)n; Text += n; Len -= n; if (!Len) return; }
    WDOC *D = R->D;
    WDocInsert(D, D->Len - 1, Text, Len, WStyleId(&st->S), 0);
}

static VOID Par(RTF *R)
{
    RSTATE *st = &R->Stack[R->Top];
    WDOC *D = R->D;
    UCHAR pa = PA_MAKE(st->Align, st->List, MIN(st->Indent, 7));
    /* the final '\n' takes this paragraph's attributes; a new one follows */
    D->Para[D->Len - 1] = pa;
    WDocInsert(D, D->Len, "\n", 1, WStyleId(&st->S), 0);
    D->Style[D->Len - 2] = WStyleId(&st->S);
}

static BOOLEAN IsDestination(PCSTR w)
{
    static const PCSTR skip[] = { "fonttbl", "colortbl", "stylesheet", "info", "pict", "object", "header", "footer",
        "headerl", "headerr", "headerf", "footerl", "footerr", "footerf", "footnote", "pntext", "listtable", "listoverridetable",
        "rsidtbl", "generator", "xmlnstbl", "themedata", "colorschememapping", "latentstyles", "datastore", "mmathPr",
        "fldinst", "shp", "shpinst", "nonshppict", "bkmkstart", "bkmkend", "field" };
    for (ULONG i = 0; i < ARRAYSIZE(skip); i++) if (!strcmp(w, skip[i])) return TRUE;
    return FALSE;
}

/* the font table: "{\f0\fswiss\fcharset0 Arial;}" */
static VOID FontTable(RTF *R, PCSTR s, ULONG n)
{
    ULONG i = 0;
    while (i < n) {
        while (i < n && s[i] != '{') i++;
        if (i >= n) break;
        ULONG e = i + 1;
        int depth = 1;
        while (e < n && depth) { if (s[e] == '{') depth++; else if (s[e] == '}') depth--; e++; }
        /* inside: \fN ... name; */
        LONG num = -1;
        CHAR kind[16] = "";
        CHAR name[64] = "";
        ULONG k = i + 1;
        while (k < e - 1) {
            if (s[k] == '\\') {
                k++;
                CHAR w[24];
                ULONG wl = 0;
                while (k < e && isalpha_(s[k]) && wl < sizeof(w) - 1) w[wl++] = s[k++];
                w[wl] = 0;
                LONG v = 0;
                BOOLEAN has = FALSE;
                while (k < e && s[k] >= '0' && s[k] <= '9') { v = v * 10 + (s[k++] - '0'); has = TRUE; }
                if (k < e && s[k] == ' ') k++;
                if (!strcmp(w, "f") && has) num = v;
                else if (w[0] == 'f' && wl > 1 && strcmp(w, "fcharset") && strcmp(w, "fprq")) strncpy(kind, w + 1, sizeof(kind) - 1);
                if (!wl && k < e) k++;                 /* \* and friends */
            } else if (s[k] == '{') {                  /* a nested group (panose, altname): skip */
                int d = 1;
                k++;
                while (k < e && d) { if (s[k] == '{') d++; else if (s[k] == '}') d--; k++; }
            } else {
                ULONG st = k;
                while (k < e - 1 && s[k] != ';' && s[k] != '{' && s[k] != '\\') k++;
                ULONG nl = MIN(k - st, (ULONG)sizeof(name) - 1);
                if (nl && !name[0]) { memcpy(name, s + st, nl); name[nl] = 0; }
                if (k < e - 1 && s[k] == ';') k++;
            }
        }
        if (num >= 0 && num < 64) R->FontFamily[num] = FamilyFor(name, kind);
        i = e;
    }
}

static VOID ColorTable(RTF *R, PCSTR s, ULONG n)
{
    ULONG r = 0, g = 0, b = 0;
    R->ColorCount = 0;
    for (ULONG i = 0; i < n && R->ColorCount < 64; i++) {
        if (s[i] == ';') { R->Colors[R->ColorCount++] = RGB(r, g, b); r = g = b = 0; continue; }
        if (s[i] != '\\') continue;
        ULONG v = 0, k = i + 1;
        CHAR w[8];
        ULONG wl = 0;
        while (k < n && isalpha_(s[k]) && wl < 7) w[wl++] = s[k++];
        w[wl] = 0;
        while (k < n && s[k] >= '0' && s[k] <= '9') v = v * 10 + (ULONG)(s[k++] - '0');
        if (!strcmp(w, "red")) r = v; else if (!strcmp(w, "green")) g = v; else if (!strcmp(w, "blue")) b = v;
        i = k - 1;
    }
}

BOOLEAN RtfLooksLikeRtf(PCSTR Data, ULONG Len) { return Len > 5 && !strncmp(Data, "{\\rtf", 5); }

static const USHORT W1252[32] = { 0x20AC, 0x81, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x8D, 0x017D, 0x8F,
                                  0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x9D, 0x017E, 0x0178 };

static VOID EmitCp(RTF *R, ULONG cp)
{
    CHAR u[4];
    ULONG n = OfcEncode(cp, u);
    Emit(R, u, n);
}

NTSTATUS RtfLoad(WDOC *D, PCSTR s, ULONG n)
{
    RTF *R = ExAllocatePoolZero(NonPagedPool, sizeof(RTF), 'ftrA');
    if (!R) return STATUS_INSUFFICIENT_RESOURCES;
    WDocFree(D);
    if (!WDocInit(D)) { ExFreePool(R); return STATUS_INSUFFICIENT_RESOURCES; }
    R->D = D;
    R->Stack[0].S = DefaultStyle;
    R->Stack[0].S.Size = 12;
    R->Stack[0].Uc = 1;
    BOOLEAN pnBullet = FALSE, pnNumber = FALSE;
    ULONG i = 0;
    while (i < n) {
        CHAR c = s[i];
        if (c == '{') {
            if (R->Top < 63) { R->Stack[R->Top + 1] = R->Stack[R->Top]; R->Top++; }
            i++;
            /* {\* ...} an optional destination: skip it unless it's \pn, which says what kind of list this is */
            if (i + 1 < n && s[i] == '\\' && s[i + 1] == '*') {
                ULONG k = i + 2;
                while (k < n && (s[k] == ' ' || s[k] == '\r' || s[k] == '\n')) k++;
                if (k + 3 < n && !strncmp(s + k, "\\pn", 3) && !isalpha_(s[k + 3])) {
                    /* look inside for \pnlvlblt or \pnlvlbody */
                    int depth = 1;
                    ULONG e = k;
                    while (e < n && depth) { if (s[e] == '{') depth++; else if (s[e] == '}') depth--; e++; }
                    for (ULONG q = k; q + 9 < e; q++) {
                        if (!strncmp(s + q, "\\pnlvlblt", 9)) pnBullet = TRUE;
                        if (!strncmp(s + q, "\\pnlvlbody", 10) || !strncmp(s + q, "\\pndec", 6)) pnNumber = TRUE;
                    }
                    if (R->Top > 0) R->Top--;
                    i = e;
                    if (pnBullet) R->Stack[R->Top].List = 1; else if (pnNumber) R->Stack[R->Top].List = 2;
                    pnBullet = pnNumber = FALSE;
                    continue;
                }
                R->Stack[R->Top].Skip = TRUE;
            }
            continue;
        }
        if (c == '}') { if (R->Top > 0) { RSTATE in = R->Stack[R->Top]; R->Top--; RSTATE *o = &R->Stack[R->Top];
                          /* paragraph properties set inside a group stay (Word puts \pard inside groups rarely) */
                          if (!in.Skip) { o->Align = in.Align; o->List = in.List; o->Indent = in.Indent; } } i++; continue; }
        if (c == '\r' || c == '\n') { i++; continue; }
        if (c != '\\') {
            ULONG st = i;
            while (i < n && s[i] != '\\' && s[i] != '{' && s[i] != '}' && s[i] != '\r' && s[i] != '\n') i++;
            /* plain bytes are windows-1252 */
            for (ULONG k = st; k < i; k++) {
                UCHAR b = (UCHAR)s[k];
                if (b < 0x80) { CHAR one = (CHAR)b; Emit(R, &one, 1); }
                else EmitCp(R, b < 0xA0 ? W1252[b - 0x80] : b);
            }
            continue;
        }
        /* a control */
        i++;
        if (i >= n) break;
        c = s[i];
        if (c == '\\' || c == '{' || c == '}') { Emit(R, &s[i], 1); i++; continue; }
        if (c == '~') { EmitCp(R, 0xA0); i++; continue; }
        if (c == '-' || c == '_') { if (c == '_') EmitCp(R, 0x2011); i++; continue; }
        if (c == '\'') {
            ULONG v = 0;
            for (int k = 1; k <= 2 && i + k < n; k++) { CHAR h = s[i + k]; v = v * 16 + (ULONG)(h >= '0' && h <= '9' ? h - '0' : (h | 32) - 'a' + 10); }
            i += 3;
            if (R->SkipBytes > 0) { R->SkipBytes--; continue; }
            if (R->Stack[R->Top].S.Family == FAMILY_SYMBOL) { if (v == 0xB7) EmitCp(R, 0x2022); continue; }   /* Symbol font */
            EmitCp(R, v >= 0x80 && v < 0xA0 ? W1252[v - 0x80] : v);
            continue;
        }
        if (c == '*') { i++; continue; }
        if (!isalpha_(c)) { i++; continue; }
        CHAR w[32];
        ULONG wl = 0;
        while (i < n && isalpha_(s[i]) && wl < sizeof(w) - 1) w[wl++] = s[i++];
        w[wl] = 0;
        BOOLEAN has = FALSE, neg = FALSE;
        LONG v = 0;
        if (i < n && s[i] == '-') { neg = TRUE; i++; }
        while (i < n && s[i] >= '0' && s[i] <= '9') { v = v * 10 + (s[i++] - '0'); has = TRUE; }
        if (neg) v = -v;
        if (i < n && s[i] == ' ') i++;
        RSTATE *st = &R->Stack[R->Top];
        if (IsDestination(w)) {
            /* skip to the end of this group, reading the tables we care about */
            int depth = 1;
            ULONG e = i;
            while (e < n && depth) {
                if (s[e] == '\\' && e + 1 < n) { e += 2; continue; }
                if (s[e] == '{') depth++; else if (s[e] == '}') depth--;
                e++;
            }
            if (!strcmp(w, "fonttbl")) FontTable(R, s + i, e - i);
            else if (!strcmp(w, "colortbl")) ColorTable(R, s + i, e - i);
            if (R->Top > 0) R->Top--;
            i = e;
            continue;
        }
        if (st->Skip) continue;
        if (!strcmp(w, "par") || !strcmp(w, "line")) Par(R);
        else if (!strcmp(w, "page")) { Emit(R, "\f", 1); Par(R); }
        else if (!strcmp(w, "pard")) { st->Align = 0; st->List = 0; st->Indent = 0; }
        else if (!strcmp(w, "plain")) { UCHAR f = st->S.Family; st->S = DefaultStyle; st->S.Size = 12; st->S.Family = f; }
        else if (!strcmp(w, "tab")) Emit(R, "\t", 1);
        else if (!strcmp(w, "b")) st->S.Bold = !has || v;
        else if (!strcmp(w, "i")) st->S.Italic = !has || v;
        else if (!strcmp(w, "ul")) st->S.Underline = !has || v;
        else if (!strcmp(w, "ulnone")) st->S.Underline = FALSE;
        else if (!strcmp(w, "strike")) st->S.Strike = !has || v;
        else if (!strcmp(w, "fs") && has) st->S.Size = (UCHAR)CLAMP(v / 2, 6, 72);
        else if (!strcmp(w, "f") && has) st->S.Family = v >= 0 && v < 64 ? R->FontFamily[v] : DF_SANS;
        else if (!strcmp(w, "cf") && has) st->S.Color = v > 0 && (ULONG)v < R->ColorCount ? R->Colors[v] | 0xFF000000u : 0;
        else if ((!strcmp(w, "highlight") || !strcmp(w, "cb") || !strcmp(w, "chcbpat")) && has)
            st->S.Back = v > 0 && (ULONG)v < R->ColorCount ? R->Colors[v] | 0xFF000000u : 0;
        else if (!strcmp(w, "ql")) st->Align = 0;
        else if (!strcmp(w, "qc")) st->Align = 1;
        else if (!strcmp(w, "qr")) st->Align = 2;
        else if (!strcmp(w, "qj")) st->Align = 3;
        else if (!strcmp(w, "li") && has) st->Indent = (UCHAR)CLAMP((st->List ? v - 720 : v) / 720, 0, 7);
        else if (!strcmp(w, "pnlvlblt")) st->List = 1;
        else if (!strcmp(w, "pnlvlbody")) st->List = 2;
        else if (!strcmp(w, "uc") && has) st->Uc = v;
        else if (!strcmp(w, "u") && has) { EmitCp(R, (ULONG)(v < 0 ? v + 65536 : v)); R->SkipBytes = st->Uc; }
        else if (!strcmp(w, "emdash")) EmitCp(R, 0x2014);
        else if (!strcmp(w, "endash")) EmitCp(R, 0x2013);
        else if (!strcmp(w, "bullet")) EmitCp(R, 0x2022);
        else if (!strcmp(w, "lquote")) EmitCp(R, 0x2018);
        else if (!strcmp(w, "rquote")) EmitCp(R, 0x2019);
        else if (!strcmp(w, "ldblquote")) EmitCp(R, 0x201C);
        else if (!strcmp(w, "rdblquote")) EmitCp(R, 0x201D);
        else if (!strcmp(w, "cell") || !strcmp(w, "row")) { if (!strcmp(w, "row")) Par(R); else Emit(R, "\t", 1); }
    }
    /* the last paragraph's attributes */
    D->Para[D->Len - 1] = PA_MAKE(R->Stack[R->Top].Align, R->Stack[R->Top].List, MIN(R->Stack[R->Top].Indent, 7));
    /* a document that ended with \par has an empty last paragraph: drop it */
    if (D->Len >= 2 && D->Text[D->Len - 2] == '\n') WDocDelete(D, D->Len - 1, 1);
    ExFreePool(R);
    return STATUS_SUCCESS;
}
