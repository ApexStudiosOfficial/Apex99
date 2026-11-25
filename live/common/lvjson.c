/*
 * lvjson.c - a little JSON (see lvjson.h).
 */
#include "lvjson.h"

typedef struct { PCSTR P, E; } JP;
static VOID Ws(JP *j) { while (j->P < j->E && (*j->P == ' ' || *j->P == '\t' || *j->P == '\r' || *j->P == '\n')) j->P++; }
static JVAL *JNew(UCHAR Type) { JVAL *v = OfcAlloc(sizeof(JVAL)); if (v) v->Type = Type; return v; }

static ULONG Hex4(PCSTR p)
{
    ULONG v = 0;
    for (int i = 0; i < 4; i++) {
        CHAR c = p[i];
        v = v * 16 + (ULONG)(c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : 0);
    }
    return v;
}

static PCHAR JString(JP *j)
{
    if (j->P >= j->E || *j->P != '"') return NULL;
    j->P++;
    OFC_BUF b = { 0 };
    while (j->P < j->E && *j->P != '"') {
        CHAR c = *j->P++;
        if (c != '\\') { OfcPut(&b, &c, 1); continue; }
        if (j->P >= j->E) break;
        c = *j->P++;
        switch (c) {
        case 'n': OfcPut(&b, "\n", 1); break;
        case 't': OfcPut(&b, "\t", 1); break;
        case 'r': OfcPut(&b, "\r", 1); break;
        case 'b': case 'f': break;
        case 'u': {
            if (j->E - j->P < 4) { j->P = j->E; break; }
            ULONG cp = Hex4(j->P);
            j->P += 4;
            if (cp >= 0xD800 && cp < 0xDC00 && j->E - j->P >= 6 && j->P[0] == '\\' && j->P[1] == 'u') {
                ULONG lo = Hex4(j->P + 2);
                if (lo >= 0xDC00 && lo < 0xE000) { cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); j->P += 6; }
            }
            CHAR u[4];
            ULONG n = OfcEncode(cp, u);
            OfcPut(&b, u, n);
            break;
        }
        default: OfcPut(&b, &c, 1); break;
        }
    }
    if (j->P < j->E) j->P++;
    OfcPut(&b, "", 1);
    return b.Data ? b.Data : OfcStrDup("");
}

static JVAL *JValue(JP *j, int Depth)
{
    Ws(j);
    if (j->P >= j->E || Depth > 64) return NULL;
    CHAR c = *j->P;
    if (c == '"') { JVAL *v = JNew(J_STR); if (v) v->Str = JString(j); return v; }
    if (c == '{' || c == '[') {
        BOOLEAN obj = c == '{';
        JVAL *v = JNew(obj ? J_OBJ : J_ARR);
        if (!v) return NULL;
        j->P++;
        ULONG cap = 0;
        for (;;) {
            Ws(j);
            if (j->P >= j->E) break;
            if (*j->P == (obj ? '}' : ']')) { j->P++; break; }
            if (*j->P == ',') { j->P++; continue; }
            PCHAR key = NULL;
            if (obj) {
                key = JString(j);
                if (!key) break;
                Ws(j);
                if (j->P < j->E && *j->P == ':') j->P++;
            }
            JVAL *item = JValue(j, Depth + 1);
            if (!item) { if (key) ExFreePool(key); break; }
            if (v->Count == cap) {
                ULONG nc = cap ? cap * 2 : 8;
                JVAL **ni = OfcAlloc(nc * sizeof(JVAL *));
                PCHAR *nk = obj ? OfcAlloc(nc * sizeof(PCHAR)) : NULL;
                if (!ni || (obj && !nk)) { JsonFree(item); if (key) ExFreePool(key); break; }
                if (v->Items) { memcpy(ni, v->Items, cap * sizeof(JVAL *)); ExFreePool(v->Items); }
                if (v->Keys) { memcpy(nk, v->Keys, cap * sizeof(PCHAR)); ExFreePool(v->Keys); }
                v->Items = ni; v->Keys = nk; cap = nc;
            }
            v->Items[v->Count] = item;
            if (obj) v->Keys[v->Count] = key;
            v->Count++;
        }
        return v;
    }
    if (!strncmp(j->P, "true", MIN(4, (ULONG)(j->E - j->P)))) { j->P += 4; return JNew(J_TRUE); }
    if (!strncmp(j->P, "false", MIN(5, (ULONG)(j->E - j->P)))) { j->P += 5; return JNew(J_FALSE); }
    if (!strncmp(j->P, "null", MIN(4, (ULONG)(j->E - j->P)))) { j->P += 4; return JNew(J_NULL); }
    JVAL *v = JNew(J_NUM);
    if (!v) return NULL;
    LONG sign = 1, n = 0;
    if (j->P < j->E && *j->P == '-') { sign = -1; j->P++; }
    while (j->P < j->E && *j->P >= '0' && *j->P <= '9') n = n * 10 + (*j->P++ - '0');
    while (j->P < j->E && (*j->P == '.' || *j->P == 'e' || *j->P == 'E' || *j->P == '+' || *j->P == '-' || (*j->P >= '0' && *j->P <= '9'))) j->P++;
    v->Num = n * sign;
    return v;
}

JVAL *JsonParse(PCSTR Text, ULONG Len) { JP j = { Text, Text + Len }; return JValue(&j, 0); }

VOID JsonFree(JVAL *v)
{
    if (!v) return;
    for (ULONG i = 0; i < v->Count; i++) { JsonFree(v->Items[i]); if (v->Keys && v->Keys[i]) ExFreePool(v->Keys[i]); }
    if (v->Items) ExFreePool(v->Items);
    if (v->Keys) ExFreePool(v->Keys);
    if (v->Str) ExFreePool(v->Str);
    ExFreePool(v);
}

JVAL *JsonGet(JVAL *o, PCSTR Key)
{
    if (!o || o->Type != J_OBJ) return NULL;
    for (ULONG i = 0; i < o->Count; i++) if (!strcmp(o->Keys[i], Key)) return o->Items[i];
    return NULL;
}

PCSTR JsonStr(JVAL *v) { return v && v->Type == J_STR && v->Str ? v->Str : ""; }

VOID JsonEscape(OFC_BUF *B, PCSTR t)
{
    OfcPut(B, "\"", 1);
    for (; *t; t++) {
        UCHAR c = (UCHAR)*t;
        if (c == '"') OfcPut(B, "\\\"", 2);
        else if (c == '\\') OfcPut(B, "\\\\", 2);
        else if (c == '\n') OfcPut(B, "\\n", 2);
        else if (c == '\r') OfcPut(B, "\\r", 2);
        else if (c == '\t') OfcPut(B, "\\t", 2);
        else if (c < 0x20) OfcPrintf(B, "\\u%04x", c);
        else OfcPut(B, (PCSTR)t, 1);
    }
    OfcPut(B, "\"", 1);
}

PCSTR JsonNextObject(PCSTR p, PCSTR End, PCSTR *ObjEnd)
{
    int depth = 0;
    PCSTR start = NULL;
    BOOLEAN str = FALSE, esc = FALSE;
    for (; p < End; p++) {
        CHAR c = *p;
        if (str) { if (esc) esc = FALSE; else if (c == '\\') esc = TRUE; else if (c == '"') str = FALSE; continue; }
        if (c == '"') str = TRUE;
        else if (c == '{') { if (!depth) start = p; depth++; }
        else if (c == '}' && depth > 0) { if (!--depth && start) { *ObjEnd = p + 1; return start; } }
    }
    return NULL;
}

static const CHAR B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
VOID Base64Encode(OFC_BUF *B, const UCHAR *d, ULONG n)
{
    for (ULONG i = 0; i < n; i += 3) {
        ULONG v = (ULONG)d[i] << 16 | (i + 1 < n ? (ULONG)d[i + 1] << 8 : 0) | (i + 2 < n ? d[i + 2] : 0);
        CHAR o[4] = { B64[v >> 18], B64[(v >> 12) & 63], i + 1 < n ? B64[(v >> 6) & 63] : '=', i + 2 < n ? B64[v & 63] : '=' };
        OfcPut(B, o, 4);
    }
}
ULONG Base64Decode(PCSTR In, PUCHAR Out, ULONG Max)
{
    ULONG v = 0, bits = 0, n = 0;
    for (; *In; In++) {
        PCSTR k = strchr(B64, *In);
        if (!k || *In == '=') continue;
        v = v << 6 | (ULONG)(k - B64);
        bits += 6;
        if (bits >= 8) { bits -= 8; if (n < Max) Out[n] = (UCHAR)(v >> bits); n++; }
    }
    return n;
}

