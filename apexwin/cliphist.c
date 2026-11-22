/*
 * cliphist.c - clipboard history (Milestone 36): Win+V shows the last 25 things you copied; pick one
 * and it's pasted into the window you were in. Pinned items stay, even after a restart
 * (C:\ApexOS\CLIPPINS.TXT); the rest are forgotten when ApexOS shuts down, like Windows.
 */
#include "shell.h"

SHWINDOW ClipHistoryWindow;

#define CH_MAX      25
#define CH_MAXLEN   (64 * 1024)
typedef struct { PCHAR Text; ULONG Length; BOOLEAN Pinned; } CH_ITEM;
static CH_ITEM Items[CH_MAX];
static ULONG Count;
static PSHWINDOW Target;              /* where the paste goes */
static int Scroll, Sel;
static BOOLEAN Loaded, Pasting;

#define PANEL_W 380
#define PANEL_H 470
#define CARD_H  74
enum { CH_CLEAR = EL_FIRST, CH_ITEM0 = 100, CH_PIN0 = 200, CH_DEL0 = 300 };

static VOID SavePins(VOID)
{
    /* each pinned item: its length in decimal, a newline, then the text */
    ULONG size = 16;
    for (ULONG i = 0; i < Count; i++) if (Items[i].Pinned) size += Items[i].Length + 16;
    PCHAR b = ExAllocatePoolWithTag(NonPagedPool, size, 'hpiC');
    if (!b) return;
    ULONG n = 0;
    for (ULONG i = 0; i < Count; i++) {
        if (!Items[i].Pinned) continue;
        n += (ULONG)_snprintf(b + n, size - n, "%u\n", Items[i].Length);
        memcpy(b + n, Items[i].Text, Items[i].Length);
        n += Items[i].Length;
    }
    if (n) IoWriteWholeFile(L"C:\\ApexOS\\CLIPPINS.TXT", b, n);
    else ZwDeleteFile(L"C:\\ApexOS\\CLIPPINS.TXT");
    ExFreePool(b);
}

static VOID Remove(ULONG i)
{
    if (i >= Count) return;
    ExFreePool(Items[i].Text);
    memmove(&Items[i], &Items[i + 1], (Count - i - 1) * sizeof(CH_ITEM));
    Count--;
}

/* newest first; the same text again moves to the top */
static VOID Add(PCSTR Text, ULONG Length, BOOLEAN Pinned)
{
    if (!Length || Length > CH_MAXLEN) return;
    for (ULONG i = 0; i < Count; i++)
        if (Items[i].Length == Length && !memcmp(Items[i].Text, Text, Length)) {
            CH_ITEM it = Items[i];
            memmove(&Items[1], &Items[0], i * sizeof(CH_ITEM));
            Items[0] = it;
            return;
        }
    if (Count == CH_MAX) {                             /* forget the oldest that isn't pinned */
        int k = -1;
        for (int i = (int)Count - 1; i >= 0; i--) if (!Items[i].Pinned) { k = i; break; }
        if (k < 0) return;
        Remove((ULONG)k);
    }
    PCHAR copy = ExAllocatePoolWithTag(NonPagedPool, Length + 1, 'hpiC');
    if (!copy) return;
    memcpy(copy, Text, Length);
    copy[Length] = 0;
    memmove(&Items[1], &Items[0], Count * sizeof(CH_ITEM));
    Items[0] = (CH_ITEM){ copy, Length, Pinned };
    Count++;
}

static VOID LoadPins(VOID)
{
    Loaded = TRUE;
    PCHAR d;
    ULONG size;
    if (!NT_SUCCESS(IoReadWholeFile(L"C:\\ApexOS\\CLIPPINS.TXT", (PVOID *)&d, &size))) return;
    ULONG i = 0;
    PCSTR starts[CH_MAX];
    ULONG lens[CH_MAX], n = 0;
    while (i < size && n < CH_MAX) {
        ULONG len = 0;
        while (i < size && d[i] >= '0' && d[i] <= '9') len = len * 10 + (ULONG)(d[i++] - '0');
        if (i >= size || d[i] != '\n' || i + 1 + len > size) break;
        i++;
        starts[n] = d + i; lens[n] = len; n++;
        i += len;
    }
    for (int k = (int)n - 1; k >= 0; k--) Add(starts[k], lens[k], TRUE);        /* keep their order */
    ExFreePool(d);
}

/* shell.c: everything copied comes through here */
VOID ShClipHistoryAdd(PCSTR Text, ULONG Length)
{
    if (!Loaded) LoadPins();
    if (Pasting) return;
    Add(Text, Length, FALSE);
    if (ClipHistoryWindow.Open) ShInvalidateWindow(&ClipHistoryWindow);
}

/* ------------------------------------------------------------ the panel */
static BOOLEAN Dark(VOID) { return ShDarkApps || ShStyle == STYLE_FLUENT; }

static RECT CardRect(RECT c, ULONG i) { return MakeRect(c.left + 12, c.top + 52 + (LONG)i * (CARD_H + 8) - Scroll, c.right - c.left - 24, CARD_H); }
static RECT PinRect(RECT card) { return MakeRect(card.right - 30, card.top + 6, 24, 24); }
static RECT DelRect(RECT card) { return MakeRect(card.right - 30, card.top + 34, 24, 24); }
static RECT ClearRect(RECT c) { return MakeRect(c.right - 92, c.top + 14, 80, 26); }

static VOID DrawPin(PSURFACE s, RECT r, BOOLEAN On, ULONG Fg)
{
    LONG cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    ULONG col = On ? RGB(80, 160, 255) : Fg;
    GdiRoundRect(s, MakeRect(cx - 4, cy - 7, 8, 7), 2, col, col);          /* the head */
    GdiFillRect(s, MakeRect(cx - 6, cy, 12, 2), col);                      /* the collar */
    GdiFillRect(s, MakeRect(cx, cy + 2, 1, 6), col);                       /* the needle */
}

static VOID DrawCross(PSURFACE s, RECT r, ULONG Fg)
{
    LONG cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    for (int k = -4; k <= 4; k++) {
        GdiFillRect(s, MakeRect(cx + k, cy + k, 2, 1), Fg);
        GdiFillRect(s, MakeRect(cx + k, cy - k, 2, 1), Fg);
    }
}

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    BOOLEAN dk = Dark();
    ULONG bg = dk ? RGB(40, 42, 48) : RGB(243, 244, 247), card = dk ? RGB(56, 58, 66) : RGB(255, 255, 255),
          cardHot = dk ? RGB(68, 71, 82) : RGB(232, 240, 252), fg = dk ? RGB(240, 240, 244) : RGB(24, 26, 30),
          dim = dk ? RGB(160, 164, 176) : RGB(100, 106, 118), line = dk ? RGB(70, 72, 80) : RGB(210, 214, 222);
    GdiRoundRect(s, c, 8, bg, bg);
    GdiRoundFrame(s, c, 8, line);
    FontDraw(s, Apxw.FontUiBold, c.left + 16, c.top + 32, "Clipboard", fg);
    if (Count) ShDrawFlatButton(s, ClearRect(c), "Clear all", w->Hot == CH_CLEAR, w->Pressed == CH_CLEAR, TRUE);
    RECT list = MakeRect(c.left, c.top + 48, c.right - c.left, c.bottom - c.top - 56);
    RECT oldClip = s->Clip;
    IntersectRect(&s->Clip, &oldClip, &list);
    if (!Count) {
        FontDraw(s, Apxw.FontUiBold, c.left + 24, c.top + 100, "Nothing here yet", fg);
        FontDrawFit(s, Apxw.FontUi, c.left + 24, c.top + 124, "What you copy shows up here, so you can paste", dim, c.right - c.left - 48);
        FontDrawFit(s, Apxw.FontUi, c.left + 24, c.top + 144, "it again later. Pin the things you use often.", dim, c.right - c.left - 48);
    }
    for (ULONG i = 0; i < Count; i++) {
        RECT r = CardRect(c, i);
        if (r.bottom < list.top || r.top > list.bottom) continue;
        BOOLEAN hot = w->Hot == (int)(CH_ITEM0 + i) || w->Hot == (int)(CH_PIN0 + i) || w->Hot == (int)(CH_DEL0 + i) || Sel == (int)i;
        GdiRoundRect(s, r, 6, hot ? cardHot : card, hot ? cardHot : card);
        if (Sel == (int)i) GdiRoundFrame(s, r, 6, RGB(80, 160, 255));
        /* up to three lines of it */
        PCSTR p = Items[i].Text, end = p + Items[i].Length;
        for (int ln = 0; ln < 3 && p < end; ln++) {
            CHAR t[160];
            ULONG n = 0;
            while (p < end && *p != '\n' && n + 1 < sizeof(t)) { if (*p != '\r') t[n++] = *p == '\t' ? ' ' : *p; p++; }
            while (p < end && *p != '\n') p++;
            if (p < end) p++;
            t[n] = 0;
            if (ln == 2 && p < end) strcpy(t + MIN(n, sizeof(t) - 5), "...");
            FontDrawFit(s, Apxw.FontUi, r.left + 12, r.top + 20 + ln * 19, t, fg, r.right - r.left - 56);
        }
        DrawPin(s, PinRect(r), Items[i].Pinned, w->Hot == (int)(CH_PIN0 + i) ? fg : dim);
        if (hot) DrawCross(s, DelRect(r), w->Hot == (int)(CH_DEL0 + i) ? fg : dim);
    }
    s->Clip = oldClip;
}

static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    RECT r = ClearRect(c);
    if (Count && PtInRect(&r, x, y)) return CH_CLEAR;
    if (y < c.top + 48) return 0;
    for (ULONG i = 0; i < Count; i++) {
        RECT k = CardRect(c, i);
        if (!PtInRect(&k, x, y)) continue;
        RECT p = PinRect(k), d = DelRect(k);
        if (PtInRect(&p, x, y)) return (int)(CH_PIN0 + i);
        if (PtInRect(&d, x, y)) return (int)(CH_DEL0 + i);
        return (int)(CH_ITEM0 + i);
    }
    return 0;
}

static VOID PasteItem(PSHWINDOW w, ULONG i)
{
    if (i >= Count) return;
    PCHAR text = Items[i].Text;
    ULONG len = Items[i].Length;
    Pasting = TRUE;
    ShSetClipboardText(text, len);
    Pasting = FALSE;
    Add(text, len, Items[i].Pinned);                    /* to the top */
    ShCloseWindow(w);
    if (Target && Target->Open && !Target->Minimized) {
        ShBringToFront(Target);
        ShSendKey(Target, 0x2F, FALSE, 'v', FALSE, TRUE, FALSE);        /* Ctrl+V */
    }
}

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl);
    if (id == CH_CLEAR) {
        for (int i = (int)Count - 1; i >= 0; i--) if (!Items[i].Pinned) Remove((ULONG)i);
        Scroll = 0;
        Sel = Count ? 0 : -1;
    } else if (id >= CH_PIN0 && id < CH_PIN0 + CH_MAX) {
        Items[id - CH_PIN0].Pinned = !Items[id - CH_PIN0].Pinned;
        SavePins();
    } else if (id >= CH_DEL0 && id < CH_DEL0 + CH_MAX) {
        BOOLEAN pinned = Items[id - CH_DEL0].Pinned;
        Remove((ULONG)(id - CH_DEL0));
        if (pinned) SavePins();
        if (Sel >= (int)Count) Sel = (int)Count - 1;
    } else if (id >= CH_ITEM0 && id < CH_ITEM0 + CH_MAX) {
        PasteItem(w, (ULONG)(id - CH_ITEM0));
        return;
    }
    ShInvalidateWindow(w);
}

static VOID EnsureVisible(PSHWINDOW w)
{
    RECT c = ShClientRect(w);
    if (Sel < 0) return;
    RECT r = CardRect(c, (ULONG)Sel);
    if (r.top < c.top + 52) Scroll -= c.top + 52 - r.top;
    if (r.bottom > c.bottom - 8) Scroll += r.bottom - (c.bottom - 8);
}

static VOID Wheel(PSHWINDOW w, LONG Delta)
{
    RECT c = ShClientRect(w);
    LONG total = (LONG)Count * (CARD_H + 8), view = c.bottom - c.top - 60;
    Scroll = CLAMP(Scroll - Delta / 2, 0, MAX(0, total - view));
    ShInvalidateWindow(w);
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Code == 0x01 && !k->E0) { ShCloseWindow(w); if (Target && Target->Open) ShBringToFront(Target); return; }
    if (!Count) return;
    if (k->E0 && k->Code == 0x48) Sel = MAX(0, Sel - 1);
    else if (k->E0 && k->Code == 0x50) Sel = MIN((int)Count - 1, Sel + 1);
    else if (k->Code == 0x1C && Sel >= 0) { PasteItem(w, (ULONG)Sel); return; }
    else if (k->E0 && k->Code == 0x53 && Sel >= 0) { Click(w, CH_DEL0 + Sel, 0, 0, FALSE); return; }
    else return;
    EnsureVisible(w);
    ShInvalidateWindow(w);
}

static VOID Tick(PSHWINDOW w)
{
    /* like a flyout: it goes when you click somewhere else */
    if (w->Open && !ShIsActive(w) && !ShPopupMenuOpen()) ShCloseWindow(w);
}

/* Win+V */
VOID ShShowClipHistory(VOID)
{
    if (!Loaded) LoadPins();
    PSHWINDOW top = ShTopWindow();
    if (top == &ClipHistoryWindow) { ShCloseWindow(&ClipHistoryWindow); return; }
    Target = top;
    Scroll = 0;
    Sel = Count ? 0 : -1;
    LONG W = Apxw.Width, H = Apxw.Height;
    ClipHistoryWindow.Rect = MakeRect(W - PANEL_W - 16, MAX(8, H - PANEL_H - 64), PANEL_W, MIN(PANEL_H, H - 80));
    ShOpenWindow(&ClipHistoryWindow);
}

VOID ClipHistoryInitialize(VOID)
{
    SHWINDOW *w = &ClipHistoryWindow;
    w->Title = "Clipboard";
    w->Dialog = TRUE;
    w->Frameless = TRUE;
    w->FixedSize = TRUE;
    w->Rect = MakeRect(600, 200, PANEL_W, PANEL_H);
    w->Paint = Paint;
    w->HitTest = HitTest;
    w->Click = Click;
    w->Key = Key;
    w->Wheel = Wheel;
    w->Tick = Tick;
}
