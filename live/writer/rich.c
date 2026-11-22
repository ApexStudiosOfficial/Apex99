/*
 * rich.c - Apex Journal Writer's text (Milestone 32): what you see is what's published.
 *
 * One buffer of UTF-8 with a look per byte (RATTR): bold, italic, underline, strike, code and a
 * link, and on each paragraph's '\n' the paragraph's style and alignment. A picture or a divider
 * is a character of its own (RT_PICTURE, RT_DIVIDER) in a paragraph by itself. The buffer always
 * ends with a '\n', the last paragraph's, which can't be deleted.
 */
#include "writer.h"

const RTHEME RtEditTheme = { RGB(255, 255, 255), RGB(30, 34, 40), RGB(31, 56, 100), RGB(0, 102, 204), RGB(90, 96, 108),
                             RGB(240, 242, 245), RGB(200, 204, 212), DF_BODY, DF_HEADINGS };

#define INDENT_LIST  30
#define INDENT_QUOTE 26
#define PARA_GAP     10

/* ------------------------------------------------------------ the buffer */
static BOOLEAN Grow(RTEXT *t, ULONG Need)
{
    if (Need <= t->Cap) return TRUE;
    ULONG cap = MAX(Need + 256, t->Cap * 2);
    PCHAR nt = OfcAlloc(cap + 1);
    RATTR *na = OfcAlloc(cap * sizeof(RATTR));
    LONG *nx = OfcAlloc((cap + 1) * sizeof(LONG));
    if (!nt || !na || !nx) { if (nt) ExFreePool(nt); if (na) ExFreePool(na); if (nx) ExFreePool(nx); return FALSE; }
    if (t->Text) { memcpy(nt, t->Text, t->Len); ExFreePool(t->Text); }
    if (t->Attr) { memcpy(na, t->Attr, t->Len * sizeof(RATTR)); ExFreePool(t->Attr); }
    if (t->Xs) ExFreePool(t->Xs);
    t->Text = nt; t->Attr = na; t->Xs = nx; t->Cap = cap;
    return TRUE;
}

VOID RtInit(RTEXT *t)
{
    memset(t, 0, sizeof(*t));
    t->Theme = &RtEditTheme;
    Grow(t, 256);
    t->Text[0] = '\n';
    t->Len = 1;
    t->Dirty = TRUE;
}

static VOID FreeUndo(RTEXT *t)
{
    for (ULONG i = 0; i < t->UndoCount; i++) { ExFreePool(t->Undo[i].Text); ExFreePool(t->Undo[i].Attr); }
    for (ULONG i = 0; i < t->RedoCount; i++) { ExFreePool(t->Redo[i].Text); ExFreePool(t->Redo[i].Attr); }
    t->UndoCount = t->RedoCount = 0;
}

VOID RtClear(RTEXT *t)
{
    FreeUndo(t);
    for (int i = 0; i < RT_LINKS; i++) if (t->Links[i]) { ExFreePool(t->Links[i]); t->Links[i] = NULL; }
    for (int i = 0; i < RT_PICS; i++) if (t->Pics[i]) { OfcPicFree(&t->Pics[i]->P); ExFreePool(t->Pics[i]); t->Pics[i] = NULL; }
    t->Len = 1;
    t->Text[0] = '\n';
    memset(t->Attr, 0, sizeof(RATTR));
    t->Caret = t->Anchor = 0;
    t->TypeF = t->TypeLink = 0;
    t->Dirty = TRUE;
}

VOID RtFree(RTEXT *t)
{
    RtClear(t);
    if (t->Text) ExFreePool(t->Text);
    if (t->Attr) ExFreePool(t->Attr);
    if (t->Xs) ExFreePool(t->Xs);
    if (t->Lines) ExFreePool(t->Lines);
    memset(t, 0, sizeof(*t));
}

static ULONG SelA(RTEXT *t) { return MIN(t->Caret, t->Anchor); }
static ULONG SelB(RTEXT *t) { return MAX(t->Caret, t->Anchor); }
BOOLEAN RtHasSel(RTEXT *t) { return t->Caret != t->Anchor; }
static ULONG ParaStart(RTEXT *t, ULONG i) { while (i && t->Text[i - 1] != '\n') i--; return i; }
static ULONG ParaEnd(RTEXT *t, ULONG i) { while (i < t->Len - 1 && t->Text[i] != '\n') i++; return i; }   /* its '\n' */
UCHAR RtParaAt(RTEXT *t, ULONG i) { return t->Attr[ParaEnd(t, MIN(i, t->Len - 1))].Para; }

static ULONG Next(RTEXT *t, ULONG i) { return i < t->Len ? OfcNextChar(t->Text, i, t->Len) : i; }
static ULONG Prev(RTEXT *t, ULONG i) { return i ? OfcPrevChar(t->Text, i) : 0; }

/* typing takes the look of the character before the caret */
static VOID PickUpLook(RTEXT *t)
{
    ULONG i = t->Caret;
    if (i && t->Text[i - 1] != '\n' && t->Text[i - 1] != RT_PICTURE && t->Text[i - 1] != RT_DIVIDER) {
        ULONG p = Prev(t, i);
        t->TypeF = t->Attr[p].F;
        t->TypeLink = t->Attr[p].Link;
        /* a link doesn't go on past its end */
        if (t->TypeLink && (i >= t->Len - 1 || t->Attr[i].Link != t->TypeLink)) t->TypeLink = 0;
    } else { t->TypeF = 0; t->TypeLink = 0; }
}

VOID RtPickUp(RTEXT *t) { t->Typing = FALSE; PickUpLook(t); }

/* ------------------------------------------------------------ undo */
VOID RtPushUndo(RTEXT *t)
{
    if (t->UndoCount == ARRAYSIZE(t->Undo)) {
        ExFreePool(t->Undo[0].Text); ExFreePool(t->Undo[0].Attr);
        memmove(t->Undo, t->Undo + 1, sizeof(t->Undo[0]) * (ARRAYSIZE(t->Undo) - 1));
        t->UndoCount--;
    }
    PCHAR s = OfcAlloc(t->Len + 1);
    RATTR *a = OfcAlloc(t->Len * sizeof(RATTR));
    if (!s || !a) { if (s) ExFreePool(s); if (a) ExFreePool(a); return; }
    memcpy(s, t->Text, t->Len);
    memcpy(a, t->Attr, t->Len * sizeof(RATTR));
    t->Undo[t->UndoCount].Text = s;
    t->Undo[t->UndoCount].Attr = a;
    t->Undo[t->UndoCount].Len = t->Len;
    t->Undo[t->UndoCount].Caret = t->Caret;
    t->UndoCount++;
    for (ULONG i = 0; i < t->RedoCount; i++) { ExFreePool(t->Redo[i].Text); ExFreePool(t->Redo[i].Attr); }
    t->RedoCount = 0;
}

static BOOLEAN Swap(RTEXT *t, BOOLEAN IsUndo)
{
    ULONG *from = IsUndo ? &t->UndoCount : &t->RedoCount, *to = IsUndo ? &t->RedoCount : &t->UndoCount;
    __typeof__(t->Undo[0]) *fa = IsUndo ? t->Undo : t->Redo, *ta = IsUndo ? t->Redo : t->Undo;
    if (!*from) return FALSE;
    __typeof__(t->Undo[0]) s = fa[--*from];
    if (*to < ARRAYSIZE(t->Undo)) {
        PCHAR c = OfcAlloc(t->Len + 1);
        RATTR *a = OfcAlloc(t->Len * sizeof(RATTR));
        if (c && a) {
            memcpy(c, t->Text, t->Len); memcpy(a, t->Attr, t->Len * sizeof(RATTR));
            ta[*to].Text = c; ta[*to].Attr = a; ta[*to].Len = t->Len; ta[*to].Caret = t->Caret;
            (*to)++;
        } else { if (c) ExFreePool(c); if (a) ExFreePool(a); }
    }
    if (Grow(t, s.Len + 1)) {
        memcpy(t->Text, s.Text, s.Len);
        memcpy(t->Attr, s.Attr, s.Len * sizeof(RATTR));
        t->Len = s.Len;
        t->Caret = t->Anchor = MIN(s.Caret, t->Len - 1);
    }
    ExFreePool(s.Text);
    ExFreePool(s.Attr);
    t->Dirty = TRUE;
    t->Typing = FALSE;
    PickUpLook(t);
    return TRUE;
}
BOOLEAN RtUndo(RTEXT *t) { return Swap(t, TRUE); }
BOOLEAN RtRedo(RTEXT *t) { return Swap(t, FALSE); }

/* ------------------------------------------------------------ changing it */
static VOID Delete(RTEXT *t, ULONG a, ULONG b)
{
    b = MIN(b, t->Len - 1);                                     /* the last '\n' stays */
    if (b <= a) return;
    /* the paragraph the deletion starts in keeps its style */
    ULONG t1 = ParaEnd(t, a);
    UCHAR keep = t->Attr[t1].Para;
    BOOLEAN spans = t1 < b;
    memmove(t->Text + a, t->Text + b, t->Len - b);
    memmove(t->Attr + a, t->Attr + b, (t->Len - b) * sizeof(RATTR));
    t->Len -= b - a;
    if (spans) t->Attr[ParaEnd(t, a)].Para = keep;
    t->Caret = t->Anchor = a;
    t->Dirty = TRUE;
}

VOID RtDeleteSel(RTEXT *t) { if (RtHasSel(t)) Delete(t, SelA(t), SelB(t)); }

static BOOLEAN InsertRaw(RTEXT *t, PCSTR s, ULONG n, RATTR Look)
{
    if (!Grow(t, t->Len + n + 1)) return FALSE;
    ULONG at = t->Caret;
    UCHAR para = RtParaAt(t, at);
    memmove(t->Text + at + n, t->Text + at, t->Len - at);
    memmove(t->Attr + at + n, t->Attr + at, (t->Len - at) * sizeof(RATTR));
    for (ULONG i = 0; i < n; i++) {
        t->Text[at + i] = s[i] == '\r' ? ' ' : s[i] == '\t' ? ' ' : s[i];
        t->Attr[at + i] = Look;
        if (s[i] == '\n') { t->Attr[at + i].F = 0; t->Attr[at + i].Link = 0; t->Attr[at + i].Para = para; }
    }
    t->Len += n;
    t->Caret = t->Anchor = at + n;
    t->Dirty = TRUE;
    return TRUE;
}

BOOLEAN RtInsert(RTEXT *t, PCSTR s, ULONG n)
{
    RtDeleteSel(t);
    RATTR look = { t->TypeF, t->TypeLink, 0, 0 };
    return InsertRaw(t, s, n, look);
}

VOID RtInsertSpecial(RTEXT *t, CHAR Kind, UCHAR Pic)
{
    RtPushUndo(t);
    RtDeleteSel(t);
    ULONG ps = ParaStart(t, t->Caret), pe = ParaEnd(t, t->Caret);
    RATTR none = { 0 };
    if (t->Caret > ps || pe > ps) {                              /* not an empty paragraph: give it one */
        if (t->Caret > ps && t->Caret < pe) InsertRaw(t, "\n", 1, none);
        else if (t->Caret == ps) { InsertRaw(t, "\n", 1, none); t->Caret = t->Anchor = ps; }
        else InsertRaw(t, "\n", 1, none);
    }
    ULONG at = t->Caret;
    CHAR c = Kind;
    InsertRaw(t, &c, 1, none);
    t->Attr[at].Pic = Pic;
    t->Attr[ParaEnd(t, at)].Para = RP_NORMAL;
    /* a paragraph after it to type in */
    t->Caret = t->Anchor = ParaEnd(t, at);
    if (t->Caret == t->Len - 1 || t->Text[t->Caret + 1] == RT_PICTURE || t->Text[t->Caret + 1] == RT_DIVIDER) {
        InsertRaw(t, "\n", 1, none);
        t->Attr[t->Caret - 1].Para = RP_NORMAL;
        t->Attr[ParaEnd(t, t->Caret)].Para = RP_NORMAL;
    } else t->Caret = t->Anchor = t->Caret + 1;
    t->Typing = FALSE;
    PickUpLook(t);
}

static VOID Enter(RTEXT *t)
{
    ULONG ps = ParaStart(t, t->Caret), pe = ParaEnd(t, t->Caret);
    UCHAR para = t->Attr[pe].Para, st = RP_STYLE(para);
    /* Enter in an empty list item or quote ends the list */
    if (ps == pe && (st == RP_BULLET || st == RP_NUMBER || st == RP_QUOTE)) { t->Attr[pe].Para = para & 0x30; t->Dirty = TRUE; return; }
    BOOLEAN atEnd = t->Caret == pe;
    RATTR none = { 0 };
    InsertRaw(t, "\n", 1, none);
    /* after a heading comes ordinary text */
    if (atEnd && (st == RP_H1 || st == RP_H2 || st == RP_H3)) t->Attr[ParaEnd(t, t->Caret)].Para = RP_NORMAL | (para & 0x30);
}

/* ------------------------------------------------------------ looks */
static BOOLEAN Plain(CHAR c) { return c != '\n' && c != RT_PICTURE && c != RT_DIVIDER; }

BOOLEAN RtHas(RTEXT *t, UCHAR Flag)
{
    if (!RtHasSel(t)) return (t->TypeF & Flag) != 0;
    BOOLEAN any = FALSE;
    for (ULONG i = SelA(t); i < SelB(t); i++) if (Plain(t->Text[i])) { if (!(t->Attr[i].F & Flag)) return FALSE; any = TRUE; }
    return any;
}

VOID RtToggle(RTEXT *t, UCHAR Flag)
{
    if (!RtHasSel(t)) { t->TypeF ^= Flag; return; }
    RtPushUndo(t);
    BOOLEAN on = !RtHas(t, Flag);
    for (ULONG i = SelA(t); i < SelB(t); i++) if (Plain(t->Text[i])) { if (on) t->Attr[i].F |= Flag; else t->Attr[i].F &= ~Flag; }
    t->Dirty = TRUE;
    t->Typing = FALSE;
}

VOID RtClearFormat(RTEXT *t)
{
    RtPushUndo(t);
    t->TypeF = 0;
    for (ULONG i = SelA(t); i < SelB(t); i++) if (Plain(t->Text[i])) t->Attr[i].F = 0;
    t->Dirty = TRUE;
}

VOID RtSetPara(RTEXT *t, UCHAR Style)
{
    RtPushUndo(t);
    ULONG a = SelA(t), b = SelB(t);
    BOOLEAN all = TRUE;                                          /* already that style: a list button turns it off */
    for (ULONG i = ParaEnd(t, a); ; i = ParaEnd(t, i + 1)) { if (RP_STYLE(t->Attr[i].Para) != Style) all = FALSE; if (i >= b || i >= t->Len - 1) break; }
    UCHAR to = all && (Style == RP_BULLET || Style == RP_NUMBER || Style == RP_QUOTE || Style == RP_CODE) ? RP_NORMAL : Style;
    for (ULONG i = ParaEnd(t, a); ; i = ParaEnd(t, i + 1)) {
        t->Attr[i].Para = (t->Attr[i].Para & 0x30) | to;
        if (i >= b || i >= t->Len - 1) break;
    }
    t->Dirty = TRUE;
    t->Typing = FALSE;
}

VOID RtSetAlign(RTEXT *t, UCHAR Align)
{
    RtPushUndo(t);
    ULONG a = SelA(t), b = SelB(t);
    for (ULONG i = ParaEnd(t, a); ; i = ParaEnd(t, i + 1)) {
        t->Attr[i].Para = (UCHAR)((t->Attr[i].Para & 15) | (Align << 4));
        if (i >= b || i >= t->Len - 1) break;
    }
    t->Dirty = TRUE;
}

PCSTR RtLinkAt(RTEXT *t, ULONG i)
{
    if (i >= t->Len) return NULL;
    UCHAR l = t->Attr[i].Link;
    if (!l && i) l = t->Attr[i - 1].Link;
    return l && t->Links[l] ? t->Links[l] : NULL;
}

VOID RtSetLink(RTEXT *t, PCSTR Url)
{
    RtPushUndo(t);
    ULONG a = SelA(t), b = SelB(t);
    if (a == b) {                                               /* no selection: the link the caret is in */
        UCHAR l = t->Attr[a].Link ? t->Attr[a].Link : a ? t->Attr[a - 1].Link : 0;
        if (!l) return;
        while (a && t->Attr[a - 1].Link == l) a--;
        while (b < t->Len && t->Attr[b].Link == l) b++;
    }
    UCHAR idx = 0;
    if (Url && *Url) {
        for (UCHAR i = 1; i < RT_LINKS; i++) if (t->Links[i] && !strcmp(t->Links[i], Url)) { idx = i; break; }
        if (!idx) {
            /* a free slot: one no character uses any more */
            for (UCHAR i = 1; i < RT_LINKS && !idx; i++) {
                BOOLEAN used = FALSE;
                if (t->Links[i]) for (ULONG k = 0; k < t->Len && !used; k++) if (t->Attr[k].Link == i && (k < a || k >= b)) used = TRUE;
                if (!used) { if (t->Links[i]) ExFreePool(t->Links[i]); t->Links[i] = OfcStrDup(Url); idx = t->Links[i] ? i : 0; }
            }
        }
        if (!idx) return;
    }
    for (ULONG i = a; i < b; i++) if (Plain(t->Text[i])) t->Attr[i].Link = idx;
    t->Dirty = TRUE;
}

VOID RtSelectAll(RTEXT *t) { t->Anchor = 0; t->Caret = t->Len - 1; }

ULONG RtSelText(RTEXT *t, PCHAR Out, ULONG Size)
{
    ULONG n = 0;
    for (ULONG i = SelA(t); i < SelB(t) && n + 1 < Size; i++) {
        CHAR c = t->Text[i];
        if (c == RT_PICTURE || c == RT_DIVIDER) continue;
        Out[n++] = c;
    }
    Out[n] = 0;
    return n;
}

ULONG RtWords(RTEXT *t)
{
    ULONG w = 0;
    BOOLEAN in = FALSE;
    for (ULONG i = 0; i < t->Len; i++) {
        BOOLEAN word = OfcIsWord(t->Text[i]);
        if (word && !in) w++;
        in = word;
    }
    return w;
}

int RtAddPicture(RTEXT *t, PCWSTR File)
{
    int k = -1;
    for (int i = 0; i < RT_PICS; i++) {
        if (!t->Pics[i]) { k = i; break; }
        BOOLEAN used = FALSE;
        for (ULONG c = 0; c < t->Len && !used; c++) if (t->Text[c] == RT_PICTURE && t->Attr[c].Pic == i) used = TRUE;
        if (!used) { OfcPicFree(&t->Pics[i]->P); ExFreePool(t->Pics[i]); t->Pics[i] = NULL; k = i; break; }
    }
    if (k < 0) return -1;
    RPIC *p = OfcAlloc(sizeof(RPIC));
    if (!p) return -1;
    if (!OfcPicLoadFile(&p->P, File)) { ExFreePool(p); return -1; }
    OfcLeafUtf8(File, p->Name, sizeof(p->Name));
    t->Pics[k] = p;
    return k;
}

/* ------------------------------------------------------------ the caret */
static ULONG LineOf(RTEXT *t, ULONG i)
{
    ULONG lo = 0, hi = t->LineCount;
    while (hi - lo > 1) { ULONG m = (lo + hi) / 2; if (t->Lines[m].Start <= i) lo = m; else hi = m; }
    return lo;
}

static ULONG AtX(RTEXT *t, ULONG Line, LONG x)
{
    RLINE *l = &t->Lines[Line];
    ULONG best = l->Start;
    LONG bd = 0x7FFFFFFF;
    for (ULONG i = l->Start; i <= l->End; i = Next(t, i)) {
        LONG d = t->Xs[i] - x;
        if (d < 0) d = -d;
        if (d < bd) { bd = d; best = i; }
        if (i == l->End) break;
    }
    return best;
}

ULONG RtHit(RTEXT *t, LONG x, LONG y)
{
    if (t->Dirty) RtLayout(t, t->Width);
    if (!t->LineCount) return 0;
    ULONG k = 0;
    while (k + 1 < t->LineCount && y >= t->Lines[k + 1].Y) k++;
    return AtX(t, k, x);
}

BOOLEAN RtCaretPos(RTEXT *t, PLONG X, PLONG Y, PLONG H)
{
    if (t->Dirty) RtLayout(t, t->Width);
    if (!t->LineCount) return FALSE;
    RLINE *l = &t->Lines[LineOf(t, t->Caret)];
    *X = t->Xs[t->Caret];
    *Y = l->Y;
    *H = l->H;
    return TRUE;
}

static VOID Move(RTEXT *t, ULONG To, BOOLEAN Extend)
{
    t->Caret = MIN(To, t->Len - 1);
    if (!Extend) t->Anchor = t->Caret;
    t->Typing = FALSE;
    PickUpLook(t);
}

BOOLEAN RtKey(RTEXT *t, PKEY_EVENT k)
{
    if (k->Up) return FALSE;
    if (t->Dirty) RtLayout(t, t->Width);
    BOOLEAN ext = k->Shift;
    if (k->Ctrl) {
        switch (k->Code) {
        case 0x1E: RtSelectAll(t); return TRUE;                                 /* Ctrl+A */
        case 0x30: RtToggle(t, RF_BOLD); return TRUE;                           /* Ctrl+B */
        case 0x17: RtToggle(t, RF_ITALIC); return TRUE;                         /* Ctrl+I */
        case 0x16: RtToggle(t, RF_UNDER); return TRUE;                          /* Ctrl+U */
        case 0x2C: return RtUndo(t);                                            /* Ctrl+Z */
        case 0x15: return RtRedo(t);                                            /* Ctrl+Y */
        case 0x2E: case 0x2D: {                                                 /* Ctrl+C, Ctrl+X */
            if (!RtHasSel(t)) return FALSE;
            ULONG n = SelB(t) - SelA(t) + 1;
            PCHAR b = OfcAlloc(n + 1);
            if (b) { ULONG m = RtSelText(t, b, n + 1); ShSetClipboardText(b, m); ExFreePool(b); }
            if (k->Code == 0x2D) { RtPushUndo(t); RtDeleteSel(t); }
            return TRUE;
        }
        case 0x2F: {                                                            /* Ctrl+V */
            ULONG n;
            PCSTR c = ShGetClipboardText(&n);
            if (!c) return FALSE;
            RtPushUndo(t);
            t->Typing = FALSE;
            return RtInsert(t, c, n);
        }
        case 0x4B: {                                                            /* a word left */
            ULONG i = t->Caret;
            while (i && !OfcIsWord(t->Text[i - 1])) i--;
            while (i && OfcIsWord(t->Text[i - 1])) i--;
            Move(t, i, ext);
            return TRUE;
        }
        case 0x4D: {
            ULONG i = t->Caret;
            while (i < t->Len - 1 && OfcIsWord(t->Text[i])) i++;
            while (i < t->Len - 1 && !OfcIsWord(t->Text[i])) i++;
            Move(t, i, ext);
            return TRUE;
        }
        case 0x47: Move(t, 0, ext); return TRUE;
        case 0x4F: Move(t, t->Len - 1, ext); return TRUE;
        }
        return FALSE;
    }
    ULONG line = t->LineCount ? LineOf(t, t->Caret) : 0;
    switch (k->Code) {
    case 0x4B: if (RtHasSel(t) && !ext) Move(t, SelA(t), FALSE); else Move(t, Prev(t, t->Caret), ext); return TRUE;
    case 0x4D: if (RtHasSel(t) && !ext) Move(t, SelB(t), FALSE); else Move(t, Next(t, t->Caret), ext); return TRUE;
    case 0x48: if (line) Move(t, AtX(t, line - 1, t->Xs[t->Caret]), ext); else Move(t, 0, ext); return TRUE;
    case 0x50: if (line + 1 < t->LineCount) Move(t, AtX(t, line + 1, t->Xs[t->Caret]), ext); else Move(t, t->Len - 1, ext); return TRUE;
    case 0x47: Move(t, t->Lines[line].Start, ext); return TRUE;
    case 0x4F: Move(t, t->Lines[line].End, ext); return TRUE;
    case 0x49: case 0x51: {
        LONG y = t->Lines[line].Y + (k->Code == 0x49 ? -400 : 400);
        Move(t, RtHit(t, t->Xs[t->Caret], MAX(0, y)), ext);
        return TRUE;
    }
    case 0x53:                                                                  /* Delete */
        RtPushUndo(t);
        if (RtHasSel(t)) RtDeleteSel(t);
        else Delete(t, t->Caret, Next(t, t->Caret));
        t->Typing = FALSE;
        return TRUE;
    }
    if (k->Ch == '\b') {
        RtPushUndo(t);
        t->Typing = FALSE;
        if (RtHasSel(t)) { RtDeleteSel(t); PickUpLook(t); return TRUE; }
        ULONG ps = ParaStart(t, t->Caret);
        UCHAR st = RP_STYLE(RtParaAt(t, t->Caret));
        if (t->Caret == ps && st != RP_NORMAL) { t->Attr[ParaEnd(t, ps)].Para &= 0x30; t->Dirty = TRUE; return TRUE; }
        if (!t->Caret) return FALSE;
        Delete(t, Prev(t, t->Caret), t->Caret);
        PickUpLook(t);
        return TRUE;
    }
    if (k->Ch == '\n') { RtPushUndo(t); t->Typing = FALSE; RtDeleteSel(t); Enter(t); return TRUE; }
    if ((UCHAR)k->Ch >= 32) {
        CHAR c = k->Ch;
        if (!t->Typing || c == ' ' || RtHasSel(t)) RtPushUndo(t);
        t->Typing = TRUE;
        return RtInsert(t, &c, 1);
    }
    return FALSE;
}

/* ------------------------------------------------------------ layout */
static UCHAR SizeOf(UCHAR St) { return St == RP_H1 ? 24 : St == RP_H2 ? 18 : St == RP_H3 ? 14 : St == RP_CODE ? 10 : 12; }
static PAPXFONT FontFor(RTEXT *t, UCHAR St, UCHAR F)
{
    BOOLEAN head = St == RP_H1 || St == RP_H2 || St == RP_H3;
    UCHAR fam = St == RP_CODE || (F & RF_CODE) ? DF_CODE : head ? t->Theme->Head : t->Theme->Body;
    return OfcFont(fam, (F & RF_CODE) && !head ? 11 : SizeOf(St), head || (F & RF_BOLD), St == RP_QUOTE ? !(F & RF_ITALIC) : (F & RF_ITALIC) != 0);
}

static LONG PicHeight(RTEXT *t, UCHAR Pic, LONG Width, PLONG W)
{
    RPIC *p = Pic < RT_PICS ? t->Pics[Pic] : NULL;
    if (!p || !p->P.W || !p->P.H) { *W = MIN(Width, 200); return 120; }
    LONG w = MIN(p->P.W, Width);
    *W = w;
    return (LONG)((LONGLONG)p->P.H * w / p->P.W);
}

static BOOLEAN AddLine(RTEXT *t, ULONG s, ULONG e, LONG y, LONG h, LONG base, LONG x0)
{
    if (t->LineCount == t->LineCap) {
        ULONG cap = t->LineCap ? t->LineCap * 2 : 64;
        RLINE *n = OfcAlloc(cap * sizeof(RLINE));
        if (!n) return FALSE;
        if (t->Lines) { memcpy(n, t->Lines, t->LineCount * sizeof(RLINE)); ExFreePool(t->Lines); }
        t->Lines = n;
        t->LineCap = cap;
    }
    t->Lines[t->LineCount++] = (RLINE){ s, e, y, h, base, x0 };
    return TRUE;
}

VOID RtLayout(RTEXT *t, LONG Width)
{
    t->Width = Width = MAX(Width, 120);
    t->LineCount = 0;
    LONG y = 0;
    for (ULONG ps = 0; ps < t->Len; ) {
        ULONG pe = ParaEnd(t, ps);
        UCHAR para = t->Attr[pe].Para, st = RP_STYLE(para), al = RP_ALIGN(para);
        LONG indent = st == RP_BULLET || st == RP_NUMBER ? INDENT_LIST : st == RP_QUOTE ? INDENT_QUOTE : st == RP_CODE ? 12 : 0;
        LONG avail = Width - indent - (st == RP_CODE ? 12 : 0);
        if (st == RP_H1 || st == RP_H2) y += st == RP_H1 ? 10 : 6;
        if (pe > ps && (t->Text[ps] == RT_PICTURE || t->Text[ps] == RT_DIVIDER)) {
            LONG w = Width, h = 22;
            if (t->Text[ps] == RT_PICTURE) h = PicHeight(t, t->Attr[ps].Pic, Width, &w) + 8;
            LONG x0 = al == 1 ? (Width - w) / 2 : al == 2 ? Width - w : 0;
            if (t->Text[ps] == RT_DIVIDER) x0 = 0;
            t->Xs[ps] = x0;
            for (ULONG i = ps + 1; i <= pe; i++) t->Xs[i] = x0 + w;
            AddLine(t, ps, pe, y, h, h - 4, x0);
            y += h + PARA_GAP;
            ps = pe + 1;
            continue;
        }
        PAPXFONT pf = FontFor(t, st, 0);
        ULONG ls = ps;
        while (TRUE) {
            /* one line: as many characters as fit, broken after a space */
            LONG x = 0, asc = pf->Ascent, desc = pf->LineHeight - pf->Ascent;
            ULONG i = ls, brk = 0;
            LONG xbrk = 0;
            while (i < pe) {
                ULONG n = Next(t, i);
                PAPXFONT f = FontFor(t, st, t->Attr[i].F);
                LONG w = FontMeasureN(f, t->Text + i, n - i);
                if (x + w > avail && i > ls) break;
                t->Xs[i] = x;
                x += w;
                asc = MAX(asc, f->Ascent);
                desc = MAX(desc, f->LineHeight - f->Ascent);
                if (t->Text[i] == ' ') { brk = n; xbrk = x; }
                i = n;
            }
            ULONG end = i;
            LONG lw = x;
            if (i < pe && brk > ls) { end = brk; lw = xbrk; }
            LONG x0 = indent + (al == 1 ? (avail - lw) / 2 : al == 2 ? avail - lw : 0);
            for (ULONG k = ls; k < end; k++) t->Xs[k] += x0;
            t->Xs[end] = x0 + lw;
            LONG h = asc + desc + (st == RP_CODE ? 2 : 4);
            AddLine(t, ls, end, y, h, asc + 2, x0);
            y += h;
            if (end >= pe) break;
            ls = end;
        }
        y += st == RP_BULLET || st == RP_NUMBER || st == RP_CODE ? (pe + 1 < t->Len && RP_STYLE(t->Attr[ParaEnd(t, pe + 1)].Para) == st ? 2 : PARA_GAP) : PARA_GAP;
        ps = pe + 1;
    }
    t->Xs[t->Len] = t->Len ? t->Xs[t->Len - 1] : 0;
    t->Height = y;
    t->Dirty = FALSE;
}

/* ------------------------------------------------------------ painting */
VOID RtPaint(RTEXT *t, PSURFACE s, LONG X, LONG Y, BOOLEAN Focused, BOOLEAN CaretOn)
{
    if (t->Dirty) RtLayout(t, t->Width);
    const RTHEME *th = t->Theme;
    RECT clip = s->Clip;
    ULONG a = SelA(t), b = SelB(t);
    int number = 0;
    for (ULONG li = 0; li < t->LineCount; li++) {
        RLINE *l = &t->Lines[li];
        LONG ly = Y + l->Y;
        ULONG pe = ParaEnd(t, l->Start);
        UCHAR para = t->Attr[pe].Para, st = RP_STYLE(para);
        BOOLEAN first = l->Start == ParaStart(t, l->Start);
        if (first) number = st == RP_NUMBER ? number + 1 : 0;
        if (ly > clip.bottom) break;
        if (ly + l->H < clip.top) continue;
        CHAR c0 = t->Text[l->Start];
        if ((c0 == RT_PICTURE || c0 == RT_DIVIDER) && l->End > l->Start) {
            BOOLEAN sel = a <= l->Start && b > l->Start;
            if (c0 == RT_DIVIDER) {
                GdiFillRect(s, MakeRect(X + 20, ly + 10, t->Width - 40, 2), th->Rule);
                if (sel) GdiRoundFrame(s, MakeRect(X, ly + 2, t->Width, 18), 2, ShColors.SelBorder);
            } else {
                LONG w;
                LONG h = PicHeight(t, t->Attr[l->Start].Pic, t->Width, &w);
                RECT r = MakeRect(X + l->X0, ly + 4, w, h);
                RPIC *p = t->Attr[l->Start].Pic < RT_PICS ? t->Pics[t->Attr[l->Start].Pic] : NULL;
                if (p) OfcPicDraw(&p->P, s, r);
                else { GdiFillRect(s, r, RGB(230, 232, 236)); FontDraw(s, Apxw.FontUi, r.left + 10, r.top + 24, "(picture)", RGB(120, 126, 136)); }
                if (sel) { GdiRoundFrame(s, InflateRectR(r, 2), 0, ShColors.SelBorder); GdiRoundFrame(s, InflateRectR(r, 3), 0, ShColors.SelBorder); }
            }
            if (Focused && CaretOn && t->Caret == l->Start && !RtHasSel(t)) GdiFillRect(s, MakeRect(X + l->X0 - 3, ly, 2, l->H), th->Ink);
            continue;
        }
        if (st == RP_CODE) GdiFillRect(s, MakeRect(X, ly, t->Width, l->H + (l->End >= pe ? 0 : 0)), th->CodeBack);
        if (st == RP_QUOTE) GdiFillRect(s, MakeRect(X + 6, ly, 4, l->H), th->Quote);
        if (first && (st == RP_BULLET || st == RP_NUMBER)) {
            PAPXFONT f = FontFor(t, st, 0);
            if (st == RP_BULLET) GdiRoundRect(s, MakeRect(X + 12, ly + l->Base - f->Ascent / 2 - 3, 6, 6), 3, th->Ink, th->Ink);
            else { CHAR n[8]; _snprintf(n, sizeof(n), "%d.", number); FontDraw(s, f, X + INDENT_LIST - 6 - FontMeasure(f, n), ly + l->Base, n, th->Ink); }
        }
        /* the selection behind the text */
        if (b > l->Start && a <= l->End && a != b) {
            ULONG sa = MAX(a, l->Start), sb = MIN(b, l->End);
            LONG x1 = t->Xs[sa], x2 = sb > sa ? t->Xs[sb] : x1;
            if (b > l->End && l->End == pe) x2 += 6;                  /* the paragraph mark */
            GdiFillRect(s, MakeRect(X + x1, ly, MAX(x2 - x1, 2), l->H), Focused ? RGB(173, 214, 255) : RGB(220, 224, 230));
        }
        for (ULONG i = l->Start; i < l->End; ) {
            /* a run of the same look */
            ULONG j = i;
            UCHAR f = t->Attr[i].F, ln = t->Attr[i].Link;
            while (j < l->End && t->Attr[j].F == f && t->Attr[j].Link == ln) j = Next(t, j);
            PAPXFONT font = FontFor(t, st, f);
            BOOLEAN head = st == RP_H1 || st == RP_H2 || st == RP_H3;
            ULONG ink = ln ? th->Link : head ? th->Heading : st == RP_QUOTE ? th->Quote : th->Ink;
            LONG x1 = X + t->Xs[i], x2 = X + (j < l->End ? t->Xs[j] : t->Xs[l->End]);
            ULONG jj = j;
            while (jj > i && t->Text[jj - 1] == ' ' && jj == l->End) jj--;   /* no underline under a line's last space */
            LONG xu = jj < j ? X + t->Xs[jj] : x2;
            if ((f & RF_CODE) && st != RP_CODE) GdiRoundRect(s, MakeRect(x1 - 1, ly + 2, x2 - x1 + 2, l->H - 4), 3, th->CodeBack, th->CodeBack);
            FontDrawN(s, font, x1, ly + l->Base, t->Text + i, j - i, ink);
            if ((f & RF_UNDER) || ln) GdiFillRect(s, MakeRect(x1, ly + l->Base + 2, xu - x1, 1), ink);
            if (f & RF_STRIKE) GdiFillRect(s, MakeRect(x1, ly + l->Base - font->Ascent / 3, xu - x1, 1), ink);
            i = j;
        }
        if (Focused && CaretOn && !RtHasSel(t) && t->Caret >= l->Start && (t->Caret < l->End || (t->Caret == l->End && (li + 1 == t->LineCount || t->Lines[li + 1].Start > t->Caret))))
            GdiFillRect(s, MakeRect(X + t->Xs[t->Caret], ly + 2, 2, l->H - 4), th->Ink);
    }
}

/* ------------------------------------------------------------ the file */
static VOID Hex(OFC_BUF *b, UCHAR v) { static const char h[] = "0123456789abcdef"; CHAR c[2] = { h[v >> 4], h[v & 15] }; OfcPut(b, c, 2); }
static int Unhex(CHAR c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : 0; }

VOID RtSave(RTEXT *t, OFC_BUF *b)
{
    for (int i = 1; i < RT_LINKS; i++) if (t->Links[i]) { OfcPrintf(b, "Link\t%d\t", i); OfcPutEscaped(b, t->Links[i], (ULONG)strlen(t->Links[i])); OfcPuts(b, "\n"); }
    for (int i = 0; i < RT_PICS; i++) {
        if (!t->Pics[i]) continue;
        BOOLEAN used = FALSE;
        for (ULONG c = 0; c < t->Len && !used; c++) if (t->Text[c] == RT_PICTURE && t->Attr[c].Pic == i) used = TRUE;
        if (!used) continue;
        OfcPrintf(b, "Pic\t%d\t", i);
        OfcPutEscaped(b, t->Pics[i]->Name, (ULONG)strlen(t->Pics[i]->Name));
        OfcPuts(b, "\t");
        OfcBase64(b, t->Pics[i]->P.Data, t->Pics[i]->P.Len);
        OfcPuts(b, "\n");
    }
    for (ULONG ps = 0; ps < t->Len; ) {
        ULONG pe = ParaEnd(t, ps);
        OfcPrintf(b, "Para\t%u\t", t->Attr[pe].Para);
        for (ULONG i = ps; i < pe; i++) {                       /* a picture or divider: \x1A then # or - */
            if (t->Text[i] == RT_PICTURE || t->Text[i] == RT_DIVIDER) OfcPut(b, t->Text[i] == RT_PICTURE ? "\x1A#" : "\x1A-", 2);
            else OfcPutEscaped(b, t->Text + i, 1);
        }
        OfcPuts(b, "\t");
        for (ULONG i = ps; i < pe; i++) { Hex(b, t->Attr[i].F); Hex(b, t->Text[i] == RT_PICTURE ? t->Attr[i].Pic : t->Attr[i].Link); }
        OfcPuts(b, "\n");
        ps = pe + 1;
    }
}

static BOOLEAN Loading;
BOOLEAN RtLoadLine(RTEXT *t, PCHAR Line)
{
    PCHAR p = Line;
    PCHAR kind = OfcField(&p);
    if (!kind) return FALSE;
    if (!strcmp(kind, "Link")) {
        PCHAR n = OfcField(&p), u = OfcField(&p);
        int i = n ? (int)atoi_(n) : 0;
        if (i > 0 && i < RT_LINKS && u) { if (t->Links[i]) ExFreePool(t->Links[i]); t->Links[i] = OfcStrDup(u); }
        return TRUE;
    }
    if (!strcmp(kind, "Pic")) {
        PCHAR n = OfcField(&p), name = OfcField(&p), data = OfcField(&p);
        int i = n ? (int)atoi_(n) : -1;
        if (i < 0 || i >= RT_PICS || !data) return TRUE;
        ULONG max = (ULONG)strlen(data) * 3 / 4 + 4;
        PUCHAR bin = OfcAlloc(max);
        RPIC *pic = OfcAlloc(sizeof(RPIC));
        if (bin && pic) {
            ULONG len = OfcUnbase64(data, bin, max);
            if (OfcPicSet(&pic->P, bin, len)) {
                strncpy(pic->Name, name ? name : "picture", sizeof(pic->Name) - 1);
                if (t->Pics[i]) { OfcPicFree(&t->Pics[i]->P); ExFreePool(t->Pics[i]); }
                t->Pics[i] = pic;
                pic = NULL;
            }
        }
        if (bin) ExFreePool(bin);
        if (pic) ExFreePool(pic);
        return TRUE;
    }
    if (!strcmp(kind, "Para")) {
        PCHAR ps = OfcField(&p), text = OfcField(&p), looks = OfcField(&p);
        if (!ps || !text) return TRUE;
        if (!Loading) { Loading = TRUE; t->Len = 0; }
        ULONG n = (ULONG)strlen(text);
        if (!Grow(t, t->Len + n + 2)) return TRUE;
        ULONG at = t->Len;
        for (ULONG i = 0; i < n; i++) {
            CHAR c = text[i];
            if ((UCHAR)c == 0x1A && i + 1 < n) { i++; c = text[i] == '#' ? RT_PICTURE : RT_DIVIDER; }
            t->Text[t->Len] = c;
            ULONG k = t->Len - at;
            RATTR a = { 0 };
            if (looks && strlen(looks) >= (k + 1) * 4) {
                a.F = (UCHAR)(Unhex(looks[k * 4]) * 16 + Unhex(looks[k * 4 + 1]));
                UCHAR v = (UCHAR)(Unhex(looks[k * 4 + 2]) * 16 + Unhex(looks[k * 4 + 3]));
                if (c == RT_PICTURE) a.Pic = v; else a.Link = v;
            }
            t->Attr[t->Len++] = a;
        }
        t->Text[t->Len] = '\n';
        RATTR e = { 0, 0, (UCHAR)atoi_(ps), 0 };
        t->Attr[t->Len++] = e;
        return TRUE;
    }
    return FALSE;
}

VOID RtLoadDone(RTEXT *t)
{
    if (!Loading || !t->Len) { t->Len = 1; t->Text[0] = '\n'; memset(t->Attr, 0, sizeof(RATTR)); }
    Loading = FALSE;
    t->Caret = t->Anchor = 0;
    t->Dirty = TRUE;
    FreeUndo(t);
    PickUpLook(t);
}

/* ------------------------------------------------------------ HTML */
VOID HtmlEscape(OFC_BUF *b, PCSTR s, ULONG n)
{
    for (ULONG i = 0; i < n; i++) {
        CHAR c = s[i];
        if (c == '<') OfcPuts(b, "&lt;");
        else if (c == '>') OfcPuts(b, "&gt;");
        else if (c == '&') OfcPuts(b, "&amp;");
        else if (c == '"') OfcPuts(b, "&quot;");
        else OfcPut(b, &c, 1);
    }
}

static PCSTR PicExt(RPIC *p)
{
    PUCHAR d = p->P.Data;
    if (p->P.Len > 4 && d[0] == 0x89 && d[1] == 'P') return "png";
    if (p->P.Len > 3 && d[0] == 0xFF && d[1] == 0xD8) return "jpg";
    if (p->P.Len > 3 && d[0] == 'G' && d[1] == 'I') return "gif";
    if (p->P.Len > 12 && d[0] == 'R' && d[8] == 'W') return "webp";
    return "bmp";
}

VOID RtHtml(RTEXT *t, OFC_BUF *b, PCWSTR PicFolder, PCSTR PicPrefix, PCSTR PicUrl)
{
    UCHAR list = RP_NORMAL;                                     /* an open <ul> or <ol> */
    for (ULONG ps = 0; ps < t->Len; ) {
        ULONG pe = ParaEnd(t, ps);
        UCHAR para = t->Attr[pe].Para, st = RP_STYLE(para), al = RP_ALIGN(para);
        if (list && st != list) { OfcPuts(b, list == RP_BULLET ? "</ul>\n" : "</ol>\n"); list = RP_NORMAL; }
        if (!list && (st == RP_BULLET || st == RP_NUMBER)) { OfcPuts(b, st == RP_BULLET ? "<ul>\n" : "<ol>\n"); list = st; }
        if (pe == ps + 1 && t->Text[ps] == RT_DIVIDER) { OfcPuts(b, "<hr>\n"); ps = pe + 1; continue; }
        if (pe == ps + 1 && t->Text[ps] == RT_PICTURE) {
            RPIC *p = t->Attr[ps].Pic < RT_PICS ? t->Pics[t->Attr[ps].Pic] : NULL;
            if (p) {
                CHAR name[96];
                _snprintf(name, sizeof(name), "%s-%u.%s", PicPrefix, t->Attr[ps].Pic + 1, PicExt(p));
                if (PicFolder) {
                    WCHAR f[300], wn[96];
                    OfcToWide(wn, ARRAYSIZE(wn), name, (ULONG)strlen(name));
                    _snwprintf(f, ARRAYSIZE(f), L"%s\\%s", PicFolder, wn);
                    IoWriteWholeFile(f, p->P.Data, p->P.Len);
                }
                OfcPrintf(b, "<p class=\"pic\"%s><img src=\"%s%s\" alt=\"", al == 1 ? " style=\"text-align:center\"" : al == 2 ? " style=\"text-align:right\"" : "",
                          PicUrl ? PicUrl : "", name);
                HtmlEscape(b, p->Name, (ULONG)strlen(p->Name));
                OfcPrintf(b, "\" width=\"%ld\"></p>\n", (LONG)MIN(p->P.W, 720));
            }
            ps = pe + 1;
            continue;
        }
        static PCSTR const open[RP_COUNT] = { "p", "h1", "h2", "h3", "blockquote", "li", "li", "pre" };
        OfcPrintf(b, "<%s%s>", open[st], al == 1 ? " style=\"text-align:center\"" : al == 2 ? " style=\"text-align:right\"" : "");
        if (st == RP_CODE) OfcPuts(b, "<code>");
        if (ps == pe && st != RP_CODE) OfcPuts(b, "&nbsp;");
        UCHAR f = 0, ln = 0;
        for (ULONG i = ps; i <= pe; i++) {
            UCHAR nf = i < pe ? t->Attr[i].F : 0, nl = i < pe ? t->Attr[i].Link : 0;
            if (nf != f || nl != ln) {
                /* close what's open (inner first), then open the new */
                if (f & RF_CODE) OfcPuts(b, "</code>");
                if (f & RF_STRIKE) OfcPuts(b, "</s>");
                if (f & RF_UNDER) OfcPuts(b, "</u>");
                if (f & RF_ITALIC) OfcPuts(b, "</em>");
                if (f & RF_BOLD) OfcPuts(b, "</strong>");
                if (ln && ln != nl) OfcPuts(b, "</a>");
                if (nl && nl != ln && t->Links[nl]) { OfcPuts(b, "<a href=\""); HtmlEscape(b, t->Links[nl], (ULONG)strlen(t->Links[nl])); OfcPuts(b, "\">"); }
                if (nf & RF_BOLD) OfcPuts(b, "<strong>");
                if (nf & RF_ITALIC) OfcPuts(b, "<em>");
                if (nf & RF_UNDER) OfcPuts(b, "<u>");
                if (nf & RF_STRIKE) OfcPuts(b, "<s>");
                if (nf & RF_CODE) OfcPuts(b, "<code>");
                f = nf;
                ln = nl && t->Links[nl] ? nl : 0;
            }
            if (i < pe) HtmlEscape(b, t->Text + i, 1);
        }
        if (st == RP_CODE) OfcPuts(b, "</code>");
        OfcPrintf(b, "</%s>\n", open[st]);
        ps = pe + 1;
    }
    if (list) OfcPuts(b, list == RP_BULLET ? "</ul>\n" : "</ol>\n");
}
