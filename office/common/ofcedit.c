/*
 * ofcedit.c - OFC_TEXT: a multi-line text box of one style, for note containers, text
 * boxes, message bodies and posts. It wraps at word boundaries, keeps a caret and a
 * selection, and takes the usual keys (arrows, Home/End, Ctrl+arrows, Shift to select,
 * Ctrl+A/C/X/V, Backspace/Delete, Ctrl+Backspace). A paragraph may begin with a mark
 * byte: a check box (to do / done) or a bullet, drawn as such and deleted like a letter.
 */
#include "ofc.h"

#define MARK_W 20

static BOOLEAN IsMark(CHAR c) { return c == OFC_MARK_TODO || c == OFC_MARK_DONE || c == OFC_MARK_BULLET || c == OFC_MARK_STAR; }

static BOOLEAN Grow(OFC_TEXT *t, ULONG Need)
{
    if (t->Len + Need + 1 <= t->Cap) return TRUE;
    ULONG cap = MAX(t->Cap * 2, t->Len + Need + 256);
    PCHAR n = ExAllocatePoolWithTag(NonPagedPool, cap, 'txTO');
    if (!n) return FALSE;
    if (t->Text) { memcpy(n, t->Text, t->Len); ExFreePool(t->Text); }
    t->Text = n;
    t->Cap = cap;
    t->Text[t->Len] = 0;
    return TRUE;
}

VOID OfcTextInit(OFC_TEXT *t, PAPXFONT Font)
{
    memset(t, 0, sizeof(*t));
    t->Font = Font ? Font : Apxw.FontUi;
    t->Color = RGB(20, 20, 20);
    t->PrefX = -1;
    Grow(t, 16);
    t->Dirty = TRUE;
}
VOID OfcTextFree(OFC_TEXT *t)
{
    if (t->Text) ExFreePool(t->Text);
    if (t->Lines) ExFreePool(t->Lines);
    memset(t, 0, sizeof(*t));
}
VOID OfcTextSet(OFC_TEXT *t, PCSTR Text, ULONG Len)
{
    t->Len = 0;
    if (Grow(t, Len)) {
        ULONG o = 0;
        for (ULONG i = 0; i < Len; i++) if (Text[i] != '\r' && (!t->SingleLine || Text[i] != '\n')) t->Text[o++] = Text[i];
        t->Len = o;
        t->Text[o] = 0;
    }
    t->Caret = t->Anchor = 0;
    t->ScrollY = 0;
    t->Dirty = TRUE;
}

static PAPXFONT Fnt(OFC_TEXT *t) { return t->Font ? t->Font : Apxw.FontUi; }
static LONG CharW(OFC_TEXT *t, ULONG i, ULONG n)
{
    if (n == 1 && IsMark(t->Text[i])) return MARK_W;
    if (t->Password) return FontMeasure(Fnt(t), "\xE2\x80\xA2");
    return FontMeasureN(Fnt(t), t->Text + i, n);
}
static LONG Span(OFC_TEXT *t, ULONG s, ULONG e)
{
    LONG x = 0;
    while (s < e) {
        ULONG n = OfcNextChar(t->Text, s, e);
        if (IsMark(t->Text[s]) || t->Password) x += CharW(t, s, n - s);
        else {
            /* a run of ordinary characters at once */
            ULONG k = s;
            while (k < e && !IsMark(t->Text[k])) k++;
            x += FontMeasureN(Fnt(t), t->Text + s, k - s);
            n = k;
        }
        s = n;
    }
    return x;
}

static VOID AddLine(OFC_TEXT *t, ULONG s, ULONG e, LONG y)
{
    if (t->LineCount == t->LineCap) {
        ULONG cap = t->LineCap ? t->LineCap * 2 : 32;
        PVOID n = ExAllocatePoolWithTag(NonPagedPool, cap * sizeof(t->Lines[0]), 'nlTO');
        if (!n) return;
        if (t->Lines) { memcpy(n, t->Lines, t->LineCount * sizeof(t->Lines[0])); ExFreePool(t->Lines); }
        t->Lines = n;
        t->LineCap = cap;
    }
    t->Lines[t->LineCount].Start = s;
    t->Lines[t->LineCount].End = e;
    t->Lines[t->LineCount].Y = y;
    t->LineCount++;
}

VOID OfcTextLayout(OFC_TEXT *t, LONG Width)
{
    if (!t->Dirty && Width == t->Width) return;
    t->Dirty = FALSE;
    t->Width = Width;
    t->LineCount = 0;
    PAPXFONT f = Fnt(t);
    t->LineH = MAX(f->LineHeight, f->Ascent + f->Descent + 2);
    LONG y = 0;
    ULONG ps = 0;
    for (;;) {
        ULONG pe = ps;
        while (pe < t->Len && t->Text[pe] != '\n') pe++;
        /* the paragraph's lines; a mark's indent carries to its wrapped lines */
        LONG indent = ps < pe && IsMark(t->Text[ps]) ? MARK_W : 0;
        ULONG ls = ps;
        for (;;) {
            LONG avail = (ls == ps ? Width : Width - indent);
            ULONG i = ls, lastBreak = 0;
            LONG x = 0;
            while (i < pe) {
                ULONG nx = OfcNextChar(t->Text, i, pe);
                LONG w = CharW(t, i, nx - i);
                if (!t->SingleLine && x + w > avail && i > ls && t->Text[i] != ' ') break;
                x += w;
                if (t->Text[i] == ' ' || t->Text[i] == '-') lastBreak = nx;
                i = nx;
            }
            ULONG le = i;
            if (i < pe && lastBreak > ls) le = lastBreak;
            AddLine(t, ls, le, y);
            y += t->LineH;
            if (le >= pe) break;
            ls = le;
        }
        if (pe >= t->Len) break;
        ps = pe + 1;
    }
}

LONG OfcTextHeight(OFC_TEXT *t, LONG Width) { OfcTextLayout(t, Width); return (LONG)t->LineCount * t->LineH; }

static ULONG LineOf(OFC_TEXT *t, ULONG i)
{
    for (ULONG k = 0; k + 1 < t->LineCount; k++) {
        if (i < t->Lines[k + 1].Start) return k;
        if (i == t->Lines[k + 1].Start && t->Lines[k].End < t->Lines[k + 1].Start) return k + 1;
    }
    return t->LineCount ? t->LineCount - 1 : 0;
}
static BOOLEAN WrapLine(OFC_TEXT *t, ULONG k)    /* a line that continues a paragraph */
{
    ULONG s = t->Lines[k].Start;
    return s > 0 && t->Text[s - 1] != '\n';
}
static LONG LineX0(OFC_TEXT *t, ULONG k)
{
    LONG x = 0;
    if (WrapLine(t, k)) {
        ULONG ps = t->Lines[k].Start;
        while (ps && t->Text[ps - 1] != '\n') ps--;
        if (IsMark(t->Text[ps])) x = MARK_W;
    }
    if (t->Align) {
        ULONG e = t->Lines[k].End;
        while (e > t->Lines[k].Start && (t->Text[e - 1] == ' ' || t->Text[e - 1] == '\n')) e--;
        LONG w = Span(t, t->Lines[k].Start, e) + x;
        x += t->Align == 1 ? (t->Width - w) / 2 : t->Width - w;
        if (x < 0) x = 0;
    }
    return x;
}
static ULONG IndexAtX(OFC_TEXT *t, ULONG k, LONG x)
{
    ULONG s = t->Lines[k].Start, e = t->Lines[k].End;
    if (k + 1 < t->LineCount && e == t->Lines[k + 1].Start && e > s) { /* a wrapped line: its last space stays on it */ }
    x -= LineX0(t, k);
    LONG cx = 0;
    for (ULONG i = s; i < e;) {
        ULONG n = OfcNextChar(t->Text, i, e);
        if (t->Text[i] == '\n') return i;
        LONG w = CharW(t, i, n - i);
        if (x < cx + w / 2) return i;
        cx += w;
        i = n;
    }
    ULONG r = e;
    if (k + 1 < t->LineCount && r == t->Lines[k + 1].Start && r > s) r = OfcPrevChar(t->Text, r);
    if (r < e && t->Text[r] != ' ') r = e;
    return r;
}

static ULONG IndexAt(OFC_TEXT *t, RECT r, LONG x, LONG y)
{
    OfcTextLayout(t, r.right - r.left);
    if (!t->LineCount) return 0;
    LONG ly = y - r.top + t->ScrollY;
    LONG k = ly / MAX(t->LineH, 1);
    k = CLAMP(k, 0, (LONG)t->LineCount - 1);
    return IndexAtX(t, (ULONG)k, x - r.left);
}

VOID OfcTextPaint(OFC_TEXT *t, PSURFACE s, RECT r, BOOLEAN Focused, BOOLEAN CaretOn)
{
    OfcTextLayout(t, r.right - r.left);
    PAPXFONT f = Fnt(t);
    LONG vh = r.bottom - r.top, th = (LONG)t->LineCount * t->LineH;
    /* keep the caret in view when the box is shorter than the text */
    if (Focused && th > vh) {
        LONG cy = t->Lines[LineOf(t, t->Caret)].Y;
        if (cy < t->ScrollY) t->ScrollY = cy;
        if (cy + t->LineH > t->ScrollY + vh) t->ScrollY = cy + t->LineH - vh;
    }
    t->ScrollY = CLAMP(t->ScrollY, 0, MAX(0, th - vh));
    RECT clip = s->Clip, cc;
    if (!IntersectRect(&cc, &clip, &r)) return;
    GdiSetClip(s, &cc);
    ULONG ss = MIN(t->Caret, t->Anchor), se = MAX(t->Caret, t->Anchor);
    for (ULONG k = 0; k < t->LineCount; k++) {
        LONG y = r.top + t->Lines[k].Y - t->ScrollY;
        if (y + t->LineH < r.top || y > r.bottom) continue;
        LONG x = r.left + LineX0(t, k), base = y + (t->LineH + f->Ascent - f->Descent) / 2;
        ULONG s0 = t->Lines[k].Start, e0 = t->Lines[k].End;
        for (ULONG i = s0; i < e0;) {
            ULONG n;
            if (IsMark(t->Text[i])) n = i + 1;
            else { n = i; while (n < e0 && !IsMark(t->Text[n]) && t->Text[n] != '\n') n++; if (n == i) n = i + 1; }
            LONG w = t->Text[i] == '\n' ? 0 : Span(t, i, n);
            /* the selection behind the run */
            if (Focused && ss != se && se > i && ss < n) {
                LONG a = x + (ss > i ? Span(t, i, ss) : 0), b = x + (se < n ? Span(t, i, se) : w);
                GdiFillRect(s, MakeRect(a, y, MAX(b - a, 2), t->LineH), RGB(173, 214, 255));
            }
            if (IsMark(t->Text[i])) {
                LONG my = y + (t->LineH - 12) / 2;
                if (t->Text[i] == OFC_MARK_BULLET) GdiRoundRect(s, MakeRect(x + 5, y + t->LineH / 2 - 3, 6, 6), 3, t->Color, t->Color);
                else if (t->Text[i] == OFC_MARK_STAR) {
                    /* a five-pointed star, row by row */
                    static const UCHAR rows[12][2] = { {5,7},{5,7},{4,8},{4,8},{0,12},{1,11},{2,10},{3,9},{2,10},{2,10},{1,4},{1,4} };
                    for (int q = 0; q < 12; q++) {
                        GdiFillRect(s, MakeRect(x + 2 + rows[q][0], my + q, rows[q][1] - rows[q][0], 1), RGB(240, 180, 20));
                        if (q >= 10) GdiFillRect(s, MakeRect(x + 2 + 12 - rows[q][1], my + q, rows[q][1] - rows[q][0], 1), RGB(240, 180, 20));
                    }
                }
                else {
                    RECT b = MakeRect(x + 2, my, 12, 12);
                    GdiGradientRect(s, b, RGB(255, 255, 255), RGB(232, 236, 242));
                    GdiRoundFrame(s, b, 1, RGB(120, 128, 142));
                    if (t->Text[i] == OFC_MARK_DONE)
                        for (int q = 0; q < 7; q++) GdiFillRect(s, MakeRect(b.left + 2 + q, b.top + (q < 3 ? 5 + q : 10 - q), 2, 2), RGB(40, 140, 60));
                }
            } else if (t->Text[i] != '\n') {
                if (t->Password) for (ULONG q = i; q < n; q = OfcNextChar(t->Text, q, n)) FontDraw(s, f, x + Span(t, i, q), base, "\xE2\x80\xA2", t->Color);
                else {
                    /* a done to-do's text is struck through */
                    ULONG ps = i;
                    while (ps && t->Text[ps - 1] != '\n') ps--;
                    BOOLEAN done = t->Text[ps] == OFC_MARK_DONE;
                    FontDrawN(s, f, x, base, t->Text + i, n - i, done ? RGB(130, 130, 130) : t->Color);
                    if (done) GdiFillRect(s, MakeRect(x, base - f->Ascent / 3, w, 1), RGB(130, 130, 130));
                }
            }
            x += w;
            i = n;
        }
    }
    if (Focused && CaretOn && ss == se && !t->ReadOnly && t->LineCount) {
        ULONG k = LineOf(t, t->Caret);
        LONG cx = r.left + LineX0(t, k) + Span(t, t->Lines[k].Start, MIN(t->Caret, t->Lines[k].End));
        LONG y = r.top + t->Lines[k].Y - t->ScrollY;
        GdiFillRect(s, MakeRect(cx, y + 1, 1, t->LineH - 2), RGB(0, 0, 0));
    }
    GdiSetClip(s, &clip);
}

VOID OfcTextClick(OFC_TEXT *t, RECT r, LONG x, LONG y, BOOLEAN Extend, BOOLEAN Dbl)
{
    ULONG i = IndexAt(t, r, x, y);
    t->Caret = i;
    if (!Extend) t->Anchor = i;
    t->PrefX = -1;
    if (Dbl) {
        ULONG s = i, e = i;
        while (s && OfcIsWord(t->Text[s - 1])) s--;
        while (e < t->Len && OfcIsWord(t->Text[e])) e++;
        t->Anchor = s;
        t->Caret = e;
    }
}
VOID OfcTextDrag(OFC_TEXT *t, RECT r, LONG x, LONG y)
{
    if (y < r.top) t->ScrollY -= t->LineH;
    else if (y > r.bottom) t->ScrollY += t->LineH;
    t->Caret = IndexAt(t, r, x, CLAMP(y, r.top, r.bottom - 1));
}

static BOOLEAN ChangedFlag;
BOOLEAN OfcTextChanged(OFC_TEXT *t) { UNREFERENCED_PARAMETER(t); BOOLEAN c = ChangedFlag; ChangedFlag = FALSE; return c; }

static VOID DeleteRange(OFC_TEXT *t, ULONG s, ULONG e)
{
    if (e <= s) return;
    memmove(t->Text + s, t->Text + e, t->Len - e + 1);
    t->Len -= e - s;
    t->Caret = t->Anchor = s;
    t->Dirty = TRUE;
    ChangedFlag = TRUE;
}

BOOLEAN OfcTextInsert(OFC_TEXT *t, PCSTR Text, ULONG Len)
{
    if (t->ReadOnly) return FALSE;
    ULONG s = MIN(t->Caret, t->Anchor), e = MAX(t->Caret, t->Anchor);
    DeleteRange(t, s, e);
    if (!Grow(t, Len)) return FALSE;
    ULONG o = 0;
    PCHAR tmp = ExAllocatePoolWithTag(NonPagedPool, Len + 1, 'tiTO');
    if (!tmp) return FALSE;
    for (ULONG i = 0; i < Len; i++) if (Text[i] != '\r' && (!t->SingleLine || Text[i] != '\n')) tmp[o++] = Text[i] == '\t' && t->SingleLine ? ' ' : Text[i];
    memmove(t->Text + s + o, t->Text + s, t->Len - s + 1);
    memcpy(t->Text + s, tmp, o);
    ExFreePool(tmp);
    t->Len += o;
    t->Caret = t->Anchor = s + o;
    t->Dirty = TRUE;
    ChangedFlag = TRUE;
    return TRUE;
}

VOID OfcTextSelectAll(OFC_TEXT *t) { t->Anchor = 0; t->Caret = t->Len; }

VOID OfcTextCopy(OFC_TEXT *t)
{
    ULONG s = MIN(t->Caret, t->Anchor), e = MAX(t->Caret, t->Anchor);
    if (e <= s || t->Password) return;
    /* marks become "[ ] ", "[x] " and "* " on the clipboard */
    OFC_BUF b = { 0 };
    for (ULONG i = s; i < e; i++) {
        if (t->Text[i] == OFC_MARK_TODO) OfcPuts(&b, "[ ] ");
        else if (t->Text[i] == OFC_MARK_DONE) OfcPuts(&b, "[x] ");
        else if (t->Text[i] == OFC_MARK_BULLET) OfcPuts(&b, "* ");
        else if (t->Text[i] == OFC_MARK_STAR) OfcPuts(&b, "(!) ");
        else OfcPut(&b, t->Text + i, 1);
    }
    if (b.Data) ShSetClipboardText(b.Data, b.Len);
    OfcBufFree(&b);
}

BOOLEAN OfcTextToggleMark(OFC_TEXT *t, CHAR Mark)
{
    if (t->ReadOnly) return FALSE;
    ULONG ps = t->Caret;
    while (ps && t->Text[ps - 1] != '\n') ps--;
    if (IsMark(t->Text[ps])) {
        BOOLEAN same = t->Text[ps] == Mark || (Mark == OFC_MARK_TODO && t->Text[ps] == OFC_MARK_DONE);
        if (same) { DeleteRange(t, ps, ps + 1); if (t->Caret > ps) t->Caret--; t->Anchor = t->Caret; return TRUE; }
        t->Text[ps] = Mark;
        t->Dirty = TRUE;
        ChangedFlag = TRUE;
        return TRUE;
    }
    ULONG c = t->Caret;
    t->Caret = t->Anchor = ps;
    OfcTextInsert(t, &Mark, 1);
    t->Caret = t->Anchor = c + 1;
    return TRUE;
}

BOOLEAN OfcTextMarkAt(OFC_TEXT *t, RECT r, LONG x, LONG y)
{
    OfcTextLayout(t, r.right - r.left);
    if (!t->LineCount) return FALSE;
    LONG k = (y - r.top + t->ScrollY) / MAX(t->LineH, 1);
    if (k < 0 || k >= (LONG)t->LineCount || WrapLine(t, (ULONG)k)) return FALSE;
    ULONG s = t->Lines[k].Start;
    LONG x0 = r.left + LineX0(t, (ULONG)k);
    if ((t->Text[s] == OFC_MARK_TODO || t->Text[s] == OFC_MARK_DONE) && x >= x0 && x < x0 + MARK_W) {
        t->Text[s] = t->Text[s] == OFC_MARK_TODO ? OFC_MARK_DONE : OFC_MARK_TODO;
        ChangedFlag = TRUE;
        return TRUE;
    }
    return FALSE;
}

static VOID Vertical(OFC_TEXT *t, LONG d, BOOLEAN Extend)
{
    if (!t->LineCount) return;
    ULONG k = LineOf(t, t->Caret);
    if (t->PrefX < 0) t->PrefX = LineX0(t, k) + Span(t, t->Lines[k].Start, MIN(t->Caret, t->Lines[k].End));
    LONG n = (LONG)k + d;
    if (n < 0) t->Caret = 0;
    else if (n >= (LONG)t->LineCount) t->Caret = t->Len;
    else t->Caret = IndexAtX(t, (ULONG)n, t->PrefX);
    if (!Extend) t->Anchor = t->Caret;
}

BOOLEAN OfcTextKey(OFC_TEXT *t, PKEY_EVENT k)
{
    if (k->Up) return FALSE;
    BOOLEAN sh = k->Shift;
    ULONG s = MIN(t->Caret, t->Anchor), e = MAX(t->Caret, t->Anchor);
    LONG keepX = t->PrefX;
    t->PrefX = -1;
    if (k->Ctrl) {
        switch (k->Code) {
        case 0x1E: OfcTextSelectAll(t); return TRUE;
        case 0x2E: OfcTextCopy(t); return FALSE;
        case 0x2D: if (e > s && !t->ReadOnly && !t->Password) { OfcTextCopy(t); DeleteRange(t, s, e); } return TRUE;
        case 0x2F: { ULONG n; PCSTR c = ShGetClipboardText(&n); if (c && !t->ReadOnly) OfcTextInsert(t, c, n); return TRUE; }
        case 0x4B: { ULONG i = t->Caret; while (i && !OfcIsWord(t->Text[i - 1])) i--; while (i && OfcIsWord(t->Text[i - 1])) i--; t->Caret = i; if (!sh) t->Anchor = i; return TRUE; }
        case 0x4D: { ULONG i = t->Caret; while (i < t->Len && OfcIsWord(t->Text[i])) i++; while (i < t->Len && !OfcIsWord(t->Text[i])) i++; t->Caret = i; if (!sh) t->Anchor = i; return TRUE; }
        case 0x47: t->Caret = 0; if (!sh) t->Anchor = 0; return TRUE;
        case 0x4F: t->Caret = t->Len; if (!sh) t->Anchor = t->Len; return TRUE;
        }
        if (k->Ch == '\b' && !t->ReadOnly) {
            if (e > s) { DeleteRange(t, s, e); return TRUE; }
            ULONG i = t->Caret;
            while (i && t->Text[i - 1] == ' ') i--;
            while (i && OfcIsWord(t->Text[i - 1])) i--;
            if (i == t->Caret && i) i--;
            DeleteRange(t, i, t->Caret);
            return TRUE;
        }
        return FALSE;
    }
    OfcTextLayout(t, t->Width);
    switch (k->Code) {
    case 0x4B: if (e > s && !sh) t->Caret = s; else t->Caret = OfcPrevChar(t->Text, t->Caret); if (!sh) t->Anchor = t->Caret; return TRUE;
    case 0x4D: if (e > s && !sh) t->Caret = e; else t->Caret = OfcNextChar(t->Text, t->Caret, t->Len); if (!sh) t->Anchor = t->Caret; return TRUE;
    case 0x48: if (t->SingleLine) return FALSE; t->PrefX = keepX; Vertical(t, -1, sh); return TRUE;
    case 0x50: if (t->SingleLine) return FALSE; t->PrefX = keepX; Vertical(t, 1, sh); return TRUE;
    case 0x47: if (t->LineCount) t->Caret = t->Lines[LineOf(t, t->Caret)].Start; if (!sh) t->Anchor = t->Caret; return TRUE;
    case 0x4F: {
        if (!t->LineCount) return TRUE;
        ULONG ln = LineOf(t, t->Caret), en = t->Lines[ln].End;
        if (en > t->Lines[ln].Start && ln + 1 < t->LineCount && en == t->Lines[ln + 1].Start) en = OfcPrevChar(t->Text, en);
        t->Caret = en;
        if (!sh) t->Anchor = en;
        return TRUE;
    }
    case 0x53:
        if ((k->E0 || !k->Ch) && !t->ReadOnly) {
            if (e > s) DeleteRange(t, s, e);
            else if (t->Caret < t->Len) DeleteRange(t, t->Caret, OfcNextChar(t->Text, t->Caret, t->Len));
            return TRUE;
        }
        break;
    }
    if (t->ReadOnly) return FALSE;
    if (k->Ch == '\b') {
        if (e > s) DeleteRange(t, s, e);
        else if (t->Caret) DeleteRange(t, OfcPrevChar(t->Text, t->Caret), t->Caret);
        return TRUE;
    }
    if (k->Ch == '\n') {
        if (t->SingleLine) return FALSE;
        /* Enter in a marked paragraph carries the mark on; on an empty marked line it ends the list */
        ULONG ps = s;
        while (ps && t->Text[ps - 1] != '\n') ps--;
        CHAR m = IsMark(t->Text[ps]) ? t->Text[ps] : 0;
        if (m && e == s && s == ps + 1 && (s == t->Len || t->Text[s] == '\n')) { DeleteRange(t, ps, ps + 1); return TRUE; }
        CHAR ins[2] = { '\n', m == OFC_MARK_DONE ? OFC_MARK_TODO : m };
        OfcTextInsert(t, ins, m ? 2 : 1);
        return TRUE;
    }
    if (k->Ch == '\t' && t->SingleLine) return FALSE;
    if ((UCHAR)k->Ch >= 32 || k->Ch == '\t') { CHAR c = k->Ch; OfcTextInsert(t, &c, 1); return TRUE; }
    return FALSE;
}
