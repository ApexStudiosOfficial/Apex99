/*
 * webjs.c - JavaScript for Apex Thundershock: the Duktape engine (duktape.c, ES5.1 with some
 * ES2015) and the page's objects: window, document, elements, events and timers.
 *
 * Each document has its own heap. The page's <script>s run on the loader's thread before
 * the page is shown; after that everything (events, timers) runs on the desktop thread.
 * Elements are wrapped once (a stash table keyed by the WNODE's address), so properties a
 * script puts on an element stay. Scripts change the tree directly; Dirty tells the browser
 * to restyle and lay the page out again.
 */
#include "../shell.h"
#include "../web.h"
#include "../http.h"
#include "duktape.h"

#define JS_TIMERS       64
#define JS_TIMEOUT_MS   4000

typedef struct {
    ULONG Id;
    ULONGLONG Due;
    ULONG Interval;             /* 0: once */
} JSTIMER;

typedef struct _WEBJS {
    duk_context *Ctx;
    WDOC *D;
    BOOLEAN Dirty;
    ULONGLONG Started;          /* this entry into the engine (for the time limit) */
    BOOLEAN Running;
    JSTIMER Timers[JS_TIMERS];
    ULONG NextTimer;
    PCHAR Write;                /* document.write output while a script runs */
    ULONG WriteLen, WriteCap;
    CHAR Navigate[HTTP_URL_MAX];
    CHAR Alert[512];
    BOOLEAN AlertPending;
    ULONG Errors;
} WEBJS;

/* ================================================================ what Duktape needs from us */
typedef struct { ULONG Size; ULONG Pad[3]; } JSBLK;
void *ApexJsMalloc(size_t n)
{
    JSBLK *b = ExAllocatePoolWithTag(NonPagedPool, sizeof(JSBLK) + n, 'sJbW');
    if (!b) return NULL;
    b->Size = (ULONG)n;
    return b + 1;
}
void ApexJsFree(void *p) { if (p) ExFreePool((JSBLK *)p - 1); }
void *ApexJsRealloc(void *p, size_t n)
{
    if (!p) return ApexJsMalloc(n);
    if (!n) { ApexJsFree(p); return NULL; }
    JSBLK *b = (JSBLK *)p - 1;
    if (n <= b->Size && n > b->Size / 2) return p;
    void *q = ApexJsMalloc(n);
    if (!q) return NULL;
    memcpy(q, p, MIN(b->Size, (ULONG)n));
    ApexJsFree(p);
    return q;
}
static void *JsAlloc(void *u, duk_size_t n) { UNREFERENCED_PARAMETER(u); return ApexJsMalloc(n); }
static void *JsRealloc(void *u, void *p, duk_size_t n) { UNREFERENCED_PARAMETER(u); return ApexJsRealloc(p, n); }
static void JsFree(void *u, void *p) { UNREFERENCED_PARAMETER(u); ApexJsFree(p); }
static void JsFatal(void *u, const char *msg) { UNREFERENCED_PARAMETER(u); KeBugCheckEx(0xDEAD0005, (ULONG_PTR)msg, 0, 0, 0); }

double ApexJsDateNow(void)
{
    LARGE_INTEGER t;
    KeQuerySystemTime(&t);                      /* 100 ns since 1601 */
    return (double)((t.QuadPart - 116444736000000000LL) / 10000);
}
int ApexJsTzOffset(double t) { UNREFERENCED_PARAMETER(t); return 0; }
int ApexJsTimeout(void *udata)
{
    WEBJS *J = udata;
    return J && J->Running && KeQueryTickCount() - J->Started > JS_TIMEOUT_MS;
}
__attribute__((weak)) void abort(void) { KeBugCheckEx(0xDEAD0006, 0, 0, 0, 0); for (;;) {} }
__attribute__((weak)) double cbrt(double x) { return x < 0 ? -pow(-x, 1.0 / 3) : pow(x, 1.0 / 3); }
__attribute__((weak)) double log10(double x) { return log(x) / 2.302585092994045684; }
__attribute__((weak)) double log2(double x) { return log(x) / 0.693147180559945309; }
__attribute__((weak)) int sprintf(char *b, const char *f, ...) { va_list ap; va_start(ap, f); int n = _vsnprintf(b, 512, f, ap); va_end(ap); return n; }
__attribute__((weak)) int sscanf(const char *s, const char *f, ...) { UNREFERENCED_PARAMETER(s); UNREFERENCED_PARAMETER(f); return 0; }

/* ================================================================ helpers */
static WEBJS *JsOf(duk_context *ctx)
{
    duk_memory_functions f;
    duk_get_memory_functions(ctx, &f);
    return f.udata;
}

static PCHAR Dup(WDOC *D, PCSTR s) { return WebStrDup(&D->Arena, s, (ULONG)strlen(s)); }

static VOID SetAttr(WDOC *D, WNODE *n, PCSTR Name, PCSTR Value)
{
    for (USHORT i = 0; i < n->AttrCount; i++)
        if (!strcmp(n->Attrs[i].Name, Name)) { n->Attrs[i].Value = Dup(D, Value); goto cache; }
    {
        WATTR *a = WebAlloc(&D->Arena, (n->AttrCount + 1) * sizeof(WATTR));
        if (!a) return;
        if (n->AttrCount) memcpy(a, n->Attrs, n->AttrCount * sizeof(WATTR));
        a[n->AttrCount].Name = Dup(D, Name);
        a[n->AttrCount].Value = Dup(D, Value);
        n->Attrs = a;
        n->AttrCount++;
    }
cache:
    if (!strcmp(Name, "id")) n->Id = WebAttr(n, "id");
    else if (!strcmp(Name, "class")) n->Class = WebAttr(n, "class");
}

static VOID RemoveAttr(WNODE *n, PCSTR Name)
{
    for (USHORT i = 0; i < n->AttrCount; i++)
        if (!strcmp(n->Attrs[i].Name, Name)) {
            n->Attrs[i] = n->Attrs[n->AttrCount - 1];
            n->AttrCount--;
            break;
        }
    if (!strcmp(Name, "id")) n->Id = NULL;
    else if (!strcmp(Name, "class")) n->Class = NULL;
}

static VOID Detach(WNODE *c)
{
    WNODE *p = c->Parent;
    if (!p) return;
    if (c->Prev) c->Prev->Next = c->Next; else p->First = c->Next;
    if (c->Next) c->Next->Prev = c->Prev; else p->Last = c->Prev;
    c->Parent = c->Prev = c->Next = NULL;
}

static VOID InsertBefore(WNODE *p, WNODE *c, WNODE *ref)
{
    Detach(c);
    if (!ref || ref->Parent != p) { WebAppend(p, c); return; }
    c->Parent = p;
    c->Next = ref;
    c->Prev = ref->Prev;
    if (ref->Prev) ref->Prev->Next = c; else p->First = c;
    ref->Prev = c;
}

static BOOLEAN Contains(WNODE *a, WNODE *b) { for (; b; b = b->Parent) if (a == b) return TRUE; return FALSE; }

static WNODE *NewText(WDOC *D, PCSTR s, ULONG n)
{
    WNODE *t = WebAlloc(&D->Arena, sizeof(WNODE));
    if (!t) return NULL;
    t->Type = N_TEXT;
    t->Text = WebStrDup(&D->Arena, s, n);
    t->TextLen = n;
    t->Order = D->NodeCount++;
    return t;
}

/* a growing text buffer in the pool */
typedef struct { PCHAR B; ULONG N, Cap; } SBUF;
static VOID Put(SBUF *s, PCSTR t, ULONG n)
{
    if (s->N + n + 1 > s->Cap) {
        ULONG cap = MAX(s->Cap * 2, s->N + n + 256);
        PCHAR b = ApexJsMalloc(cap);
        if (!b) return;
        if (s->B) { memcpy(b, s->B, s->N); ApexJsFree(s->B); }
        s->B = b;
        s->Cap = cap;
    }
    memcpy(s->B + s->N, t, n);
    s->N += n;
    s->B[s->N] = 0;
}
static VOID PutS(SBUF *s, PCSTR t) { Put(s, t, (ULONG)strlen(t)); }
static VOID PutEsc(SBUF *s, PCSTR t, ULONG n, BOOLEAN Attr)
{
    for (ULONG i = 0; i < n; i++) {
        CHAR c = t[i];
        if (c == '<') PutS(s, "&lt;"); else if (c == '>') PutS(s, "&gt;"); else if (c == '&') PutS(s, "&amp;");
        else if (Attr && c == '"') PutS(s, "&quot;"); else Put(s, &c, 1);
    }
}

static BOOLEAN IsVoid(USHORT t)
{
    return t == TAG_BR || t == TAG_IMG || t == TAG_INPUT || t == TAG_HR || t == TAG_META || t == TAG_LINK || t == TAG_COL ||
           t == TAG_WBR || t == TAG_AREA || t == TAG_BASE || t == TAG_EMBED || t == TAG_PARAM || t == TAG_SOURCE || t == TAG_TRACK;
}

static VOID Serialize(SBUF *s, WNODE *n, BOOLEAN Self)
{
    if (n->Type == N_TEXT) {
        BOOLEAN raw = n->Parent && (n->Parent->Tag == TAG_SCRIPT || n->Parent->Tag == TAG_STYLE);
        if (raw) Put(s, n->Text, n->TextLen); else PutEsc(s, n->Text, n->TextLen, FALSE);
        return;
    }
    if (Self) {
        PutS(s, "<"); PutS(s, n->Name);
        for (USHORT i = 0; i < n->AttrCount; i++) {
            PutS(s, " "); PutS(s, n->Attrs[i].Name); PutS(s, "=\"");
            PutEsc(s, n->Attrs[i].Value, (ULONG)strlen(n->Attrs[i].Value), TRUE);
            PutS(s, "\"");
        }
        PutS(s, ">");
        if (IsVoid(n->Tag)) return;
    }
    for (WNODE *c = n->First; c; c = c->Next) Serialize(s, c, TRUE);
    if (Self) { PutS(s, "</"); PutS(s, n->Name); PutS(s, ">"); }
}

static VOID TextOf(SBUF *s, WNODE *n)
{
    if (n->Type == N_TEXT) { Put(s, n->Text, n->TextLen); return; }
    if (n->Tag == TAG_BR) { PutS(s, "\n"); return; }
    for (WNODE *c = n->First; c; c = c->Next) TextOf(s, c);
}

/* a copy of a node (from another document's arena) into D */
static WNODE *CopyNode(WDOC *D, WNODE *n, BOOLEAN Deep)
{
    WNODE *c;
    if (n->Type == N_TEXT) return NewText(D, n->Text, n->TextLen);
    c = WebNewElement(D, Dup(D, n->Name));
    if (!c) return NULL;
    for (USHORT i = 0; i < n->AttrCount; i++) SetAttr(D, c, n->Attrs[i].Name, n->Attrs[i].Value);
    if (n->Value) { c->Value = WebStrDup(&D->Arena, n->Value, n->ValueLen); c->ValueLen = c->ValueCap = n->ValueLen; }
    c->Checked = n->Checked;
    if (Deep) for (WNODE *k = n->First; k; k = k->Next) { WNODE *x = CopyNode(D, k, TRUE); if (x) WebAppend(c, x); }
    return c;
}

/* HTML text into nodes of D, appended to Parent (before Before, if given) */
static VOID ParseInto(WDOC *D, WNODE *Parent, WNODE *Before, PCSTR Html, ULONG Len)
{
    static const char pre[] = "<!DOCTYPE html><html><body>";
    PCHAR buf = ApexJsMalloc(Len + sizeof(pre) + 16);
    if (!buf) return;
    memcpy(buf, pre, sizeof(pre) - 1);
    memcpy(buf + sizeof(pre) - 1, Html, Len);
    ULONG total = (ULONG)(sizeof(pre) - 1 + Len);
    buf[total] = 0;
    WDOC *T = WebParseHtml(D->Url, "text/html", (PUCHAR)buf, total);
    ApexJsFree(buf);
    if (!T) return;
    /* <head> things (a <style> at the start, say) land in the head: take them too */
    WNODE *srcs[2] = { T->Head, T->Body };
    for (int k = 0; k < 2; k++) {
        if (!srcs[k]) continue;
        for (WNODE *c = srcs[k]->First; c; c = c->Next) {
            if (k == 0 && c->Tag == TAG_TITLE) continue;
            WNODE *x = CopyNode(D, c, TRUE);
            if (x) InsertBefore(Parent, x, Before);
        }
    }
    WebFreeDocument(T);
}

static VOID ClearChildren(WNODE *n) { while (n->First) Detach(n->First); }

/* ================================================================ wrapping nodes */
#define HIDDEN_NODE DUK_HIDDEN_SYMBOL("n")

static VOID PushNode(duk_context *ctx, WNODE *n)
{
    if (!n) { duk_push_null(ctx); return; }
    CHAR key[16];
    _snprintf(key, sizeof(key), "%p", n);
    duk_push_global_stash(ctx);
    duk_get_prop_string(ctx, -1, "nodes");
    if (duk_get_prop_string(ctx, -1, key)) { duk_replace(ctx, -3); duk_pop(ctx); return; }
    duk_pop(ctx);
    duk_push_object(ctx);
    duk_get_prop_string(ctx, -3, n->Type == N_TEXT ? "TextProto" : "ElementProto");
    duk_set_prototype(ctx, -2);
    duk_push_pointer(ctx, n);
    duk_put_prop_string(ctx, -2, HIDDEN_NODE);
    duk_dup(ctx, -1);
    duk_put_prop_string(ctx, -3, key);
    duk_replace(ctx, -3);
    duk_pop(ctx);
}

static WNODE *NodeAt(duk_context *ctx, duk_idx_t i)
{
    if (!duk_is_object(ctx, i)) return NULL;
    duk_get_prop_string(ctx, i, HIDDEN_NODE);
    WNODE *n = duk_get_pointer(ctx, -1);
    duk_pop(ctx);
    return n;
}

static WNODE *This(duk_context *ctx)
{
    duk_push_this(ctx);
    WNODE *n = NodeAt(ctx, -1);
    duk_pop(ctx);
    if (!n) (void)duk_type_error(ctx, "not an element");
    return n;
}

static VOID PushArray(duk_context *ctx, WNODE **List, ULONG Count)
{
    duk_push_array(ctx);
    for (ULONG i = 0; i < Count; i++) { PushNode(ctx, List[i]); duk_put_prop_index(ctx, -2, i); }
}

/* ================================================================ selectors */
/* compound selectors (tag, #id, .class, [attr], [attr=value], *) with descendant and child combinators, comma lists */
static BOOLEAN HasClass(WNODE *n, PCSTR c, ULONG len)
{
    PCSTR p = n->Class;
    if (!p) return FALSE;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == '\n') p++;
        PCSTR s = p;
        while (*p && *p != ' ' && *p != '\t' && *p != '\n') p++;
        if ((ULONG)(p - s) == len && !memcmp(s, c, len)) return TRUE;
    }
    return FALSE;
}

static BOOLEAN MatchCompound(WNODE *n, PCSTR s, ULONG len)
{
    if (n->Type != N_ELEMENT) return FALSE;
    ULONG i = 0;
    while (i < len) {
        CHAR c = s[i];
        if (c == '*') { i++; continue; }
        if (c == '#' || c == '.') {
            ULONG j = ++i;
            while (j < len && s[j] != '#' && s[j] != '.' && s[j] != '[' && s[j] != ':') j++;
            if (c == '#') { if (!n->Id || strlen(n->Id) != j - i || memcmp(n->Id, s + i, j - i)) return FALSE; }
            else if (!HasClass(n, s + i, j - i)) return FALSE;
            i = j;
        } else if (c == '[') {
            ULONG j = ++i;
            while (j < len && s[j] != ']' && s[j] != '=') j++;
            CHAR name[48];
            ULONG nl = MIN(j - i, 47u);
            for (ULONG k = 0; k < nl; k++) name[k] = (CHAR)tolower(s[i + k]);
            name[nl] = 0;
            PCSTR v = WebAttr(n, name);
            if (!v) return FALSE;
            if (j < len && s[j] == '=') {
                ULONG a = j + 1, b;
                CHAR q = 0;
                if (a < len && (s[a] == '"' || s[a] == '\'')) q = s[a++];
                b = a;
                while (b < len && s[b] != (q ? q : ']')) b++;
                if (strlen(v) != b - a || memcmp(v, s + a, b - a)) return FALSE;
                j = b;
                if (q) j++;
            }
            while (j < len && s[j] != ']') j++;
            i = j + 1;
        } else if (c == ':') {
            /* pseudo-classes: :first-child and friends we can answer; the rest match */
            ULONG j = ++i;
            while (j < len && s[j] != '#' && s[j] != '.' && s[j] != '[' && s[j] != ':') j++;
            if (j - i == 11 && !memcmp(s + i, "first-child", 11)) {
                for (WNODE *p = n->Prev; p; p = p->Prev) if (p->Type == N_ELEMENT) return FALSE;
            } else if (j - i == 10 && !memcmp(s + i, "last-child", 10)) {
                for (WNODE *p = n->Next; p; p = p->Next) if (p->Type == N_ELEMENT) return FALSE;
            } else if (j - i == 7 && !memcmp(s + i, "checked", 7)) {
                if (!n->Checked) return FALSE;
            }
            i = j;
        } else {
            ULONG j = i;
            while (j < len && s[j] != '#' && s[j] != '.' && s[j] != '[' && s[j] != ':') j++;
            if (strlen(n->Name) != j - i) return FALSE;
            for (ULONG k = 0; k < j - i; k++) if (tolower(s[i + k]) != n->Name[k]) return FALSE;
            i = j;
        }
    }
    return TRUE;
}

/* one complex selector, matched right to left */
static BOOLEAN MatchComplex(WNODE *n, PCSTR s, ULONG len)
{
    while (len && (s[len - 1] == ' ' || s[len - 1] == '>')) len--;
    while (len && s[0] == ' ') { s++; len--; }
    if (!len) return FALSE;
    LONG e = (LONG)len - 1;
    LONG b = e;
    while (b >= 0 && s[b] != ' ' && s[b] != '>') b--;
    if (!MatchCompound(n, s + b + 1, (ULONG)(e - b))) return FALSE;
    if (b < 0) return TRUE;
    /* the combinator */
    LONG k = b;
    BOOLEAN child = FALSE;
    while (k >= 0 && (s[k] == ' ' || s[k] == '>')) { if (s[k] == '>') child = TRUE; k--; }
    if (k < 0) return TRUE;
    if (child) return n->Parent && MatchComplex(n->Parent, s, (ULONG)(k + 1));
    for (WNODE *p = n->Parent; p; p = p->Parent) if (MatchComplex(p, s, (ULONG)(k + 1))) return TRUE;
    return FALSE;
}

static BOOLEAN Matches(WNODE *n, PCSTR sel)
{
    PCSTR p = sel;
    while (*p) {
        PCSTR s = p;
        int depth = 0;
        while (*p && (*p != ',' || depth)) { if (*p == '(' || *p == '[') depth++; else if (*p == ')' || *p == ']') depth--; p++; }
        if (MatchComplex(n, s, (ULONG)(p - s))) return TRUE;
        if (*p == ',') p++;
    }
    return FALSE;
}

typedef struct { WNODE **L; ULONG N, Cap; } NLIST;
static VOID NAdd(NLIST *l, WNODE *n)
{
    if (l->N == l->Cap) {
        ULONG cap = l->Cap ? l->Cap * 2 : 32;
        WNODE **x = ApexJsMalloc(cap * sizeof(WNODE *));
        if (!x) return;
        if (l->L) { memcpy(x, l->L, l->N * sizeof(WNODE *)); ApexJsFree(l->L); }
        l->L = x;
        l->Cap = cap;
    }
    l->L[l->N++] = n;
}

enum { FIND_SELECTOR, FIND_TAG, FIND_CLASS, FIND_NAME };
static VOID Find(WNODE *n, int How, PCSTR What, NLIST *Out, BOOLEAN One)
{
    for (WNODE *c = n->First; c; c = c->Next) {
        if (One && Out->N) return;
        if (c->Type != N_ELEMENT) continue;
        BOOLEAN m = FALSE;
        if (How == FIND_SELECTOR) m = Matches(c, What);
        else if (How == FIND_TAG) m = !strcmp(What, "*") || !_stricmp(c->Name, What);
        else if (How == FIND_CLASS) {
            m = TRUE;
            for (PCSTR p = What; *p && m;) {
                while (*p == ' ') p++;
                PCSTR s = p;
                while (*p && *p != ' ') p++;
                if (p > s && !HasClass(c, s, (ULONG)(p - s))) m = FALSE;
            }
        } else if (How == FIND_NAME) { PCSTR v = WebAttr(c, "name"); m = v && !strcmp(v, What); }
        if (m) NAdd(Out, c);
        Find(c, How, What, Out, One);
    }
}

static WNODE *ById(WNODE *n, PCSTR Id)
{
    for (WNODE *c = n->First; c; c = c->Next) {
        if (c->Type != N_ELEMENT) continue;
        if (c->Id && !strcmp(c->Id, Id)) return c;
        WNODE *x = ById(c, Id);
        if (x) return x;
    }
    return NULL;
}

static duk_ret_t FindAndPush(duk_context *ctx, WNODE *Root, int How, BOOLEAN One)
{
    PCSTR what = duk_safe_to_string(ctx, 0);
    NLIST l = { 0 };
    if (Root) Find(Root, How, what, &l, One);
    if (One) PushNode(ctx, l.N ? l.L[0] : NULL);
    else PushArray(ctx, l.L, l.N);
    if (l.L) ApexJsFree(l.L);
    return 1;
}

/* ================================================================ element functions */
static VOID Changed(duk_context *ctx) { JsOf(ctx)->Dirty = TRUE; }

static duk_ret_t E_getAttribute(duk_context *ctx)
{
    WNODE *n = This(ctx);
    CHAR name[64];
    strncpy(name, duk_safe_to_string(ctx, 0), sizeof(name) - 1);
    name[sizeof(name) - 1] = 0;
    for (PCHAR p = name; *p; p++) *p = (CHAR)tolower(*p);
    PCSTR v = WebAttr(n, name);
    if (v) duk_push_string(ctx, v); else duk_push_null(ctx);
    return 1;
}
static duk_ret_t E_setAttribute(duk_context *ctx)
{
    WNODE *n = This(ctx);
    CHAR name[64];
    strncpy(name, duk_safe_to_string(ctx, 0), sizeof(name) - 1);
    name[sizeof(name) - 1] = 0;
    for (PCHAR p = name; *p; p++) *p = (CHAR)tolower(*p);
    PCSTR v = duk_safe_to_string(ctx, 1);
    SetAttr(JsOf(ctx)->D, n, name, v);
    if (!strcmp(name, "value") && n->Tag == TAG_INPUT) { n->Value = NULL; n->ValueLen = 0; }
    Changed(ctx);
    return 0;
}
static duk_ret_t E_removeAttribute(duk_context *ctx) { RemoveAttr(This(ctx), duk_safe_to_string(ctx, 0)); Changed(ctx); return 0; }
static duk_ret_t E_hasAttribute(duk_context *ctx) { duk_push_boolean(ctx, WebAttr(This(ctx), duk_safe_to_string(ctx, 0)) != NULL); return 1; }

static duk_ret_t E_appendChild(duk_context *ctx)
{
    WNODE *p = This(ctx), *c = NodeAt(ctx, 0);
    if (!c || Contains(c, p)) return duk_type_error(ctx, "can't append that");
    Detach(c);
    WebAppend(p, c);
    Changed(ctx);
    duk_dup(ctx, 0);
    return 1;
}
static duk_ret_t E_insertBefore(duk_context *ctx)
{
    WNODE *p = This(ctx), *c = NodeAt(ctx, 0), *ref = NodeAt(ctx, 1);
    if (!c || Contains(c, p)) return duk_type_error(ctx, "can't insert that");
    InsertBefore(p, c, ref);
    Changed(ctx);
    duk_dup(ctx, 0);
    return 1;
}
static duk_ret_t E_removeChild(duk_context *ctx)
{
    WNODE *p = This(ctx), *c = NodeAt(ctx, 0);
    if (!c || c->Parent != p) return duk_type_error(ctx, "not a child");
    Detach(c);
    Changed(ctx);
    duk_dup(ctx, 0);
    return 1;
}
static duk_ret_t E_replaceChild(duk_context *ctx)
{
    WNODE *p = This(ctx), *c = NodeAt(ctx, 0), *old = NodeAt(ctx, 1);
    if (!c || !old || old->Parent != p) return duk_type_error(ctx, "not a child");
    InsertBefore(p, c, old);
    Detach(old);
    Changed(ctx);
    duk_dup(ctx, 1);
    return 1;
}
static duk_ret_t E_remove(duk_context *ctx) { Detach(This(ctx)); Changed(ctx); return 0; }
static duk_ret_t E_cloneNode(duk_context *ctx) { PushNode(ctx, CopyNode(JsOf(ctx)->D, This(ctx), duk_to_boolean(ctx, 0))); return 1; }
static duk_ret_t E_contains(duk_context *ctx) { WNODE *o = NodeAt(ctx, 0); duk_push_boolean(ctx, o && Contains(This(ctx), o)); return 1; }
static duk_ret_t E_getElementsByTagName(duk_context *ctx) { return FindAndPush(ctx, This(ctx), FIND_TAG, FALSE); }
static duk_ret_t E_getElementsByClassName(duk_context *ctx) { return FindAndPush(ctx, This(ctx), FIND_CLASS, FALSE); }
static duk_ret_t E_querySelector(duk_context *ctx) { return FindAndPush(ctx, This(ctx), FIND_SELECTOR, TRUE); }
static duk_ret_t E_querySelectorAll(duk_context *ctx) { return FindAndPush(ctx, This(ctx), FIND_SELECTOR, FALSE); }
static duk_ret_t E_matches(duk_context *ctx) { duk_push_boolean(ctx, Matches(This(ctx), duk_safe_to_string(ctx, 0))); return 1; }

/* ---------------------------------------------------------------- properties (get, set) */
static duk_ret_t G_tagName(duk_context *ctx)
{
    WNODE *n = This(ctx);
    if (n->Type == N_TEXT) { duk_push_string(ctx, "#text"); return 1; }
    CHAR up[48];
    ULONG i = 0;
    for (; n->Name[i] && i < 47; i++) up[i] = (CHAR)toupper(n->Name[i]);
    up[i] = 0;
    duk_push_string(ctx, up);
    return 1;
}
static duk_ret_t G_nodeType(duk_context *ctx) { duk_push_int(ctx, This(ctx)->Type == N_TEXT ? 3 : 1); return 1; }
static duk_ret_t G_parent(duk_context *ctx) { WNODE *n = This(ctx); PushNode(ctx, n->Parent); return 1; }
static duk_ret_t G_first(duk_context *ctx) { PushNode(ctx, This(ctx)->First); return 1; }
static duk_ret_t G_last(duk_context *ctx) { PushNode(ctx, This(ctx)->Last); return 1; }
static duk_ret_t G_next(duk_context *ctx) { PushNode(ctx, This(ctx)->Next); return 1; }
static duk_ret_t G_prev(duk_context *ctx) { PushNode(ctx, This(ctx)->Prev); return 1; }
static duk_ret_t G_firstEl(duk_context *ctx) { WNODE *c = This(ctx)->First; while (c && c->Type != N_ELEMENT) c = c->Next; PushNode(ctx, c); return 1; }
static duk_ret_t G_lastEl(duk_context *ctx) { WNODE *c = This(ctx)->Last; while (c && c->Type != N_ELEMENT) c = c->Prev; PushNode(ctx, c); return 1; }
static duk_ret_t G_nextEl(duk_context *ctx) { WNODE *c = This(ctx)->Next; while (c && c->Type != N_ELEMENT) c = c->Next; PushNode(ctx, c); return 1; }
static duk_ret_t G_prevEl(duk_context *ctx) { WNODE *c = This(ctx)->Prev; while (c && c->Type != N_ELEMENT) c = c->Prev; PushNode(ctx, c); return 1; }
static duk_ret_t G_children(duk_context *ctx)
{
    NLIST l = { 0 };
    for (WNODE *c = This(ctx)->First; c; c = c->Next) if (c->Type == N_ELEMENT) NAdd(&l, c);
    PushArray(ctx, l.L, l.N);
    if (l.L) ApexJsFree(l.L);
    return 1;
}
static duk_ret_t G_childNodes(duk_context *ctx)
{
    NLIST l = { 0 };
    for (WNODE *c = This(ctx)->First; c; c = c->Next) NAdd(&l, c);
    PushArray(ctx, l.L, l.N);
    if (l.L) ApexJsFree(l.L);
    return 1;
}
static duk_ret_t G_innerHTML(duk_context *ctx)
{
    SBUF s = { 0 };
    Serialize(&s, This(ctx), FALSE);
    duk_push_lstring(ctx, s.B ? s.B : "", s.N);
    if (s.B) ApexJsFree(s.B);
    return 1;
}
static duk_ret_t G_outerHTML(duk_context *ctx)
{
    SBUF s = { 0 };
    Serialize(&s, This(ctx), TRUE);
    duk_push_lstring(ctx, s.B ? s.B : "", s.N);
    if (s.B) ApexJsFree(s.B);
    return 1;
}
static duk_ret_t S_innerHTML(duk_context *ctx)
{
    WNODE *n = This(ctx);
    duk_size_t len;
    PCSTR h = duk_safe_to_lstring(ctx, 0, &len);
    ClearChildren(n);
    ParseInto(JsOf(ctx)->D, n, NULL, h, (ULONG)len);
    Changed(ctx);
    return 0;
}
static duk_ret_t G_text(duk_context *ctx)
{
    SBUF s = { 0 };
    WNODE *n = This(ctx);
    if ((n->Tag == TAG_SCRIPT || n->Tag == TAG_STYLE) && n->Value) { duk_push_lstring(ctx, n->Value, n->ValueLen); return 1; }
    TextOf(&s, n);
    duk_push_lstring(ctx, s.B ? s.B : "", s.N);
    if (s.B) ApexJsFree(s.B);
    return 1;
}
static duk_ret_t S_text(duk_context *ctx)
{
    WNODE *n = This(ctx);
    duk_size_t len;
    PCSTR t = duk_safe_to_lstring(ctx, 0, &len);
    WDOC *D = JsOf(ctx)->D;
    if (n->Type == N_TEXT) { n->Text = WebStrDup(&D->Arena, t, (ULONG)len); n->TextLen = (ULONG)len; }
    else {
        ClearChildren(n);
        WNODE *x = NewText(D, t, (ULONG)len);
        if (x) WebAppend(n, x);
        if (n->Tag == TAG_TEXTAREA) { n->Value = WebStrDup(&D->Arena, t, (ULONG)len); n->ValueLen = n->ValueCap = (ULONG)len; }
    }
    Changed(ctx);
    return 0;
}

/* value: what's typed in a field (Value), else the value attribute */
static duk_ret_t G_value(duk_context *ctx)
{
    WNODE *n = This(ctx);
    if (n->Value) { duk_push_lstring(ctx, n->Value, n->ValueLen); return 1; }
    if (n->Tag == TAG_TEXTAREA) return G_text(ctx);
    if (n->Tag == TAG_SELECT) {
        WNODE *sel = NULL, *first = NULL;
        NLIST l = { 0 };
        Find(n, FIND_TAG, "option", &l, FALSE);
        for (ULONG i = 0; i < l.N; i++) { if (!first) first = l.L[i]; if (WebAttr(l.L[i], "selected")) sel = l.L[i]; }
        if (l.L) ApexJsFree(l.L);
        if (!sel) sel = first;
        if (!sel) { duk_push_string(ctx, ""); return 1; }
        PCSTR v = WebAttr(sel, "value");
        if (v) { duk_push_string(ctx, v); return 1; }
        SBUF s = { 0 };
        TextOf(&s, sel);
        duk_push_lstring(ctx, s.B ? s.B : "", s.N);
        if (s.B) ApexJsFree(s.B);
        return 1;
    }
    PCSTR v = WebAttr(n, "value");
    duk_push_string(ctx, v ? v : "");
    return 1;
}
static duk_ret_t S_value(duk_context *ctx)
{
    WNODE *n = This(ctx);
    duk_size_t len;
    PCSTR v = duk_safe_to_lstring(ctx, 0, &len);
    WDOC *D = JsOf(ctx)->D;
    if (n->Tag == TAG_SELECT) {
        NLIST l = { 0 };
        Find(n, FIND_TAG, "option", &l, FALSE);
        for (ULONG i = 0; i < l.N; i++) {
            PCSTR ov = WebAttr(l.L[i], "value");
            if (ov && !strcmp(ov, v)) SetAttr(D, l.L[i], "selected", "selected"); else RemoveAttr(l.L[i], "selected");
        }
        if (l.L) ApexJsFree(l.L);
    } else {
        ULONG cap = (ULONG)len + 64;
        n->Value = WebAlloc(&D->Arena, cap);
        if (n->Value) { memcpy(n->Value, v, len); n->ValueLen = (ULONG)len; n->ValueCap = cap; }
    }
    Changed(ctx);
    return 0;
}
static duk_ret_t G_checked(duk_context *ctx) { duk_push_boolean(ctx, This(ctx)->Checked); return 1; }
static duk_ret_t S_checked(duk_context *ctx) { This(ctx)->Checked = duk_to_boolean(ctx, 0); Changed(ctx); return 0; }

/* attributes reflected as properties: the name is in the function's "a" property */
static duk_ret_t G_reflect(duk_context *ctx)
{
    WNODE *n = This(ctx);
    duk_push_current_function(ctx);
    duk_get_prop_string(ctx, -1, "a");
    PCSTR a = duk_get_string(ctx, -1);
    BOOLEAN boolean = a && a[0] == '?';
    PCSTR v = WebAttr(n, boolean ? a + 1 : a);
    if (boolean) duk_push_boolean(ctx, v != NULL);
    else if (v && (!strcmp(a, "href") || !strcmp(a, "src") || !strcmp(a, "action"))) {
        CHAR u[HTTP_URL_MAX];
        HttpResolveUrl(JsOf(ctx)->D->Url, v, u, sizeof(u));
        duk_push_string(ctx, u);
    } else duk_push_string(ctx, v ? v : "");
    return 1;
}
static duk_ret_t S_reflect(duk_context *ctx)
{
    WNODE *n = This(ctx);
    duk_push_current_function(ctx);
    duk_get_prop_string(ctx, -1, "a");
    PCSTR a = duk_get_string(ctx, -1);
    if (a && a[0] == '?') { if (duk_to_boolean(ctx, 0)) SetAttr(JsOf(ctx)->D, n, a + 1, a + 1); else RemoveAttr(n, a + 1); }
    else if (a) SetAttr(JsOf(ctx)->D, n, a, duk_safe_to_string(ctx, 0));
    Changed(ctx);
    return 0;
}

/* the style attribute, one property at a time (the JS side turns camelCase into css-names) */
static duk_ret_t N_getStyle(duk_context *ctx)
{
    WNODE *n = NodeAt(ctx, 0);
    PCSTR prop = duk_safe_to_string(ctx, 1);
    PCSTR st = n ? WebAttr(n, "style") : NULL;
    ULONG pl = (ULONG)strlen(prop);
    while (st && *st) {
        while (*st == ' ' || *st == ';') st++;
        PCSTR k = st;
        while (*st && *st != ':' && *st != ';') st++;
        PCSTR ke = st;
        while (ke > k && ke[-1] == ' ') ke--;
        if (*st != ':') continue;
        st++;
        while (*st == ' ') st++;
        PCSTR v = st;
        while (*st && *st != ';') st++;
        PCSTR ve = st;
        while (ve > v && ve[-1] == ' ') ve--;
        if ((ULONG)(ke - k) == pl && !_strnicmp(k, prop, pl)) { duk_push_lstring(ctx, v, (duk_size_t)(ve - v)); return 1; }
    }
    duk_push_string(ctx, "");
    return 1;
}
static duk_ret_t N_setStyle(duk_context *ctx)
{
    WNODE *n = NodeAt(ctx, 0);
    if (!n) return 0;
    PCSTR prop = duk_safe_to_string(ctx, 1);
    PCSTR val = duk_safe_to_string(ctx, 2);
    PCSTR st = WebAttr(n, "style");
    ULONG pl = (ULONG)strlen(prop);
    SBUF s = { 0 };
    while (st && *st) {
        while (*st == ' ' || *st == ';') st++;
        PCSTR k = st;
        while (*st && *st != ';') st++;
        if (st == k) break;
        PCSTR colon = k;
        while (colon < st && *colon != ':') colon++;
        PCSTR ke = colon;
        while (ke > k && ke[-1] == ' ') ke--;
        if ((ULONG)(ke - k) == pl && !_strnicmp(k, prop, pl)) continue;   /* replaced below */
        Put(&s, k, (ULONG)(st - k));
        PutS(&s, ";");
    }
    if (*val) { PutS(&s, prop); PutS(&s, ":"); PutS(&s, val); PutS(&s, ";"); }
    SetAttr(JsOf(ctx)->D, n, "style", s.B ? s.B : "");
    if (s.B) ApexJsFree(s.B);
    Changed(ctx);
    return 0;
}

/* ================================================================ document and window */
static duk_ret_t D_getElementById(duk_context *ctx)
{
    WDOC *D = JsOf(ctx)->D;
    PushNode(ctx, ById(D->Root, duk_safe_to_string(ctx, 0)));
    return 1;
}
static duk_ret_t D_find(duk_context *ctx)
{
    duk_push_current_function(ctx);
    duk_get_prop_string(ctx, -1, "how");
    int how = duk_get_int(ctx, -1);
    duk_get_prop_string(ctx, -2, "one");
    BOOLEAN one = duk_get_boolean(ctx, -1);
    duk_pop_3(ctx);
    return FindAndPush(ctx, JsOf(ctx)->D->Root, how, one);
}
static duk_ret_t D_createElement(duk_context *ctx)
{
    WDOC *D = JsOf(ctx)->D;
    CHAR name[48];
    strncpy(name, duk_safe_to_string(ctx, 0), sizeof(name) - 1);
    name[sizeof(name) - 1] = 0;
    for (PCHAR p = name; *p; p++) *p = (CHAR)tolower(*p);
    PushNode(ctx, WebNewElement(D, Dup(D, name)));
    return 1;
}
static duk_ret_t D_createTextNode(duk_context *ctx)
{
    duk_size_t len;
    PCSTR t = duk_safe_to_lstring(ctx, 0, &len);
    PushNode(ctx, NewText(JsOf(ctx)->D, t, (ULONG)len));
    return 1;
}
static duk_ret_t D_root(duk_context *ctx)
{
    duk_push_current_function(ctx);
    duk_get_prop_string(ctx, -1, "which");
    int w = duk_get_int(ctx, -1);
    WDOC *D = JsOf(ctx)->D;
    PushNode(ctx, w == 0 ? D->Root : w == 1 ? D->Head : D->Body);
    return 1;
}
static duk_ret_t D_getTitle(duk_context *ctx) { duk_push_string(ctx, JsOf(ctx)->D->Title); return 1; }
static duk_ret_t D_setTitle(duk_context *ctx)
{
    WDOC *D = JsOf(ctx)->D;
    strncpy(D->Title, duk_safe_to_string(ctx, 0), sizeof(D->Title) - 1);
    JsOf(ctx)->Dirty = TRUE;
    return 0;
}
static duk_ret_t D_write(duk_context *ctx)
{
    WEBJS *J = JsOf(ctx);
    int n = duk_get_top(ctx);
    for (int i = 0; i < n; i++) {
        duk_size_t len;
        PCSTR s = duk_safe_to_lstring(ctx, i, &len);
        SBUF b = { J->Write, J->WriteLen, J->WriteCap };
        Put(&b, s, (ULONG)len);
        J->Write = b.B; J->WriteLen = b.N; J->WriteCap = b.Cap;
    }
    duk_push_current_function(ctx);
    duk_get_prop_string(ctx, -1, "ln");
    if (duk_get_boolean(ctx, -1)) {
        SBUF b = { J->Write, J->WriteLen, J->WriteCap };
        Put(&b, "\n", 1);
        J->Write = b.B; J->WriteLen = b.N; J->WriteCap = b.Cap;
    }
    return 0;
}
static duk_ret_t D_getUrl(duk_context *ctx) { duk_push_string(ctx, JsOf(ctx)->D->Url); return 1; }
static duk_ret_t W_navigate(duk_context *ctx)
{
    WEBJS *J = JsOf(ctx);
    HttpResolveUrl(J->D->Url, duk_safe_to_string(ctx, 0), J->Navigate, sizeof(J->Navigate));
    return 0;
}
static duk_ret_t W_alert(duk_context *ctx)
{
    WEBJS *J = JsOf(ctx);
    strncpy(J->Alert, duk_get_top(ctx) ? duk_safe_to_string(ctx, 0) : "", sizeof(J->Alert) - 1);
    J->AlertPending = TRUE;
    DbgPrint("Web: alert: %s\n", J->Alert);
    return 0;
}
static duk_ret_t W_log(duk_context *ctx)
{
    int n = duk_get_top(ctx);
    CHAR line[400];
    ULONG k = 0;
    for (int i = 0; i < n && k < sizeof(line) - 2; i++) {
        PCSTR s = duk_safe_to_string(ctx, i);
        if (i) line[k++] = ' ';
        while (*s && k < sizeof(line) - 2) line[k++] = *s++;
    }
    line[k] = 0;
    DbgPrint("Web: console: %s\n", line);
    return 0;
}

/* timers: the function (or code) stays in the stash under its id */
static duk_ret_t W_setTimer(duk_context *ctx)
{
    WEBJS *J = JsOf(ctx);
    duk_push_current_function(ctx);
    duk_get_prop_string(ctx, -1, "rep");
    BOOLEAN rep = duk_get_boolean(ctx, -1);
    duk_pop_2(ctx);
    ULONG ms = (ULONG)MAX(duk_get_int_default(ctx, 1, 0), 0);
    int slot = -1;
    for (int i = 0; i < JS_TIMERS; i++) if (!J->Timers[i].Id) { slot = i; break; }
    if (slot < 0) { duk_push_int(ctx, 0); return 1; }
    ULONG id = ++J->NextTimer;
    J->Timers[slot].Id = id;
    J->Timers[slot].Interval = rep ? MAX(ms, 10u) : 0;
    J->Timers[slot].Due = KeQueryTickCount() + ms;
    duk_push_global_stash(ctx);
    duk_get_prop_string(ctx, -1, "timers");
    duk_dup(ctx, 0);
    duk_put_prop_index(ctx, -2, id);
    duk_pop_2(ctx);
    duk_push_uint(ctx, id);
    return 1;
}
static duk_ret_t W_clearTimer(duk_context *ctx)
{
    WEBJS *J = JsOf(ctx);
    ULONG id = duk_get_uint_default(ctx, 0, 0);
    for (int i = 0; i < JS_TIMERS; i++) if (J->Timers[i].Id == id && id) J->Timers[i].Id = 0;
    duk_push_global_stash(ctx);
    duk_get_prop_string(ctx, -1, "timers");
    duk_del_prop_index(ctx, -1, id);
    duk_pop_2(ctx);
    return 0;
}

/* ================================================================ the JS side of the DOM */
static const char Bootstrap[] =
"(function(g){"
"var E=g.__ElementProto,T=g.__TextProto;"
/* events */
"function Ev(t,o){this.type=t;this.bubbles=!o||o.bubbles!==false;this.cancelable=true;this.defaultPrevented=false;this.__stop=false;this.timeStamp=Date.now();}"
"Ev.prototype.preventDefault=function(){this.defaultPrevented=true;};"
"Ev.prototype.stopPropagation=function(){this.__stop=true;};"
"Ev.prototype.stopImmediatePropagation=function(){this.__stop=true;};"
"g.Event=Ev;g.CustomEvent=function(t,o){Ev.call(this,t,o);this.detail=o&&o.detail;};g.CustomEvent.prototype=Object.create(Ev.prototype);"
"g.MouseEvent=g.KeyboardEvent=g.UIEvent=g.InputEvent=g.FocusEvent=g.Event;"
"function L(o){if(!o.__l)Object.defineProperty(o,'__l',{value:{},enumerable:false});return o.__l;}"
"function add(t,f){if(typeof f!=='function'&&!(f&&f.handleEvent))return;var l=L(this);(l[t]=l[t]||[]).push(f);}"
"function rem(t,f){var l=L(this)[t];if(!l)return;var i=l.indexOf(f);if(i>=0)l.splice(i,1);}"
"function fire(o,e){var l=o.__l&&o.__l[e.type];e.currentTarget=o;"
" if(l){l=l.slice();for(var i=0;i<l.length;i++){var f=l[i];try{if(typeof f==='function')f.call(o,e);else f.handleEvent(e);}catch(x){__err(x);}}}"
" var h=o['on'+e.type];"
" if(typeof h!=='function'&&o.getAttribute){var a=o.getAttribute('on'+e.type);if(a){try{h=new Function('event',a);}catch(x){__err(x);}}}"
" if(typeof h==='function'){try{if(h.call(o,e)===false)e.preventDefault();}catch(x){__err(x);}}}"
"function dispatch(e){e.target=e.target||this;var p=[];for(var n=this;n;n=n.parentNode)p.push(n);p.push(g.document);p.push(g);"
" for(var i=0;i<p.length;i++){fire(p[i],e);if(e.__stop||!e.bubbles)break;}return !e.defaultPrevented;}"
"E.addEventListener=T.addEventListener=add;E.removeEventListener=T.removeEventListener=rem;E.dispatchEvent=T.dispatchEvent=dispatch;"
"g.addEventListener=add;g.removeEventListener=rem;g.dispatchEvent=function(e){e.target=e.target||g;fire(g,e);return !e.defaultPrevented;};"
"var d=g.document;d.addEventListener=add;d.removeEventListener=rem;d.dispatchEvent=function(e){e.target=e.target||d;fire(d,e);if(!e.__stop)fire(g,e);return !e.defaultPrevented;};"
"g.__fire=function(n,t){var e=new Ev(t);e.target=n;return n.dispatchEvent(e);};"
"g.__fireDoc=function(t){var e=new Ev(t,{bubbles:false});d.dispatchEvent(e);};"
"g.__fireWin=function(t){var e=new Ev(t,{bubbles:false});e.target=g;fire(g,e);};"
"E.click=function(){g.__fire(this,'click');};E.focus=E.blur=function(){};E.scrollIntoView=function(){};"
"E.getBoundingClientRect=function(){return {left:0,top:0,right:0,bottom:0,width:0,height:0,x:0,y:0};};"
/* style: a proxy turning camelCase into css-names */
"function css(p){return p==='cssFloat'?'float':p.replace(/[A-Z]/g,function(c){return '-'+c.toLowerCase();});}"
"Object.defineProperty(E,'style',{get:function(){var n=this;return new Proxy({},{"
" get:function(t,p){if(p==='cssText')return n.getAttribute('style')||'';if(p==='setProperty')return function(k,v){__setStyle(n,k,String(v));};"
"  if(p==='getPropertyValue')return function(k){return __getStyle(n,k);};if(p==='removeProperty')return function(k){__setStyle(n,k,'');};"
"  return typeof p==='string'?__getStyle(n,css(p)):undefined;},"
" set:function(t,p,v){if(p==='cssText')n.setAttribute('style',String(v));else __setStyle(n,css(p),v==null?'':String(v));return true;}});}});"
/* classList and dataset */
"Object.defineProperty(E,'classList',{get:function(){var n=this;function a(){return (n.className||'').split(/\\s+/).filter(function(x){return x;});}"
" return {add:function(){var c=a();for(var i=0;i<arguments.length;i++)if(c.indexOf(arguments[i])<0)c.push(arguments[i]);n.className=c.join(' ');},"
" remove:function(){var r=[].slice.call(arguments);n.className=a().filter(function(x){return r.indexOf(x)<0;}).join(' ');},"
" contains:function(x){return a().indexOf(x)>=0;},"
" toggle:function(x,f){var h=a().indexOf(x)>=0;if(f===undefined)f=!h;if(f&&!h)this.add(x);else if(!f&&h)this.remove(x);return f;},"
" item:function(i){return a()[i];},get length(){return a().length;},toString:function(){return n.className;}};}});"
"Object.defineProperty(E,'dataset',{get:function(){var n=this;return new Proxy({},{get:function(t,p){var v=n.getAttribute('data-'+css(p));return v==null?undefined:v;},"
" set:function(t,p,v){n.setAttribute('data-'+css(p),v);return true;}});}});"
"E.insertAdjacentHTML=function(w,h){var t=document.createElement('div');t.innerHTML=h;var k=[].slice.call(t.childNodes);"
" for(var i=0;i<k.length;i++){if(w==='beforeend')this.appendChild(k[i]);else if(w==='afterbegin')this.insertBefore(k[i],this.firstChild);"
" else if(w==='beforebegin')this.parentNode.insertBefore(k[i],this);else if(w==='afterend')this.parentNode.insertBefore(k[i],this.nextSibling);}};"
"E.append=function(){for(var i=0;i<arguments.length;i++){var x=arguments[i];this.appendChild(typeof x==='string'?document.createTextNode(x):x);}};"
"E.prepend=function(){for(var i=arguments.length-1;i>=0;i--){var x=arguments[i];this.insertBefore(typeof x==='string'?document.createTextNode(x):x,this.firstChild);}};"
"E.closest=function(s){for(var n=this;n&&n.matches;n=n.parentNode)if(n.matches(s))return n;return null;};"
"E.hasChildNodes=function(){return !!this.firstChild;};"
"E.offsetWidth=E.offsetHeight=E.clientWidth=E.clientHeight=E.scrollTop=E.scrollLeft=0;"
"E.ELEMENT_NODE=1;E.TEXT_NODE=3;"
/* window things */
"g.window=g.self=g.top=g.parent=g.globalThis=g;"
"g.location={get href(){return __url();},set href(u){__navigate(u);},assign:function(u){__navigate(u);},replace:function(u){__navigate(u);},"
" reload:function(){__navigate(__url());},toString:function(){return __url();},"
" get hostname(){var m=/^\\w+:\\/\\/([^\\/:?#]+)/.exec(__url());return m?m[1]:'';},"
" get protocol(){var m=/^(\\w+:)/.exec(__url());return m?m[1]:'';},"
" get pathname(){var m=/^\\w+:\\/\\/[^\\/?#]*([^?#]*)/.exec(__url());return m&&m[1]?m[1]:'/';},"
" get search(){var m=/(\\?[^#]*)/.exec(__url());return m?m[1]:'';},get hash(){var m=/(#.*)$/.exec(__url());return m?m[1]:'';}};"
"d.location=g.location;"
"g.navigator={userAgent:'Mozilla/5.0 (ApexOS; Apex Thundershock) Duktape',appName:'Apex Thundershock',platform:'ApexOS',language:'en-US',languages:['en-US'],cookieEnabled:false,onLine:true};"
"g.screen={width:1024,height:768,availWidth:1024,availHeight:728,colorDepth:32};"
"g.innerWidth=1000;g.innerHeight=650;g.devicePixelRatio=1;g.scrollX=g.scrollY=g.pageXOffset=g.pageYOffset=0;"
"g.scrollTo=g.scroll=g.scrollBy=function(){};g.focus=g.blur=function(){};g.open=function(u){if(u)__navigate(u);return null;};"
"g.confirm=function(m){alert(m);return true;};g.prompt=function(m,v){return v===undefined?null:v;};"
"g.console={log:__log,info:__log,warn:__log,error:__log,debug:__log,trace:__log,dir:__log,table:__log,group:function(){},groupEnd:function(){},time:function(){},timeEnd:function(){}};"
"g.requestAnimationFrame=function(f){return setTimeout(function(){f(Date.now());},16);};g.cancelAnimationFrame=clearTimeout;"
"g.getComputedStyle=function(n){return n.style;};g.matchMedia=function(q){return {matches:false,media:q,addListener:function(){},addEventListener:function(){}};};"
"var st={};g.localStorage=g.sessionStorage={getItem:function(k){return st.hasOwnProperty(k)?st[k]:null;},setItem:function(k,v){st[k]=String(v);},"
" removeItem:function(k){delete st[k];},clear:function(){st={};},key:function(i){return Object.keys(st)[i]||null;},get length(){return Object.keys(st).length;}};"
"d.cookie='';d.readyState='loading';d.referrer='';d.characterSet='UTF-8';"
"d.createDocumentFragment=function(){return d.createElement('div');};d.createComment=function(){return d.createTextNode('');};"
"d.hasFocus=function(){return true;};d.activeElement=null;"
"g.Node={ELEMENT_NODE:1,TEXT_NODE:3};g.HTMLElement=g.Element=function(){};"
"g.XMLHttpRequest=function(){this.readyState=0;};g.XMLHttpRequest.prototype={open:function(){},send:function(){this.readyState=4;this.status=0;if(this.onerror)this.onerror();},setRequestHeader:function(){},abort:function(){}};"
"g.fetch=function(){return {then:function(a,b){if(b)b(new Error('fetch is not available'));return this;},catch:function(f){f(new Error('fetch is not available'));return this;}};};"
"})(this);";

static VOID PushNative(duk_context *ctx, duk_c_function f, duk_idx_t nargs) { duk_push_c_function(ctx, f, nargs); }

static VOID DefAccessor(duk_context *ctx, duk_idx_t obj, PCSTR name, duk_c_function get, duk_c_function set, PCSTR attr)
{
    obj = duk_normalize_index(ctx, obj);
    duk_push_string(ctx, name);
    duk_uint_t flags = DUK_DEFPROP_HAVE_GETTER | DUK_DEFPROP_HAVE_CONFIGURABLE | DUK_DEFPROP_CONFIGURABLE;
    duk_push_c_function(ctx, get, 0);
    if (attr) { duk_push_string(ctx, attr); duk_put_prop_string(ctx, -2, "a"); }
    if (set) {
        duk_push_c_function(ctx, set, 1);
        if (attr) { duk_push_string(ctx, attr); duk_put_prop_string(ctx, -2, "a"); }
        flags |= DUK_DEFPROP_HAVE_SETTER;
    }
    duk_def_prop(ctx, obj, flags);
}

static VOID DefMethod(duk_context *ctx, duk_idx_t obj, PCSTR name, duk_c_function f, duk_idx_t nargs)
{
    obj = duk_normalize_index(ctx, obj);
    duk_push_c_function(ctx, f, nargs);
    duk_put_prop_string(ctx, obj, name);
}

static duk_ret_t W_err(duk_context *ctx)
{
    WEBJS *J = JsOf(ctx);
    J->Errors++;
    if (duk_is_error(ctx, 0)) {
        duk_get_prop_string(ctx, 0, "stack");
        DbgPrint("Web: script error: %s\n", duk_safe_to_string(ctx, -1));
    } else DbgPrint("Web: script error: %s\n", duk_safe_to_string(ctx, 0));
    return 0;
}

static VOID SetupGlobals(WEBJS *J)
{
    duk_context *ctx = J->Ctx;
    duk_push_global_stash(ctx);
    duk_push_object(ctx); duk_put_prop_string(ctx, -2, "nodes");
    duk_push_object(ctx); duk_put_prop_string(ctx, -2, "timers");
    /* the element prototype */
    duk_push_object(ctx);
    duk_idx_t e = duk_get_top_index(ctx);
    DefMethod(ctx, e, "getAttribute", E_getAttribute, 1);
    DefMethod(ctx, e, "setAttribute", E_setAttribute, 2);
    DefMethod(ctx, e, "removeAttribute", E_removeAttribute, 1);
    DefMethod(ctx, e, "hasAttribute", E_hasAttribute, 1);
    DefMethod(ctx, e, "appendChild", E_appendChild, 1);
    DefMethod(ctx, e, "insertBefore", E_insertBefore, 2);
    DefMethod(ctx, e, "removeChild", E_removeChild, 1);
    DefMethod(ctx, e, "replaceChild", E_replaceChild, 2);
    DefMethod(ctx, e, "remove", E_remove, 0);
    DefMethod(ctx, e, "cloneNode", E_cloneNode, 1);
    DefMethod(ctx, e, "contains", E_contains, 1);
    DefMethod(ctx, e, "getElementsByTagName", E_getElementsByTagName, 1);
    DefMethod(ctx, e, "getElementsByClassName", E_getElementsByClassName, 1);
    DefMethod(ctx, e, "querySelector", E_querySelector, 1);
    DefMethod(ctx, e, "querySelectorAll", E_querySelectorAll, 1);
    DefMethod(ctx, e, "matches", E_matches, 1);
    DefAccessor(ctx, e, "tagName", G_tagName, NULL, NULL);
    DefAccessor(ctx, e, "nodeName", G_tagName, NULL, NULL);
    DefAccessor(ctx, e, "nodeType", G_nodeType, NULL, NULL);
    DefAccessor(ctx, e, "parentNode", G_parent, NULL, NULL);
    DefAccessor(ctx, e, "parentElement", G_parent, NULL, NULL);
    DefAccessor(ctx, e, "firstChild", G_first, NULL, NULL);
    DefAccessor(ctx, e, "lastChild", G_last, NULL, NULL);
    DefAccessor(ctx, e, "nextSibling", G_next, NULL, NULL);
    DefAccessor(ctx, e, "previousSibling", G_prev, NULL, NULL);
    DefAccessor(ctx, e, "firstElementChild", G_firstEl, NULL, NULL);
    DefAccessor(ctx, e, "lastElementChild", G_lastEl, NULL, NULL);
    DefAccessor(ctx, e, "nextElementSibling", G_nextEl, NULL, NULL);
    DefAccessor(ctx, e, "previousElementSibling", G_prevEl, NULL, NULL);
    DefAccessor(ctx, e, "children", G_children, NULL, NULL);
    DefAccessor(ctx, e, "childNodes", G_childNodes, NULL, NULL);
    DefAccessor(ctx, e, "innerHTML", G_innerHTML, S_innerHTML, NULL);
    DefAccessor(ctx, e, "outerHTML", G_outerHTML, NULL, NULL);
    DefAccessor(ctx, e, "textContent", G_text, S_text, NULL);
    DefAccessor(ctx, e, "innerText", G_text, S_text, NULL);
    DefAccessor(ctx, e, "value", G_value, S_value, NULL);
    DefAccessor(ctx, e, "checked", G_checked, S_checked, NULL);
    static const PCSTR reflect[][2] = {
        { "id", "id" }, { "className", "class" }, { "href", "href" }, { "src", "src" }, { "title", "title" }, { "name", "name" },
        { "type", "type" }, { "alt", "alt" }, { "placeholder", "placeholder" }, { "action", "action" }, { "method", "method" },
        { "target", "target" }, { "rel", "rel" }, { "lang", "lang" }, { "htmlFor", "for" }, { "width", "width" }, { "height", "height" },
        { "disabled", "?disabled" }, { "hidden", "?hidden" }, { "selected", "?selected" }, { "readOnly", "?readonly" },
        { "required", "?required" }, { "multiple", "?multiple" },
    };
    for (ULONG i = 0; i < ARRAYSIZE(reflect); i++) DefAccessor(ctx, e, reflect[i][0], G_reflect, S_reflect, reflect[i][1]);
    duk_dup(ctx, e);
    duk_put_prop_string(ctx, -3, "ElementProto");
    duk_put_global_string(ctx, "__ElementProto");
    /* text nodes */
    duk_push_object(ctx);
    duk_idx_t t = duk_get_top_index(ctx);
    DefAccessor(ctx, t, "nodeType", G_nodeType, NULL, NULL);
    DefAccessor(ctx, t, "nodeName", G_tagName, NULL, NULL);
    DefAccessor(ctx, t, "parentNode", G_parent, NULL, NULL);
    DefAccessor(ctx, t, "parentElement", G_parent, NULL, NULL);
    DefAccessor(ctx, t, "nextSibling", G_next, NULL, NULL);
    DefAccessor(ctx, t, "previousSibling", G_prev, NULL, NULL);
    DefAccessor(ctx, t, "textContent", G_text, S_text, NULL);
    DefAccessor(ctx, t, "nodeValue", G_text, S_text, NULL);
    DefAccessor(ctx, t, "data", G_text, S_text, NULL);
    DefMethod(ctx, t, "remove", E_remove, 0);
    DefMethod(ctx, t, "cloneNode", E_cloneNode, 1);
    duk_dup(ctx, t);
    duk_put_prop_string(ctx, -3, "TextProto");
    duk_put_global_string(ctx, "__TextProto");
    duk_pop(ctx);       /* the stash */

    /* document */
    duk_push_object(ctx);
    duk_idx_t d = duk_get_top_index(ctx);
    DefMethod(ctx, d, "getElementById", D_getElementById, 1);
    static const struct { PCSTR Name; int How; BOOLEAN One; } finders[] = {
        { "getElementsByTagName", FIND_TAG, FALSE }, { "getElementsByClassName", FIND_CLASS, FALSE }, { "getElementsByName", FIND_NAME, FALSE },
        { "querySelector", FIND_SELECTOR, TRUE }, { "querySelectorAll", FIND_SELECTOR, FALSE },
    };
    for (ULONG i = 0; i < ARRAYSIZE(finders); i++) {
        duk_push_c_function(ctx, D_find, 1);
        duk_push_int(ctx, finders[i].How); duk_put_prop_string(ctx, -2, "how");
        duk_push_boolean(ctx, finders[i].One); duk_put_prop_string(ctx, -2, "one");
        duk_put_prop_string(ctx, d, finders[i].Name);
    }
    DefMethod(ctx, d, "createElement", D_createElement, 1);
    DefMethod(ctx, d, "createTextNode", D_createTextNode, 1);
    for (int w = 0; w < 3; w++) {
        static const PCSTR names[] = { "documentElement", "head", "body" };
        duk_push_string(ctx, names[w]);
        duk_push_c_function(ctx, D_root, 0);
        duk_push_int(ctx, w); duk_put_prop_string(ctx, -2, "which");
        duk_def_prop(ctx, d, DUK_DEFPROP_HAVE_GETTER | DUK_DEFPROP_HAVE_CONFIGURABLE | DUK_DEFPROP_CONFIGURABLE);
    }
    DefAccessor(ctx, d, "title", D_getTitle, D_setTitle, NULL);
    DefAccessor(ctx, d, "URL", D_getUrl, NULL, NULL);
    DefAccessor(ctx, d, "documentURI", D_getUrl, NULL, NULL);
    duk_push_c_function(ctx, D_write, DUK_VARARGS); duk_put_prop_string(ctx, d, "write");
    duk_push_c_function(ctx, D_write, DUK_VARARGS); duk_push_true(ctx); duk_put_prop_string(ctx, -2, "ln"); duk_put_prop_string(ctx, d, "writeln");
    duk_push_int(ctx, 9); duk_put_prop_string(ctx, d, "nodeType");
    duk_put_global_string(ctx, "document");

    /* window functions */
    duk_push_c_function(ctx, W_alert, DUK_VARARGS); duk_put_global_string(ctx, "alert");
    duk_push_c_function(ctx, W_log, DUK_VARARGS); duk_put_global_string(ctx, "__log");
    duk_push_c_function(ctx, W_err, 1); duk_put_global_string(ctx, "__err");
    duk_push_c_function(ctx, W_navigate, 1); duk_put_global_string(ctx, "__navigate");
    duk_push_c_function(ctx, D_getUrl, 0); duk_put_global_string(ctx, "__url");
    duk_push_c_function(ctx, N_getStyle, 2); duk_put_global_string(ctx, "__getStyle");
    duk_push_c_function(ctx, N_setStyle, 3); duk_put_global_string(ctx, "__setStyle");
    duk_push_c_function(ctx, W_setTimer, DUK_VARARGS); duk_push_false(ctx); duk_put_prop_string(ctx, -2, "rep"); duk_put_global_string(ctx, "setTimeout");
    duk_push_c_function(ctx, W_setTimer, DUK_VARARGS); duk_push_true(ctx); duk_put_prop_string(ctx, -2, "rep"); duk_put_global_string(ctx, "setInterval");
    duk_push_c_function(ctx, W_clearTimer, 1); duk_put_global_string(ctx, "clearTimeout");
    duk_push_c_function(ctx, W_clearTimer, 1); duk_put_global_string(ctx, "clearInterval");

    if (duk_peval_string(ctx, Bootstrap) != 0) DbgPrint("Web: script setup failed: %s\n", duk_safe_to_string(ctx, -1));
    duk_pop(ctx);
}

/* ================================================================ running things */
static VOID Enter(WEBJS *J) { J->Started = KeQueryTickCount(); J->Running = TRUE; }
static VOID Leave(WEBJS *J) { J->Running = FALSE; }

static VOID Report(WEBJS *J, PCSTR What)
{
    duk_context *ctx = J->Ctx;
    J->Errors++;
    if (duk_is_error(ctx, -1)) {
        duk_get_prop_string(ctx, -1, "stack");
        DbgPrint("Web: %s: %s\n", What, duk_safe_to_string(ctx, -1));
        duk_pop(ctx);
    } else DbgPrint("Web: %s: %s\n", What, duk_safe_to_string(ctx, -1));
}

static VOID RunCode(WEBJS *J, PCSTR Code, ULONG Len, PCSTR Name)
{
    duk_context *ctx = J->Ctx;
    Enter(J);
    duk_push_lstring(ctx, Code, Len);
    duk_push_string(ctx, Name);
    if (duk_pcompile(ctx, DUK_COMPILE_EVAL) != 0) Report(J, "script error");
    else if (duk_pcall(ctx, 0) != 0) Report(J, "script error");
    duk_pop(ctx);
    Leave(J);
}

static WEBJS *JsNew(WDOC *D)
{
    WEBJS *J = ExAllocatePoolZero(NonPagedPool, sizeof(WEBJS), 'sJbW');
    if (!J) return NULL;
    J->D = D;
    J->Ctx = duk_create_heap(JsAlloc, JsRealloc, JsFree, J, JsFatal);
    if (!J->Ctx) { ExFreePool(J); return NULL; }
    SetupGlobals(J);
    D->Js = J;
    return J;
}

static BOOLEAN IsJsType(PCSTR t)
{
    if (!t || !*t) return TRUE;
    return !_stricmp(t, "text/javascript") || !_stricmp(t, "application/javascript") || !_stricmp(t, "module") ||
           !_stricmp(t, "text/ecmascript") || !_stricmp(t, "application/x-javascript");
}

/* every <script> in document order (scripts may add more as they go), on the loader's thread */
VOID WebJsRunScripts(WDOC *D, PCHAR (*Fetch)(PVOID Ctx, PCSTR Url, PULONG Len), PVOID FetchCtx)
{
    NLIST l = { 0 };
    Find(D->Root, FIND_TAG, "script", &l, FALSE);
    if (!l.N) { if (l.L) ApexJsFree(l.L); return; }
    WEBJS *J = D->Js ? D->Js : JsNew(D);
    if (!J) { ApexJsFree(l.L); return; }
    ULONGLONG t0 = KeQueryTickCount();
    ULONG ran = 0;
    for (ULONG i = 0; i < l.N && i < 200; i++) {
        WNODE *s = l.L[i];
        if (!IsJsType(WebAttr(s, "type"))) continue;
        PCSTR src = WebAttr(s, "src");
        PCHAR code = NULL;
        ULONG len = 0;
        CHAR name[HTTP_URL_MAX];
        if (src && *src) {
            HttpResolveUrl(D->Url, src, name, sizeof(name));
            code = Fetch ? Fetch(FetchCtx, name, &len) : NULL;
            if (!code) { DbgPrint("Web: script %s couldn't be loaded\n", name); continue; }
        } else {
            SBUF b = { 0 };
            if (s->Value) Put(&b, s->Value, s->ValueLen); else TextOf(&b, s);
            code = b.B;
            len = b.N;
            strcpy(name, "inline script");
            if (!code) continue;
        }
        J->WriteLen = 0;
        RunCode(J, code, len, name);
        ApexJsFree(code);
        ran++;
        /* document.write: what it wrote goes in after the script */
        if (J->WriteLen && s->Parent) {
            ParseInto(D, s->Parent, s->Next, J->Write, J->WriteLen);
            /* scripts it wrote run too */
            NLIST more = { 0 };
            Find(D->Root, FIND_TAG, "script", &more, FALSE);
            if (more.N > l.N) { ApexJsFree(l.L); l = more; } else if (more.L) ApexJsFree(more.L);
            J->WriteLen = 0;
        }
    }
    if (l.L) ApexJsFree(l.L);
    /* the page is loaded */
    duk_context *ctx = J->Ctx;
    Enter(J);
    duk_peval_string_noresult(ctx, "document.readyState='interactive';__fireDoc('DOMContentLoaded');document.readyState='complete';__fireWin('load');"
                                   "if(document.body&&document.body.getAttribute('onload'))try{new Function(document.body.getAttribute('onload'))();}catch(e){__err(e);}");
    Leave(J);
    J->Dirty = FALSE;          /* the page is styled after this anyway */
    DbgPrint("Web: %u scripts ran in %u ms (%u errors)\n", ran, (ULONG)(KeQueryTickCount() - t0), J->Errors);
}

/* an event on an element (the browser's own clicks, typing and submits); FALSE: the page cancelled it */
BOOLEAN WebJsEvent(WDOC *D, WNODE *Target, PCSTR Type)
{
    WEBJS *J = D ? D->Js : NULL;
    if (!J || !Target) return TRUE;
    duk_context *ctx = J->Ctx;
    Enter(J);
    duk_get_global_string(ctx, "__fire");
    PushNode(ctx, Target);
    duk_push_string(ctx, Type);
    BOOLEAN go = TRUE;
    if (duk_pcall(ctx, 2) != 0) Report(J, "event handler error");
    else go = duk_to_boolean(ctx, -1);
    duk_pop(ctx);
    Leave(J);
    return go;
}

/* timers that are due; TRUE when something ran */
BOOLEAN WebJsTick(WDOC *D)
{
    WEBJS *J = D ? D->Js : NULL;
    if (!J) return FALSE;
    duk_context *ctx = J->Ctx;
    ULONGLONG now = KeQueryTickCount();
    BOOLEAN ran = FALSE;
    for (int i = 0; i < JS_TIMERS; i++) {
        JSTIMER *t = &J->Timers[i];
        if (!t->Id || now < t->Due) continue;
        ULONG id = t->Id;
        if (t->Interval) t->Due = now + t->Interval; else t->Id = 0;
        duk_push_global_stash(ctx);
        duk_get_prop_string(ctx, -1, "timers");
        duk_get_prop_index(ctx, -1, id);
        if (!t->Interval && !t->Id) duk_del_prop_index(ctx, -2, id);
        Enter(J);
        if (duk_is_function(ctx, -1)) { if (duk_pcall(ctx, 0) != 0) Report(J, "timer error"); }
        else if (duk_is_string(ctx, -1)) {
            duk_size_t n;
            PCSTR code = duk_get_lstring(ctx, -1, &n);
            if (duk_pcompile_lstring(ctx, DUK_COMPILE_EVAL, code, n) != 0 || duk_pcall(ctx, 0) != 0) Report(J, "timer error");
            duk_pop(ctx);
        }
        Leave(J);
        duk_pop_3(ctx);
        ran = TRUE;
    }
    return ran;
}

BOOLEAN WebJsTakeDirty(WDOC *D)
{
    WEBJS *J = D ? D->Js : NULL;
    if (!J || !J->Dirty) return FALSE;
    J->Dirty = FALSE;
    return TRUE;
}

BOOLEAN WebJsTakeNavigation(WDOC *D, PCHAR Url, ULONG Size)
{
    WEBJS *J = D ? D->Js : NULL;
    if (!J || !J->Navigate[0]) return FALSE;
    strncpy(Url, J->Navigate, Size - 1);
    Url[Size - 1] = 0;
    J->Navigate[0] = 0;
    return TRUE;
}

BOOLEAN WebJsTakeAlert(WDOC *D, PCHAR Text, ULONG Size)
{
    WEBJS *J = D ? D->Js : NULL;
    if (!J || !J->AlertPending) return FALSE;
    strncpy(Text, J->Alert, Size - 1);
    Text[Size - 1] = 0;
    J->AlertPending = FALSE;
    return TRUE;
}

BOOLEAN WebJsHasTimers(WDOC *D)
{
    WEBJS *J = D ? D->Js : NULL;
    if (!J) return FALSE;
    for (int i = 0; i < JS_TIMERS; i++) if (J->Timers[i].Id) return TRUE;
    return FALSE;
}

VOID WebJsFree(WDOC *D)
{
    WEBJS *J = D ? D->Js : NULL;
    if (!J) return;
    duk_destroy_heap(J->Ctx);
    if (J->Write) ApexJsFree(J->Write);
    ExFreePool(J);
    D->Js = NULL;
}
