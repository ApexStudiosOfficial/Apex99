/*
 * ofc.c - Apex Office's shared parts (see ofc.h): the Ribbon, Backstage, the Quick Access
 * Toolbar, the status bar, Super ToolTips, the colour picker and lists, fonts, files, dates.
 *
 * The look is Office 2010's (the Silver scheme): a pale ribbon, golden hover and pressed
 * buttons, the File tab in the program's colour, Backstage with its coloured navigation.
 */
#include "ofc.h"

#define HOT_TOP     RGB(255, 245, 204)
#define HOT_BOTTOM  RGB(255, 228, 152)
#define HOT_BORDER  RGB(229, 195, 101)
#define DOWN_TOP    RGB(254, 220, 152)
#define DOWN_BOTTOM RGB(252, 190, 101)
#define DOWN_BORDER RGB(194, 150, 60)
#define INK         RGB(36, 42, 54)
#define INK_OFF     RGB(160, 165, 174)
#define LINE        RGB(182, 189, 199)

static VOID HLine(PSURFACE s, LONG x, LONG y, LONG w, ULONG c) { GdiFillRect(s, MakeRect(x, y, w, 1), c); }
static VOID VLine(PSURFACE s, LONG x, LONG y, LONG h, ULONG c) { GdiFillRect(s, MakeRect(x, y, 1, h), c); }
static ULONG Mix(ULONG a, ULONG b, ULONG t)          /* t/256 of b */
{
    ULONG r = (((a >> 16) & 255) * (256 - t) + ((b >> 16) & 255) * t) >> 8;
    ULONG g = (((a >> 8) & 255) * (256 - t) + ((b >> 8) & 255) * t) >> 8;
    ULONG l = ((a & 255) * (256 - t) + (b & 255) * t) >> 8;
    return 0xFF000000u | r << 16 | g << 8 | l;
}
static VOID Arrow(PSURFACE s, LONG cx, LONG cy, ULONG c) { for (int k = 0; k < 3; k++) HLine(s, cx - 2 + k, cy + k, 5 - 2 * k, c); }
static VOID ButtonFace(PSURFACE s, RECT r, BOOLEAN Hot, BOOLEAN Down)
{
    if (Down) { GdiRoundRect(s, r, 2, DOWN_TOP, DOWN_BOTTOM); GdiRoundFrame(s, r, 2, DOWN_BORDER); }
    else if (Hot) { GdiRoundRect(s, r, 2, HOT_TOP, HOT_BOTTOM); GdiRoundFrame(s, r, 2, HOT_BORDER); }
}
static LONG TextW(PCSTR t) { return t ? FontMeasure(Apxw.FontUi, t) : 0; }

/* ============================================================ layout */
typedef struct { const OFC_ITEM *It; RECT R; BOOLEAN Popup; } SLOT;
typedef struct { const OFC_GROUP *G; RECT R; BOOLEAN Collapsed; } GSLOT;
static SLOT Slots[200];
static ULONG SlotCount;
static GSLOT Groups[20];
static ULONG GroupCount;
static RECT TabRects[16], FileRect, MinRect, HelpRect, PopupRect;
static int TabOf[16];                       /* visible tab -> index */
static ULONG TabCount;
static int PopupGroup = -1;                 /* a collapsed group that's open */
static LONG GalleryScroll[64];              /* per gallery item, its first row of tiles */
static int MoreGallery;                     /* a gallery's "more" grid that's open (its item), or 0 */
static RECT MoreRect;
static LONG LastX, LastY;

static BOOLEAN TabVisible(OFC_BAR *B, ULONG i)
{
    const OFC_TAB *t = &B->Tabs[i];
    if (!t->ShowId) return TRUE;
    OFC_STATE st = { 0 };
    if (B->GetState) B->GetState(t->ShowId, &st);
    return st.Checked;
}
/* the tab showing went away (a contextual one, or another part of the program): the first one that's there */
static VOID FixTab(OFC_BAR *B)
{
    if (B->Tab >= 0 && (ULONG)B->Tab < B->TabCount && TabVisible(B, (ULONG)B->Tab)) return;
    for (ULONG i = 0; i < B->TabCount; i++) if (TabVisible(B, i)) { B->Tab = (int)i; return; }
}

static VOID StateOf(OFC_BAR *B, const OFC_ITEM *it, OFC_STATE *st)
{
    memset(st, 0, sizeof(*st));
    if (B->GetState && it->Id) B->GetState(it->Id, st);
    if (!st->TileW) st->TileW = 64;
    if (!st->TileH) st->TileH = 56;
}

static LONG LargeWidth(const OFC_ITEM *it)
{
    LONG w = 0;
    CHAR line[64];
    PCSTR t = it->Text ? it->Text : "";
    while (*t) {
        ULONG n = 0;
        while (t[n] && t[n] != '\n' && n < sizeof(line) - 1) { line[n] = t[n]; n++; }
        line[n] = 0;
        w = MAX(w, TextW(line) + 10);
        t += n;
        if (*t == '\n') t++;
    }
    if (it->Kind == OB_MENU && !strchr(it->Text ? it->Text : "", '\n')) w = MAX(w, 30);
    return MAX(w, 40);
}

static LONG SmallWidth(OFC_BAR *B, const OFC_ITEM *it)
{
    OFC_STATE st;
    StateOf(B, it, &st);
    switch (it->Kind) {
    case OB_DROP: return it->Width ? it->Width : 100;
    case OB_GALLERY: return it->Width ? it->Width : 3 * st.TileW + 22;
    case OB_CHECK: return 20 + TextW(it->Text) + 4;
    case OB_LABEL: return (it->Width ? it->Width : TextW(st.Text ? st.Text : it->Text)) + 6;
    }
    LONG w = it->Glyph ? 22 : 8;
    if (!(it->Flags & OF_NOLABEL) && it->Text && *it->Text) w += TextW(it->Text) + (it->Glyph ? 4 : 0);
    if (it->Kind == OB_MENU || it->Kind == OB_COLOR) w += 11;
    if (it->Width) w = it->Width;
    return w;
}

/* lays out one group's items from x; Emit: record them. Returns the group's width */
#define ITEMS_TOP 3
#define ITEMS_H   66
static LONG LayoutGroup(OFC_BAR *B, const OFC_GROUP *g, LONG x0, LONG top, BOOLEAN Emit, BOOLEAN Popup)
{
    LONG x = x0 + 4;
    for (ULONG i = 0; i < g->Count;) {
        const OFC_ITEM *it = &g->Items[i];
        if (it->Flags & OF_LARGE || it->Kind == OB_GALLERY) {
            LONG w;
            RECT r;
            if (it->Flags & OF_LARGE) { w = LargeWidth(it); r = MakeRect(x, top + ITEMS_TOP, w, ITEMS_H); }
            else { w = SmallWidth(B, it); r = MakeRect(x, top + ITEMS_TOP + 1, w, ITEMS_H - 2); }
            if (Emit && SlotCount < ARRAYSIZE(Slots)) Slots[SlotCount++] = (SLOT){ it, r, Popup };
            x += w + 2;
            i++;
            continue;
        }
        /* a block of rows: items until a large one, a gallery or OF_COL */
        ULONG j = i, rows = 1;
        for (; j < g->Count; j++) {
            const OFC_ITEM *k = &g->Items[j];
            if (j > i && (k->Flags & (OF_COL | OF_LARGE) || k->Kind == OB_GALLERY)) break;
            if (j > i && k->Flags & OF_ROW) rows++;
        }
        static const LONG RowY[4][3] = { { 0 }, { 22, 0, 0 }, { 8, 36, 0 }, { 0, 22, 44 } };
        rows = MIN(rows, 3u);
        LONG bw = 0, rx = 0;
        ULONG row = 0;
        for (ULONG k = i; k < j; k++) {
            const OFC_ITEM *it2 = &g->Items[k];
            if (k > i && it2->Flags & OF_ROW) { bw = MAX(bw, rx); rx = 0; row = MIN(row + 1, rows - 1); }
            LONG w = SmallWidth(B, it2);
            if (Emit && SlotCount < ARRAYSIZE(Slots))
                Slots[SlotCount++] = (SLOT){ it2, MakeRect(x + rx, top + ITEMS_TOP + RowY[rows][row], w, 22), Popup };
            rx += w + 1;
        }
        bw = MAX(bw, rx);
        x += bw + 3;
        i = j;
    }
    LONG w = x - x0 + 2;
    return MAX(w, TextW(g->Name) + (g->Launcher ? 30 : 16));
}

static VOID Layout(OFC_BAR *B, RECT c)
{
    SlotCount = GroupCount = TabCount = 0;
    /* the tab row */
    FileRect = MakeRect(c.left + 2, c.top + 2, 54, OFC_TABS_H - 2);
    LONG x = FileRect.right + 3;
    for (ULONG i = 0; i < B->TabCount && TabCount < 16; i++) {
        if (!TabVisible(B, i)) continue;
        LONG w = TextW(B->Tabs[i].Name) + 20;
        TabRects[TabCount] = MakeRect(x, c.top + 3, w, OFC_TABS_H - 2);
        TabOf[TabCount++] = (int)i;
        x += w + 1;
    }
    HelpRect = MakeRect(c.right - 24, c.top + 4, 20, 18);
    MinRect = MakeRect(c.right - 46, c.top + 4, 20, 18);
    if (!TabVisible(B, (ULONG)B->Tab)) B->Tab = 0;
    if (B->Minimized || B->Backstage) return;
    /* the groups of the tab showing; when they don't fit, the right-most fold into buttons */
    const OFC_TAB *t = &B->Tabs[B->Tab];
    LONG top = c.top + OFC_TABS_H, avail = c.right - c.left - 6;
    LONG nat[20] = { 0 }, total = 0;
    ULONG n = MIN((ULONG)t->Count, 20u);
    for (ULONG gi = 0; gi < n; gi++) { nat[gi] = LayoutGroup(B, &t->Groups[gi], 0, top, FALSE, FALSE); total += nat[gi] + 2; }
    BOOLEAN fold[20] = { 0 };
    for (LONG gi = (LONG)n - 1; gi >= 0 && total > avail; gi--) {
        LONG cw = MAX(TextW(t->Groups[gi].Name) + 14, 50);
        total -= nat[gi] - cw;
        fold[gi] = TRUE;
    }
    x = c.left + 3;
    for (ULONG gi = 0; gi < n; gi++) {
        const OFC_GROUP *g = &t->Groups[gi];
        LONG w = fold[gi] ? MAX(TextW(g->Name) + 14, 50) : nat[gi];
        Groups[GroupCount++] = (GSLOT){ g, MakeRect(x, top, w, OFC_RIBBON_H - 1), fold[gi] };
        if (!fold[gi]) LayoutGroup(B, g, x, top, TRUE, FALSE);
        x += w + 2;
    }
    if (PopupGroup >= (int)GroupCount || (PopupGroup >= 0 && !Groups[PopupGroup].Collapsed)) PopupGroup = -1;
    if (PopupGroup >= 0) {
        GSLOT *gs = &Groups[PopupGroup];
        LONG w = nat[PopupGroup];
        LONG px = MIN(gs->R.left, c.right - w - 4);
        PopupRect = MakeRect(px, top + OFC_RIBBON_H - 1, w, OFC_RIBBON_H - 1);
        LayoutGroup(B, gs->G, px, PopupRect.top, TRUE, TRUE);
    }
}

static LONG ChromeTop(OFC_BAR *B) { return OFC_TABS_H + (B->Minimized ? 0 : OFC_RIBBON_H) + (B->NoQat ? 0 : OFC_QAT_H); }
RECT OfcContentRect(OFC_BAR *B, RECT c) { return (RECT){ c.left, c.top + ChromeTop(B), c.right, c.bottom - OFC_STATUS_H }; }
static RECT QatRow(OFC_BAR *B, RECT c) { LONG y = c.top + OFC_TABS_H + (B->Minimized ? 0 : OFC_RIBBON_H); return MakeRect(c.left, y, c.right - c.left, OFC_QAT_H); }
static RECT QatRect(OFC_BAR *B, RECT c, ULONG i) { RECT q = QatRow(B, c); return MakeRect(q.left + 6 + (LONG)i * 24, q.top + 2, 23, 22); }

RECT OfcItemRect(OFC_BAR *B, RECT c, int Id)
{
    FixTab(B);
    Layout(B, c);
    for (ULONG i = 0; i < SlotCount; i++) if (Slots[i].It->Id == Id) return Slots[i].R;
    if (!B->NoQat) for (ULONG i = 0; i < B->QatCount; i++) if (B->Qat[i].Id == Id) return QatRect(B, c, i);
    return MakeRect(c.left + 40, c.top + OFC_TABS_H + 20, 10, 10);
}

/* ============================================================ Backstage geometry */
#define BS_NAV_W 140
enum { BSI_SAVE, BSI_SAVEAS, BSI_OPEN, BSI_CLOSE, BSI_INFO, BSI_RECENT, BSI_NEW, BSI_HELP, BSI_EXIT, BSI_COUNT };
static const struct { ULONG Flag; PCSTR Text; UCHAR Glyph; BOOLEAN Page; } BsItems[BSI_COUNT] = {
    { OBS_SAVE, "Save", G_SAVE, FALSE }, { OBS_SAVEAS, "Save As", G_SAVEAS, FALSE }, { OBS_OPEN, "Open", G_OPEN, FALSE },
    { OBS_CLOSE, "Close", G_CLOSE, FALSE }, { OBS_INFO, "Info", 0, TRUE }, { OBS_RECENT, "Recent", 0, TRUE },
    { OBS_NEW, "New", 0, TRUE }, { OBS_HELP, "Help", 0, TRUE }, { OBS_EXIT, "Exit", G_EXIT, FALSE },
};
static RECT BsArea(RECT c) { return (RECT){ c.left, c.top + OFC_TABS_H, c.right, c.bottom }; }
static RECT BsItemRect(OFC_BAR *B, RECT c, int i)
{
    RECT a = BsArea(c);
    LONG y = a.top + 8;
    for (int k = 0; k < BSI_COUNT; k++) {
        if (!(B->App->Backstage & BsItems[k].Flag)) continue;
        LONG h = BsItems[k].Page ? 34 : 26;
        if (k == BSI_INFO || k == BSI_EXIT) y += 8;
        if (k == i) return MakeRect(a.left + 4, y, BS_NAV_W - 8, h);
        y += h + 1;
    }
    return MakeRect(0, 0, 0, 0);
}
static int FirstPage(OFC_BAR *B)
{
    for (int k = 0; k < BSI_COUNT; k++) if (BsItems[k].Page && B->App->Backstage & BsItems[k].Flag) return k;
    return -1;
}

/* recent files */
#define MAX_RECENT 12
static WCHAR Recent[MAX_RECENT][260];
static ULONG RecentCount;
static WCHAR RecentFile[260];
static RECT BsRecentRect(RECT c, ULONG i) { RECT a = BsArea(c); return MakeRect(a.left + BS_NAV_W + 24, a.top + 62 + (LONG)i * 42, MIN(560, a.right - a.left - BS_NAV_W - 48), 40); }
static RECT BsTemplateRect(RECT c, ULONG i)
{
    RECT a = BsArea(c);
    LONG per = MAX(1, (a.right - a.left - BS_NAV_W - 40) / 118);
    return MakeRect(a.left + BS_NAV_W + 24 + (LONG)(i % per) * 118, a.top + 64 + (LONG)(i / per) * 130, 110, 122);
}

/* ============================================================ painting */
static VOID PaintItem(OFC_BAR *B, PSHWINDOW w, PSURFACE s, const SLOT *sl)
{
    const OFC_ITEM *it = sl->It;
    RECT r = sl->R;
    OFC_STATE st;
    StateOf(B, it, &st);
    BOOLEAN hot = w->Hot == it->Id && !st.Disabled, down = hot && w->Pressed == it->Id;
    ULONG ink = st.Disabled ? INK_OFF : INK;
    if (it->Kind == OB_LABEL) {
        FontDrawFit(s, Apxw.FontUi, r.left + 2, r.top + 15, st.Text ? st.Text : it->Text, ink, r.right - r.left - 4);
        return;
    }
    if (it->Kind == OB_GALLERY) {
        GdiFillRect(s, r, RGB(255, 255, 255));
        GdiRoundFrame(s, r, 0, hot ? HOT_BORDER : RGB(198, 204, 213));
        LONG gx = r.right - 15;
        RECT tiles = { r.left + 2, r.top + 2, gx - 1, r.bottom - 2 };
        LONG perRow = MAX(1, (tiles.right - tiles.left) / st.TileW), rowsVis = MAX(1, (tiles.bottom - tiles.top) / st.TileH);
        LONG idx = it->Id - OFC_FIRST;
        LONG *scroll = idx >= 0 && idx < 64 ? &GalleryScroll[idx] : NULL;
        LONG maxRow = MAX(0, (st.Count + perRow - 1) / perRow - rowsVis);
        if (scroll) *scroll = CLAMP(*scroll, 0, maxRow);
        LONG first = (scroll ? *scroll : 0) * perRow;
        RECT clip = s->Clip, cc;
        if (IntersectRect(&cc, &clip, &tiles)) {
            GdiSetClip(s, &cc);
            for (LONG i = first; i < st.Count && i < first + perRow * rowsVis; i++) {
                LONG k = i - first;
                RECT tr = MakeRect(tiles.left + (k % perRow) * st.TileW, tiles.top + (k / perRow) * st.TileH, st.TileW - 1, st.TileH - 1);
                BOOLEAN th = w->Hot == OFC_TILE(it->Id, i);
                if (i == st.Selected) { GdiRoundRect(s, tr, 1, DOWN_TOP, DOWN_BOTTOM); GdiRoundFrame(s, tr, 1, DOWN_BORDER); }
                else if (th) { GdiRoundRect(s, tr, 1, HOT_TOP, HOT_BOTTOM); GdiRoundFrame(s, tr, 1, HOT_BORDER); }
                if (B->DrawTile) B->DrawTile(it->Id, i, s, InflateRectR(tr, -3), th);
            }
            GdiSetClip(s, &clip);
        }
        /* up, down, more */
        LONG bh = (r.bottom - r.top) / 3;
        for (int b = 0; b < 3; b++) {
            RECT br = MakeRect(gx, r.top + b * bh, 15, b == 2 ? r.bottom - r.top - 2 * bh : bh);
            BOOLEAN bhot = w->Hot == OFC_GALBTN(it->Id, b);
            GdiGradientRect(s, br, bhot ? HOT_TOP : RGB(246, 248, 251), bhot ? HOT_BOTTOM : RGB(226, 231, 238));
            GdiRoundFrame(s, br, 0, RGB(198, 204, 213));
            LONG cx = br.left + 7, cy = (br.top + br.bottom) / 2 - 1;
            if (b == 0) for (int k = 0; k < 3; k++) HLine(s, cx - k, cy - 1 + k, 1 + 2 * k, INK);
            else { Arrow(s, cx, cy, INK); if (b == 2) HLine(s, cx - 3, cy - 3, 7, INK); }
        }
        return;
    }
    if (it->Kind == OB_DROP) {
        GdiFillRect(s, r, st.Disabled ? RGB(244, 245, 247) : RGB(255, 255, 255));
        GdiRoundFrame(s, r, 0, hot ? HOT_BORDER : RGB(171, 180, 193));
        RECT ar = { r.right - 15, r.top + 1, r.right - 1, r.bottom - 1 };
        if (hot) GdiGradientRect(s, ar, HOT_TOP, HOT_BOTTOM);
        Arrow(s, ar.left + 7, (r.top + r.bottom) / 2 - 1, ink);
        FontDrawFit(s, Apxw.FontUi, r.left + 4, r.top + 15, st.Text ? st.Text : it->Text, ink, r.right - r.left - 22);
        return;
    }
    if (it->Kind == OB_CHECK) {
        RECT bx = MakeRect(r.left + 3, r.top + 4, 13, 13);
        GdiGradientRect(s, bx, hot ? HOT_TOP : RGB(255, 255, 255), hot ? HOT_BOTTOM : RGB(236, 239, 243));
        GdiRoundFrame(s, bx, 0, RGB(142, 151, 166));
        if (st.Checked) for (int k = 0; k < 7; k++) GdiFillRect(s, MakeRect(bx.left + 2 + k, bx.top + (k < 3 ? 5 + k : 10 - k), 2, 2), RGB(30, 60, 120));
        FontDraw(s, Apxw.FontUi, r.left + 20, r.top + 15, it->Text, ink);
        return;
    }
    ButtonFace(s, r, hot || (st.Checked && FALSE), down || st.Checked);
    if (st.Checked && hot && !down) GdiRoundFrame(s, r, 2, DOWN_BORDER);
    BOOLEAN split = it->Kind == OB_COLOR;
    if (it->Flags & OF_LARGE) {
        OfcGlyphLarge(s, MakeRect(r.left, r.top + 3, r.right - r.left, 34), it->Glyph);
        if (split && hot) HLine(s, r.left + 2, r.top + 38, r.right - r.left - 4, HOT_BORDER);
        PCSTR t = it->Text ? it->Text : "";
        PCSTR nl = strchr(t, '\n');
        CHAR a[64];
        ULONG n = nl ? (ULONG)MIN((SIZE_T)(nl - t), sizeof(a) - 1) : (ULONG)MIN(strlen(t), sizeof(a) - 1);
        memcpy(a, t, n); a[n] = 0;
        LONG cx = (r.left + r.right) / 2;
        FontDraw(s, Apxw.FontUi, cx - TextW(a) / 2, r.top + 50, a, ink);
        if (nl) {
            LONG tw = TextW(nl + 1) + (it->Kind == OB_MENU ? 9 : 0);
            FontDraw(s, Apxw.FontUi, cx - tw / 2, r.top + 63, nl + 1, ink);
            if (it->Kind == OB_MENU) Arrow(s, cx + tw / 2 - 3, r.top + 58, ink);
        } else if (it->Kind == OB_MENU) Arrow(s, cx, r.top + 58, ink);
        return;
    }
    LONG x = r.left + 3;
    if (it->Glyph) {
        OfcGlyph(s, MakeRect(x, r.top + 3, 16, 16), it->Glyph, ink);
        if (it->Kind == OB_COLOR) GdiFillRect(s, MakeRect(x, r.top + 16, 16, 4), st.Color ? st.Color | 0xFF000000u : RGB(255, 255, 255));
        x += 20;
    } else x += 2;
    if (!(it->Flags & OF_NOLABEL) && it->Text && *it->Text) {
        FontDraw(s, Apxw.FontUi, x, r.top + 15, it->Text, ink);
        x += TextW(it->Text) + 2;
    }
    if (it->Kind == OB_MENU || it->Kind == OB_COLOR) {
        if (split && hot) VLine(s, r.right - 11, r.top + 2, r.bottom - r.top - 4, HOT_BORDER);
        Arrow(s, r.right - 6, r.top + 10, ink);
    }
}

static VOID PaintGroupFrame(OFC_BAR *B, PSHWINDOW w, PSURFACE s, GSLOT *gs, RECT r)
{
    UNREFERENCED_PARAMETER(B);
    /* the label, the launcher and the separator */
    LONG ly = r.bottom - 17;
    LONG tw = TextW(gs->G->Name);
    FontDraw(s, Apxw.FontUi, (r.left + r.right) / 2 - tw / 2 - (gs->G->Launcher ? 6 : 0), ly + 13, gs->G->Name, RGB(88, 98, 114));
    if (gs->G->Launcher) {
        RECT lr = MakeRect(r.right - 16, ly + 2, 13, 13);
        if (w->Hot == gs->G->Launcher) ButtonFace(s, lr, TRUE, w->Pressed == gs->G->Launcher);
        GdiRoundFrame(s, MakeRect(lr.left + 3, lr.top + 3, 7, 7), 0, RGB(110, 120, 135));
        for (int k = 0; k < 3; k++) GdiFillRect(s, MakeRect(lr.left + 7 - k, lr.top + 7 - k, 1, 1), RGB(60, 70, 90));
        GdiFillRect(s, MakeRect(lr.left + 7, lr.top + 5, 1, 3), RGB(60, 70, 90));
        GdiFillRect(s, MakeRect(lr.left + 5, lr.top + 7, 3, 1), RGB(60, 70, 90));
    }
    VLine(s, r.right, r.top + 4, r.bottom - r.top - 8, RGB(198, 204, 214));
    VLine(s, r.right + 1, r.top + 4, r.bottom - r.top - 8, RGB(255, 255, 255));
}

static VOID PaintRibbon(OFC_BAR *B, PSHWINDOW w, PSURFACE s, RECT c)
{
    RECT body = MakeRect(c.left, c.top + OFC_TABS_H, c.right - c.left, OFC_RIBBON_H);
    GdiGradientRect(s, body, RGB(252, 253, 254), RGB(229, 234, 240));
    HLine(s, body.left, body.bottom - 1, body.right - body.left, LINE);
    for (ULONG gi = 0; gi < GroupCount; gi++) {
        GSLOT *gs = &Groups[gi];
        if (gs->Collapsed) {
            RECT br = MakeRect(gs->R.left + 2, gs->R.top + 3, gs->R.right - gs->R.left - 4, gs->R.bottom - gs->R.top - 6);
            BOOLEAN hot = w->Hot == OFC_COLLAPSED + (int)gi, open = PopupGroup == (int)gi;
            ButtonFace(s, br, hot, open);
            const OFC_ITEM *first = gs->G->Count ? &gs->G->Items[0] : NULL;
            RECT ic = MakeRect((br.left + br.right) / 2 - 16, br.top + 6, 32, 32);
            GdiRoundRect(s, ic, 3, RGB(255, 255, 255), RGB(232, 236, 242));
            GdiRoundFrame(s, ic, 3, RGB(190, 197, 208));
            if (first) OfcGlyph(s, InflateRectR(ic, -8), first->Glyph, INK);
            LONG tw = TextW(gs->G->Name);
            FontDraw(s, Apxw.FontUi, (br.left + br.right) / 2 - tw / 2, br.top + 56, gs->G->Name, INK);
            Arrow(s, (br.left + br.right) / 2, br.top + 66, INK);
            VLine(s, gs->R.right, gs->R.top + 4, gs->R.bottom - gs->R.top - 8, RGB(198, 204, 214));
            continue;
        }
        PaintGroupFrame(B, w, s, gs, gs->R);
    }
    for (ULONG i = 0; i < SlotCount; i++) if (!Slots[i].Popup) PaintItem(B, w, s, &Slots[i]);
}

static VOID PaintPopups(OFC_BAR *B, PSHWINDOW w, PSURFACE s)
{
    if (PopupGroup >= 0) {
        RECT r = PopupRect;
        GdiFillRect(s, MakeRect(r.left + 3, r.top + 4, r.right - r.left, r.bottom - r.top), ARGB(50, 0, 0, 0));
        GdiGradientRect(s, r, RGB(252, 253, 254), RGB(229, 234, 240));
        GdiRoundFrame(s, r, 0, RGB(150, 160, 174));
        GSLOT g = Groups[PopupGroup];
        PaintGroupFrame(B, w, s, &g, r);
        for (ULONG i = 0; i < SlotCount; i++) if (Slots[i].Popup) PaintItem(B, w, s, &Slots[i]);
    }
    if (MoreGallery) {
        const OFC_ITEM *it = NULL;
        for (ULONG i = 0; i < SlotCount; i++) if (Slots[i].It->Id == MoreGallery) it = Slots[i].It;
        if (!it) { MoreGallery = 0; return; }
        OFC_STATE st;
        StateOf(B, it, &st);
        RECT r = MoreRect;
        GdiFillRect(s, MakeRect(r.left + 3, r.top + 4, r.right - r.left, r.bottom - r.top), ARGB(50, 0, 0, 0));
        GdiFillRect(s, r, RGB(255, 255, 255));
        GdiRoundFrame(s, r, 0, RGB(150, 160, 174));
        LONG per = MAX(1, (r.right - r.left - 4) / st.TileW);
        for (LONG i = 0; i < st.Count; i++) {
            RECT tr = MakeRect(r.left + 2 + (i % per) * st.TileW, r.top + 2 + (i / per) * st.TileH, st.TileW - 1, st.TileH - 1);
            BOOLEAN th = w->Hot == OFC_TILE(it->Id, i);
            if (i == st.Selected) { GdiRoundRect(s, tr, 1, DOWN_TOP, DOWN_BOTTOM); GdiRoundFrame(s, tr, 1, DOWN_BORDER); }
            else if (th) { GdiRoundRect(s, tr, 1, HOT_TOP, HOT_BOTTOM); GdiRoundFrame(s, tr, 1, HOT_BORDER); }
            if (B->DrawTile) B->DrawTile(it->Id, i, s, InflateRectR(tr, -3), th);
        }
    }
}

static VOID PaintTabs(OFC_BAR *B, PSHWINDOW w, PSURFACE s, RECT c)
{
    RECT row = MakeRect(c.left, c.top, c.right - c.left, OFC_TABS_H);
    GdiGradientRect(s, row, RGB(236, 239, 244), RGB(222, 227, 234));
    if (!B->Backstage && !B->Minimized) HLine(s, row.left, row.bottom - 1, row.right - row.left, LINE);
    /* File */
    BOOLEAN fh = w->Hot == OFC_FILE;
    ULONG a = B->App->Accent, d = B->App->AccentDark;
    GdiRoundRect(s, FileRect, 2, fh || B->Backstage ? Mix(a, RGB(255, 255, 255), 50) : a, fh || B->Backstage ? a : d);
    GdiRoundFrame(s, FileRect, 2, d);
    LONG tw = TextW("File");
    FontDraw(s, Apxw.FontUi, (FileRect.left + FileRect.right) / 2 - tw / 2, FileRect.top + 16, "File", RGB(255, 255, 255));
    for (ULONG i = 0; i < TabCount; i++) {
        const OFC_TAB *t = &B->Tabs[TabOf[i]];
        RECT r = TabRects[i];
        BOOLEAN sel = TabOf[i] == B->Tab && !B->Backstage && !B->Minimized, hot = w->Hot == OFC_TABID + TabOf[i];
        if (t->Context) {
            GdiGradientRect(s, MakeRect(r.left, r.top - 3, r.right - r.left, r.bottom - r.top + 2), Mix(RGB(255, 255, 255), t->ContextColor, 90), Mix(RGB(255, 255, 255), t->ContextColor, 40));
            HLine(s, r.left, r.top - 3, r.right - r.left, t->ContextColor);
            HLine(s, r.left, r.top - 2, r.right - r.left, t->ContextColor);
        }
        if (sel) {
            GdiFillRect(s, MakeRect(r.left, r.top, r.right - r.left, r.bottom - r.top + 1), RGB(252, 253, 254));
            VLine(s, r.left, r.top, r.bottom - r.top, LINE);
            VLine(s, r.right - 1, r.top, r.bottom - r.top, LINE);
            HLine(s, r.left, r.top, r.right - r.left, LINE);
        } else if (hot) {
            GdiGradientRect(s, r, RGB(248, 249, 251), RGB(238, 241, 245));
            GdiRoundFrame(s, r, 1, RGB(202, 208, 217));
        }
        FontDraw(s, Apxw.FontUi, r.left + 10, r.top + 16, t->Name, t->Context ? Mix(INK, t->ContextColor, 120) : INK);
    }
    /* minimize the ribbon, help */
    BOOLEAN mh = w->Hot == OFC_MINIMIZE, hh = w->Hot == OFC_HELP;
    ButtonFace(s, MinRect, mh, FALSE);
    LONG cx = (MinRect.left + MinRect.right) / 2, cy = MinRect.top + 7;
    for (int k = 0; k < 4; k++) HLine(s, B->Minimized ? cx - 3 + k : cx - k, B->Minimized ? cy + k : cy + k, B->Minimized ? 7 - 2 * k : 1 + 2 * k, INK);
    ButtonFace(s, HelpRect, hh, FALSE);
    GdiRoundRect(s, MakeRect(HelpRect.left + 3, HelpRect.top + 2, 14, 14), 7, RGB(90, 150, 230), RGB(30, 90, 190));
    FontDraw(s, Apxw.FontUiBold, HelpRect.left + 7, HelpRect.top + 13, "?", RGB(255, 255, 255));
}

static VOID PaintQat(OFC_BAR *B, PSHWINDOW w, PSURFACE s, RECT c)
{
    if (B->NoQat) return;
    RECT q = QatRow(B, c);
    GdiGradientRect(s, q, RGB(234, 238, 243), RGB(221, 227, 235));
    HLine(s, q.left, q.bottom - 1, q.right - q.left, RGB(176, 184, 196));
    for (ULONG i = 0; i < B->QatCount; i++) {
        const OFC_ITEM *it = &B->Qat[i];
        OFC_STATE st;
        StateOf(B, it, &st);
        RECT r = QatRect(B, c, i);
        BOOLEAN hot = w->Hot == it->Id && !st.Disabled;
        ButtonFace(s, r, hot, hot && w->Pressed == it->Id);
        OfcGlyph(s, MakeRect(r.left + 3, r.top + 3, 16, 16), it->Glyph, st.Disabled ? INK_OFF : INK);
    }
}

/* ToolTips */
static int TipId;
static ULONGLONG TipSince;
static BOOLEAN TipShown;
static const OFC_ITEM *FindItem(OFC_BAR *B, int Id, RECT *r)
{
    for (ULONG i = 0; i < SlotCount; i++) if (Slots[i].It->Id == Id) { if (r) *r = Slots[i].R; return Slots[i].It; }
    for (ULONG i = 0; i < B->QatCount; i++) if (B->Qat[i].Id == Id) { if (r) *r = MakeRect(0, 0, 0, 0); return &B->Qat[i]; }
    return NULL;
}
static VOID PaintTip(OFC_BAR *B, PSHWINDOW w, PSURFACE s, RECT c)
{
    if (!TipShown || TipId != w->Hot || OfcOverlayOpen() || ShPopupMenuOpen()) return;
    RECT ir;
    const OFC_ITEM *it = FindItem(B, TipId, &ir);
    PCSTR title = NULL, body = NULL;
    CHAR t[96];
    if (it) {
        PCSTR tip = it->Tip ? it->Tip : it->Text;
        if (!tip) return;
        PCSTR nl = strchr(tip, '\n');
        if (nl) { ULONG n = (ULONG)MIN((SIZE_T)(nl - tip), sizeof(t) - 1); memcpy(t, tip, n); t[n] = 0; title = t; body = nl + 1; }
        else title = tip;
        if (ir.right == 0) ir = QatRect(B, c, (ULONG)(it - B->Qat));
    } else if (TipId == OFC_FILE) { title = "File"; body = "Open, save, print and share, in Backstage view."; ir = FileRect; }
    else if (TipId == OFC_MINIMIZE) { title = B->Minimized ? "Expand the Ribbon (Ctrl+F1)" : "Minimize the Ribbon (Ctrl+F1)"; body = "Show only the tab names on the Ribbon."; ir = MinRect; }
    else if (TipId == OFC_HELP) { title = "Help (F1)"; body = "About this program, and how to get started."; ir = HelpRect; }
    else return;
    /* wrap the body to 230 pixels */
    LONG wmax = 240, lines = 0;
    CHAR wrapped[8][80];
    if (body) {
        PCSTR p = body;
        while (*p && lines < 8) {
            ULONG n = 0, last = 0;
            while (p[n] && p[n] != '\n' && n < 79) {
                CHAR save[80];
                memcpy(save, p, n + 1); save[n + 1] = 0;
                if (FontMeasure(Apxw.FontUi, save) > 228 && last) break;
                if (p[n] == ' ') last = n;
                n++;
            }
            if (p[n] && p[n] != '\n' && last) n = last;
            memcpy(wrapped[lines], p, n); wrapped[lines][n] = 0;
            lines++;
            p += n;
            while (*p == ' ' || *p == '\n') p++;
        }
    }
    LONG h = 26 + lines * 16 + (lines ? 6 : -4);
    LONG x = MIN(ir.left, c.right - wmax - 4);
    LONG y = it && !(ir.top > QatRow(B, c).top - 2 && ir.top < QatRow(B, c).bottom) && !B->Minimized && ir.top < c.top + OFC_TABS_H + OFC_RIBBON_H
             ? c.top + OFC_TABS_H + OFC_RIBBON_H + 2 : ir.bottom + 4;
    RECT r = MakeRect(x, y, wmax, h);
    GdiFillRect(s, MakeRect(r.left + 2, r.top + 3, wmax, h), ARGB(60, 0, 0, 0));
    GdiGradientRect(s, r, RGB(255, 255, 255), RGB(229, 230, 242));
    GdiRoundFrame(s, r, 0, RGB(118, 118, 118));
    FontDrawFit(s, Apxw.FontUiBold, r.left + 8, r.top + 18, title, RGB(76, 76, 76), wmax - 16);
    for (LONG i = 0; i < lines; i++) FontDraw(s, Apxw.FontUi, r.left + 14, r.top + 38 + i * 16, wrapped[i], RGB(76, 76, 76));
}

static VOID PaintBackstage(OFC_BAR *B, PSHWINDOW w, PSURFACE s, RECT c)
{
    RECT a = BsArea(c);
    ULONG acc = B->App->Accent;
    RECT nav = MakeRect(a.left, a.top, BS_NAV_W, a.bottom - a.top);
    GdiGradientRect(s, nav, Mix(RGB(255, 255, 255), acc, 34), Mix(RGB(255, 255, 255), acc, 18));
    VLine(s, nav.right - 1, nav.top, nav.bottom - nav.top, Mix(RGB(255, 255, 255), acc, 90));
    GdiFillRect(s, MakeRect(nav.right, a.top, a.right - nav.right, a.bottom - a.top), RGB(255, 255, 255));
    for (int k = 0; k < BSI_COUNT; k++) {
        if (!(B->App->Backstage & BsItems[k].Flag)) continue;
        RECT r = BsItemRect(B, c, k);
        BOOLEAN hot = w->Hot == OFC_BS + k, sel = BsItems[k].Page && B->BsPage == k;
        if (sel) {
            GdiGradientRect(s, r, Mix(acc, RGB(255, 255, 255), 40), B->App->AccentDark);
            for (int i = 0; i < 8; i++) VLine(s, r.right + 1 + i, (r.top + r.bottom) / 2 - 8 + i, 16 - 2 * i, RGB(255, 255, 255));
        } else if (hot) GdiRoundRect(s, r, 2, Mix(RGB(255, 255, 255), acc, 60), Mix(RGB(255, 255, 255), acc, 90));
        ULONG ink = sel ? RGB(255, 255, 255) : INK;
        if (BsItems[k].Glyph) {
            OfcGlyph(s, MakeRect(r.left + 8, r.top + 5, 16, 16), BsItems[k].Glyph, ink);
            FontDraw(s, Apxw.FontUi, r.left + 32, r.top + 17, BsItems[k].Text, ink);
        } else FontDraw(s, Apxw.FontUiBold, r.left + 12, r.top + 22, BsItems[k].Text, ink);
    }
    LONG x = nav.right + 24, y = a.top + 40;
    PAPXFONT big = WebFont(APEX_FONT_SANS, FALSE, FALSE, 24), mid = WebFont(APEX_FONT_SANS, TRUE, FALSE, 16);
    CHAR t[300];
    switch (B->BsPage) {
    case BSI_INFO: {
        _snprintf(t, sizeof(t), "Information about %s", B->DocName ? B->DocName : "this document");
        FontDrawFit(s, big, x, y, t, Mix(acc, RGB(0, 0, 0), 60), a.right - x - 16);
        y += 34;
        PCSTR info = B->Info ? B->Info() : NULL;
        if (!info || !*info) { FontDraw(s, Apxw.FontUi, x, y, "The document hasn't been saved yet.", RGB(90, 96, 108)); break; }
        FontDraw(s, mid, x, y + 6, "Properties", INK);
        y += 30;
        while (*info) {
            PCSTR tab = strchr(info, '\t'), nl = strchr(info, '\n');
            if (!nl) nl = info + strlen(info);
            ULONG n = (ULONG)MIN((SIZE_T)(nl - info), sizeof(t) - 1);
            memcpy(t, info, n); t[n] = 0;
            if (tab && tab < nl) {
                t[tab - info] = 0;
                FontDraw(s, Apxw.FontUi, x, y, t, RGB(90, 96, 108));
                FontDrawFit(s, Apxw.FontUi, x + 130, y, t + (tab - info) + 1, INK, a.right - x - 150);
            } else FontDraw(s, Apxw.FontUi, x, y, t, INK);
            y += 20;
            info = *nl ? nl + 1 : nl;
        }
        break;
    }
    case BSI_RECENT:
        FontDraw(s, big, x, y, "Recent Documents", Mix(acc, RGB(0, 0, 0), 60));
        if (!RecentCount) FontDraw(s, Apxw.FontUi, x, y + 34, "Documents you open and save show up here.", RGB(90, 96, 108));
        for (ULONG i = 0; i < RecentCount; i++) {
            RECT r = BsRecentRect(c, i);
            if (r.bottom > a.bottom) break;
            if (w->Hot == OFC_BS + 100 + (int)i) GdiRoundRect(s, r, 2, HOT_TOP, HOT_BOTTOM);
            OfcGlyph(s, MakeRect(r.left + 8, r.top + 12, 16, 16), B->App->Glyph, INK);
            CHAR leaf[128], path[300];
            OfcLeafUtf8(Recent[i], leaf, sizeof(leaf));
            ShUtf16ToUtf8(path, sizeof(path), Recent[i], (ULONG)wcslen(Recent[i]));
            FontDrawFit(s, Apxw.FontUiBold, r.left + 34, r.top + 17, leaf, INK, r.right - r.left - 40);
            FontDrawFit(s, Apxw.FontSmall, r.left + 34, r.top + 33, path, RGB(110, 116, 126), r.right - r.left - 40);
        }
        break;
    case BSI_NEW:
        FontDraw(s, big, x, y, "Available Templates", Mix(acc, RGB(0, 0, 0), 60));
        for (ULONG i = 0; i < B->App->TemplateCount; i++) {
            RECT r = BsTemplateRect(c, i);
            if (r.bottom > a.bottom) break;
            BOOLEAN hot = w->Hot == OFC_BS + 200 + (int)i;
            if (hot) { GdiRoundRect(s, r, 2, HOT_TOP, HOT_BOTTOM); GdiRoundFrame(s, r, 2, HOT_BORDER); }
            RECT pg = MakeRect(r.left + 23, r.top + 8, 64, 78);
            GdiFillRect(s, MakeRect(pg.left + 2, pg.top + 3, 64, 78), ARGB(50, 0, 0, 0));
            GdiFillRect(s, pg, RGB(255, 255, 255));
            GdiRoundFrame(s, pg, 0, RGB(180, 186, 196));
            if (i) { GdiFillRect(s, MakeRect(pg.left + 6, pg.top + 8, 52, 8), Mix(RGB(255, 255, 255), acc, 160)); for (int l = 0; l < 6; l++) HLine(s, pg.left + 6, pg.top + 24 + l * 7, l % 3 == 2 ? 30 : 52, RGB(196, 200, 208)); }
            OfcGlyphLarge(s, MakeRect(pg.left + 16, pg.top + 30, 32, 32), i ? B->App->Glyph : G_NONE);
            LONG tw = TextW(B->App->Templates[i]);
            FontDrawFit(s, Apxw.FontUi, MAX(r.left + 4, (r.left + r.right) / 2 - tw / 2), r.top + 104, B->App->Templates[i], INK, r.right - r.left - 8);
        }
        break;
    case BSI_HELP: {
        FontDraw(s, big, x, y, "Support", Mix(acc, RGB(0, 0, 0), 60));
        RECT logo = MakeRect(x, y + 24, 72, 72);
        GdiRoundRect(s, logo, 8, Mix(acc, RGB(255, 255, 255), 60), B->App->AccentDark);
        OfcGlyphLarge(s, MakeRect(logo.left + 20, logo.top + 20, 32, 32), B->App->Glyph);
        PAPXFONT h1 = WebFont(APEX_FONT_SANS, TRUE, FALSE, 20);
        FontDraw(s, h1, x + 90, y + 46, B->App->Name, INK);
        FontDraw(s, Apxw.FontUi, x + 90, y + 66, B->App->Tagline ? B->App->Tagline : "Part of Apex Office", RGB(90, 96, 108));
        FontDraw(s, Apxw.FontUi, x + 90, y + 84, "Apex Office 2.0, in the style of Office 2010", RGB(90, 96, 108));
        _snprintf(t, sizeof(t), "Product Activated  -  %s, %s", ShEditionName(), APEX_BITS == 64 ? "64-bit" : "32-bit");
        FontDraw(s, mid, x, y + 128, t, RGB(30, 120, 50));
        LONG hy = y + 160;
        static PCSTR const tips[] = {
            "Getting started",
            "  The Ribbon has your commands: pick a tab (Home, Insert...), then a button in one of its groups.",
            "  Point at a button for a moment to see what it does. The arrows by group names open more options.",
            "  Ctrl+F1 (or double-clicking a tab) hides the Ribbon to give the document more room.",
            "  The Quick Access Toolbar under the Ribbon keeps Save, Undo and Redo one click away.",
            "  File opens this Backstage view: new, open, save, recent documents and information.",
        };
        for (ULONG i = 0; i < ARRAYSIZE(tips); i++) {
            FontDrawFit(s, i ? Apxw.FontUi : Apxw.FontUiBold, x, hy, tips[i], i ? RGB(70, 76, 88) : INK, a.right - x - 16);
            hy += 20;
        }
        break;
    }
    }
}

VOID OfcPaintChrome(PSHWINDOW w, PSURFACE s, RECT c, OFC_BAR *B, PCSTR Status, PCSTR StatusRight)
{
    FixTab(B);
    Layout(B, c);
    PaintTabs(B, w, s, c);
    if (B->Backstage) { PaintBackstage(B, w, s, c); return; }
    if (!B->Minimized) PaintRibbon(B, w, s, c);
    PaintQat(B, w, s, c);
    /* the status bar */
    RECT sb = MakeRect(c.left, c.bottom - OFC_STATUS_H, c.right - c.left, OFC_STATUS_H);
    GdiGradientRect(s, sb, RGB(232, 236, 241), RGB(208, 215, 225));
    HLine(s, sb.left, sb.top, sb.right - sb.left, RGB(172, 180, 192));
    LONG rw = StatusRight ? FontMeasure(Apxw.FontSmall, StatusRight) : 0;
    FontDrawFit(s, Apxw.FontSmall, sb.left + 10, sb.top + 15, Status ? Status : "Ready", RGB(50, 56, 68), sb.right - sb.left - rw - 40);
    if (StatusRight) FontDraw(s, Apxw.FontSmall, sb.right - rw - 12, sb.top + 15, StatusRight, RGB(50, 56, 68));
    PaintPopups(B, w, s);
    PaintTip(B, w, s, c);
}

/* ============================================================ hit testing and clicks */
int OfcHitTest(OFC_BAR *B, RECT c, LONG x, LONG y)
{
    FixTab(B);
    LastX = x; LastY = y;
    Layout(B, c);
    if (PtInRect(&FileRect, x, y)) return OFC_FILE;
    for (ULONG i = 0; i < TabCount; i++) if (PtInRect(&TabRects[i], x, y)) return OFC_TABID + TabOf[i];
    if (PtInRect(&MinRect, x, y)) return OFC_MINIMIZE;
    if (PtInRect(&HelpRect, x, y)) return OFC_HELP;
    if (y >= c.top && y < c.top + OFC_TABS_H) return -1;
    if (B->Backstage) {
        RECT a = BsArea(c);
        if (!PtInRect(&a, x, y)) return 0;
        for (int k = 0; k < BSI_COUNT; k++) {
            if (!(B->App->Backstage & BsItems[k].Flag)) continue;
            RECT r = BsItemRect(B, c, k);
            if (PtInRect(&r, x, y)) return OFC_BS + k;
        }
        if (B->BsPage == BSI_RECENT) for (ULONG i = 0; i < RecentCount; i++) { RECT r = BsRecentRect(c, i); if (PtInRect(&r, x, y)) return OFC_BS + 100 + (int)i; }
        if (B->BsPage == BSI_NEW) for (ULONG i = 0; i < B->App->TemplateCount; i++) { RECT r = BsTemplateRect(c, i); if (PtInRect(&r, x, y)) return OFC_BS + 200 + (int)i; }
        return -1;
    }
    /* the open popups first */
    if (MoreGallery) {
        if (PtInRect(&MoreRect, x, y)) {
            for (ULONG i = 0; i < SlotCount; i++) if (Slots[i].It->Id == MoreGallery) {
                OFC_STATE st;
                StateOf(B, Slots[i].It, &st);
                LONG per = MAX(1, (MoreRect.right - MoreRect.left - 4) / st.TileW);
                LONG k = (x - MoreRect.left - 2) / st.TileW + (y - MoreRect.top - 2) / st.TileH * per;
                if (x - MoreRect.left - 2 < per * st.TileW && k >= 0 && k < st.Count) return OFC_TILE(MoreGallery, k);
            }
            return -1;
        }
    }
    for (int pass = 0; pass < 2; pass++) {
        if (pass == 0 && (PopupGroup < 0 || !PtInRect(&PopupRect, x, y))) continue;
        for (ULONG i = 0; i < SlotCount; i++) {
            SLOT *sl = &Slots[i];
            if (sl->Popup != (pass == 0) || !PtInRect(&sl->R, x, y)) continue;
            const OFC_ITEM *it = sl->It;
            if (it->Kind == OB_LABEL) return -1;
            OFC_STATE st;
            StateOf(B, it, &st);
            if (st.Disabled) return -1;
            if (it->Kind == OB_GALLERY) {
                LONG gx = sl->R.right - 15;
                if (x >= gx) { LONG bh = (sl->R.bottom - sl->R.top) / 3; return OFC_GALBTN(it->Id, MIN((y - sl->R.top) / MAX(bh, 1), 2)); }
                LONG perRow = MAX(1, (gx - 1 - sl->R.left - 2) / st.TileW);
                LONG idx = it->Id - OFC_FIRST, first = (idx >= 0 && idx < 64 ? GalleryScroll[idx] : 0) * perRow;
                LONG col = (x - sl->R.left - 2) / st.TileW, row = (y - sl->R.top - 2) / st.TileH;
                LONG k = first + row * perRow + col;
                if (col < perRow && k < st.Count) return OFC_TILE(it->Id, k);
                return -1;
            }
            return it->Id;
        }
        if (pass == 0) {
            const OFC_GROUP *g = Groups[PopupGroup].G;
            if (g->Launcher && x >= PopupRect.right - 18 && y >= PopupRect.bottom - 17) return g->Launcher;
            return -1;
        }
    }
    RECT body = MakeRect(c.left, c.top + OFC_TABS_H, c.right - c.left, B->Minimized ? 0 : OFC_RIBBON_H);
    if (PtInRect(&body, x, y)) {
        for (ULONG gi = 0; gi < GroupCount; gi++) {
            GSLOT *gs = &Groups[gi];
            if (!PtInRect(&gs->R, x, y)) continue;
            if (gs->Collapsed) return OFC_COLLAPSED + (int)gi;
            if (gs->G->Launcher && x >= gs->R.right - 18 && y >= gs->R.bottom - 17) return gs->G->Launcher;
        }
        return -1;
    }
    if (!B->NoQat) {
        RECT q = QatRow(B, c);
        if (PtInRect(&q, x, y)) {
            for (ULONG i = 0; i < B->QatCount; i++) {
                RECT r = QatRect(B, c, i);
                if (PtInRect(&r, x, y)) {
                    OFC_STATE st;
                    StateOf(B, &B->Qat[i], &st);
                    return st.Disabled ? -1 : B->Qat[i].Id;
                }
            }
            return -1;
        }
    }
    RECT sb = MakeRect(c.left, c.bottom - OFC_STATUS_H, c.right - c.left, OFC_STATUS_H);
    if (PtInRect(&sb, x, y)) return -1;
    return 0;
}

static VOID LoadRecent(OFC_BAR *B);
static VOID SaveRecent(VOID);

VOID OfcCloseBackstage(OFC_BAR *B, PSHWINDOW w) { if (B->Backstage) { B->Backstage = FALSE; ShInvalidateWindow(w); } }

VOID OfcShowTab(OFC_BAR *B, PSHWINDOW w, PCSTR Name)
{
    for (ULONG i = 0; i < B->TabCount; i++)
        if (!strcmp(B->Tabs[i].Name, Name) && TabVisible(B, i)) { B->Tab = (int)i; ShInvalidateWindow(w); return; }
}

BOOLEAN OfcClick(OFC_BAR *B, PSHWINDOW w, RECT c, int Id, BOOLEAN Dbl, OFC_COMMAND *Out)
{
    FixTab(B);
    memset(Out, 0, sizeof(*Out));
    Out->Index = -1;
    TipShown = FALSE;
    ShInvalidateWindow(w);
    BOOLEAN keepPopup = FALSE;
    if (Id == OFC_FILE) {
        B->Backstage = !B->Backstage;
        if (B->Backstage) { LoadRecent(B); B->BsPage = FirstPage(B); }
        PopupGroup = -1; MoreGallery = 0;
        return FALSE;
    }
    if (Id >= OFC_TABID && Id < OFC_TABID + 16) {
        BOOLEAN same = Id - OFC_TABID == B->Tab;
        B->Tab = Id - OFC_TABID;
        if (B->Backstage) B->Backstage = FALSE;
        else if (Dbl && same) B->Minimized = !B->Minimized;
        else if (B->Minimized && !Dbl) B->Minimized = FALSE;
        PopupGroup = -1; MoreGallery = 0;
        return FALSE;
    }
    if (Id == OFC_MINIMIZE) { B->Minimized = !B->Minimized; PopupGroup = -1; return FALSE; }
    if (Id == OFC_HELP) { if (B->App->Backstage & OBS_HELP) { B->Backstage = TRUE; B->BsPage = BSI_HELP; } return FALSE; }
    if (Id >= OFC_COLLAPSED && Id < OFC_COLLAPSED + 20) { PopupGroup = PopupGroup == Id - OFC_COLLAPSED ? -1 : Id - OFC_COLLAPSED; MoreGallery = 0; return FALSE; }
    if (Id >= OFC_BS && Id < OFC_BS + 0x1000) {
        int n = Id - OFC_BS;
        if (n < BSI_COUNT) {
            if (BsItems[n].Page) { B->BsPage = n; if (n == BSI_RECENT) LoadRecent(B); return FALSE; }
            B->Backstage = FALSE;
            static const int map[BSI_COUNT] = { OFC_CMD_SAVE, OFC_CMD_SAVEAS, OFC_CMD_OPEN, OFC_CMD_CLOSE, 0, 0, 0, 0, OFC_CMD_EXIT };
            Out->Kind = map[n];
            return Out->Kind != 0;
        }
        if (n >= 100 && n < 100 + (int)RecentCount) {
            B->Backstage = FALSE;
            Out->Kind = OFC_CMD_RECENT;
            wcsncpy(Out->Path, Recent[n - 100], 259);
            return TRUE;
        }
        if (n >= 200 && n < 200 + (int)B->App->TemplateCount) { B->Backstage = FALSE; Out->Kind = OFC_CMD_NEW; Out->Index = n - 200; return TRUE; }
        return FALSE;
    }
    if (Id >= 0x200000 && Id < 0x300000) {                   /* a gallery's buttons */
        int item = OFC_FIRST + (Id - 0x200000) / 4, b = (Id - 0x200000) % 4, idx = item - OFC_FIRST;
        if (b == 2) {
            RECT r = OfcItemRect(B, c, item);
            const OFC_ITEM *it = FindItem(B, item, NULL);
            OFC_STATE st;
            if (it) StateOf(B, it, &st); else return FALSE;
            LONG per = MAX(3, (r.right - r.left) / st.TileW);
            LONG rows = (st.Count + per - 1) / per;
            MoreRect = MakeRect(r.left, r.top, per * st.TileW + 4, rows * st.TileH + 4);
            MoreGallery = MoreGallery == item ? 0 : item;
        } else if (idx >= 0 && idx < 64) GalleryScroll[idx] += b ? 1 : -1;
        return FALSE;
    }
    if (Id >= 0x100000 && Id < 0x200000) {
        Out->Kind = OFC_CMD_ITEM;
        Out->Id = OFC_FIRST + (Id - 0x100000) / 256;
        Out->Index = (Id - 0x100000) % 256;
        Out->Anchor = OfcItemRect(B, c, Out->Id);
        MoreGallery = 0;
        PopupGroup = -1;
        return TRUE;
    }
    /* an item */
    const OFC_ITEM *it = FindItem(B, Id, &Out->Anchor);
    Out->Kind = OFC_CMD_ITEM;
    Out->Id = Id;
    if (it) {
        if (Out->Anchor.right == 0) Out->Anchor = OfcItemRect(B, c, Id);
        if (it->Kind == OB_COLOR) Out->Index = LastX >= Out->Anchor.right - 11 || (it->Flags & OF_LARGE && LastY >= Out->Anchor.top + 38) ? 1 : 0;
        keepPopup = it->Kind == OB_DROP || it->Kind == OB_MENU || (it->Kind == OB_COLOR && Out->Index == 1);
    }
    if (!keepPopup) { PopupGroup = -1; MoreGallery = 0; }
    return TRUE;
}

BOOLEAN OfcKey(OFC_BAR *B, PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Up) return FALSE;
    if (k->Code == 0x3B && k->Ctrl) { B->Minimized = !B->Minimized; ShInvalidateWindow(w); return TRUE; }
    if (k->Code == 0x3B && !k->Ctrl && (B->App->Backstage & OBS_HELP)) { B->Backstage = TRUE; B->BsPage = BSI_HELP; ShInvalidateWindow(w); return TRUE; }
    if (k->Code == 0x01) {
        if (OfcOverlayOpen()) { OfcOverlaysClose(w); return TRUE; }
        if (PopupGroup >= 0 || MoreGallery) { PopupGroup = -1; MoreGallery = 0; ShInvalidateWindow(w); return TRUE; }
        if (B->Backstage) { B->Backstage = FALSE; ShInvalidateWindow(w); return TRUE; }
    }
    /* Alt+F opens Backstage; Alt+another letter goes to the tab that starts with it (Alt+H Home, Alt+N Insert's "N" aside) */
    if (k->Alt && !k->Ctrl && k->Ch && (UCHAR)k->Ch > 32) {
        CHAR ch = (CHAR)tolower_(k->Ch);
        if (ch == 'f') {
            B->Backstage = !B->Backstage;
            if (B->Backstage) { LoadRecent(B); B->BsPage = FirstPage(B); }
            PopupGroup = -1; MoreGallery = 0;
        } else {
            static const struct { CHAR K; PCSTR Tab; } tips[] = { { 'h', "Home" }, { 'n', "Insert" }, { 'r', "Review" }, { 'w', "View" } };
            int found = -1;
            for (ULONG t = 0; t < ARRAYSIZE(tips) && found < 0; t++)
                if (tips[t].K == ch) for (ULONG i = 0; i < B->TabCount; i++) if (!strcmp(B->Tabs[i].Name, tips[t].Tab) && TabVisible(B, i)) { found = (int)i; break; }
            for (ULONG i = 0; i < B->TabCount && found < 0; i++)
                if ((CHAR)tolower_(B->Tabs[i].Name[0]) == ch && TabVisible(B, i)) found = (int)i;
            if (found >= 0) { B->Tab = found; B->Backstage = FALSE; B->Minimized = FALSE; }
        }
        ShInvalidateWindow(w);
        return TRUE;
    }
    if (B->Backstage) return TRUE;
    if (PopupGroup >= 0 || MoreGallery) { PopupGroup = -1; MoreGallery = 0; ShInvalidateWindow(w); }
    return FALSE;
}

VOID OfcTick(OFC_BAR *B, PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(B);
    if (w->Hot != TipId) {
        if (TipShown) ShInvalidateWindow(w);
        TipId = w->Hot;
        TipSince = ShTicks();
        TipShown = FALSE;
        return;
    }
    if (!TipShown && TipId && w->Pressed != TipId && ShTicks() - TipSince > 650) {
        BOOLEAN chrome = TipId == OFC_FILE || TipId == OFC_MINIMIZE || TipId == OFC_HELP || FindItem(B, TipId, NULL);
        if (chrome && ShIsActive(w) && !ShPopupMenuOpen()) { TipShown = TRUE; ShInvalidateWindow(w); }
    }
}

VOID OfcTitle(PSHWINDOW w, OFC_BAR *B, PCHAR Buf, ULONG Size, BOOLEAN Modified)
{
    _snprintf(Buf, Size, "%s%s - %s", B->DocName ? B->DocName : "Untitled", Modified ? "*" : "", B->App->Name);
    w->Title = Buf;
    ShInvalidateWindow(w);
}

/* ============================================================ recent files */
static PCSTR RecentApp;
static VOID LoadRecent(OFC_BAR *B)
{
    if (RecentApp == B->App->Name && RecentFile[0]) return;
    RecentApp = B->App->Name;
    RecentCount = 0;
    WCHAR dir[260], name[64];
    if (!ShGetUserFolder(L"AppData", dir, ARRAYSIZE(dir), TRUE)) return;
    ShJoinPath(dir, ARRAYSIZE(dir), dir, L"Apex Office");
    OfcMakeFolder(dir);
    RtlAnsiToUnicode(name, ARRAYSIZE(name), B->App->Name);
    wcscat(name, L".mru");
    ShJoinPath(RecentFile, ARRAYSIZE(RecentFile), dir, name);
    OFC_LINES L;
    if (!OfcLinesOpen(&L, RecentFile)) return;
    PCHAR line;
    while ((line = OfcNextLine(&L)) != NULL && RecentCount < MAX_RECENT)
        if (*line) OfcToWide(Recent[RecentCount++], 260, line, (ULONG)strlen(line));
    OfcLinesClose(&L);
}
static VOID SaveRecent(VOID)
{
    if (!RecentFile[0]) return;
    OFC_BUF b = { 0 };
    for (ULONG i = 0; i < RecentCount; i++) {
        CHAR u[520];
        ShUtf16ToUtf8(u, sizeof(u), Recent[i], (ULONG)wcslen(Recent[i]));
        OfcPrintf(&b, "%s\r\n", u);
    }
    if (!b.Failed) IoWriteWholeFile(RecentFile, b.Data ? b.Data : "", b.Len);
    OfcBufFree(&b);
}
VOID OfcAddRecent(OFC_BAR *B, PCWSTR Path)
{
    LoadRecent(B);
    if (!RecentFile[0] || !Path || !*Path) return;
    ULONG i = 0;
    while (i < RecentCount && _wcsicmp(Recent[i], Path)) i++;
    if (i == RecentCount) i = MIN(RecentCount, (ULONG)MAX_RECENT - 1);
    for (; i > 0; i--) wcscpy(Recent[i], Recent[i - 1]);
    wcsncpy(Recent[0], Path, 259);
    Recent[0][259] = 0;
    RecentCount = MIN(RecentCount + (RecentCount < MAX_RECENT ? 1 : 0), (ULONG)MAX_RECENT);
    /* the count went up only if it wasn't there before */
    ULONG n = 0;
    for (ULONG k = 0; k < MAX_RECENT && Recent[k][0]; k++) n = k + 1;
    RecentCount = n;
    SaveRecent();
}

/* ============================================================ the colour picker */
const ULONG OfcColors[40] = {
    RGB(0, 0, 0), RGB(64, 64, 64), RGB(127, 127, 127), RGB(191, 191, 191), RGB(255, 255, 255),
    RGB(31, 73, 125), RGB(79, 129, 189), RGB(192, 80, 77), RGB(155, 187, 89), RGB(128, 100, 162),
    RGB(192, 0, 0), RGB(255, 0, 0), RGB(255, 192, 0), RGB(255, 255, 0), RGB(146, 208, 80),
    RGB(0, 176, 80), RGB(0, 176, 240), RGB(0, 112, 192), RGB(0, 32, 96), RGB(112, 48, 160),
    RGB(75, 172, 198), RGB(247, 150, 70), RGB(198, 217, 241), RGB(219, 229, 241), RGB(242, 220, 219),
    RGB(235, 241, 222), RGB(229, 224, 236), RGB(219, 238, 244), RGB(253, 234, 218), RGB(238, 236, 225),
    RGB(132, 60, 12), RGB(191, 143, 0), RGB(84, 130, 53), RGB(47, 85, 151), RGB(32, 55, 100),
    RGB(255, 153, 204), RGB(204, 153, 255), RGB(153, 204, 255), RGB(153, 255, 204), RGB(255, 204, 153),
};
static struct { BOOLEAN Open, None; RECT R; int For; } Pal;
#define SW 22

VOID OfcPaletteOpen(PSHWINDOW w, RECT Anchor, int ForId, BOOLEAN AllowNone)
{
    Pal.Open = TRUE;
    Pal.None = AllowNone;
    Pal.For = ForId;
    Pal.R = MakeRect(Anchor.left, Anchor.bottom + 2, 5 * SW + 16, 8 * SW + 40 + (AllowNone ? 28 : 0));
    ShInvalidateWindow(w);
}
BOOLEAN OfcPaletteIsOpen(VOID) { return Pal.Open; }
int OfcPaletteFor(VOID) { return Pal.For; }
VOID OfcPaletteClose(PSHWINDOW w) { if (Pal.Open) { Pal.Open = FALSE; ShInvalidateWindow(w); } }

static RECT SwatchRect(int i) { return MakeRect(Pal.R.left + 8 + (i % 5) * SW, Pal.R.top + 30 + (i / 5) * SW, SW - 2, SW - 2); }
static RECT NoneRect(VOID) { return MakeRect(Pal.R.left + 8, Pal.R.bottom - 30, Pal.R.right - Pal.R.left - 16, 22); }

VOID OfcPalettePaint(PSURFACE s, int Hot)
{
    if (!Pal.Open) return;
    GdiFillRect(s, MakeRect(Pal.R.left + 3, Pal.R.top + 4, Pal.R.right - Pal.R.left, Pal.R.bottom - Pal.R.top), ARGB(60, 0, 0, 0));
    GdiFillRect(s, Pal.R, RGB(250, 250, 250));
    GdiRoundFrame(s, Pal.R, 0, RGB(134, 134, 134));
    GdiFillRect(s, MakeRect(Pal.R.left + 1, Pal.R.top + 1, Pal.R.right - Pal.R.left - 2, 22), RGB(221, 231, 238));
    FontDraw(s, Apxw.FontUiBold, Pal.R.left + 8, Pal.R.top + 16, "Theme Colors", RGB(40, 40, 40));
    for (int i = 0; i < 40; i++) {
        RECT r = SwatchRect(i);
        GdiFillRect(s, r, OfcColors[i]);
        GdiRoundFrame(s, r, 0, Hot == OFC_PALETTE + i ? RGB(242, 148, 54) : RGB(197, 197, 197));
        if (Hot == OFC_PALETTE + i) GdiRoundFrame(s, InflateRectR(r, -1), 0, RGB(255, 226, 148));
    }
    if (Pal.None) {
        RECT r = NoneRect();
        if (Hot == OFC_PALETTE + 40) ButtonFace(s, r, TRUE, FALSE);
        FontDraw(s, Apxw.FontUi, r.left + 8, r.top + 16, "No Color", RGB(30, 30, 30));
    }
}

int OfcPaletteHit(LONG x, LONG y)
{
    if (!Pal.Open) return 0;
    for (int i = 0; i < 40; i++) { RECT r = SwatchRect(i); if (PtInRect(&r, x, y)) return OFC_PALETTE + i; }
    if (Pal.None) { RECT r = NoneRect(); if (PtInRect(&r, x, y)) return OFC_PALETTE + 40; }
    return PtInRect(&Pal.R, x, y) ? OFC_PALETTE + 41 : 0;
}

BOOLEAN OfcPaletteColor(int Element, PULONG Color)
{
    int i = Element - OFC_PALETTE;
    if (i >= 0 && i < 40) { *Color = OfcColors[i]; return TRUE; }
    *Color = 0;
    return FALSE;
}

/* ============================================================ the list */
static struct { BOOLEAN Open; RECT R; int For; LONG Count, Current, RowH, Top; OFC_LISTTEXT Text; } Lst;
#define LIST_ROWS_MAX 14

VOID OfcListOpen(PSHWINDOW w, RECT Anchor, int ForId, LONG Count, OFC_LISTTEXT Text, LONG Current, LONG RowH, LONG Width)
{
    Lst.Open = TRUE;
    Lst.For = ForId;
    Lst.Count = Count;
    Lst.Text = Text;
    Lst.Current = Current;
    Lst.RowH = RowH ? RowH : 20;
    LONG rows = MIN(Count, (LONG)LIST_ROWS_MAX);
    Lst.R = MakeRect(Anchor.left, Anchor.bottom + 1, Width ? Width : MAX(Anchor.right - Anchor.left, 120), rows * Lst.RowH + 4);
    Lst.Top = CLAMP(Current - rows / 2, 0, MAX(0, Count - rows));
    ShInvalidateWindow(w);
}
BOOLEAN OfcListIsOpen(VOID) { return Lst.Open; }
int OfcListFor(VOID) { return Lst.For; }
VOID OfcListClose(PSHWINDOW w) { if (Lst.Open) { Lst.Open = FALSE; ShInvalidateWindow(w); } }
static BOOLEAN ListScrolls(VOID) { return Lst.Count > LIST_ROWS_MAX; }

VOID OfcListPaint(PSURFACE s, int Hot)
{
    if (!Lst.Open) return;
    RECT r = Lst.R;
    GdiFillRect(s, MakeRect(r.left + 3, r.top + 4, r.right - r.left, r.bottom - r.top), ARGB(60, 0, 0, 0));
    GdiFillRect(s, r, RGB(252, 252, 252));
    GdiRoundFrame(s, r, 0, RGB(134, 134, 134));
    LONG rows = MIN(Lst.Count, (LONG)LIST_ROWS_MAX), sw = ListScrolls() ? 12 : 0;
    RECT clip = s->Clip, cc;
    if (!IntersectRect(&cc, &clip, &r)) return;
    GdiSetClip(s, &cc);
    for (LONG i = 0; i < rows; i++) {
        LONG k = Lst.Top + i;
        if (k >= Lst.Count) break;
        RECT rr = MakeRect(r.left + 2, r.top + 2 + i * Lst.RowH, r.right - r.left - 4 - sw, Lst.RowH);
        if (Hot == OFC_LISTITEM + k) ButtonFace(s, rr, TRUE, FALSE);
        else if (k == Lst.Current) ButtonFace(s, rr, FALSE, TRUE);
        PAPXFONT f = NULL;
        PCSTR t = Lst.Text(k, &f);
        if (!t) continue;
        if (*t == '#') {                    /* a heading row */
            GdiFillRect(s, rr, RGB(221, 231, 238));
            FontDraw(s, Apxw.FontUiBold, rr.left + 6, rr.top + Lst.RowH / 2 + 5, t + 1, RGB(40, 40, 40));
            continue;
        }
        if (!f) f = Apxw.FontUi;
        LONG base = rr.top + (Lst.RowH + f->Ascent - f->Descent) / 2;
        FontDrawFit(s, f, rr.left + 8, base, t, RGB(20, 20, 20), rr.right - rr.left - 12);
    }
    if (sw) {
        RECT sb = { r.right - 13, r.top + 2, r.right - 2, r.bottom - 2 };
        GdiFillRect(s, sb, RGB(234, 236, 240));
        LONG th = MAX(20, (sb.bottom - sb.top) * rows / Lst.Count);
        LONG ty = sb.top + (sb.bottom - sb.top - th) * Lst.Top / MAX(1, Lst.Count - rows);
        GdiRoundRect(s, MakeRect(sb.left + 2, ty, 7, th), 3, RGB(180, 186, 196), RGB(166, 172, 184));
    }
    GdiSetClip(s, &clip);
}

int OfcListHit(LONG x, LONG y)
{
    if (!Lst.Open || !PtInRect(&Lst.R, x, y)) return 0;
    if (ListScrolls() && x >= Lst.R.right - 14) return OFC_LISTITEM - 1;
    LONG k = Lst.Top + (y - Lst.R.top - 2) / Lst.RowH;
    if (k >= 0 && k < Lst.Count) {
        PAPXFONT f;
        PCSTR t = Lst.Text(k, &f);
        if (t && *t != '#') return OFC_LISTITEM + k;
    }
    return OFC_LISTITEM - 1;
}

BOOLEAN OfcListWheel(PSHWINDOW w, LONG Delta)
{
    if (!Lst.Open) return FALSE;
    LONG rows = MIN(Lst.Count, (LONG)LIST_ROWS_MAX);
    Lst.Top = CLAMP(Lst.Top - Delta * 3, 0, MAX(0, Lst.Count - rows));
    ShInvalidateWindow(w);
    return TRUE;
}
static VOID ListScrollTo(LONG y)
{
    LONG rows = MIN(Lst.Count, (LONG)LIST_ROWS_MAX);
    Lst.Top = CLAMP((y - Lst.R.top) * Lst.Count / MAX(1, Lst.R.bottom - Lst.R.top) - rows / 2, 0, MAX(0, Lst.Count - rows));
}

VOID OfcOverlaysPaint(PSURFACE s, int Hot) { OfcPalettePaint(s, Hot); OfcListPaint(s, Hot); }
int OfcOverlaysHit(LONG x, LONG y) { int h = OfcPaletteHit(x, y); if (h) return h; h = OfcListHit(x, y); if (h == OFC_LISTITEM - 1 && x >= Lst.R.right - 14) ListScrollTo(y); return h; }
BOOLEAN OfcOverlayOpen(VOID) { return Pal.Open || Lst.Open; }
VOID OfcOverlaysClose(PSHWINDOW w) { OfcPaletteClose(w); OfcListClose(w); }

/* ============================================================ fonts */
const OFC_FAMILY OfcFamilies[DF_COUNT] = {
    { "Apex Sans", "Segoe UI", "segoe|tahoma|helvetica|sans|swiss|inter", DF_SANS, 15 },
    { "Apex Serif", "Georgia", "georgia|serif|roman|bookman", DF_SERIF, 15 },
    { "Apex Mono", "Lucida Console", "lucida console|mono|modern|fixed", DF_MONO, 3 },
    { "Apex Body", "Calibri", "calibri|carlito", DF_SANS, 15 },
    { "Apex Headings", "Cambria", "cambria|caladea", DF_SERIF, 15 },
    { "Apex Grotesk", "Arial", "arial|liberation sans|arimo|helvetica", DF_SANS, 15 },
    { "Apex Roman", "Times New Roman", "times|liberation serif|tinos", DF_SERIF, 15 },
    { "Apex Typewriter", "Courier New", "courier|liberation mono|cousine", DF_MONO, 15 },
    { "Apex Oldstyle", "Garamond", "garamond|crimson|minion", DF_SERIF, 7 },
    { "Apex Geometric", "Century Gothic", "century gothic|futura|avant|poppins", DF_SANS, 15 },
    { "Apex Book", "Book Antiqua", "book antiqua|palatino|lora", DF_SERIF, 15 },
    { "Apex Gothic", "Franklin Gothic Book", "franklin|work sans|trebuchet|verdana", DF_SANS, 15 },
    { "Apex Baskerville", "Baskerville Old Face", "baskerville", DF_SERIF, 1 },
    { "Apex Code", "Consolas", "consolas|jetbrains|menlo|monaco", DF_MONO, 3 },
    { "Apex Modern", "Tw Cen MT", "tw cen|outfit|gill sans", DF_SANS, 3 },
    { "Apex Condensed", "Impact", "impact|haettenschweiler|big shoulders|agency", DF_SANS, 3 },
    { "Apex Poster", "Rockwell", "rockwell|cooper|young serif|bookman old", DF_SERIF, 1 },
    { "Apex Deco", "Harlow Solid", "harlow|broadway|poiret|parchment", DF_SANS, 1 },
    { "Apex Handwriting", "Segoe Print", "segoe print|comic|bradley|script|handwriting", DF_SANS, 1 },
    { "Apex Pixel", "Fixedsys", "fixedsys|terminal|pixel", DF_MONO, 1 },
};
const UCHAR OfcSizes[] = { 8, 9, 10, 11, 12, 14, 16, 18, 20, 24, 28, 36, 48, 72 };
const ULONG OfcSizeCount = sizeof(OfcSizes);
static const UCHAR Px[] = { 11, 12, 13, 15, 16, 19, 21, 24, 27, 32, 37, 48, 64, 96 };
static PAPXFONT FontCache[DF_COUNT][4][ARRAYSIZE(Px)];
static UCHAR FontTried[DF_COUNT][4][ARRAYSIZE(Px)];
static WCHAR FontDir[260];
static int FontsThere = -1;

BOOLEAN OfcFontsInstalled(VOID)
{
    if (FontsThere < 0) {
        WCHAR p[300];
        ShJoinPath(p, ARRAYSIZE(p), FontDir, L"03R15.FNT");
        HANDLE h;
        FontsThere = FontDir[0] && NT_SUCCESS(ZwOpenFile(&h, p, FILE_NON_DIRECTORY_FILE)) ? 1 : 0;
        if (FontsThere) ZwClose(h);
    }
    return FontsThere == 1;
}

PAPXFONT OfcFontPx(UCHAR Family, LONG Pixels, BOOLEAN Bold, BOOLEAN Italic)
{
    if (Family >= DF_COUNT) Family = DF_SANS;
    if (Family < DF_BODY || !OfcFontsInstalled()) {
        UCHAR g = OfcFamilies[Family].Generic;
        return WebFont(g == DF_SERIF ? APEX_FONT_SERIF : g == DF_MONO ? APEX_FONT_MONO : APEX_FONT_SANS, Bold, Italic, Pixels);
    }
    ULONG si = 0;
    LONG best = 1000;
    for (ULONG i = 0; i < ARRAYSIZE(Px); i++) {
        LONG d = Pixels - Px[i];
        if (d < 0) d = -d;
        if (d < best || (d == best && Px[i] < Pixels)) { best = d; si = i; }
    }
    ULONG st = (Bold ? 1 : 0) + (Italic ? 2 : 0);
    UCHAR has = OfcFamilies[Family].Styles;
    if (!(has & (1 << st))) st = (st & 1) && (has & 2) ? 1 : (st & 2) && (has & 4) ? 2 : 0;
    if (si == ARRAYSIZE(Px) - 1 && st >= 2) si--;            /* no 72-point italics: the 48 */
    if (!FontTried[Family][st][si]) {
        FontTried[Family][st][si] = 1;
        WCHAR name[24], path[300];
        static const CHAR sty[4] = { 'R', 'B', 'I', 'X' };
        CHAR a[24];
        _snprintf(a, sizeof(a), "%02u%c%u.FNT", Family, sty[st], Px[si]);
        RtlAnsiToUnicode(name, ARRAYSIZE(name), a);
        ShJoinPath(path, ARRAYSIZE(path), FontDir, name);
        FontCache[Family][st][si] = FontLoadFile(path);
    }
    PAPXFONT f = FontCache[Family][st][si];
    if (f) return f;
    UCHAR g = OfcFamilies[Family].Generic;
    return WebFont(g == DF_SERIF ? APEX_FONT_SERIF : g == DF_MONO ? APEX_FONT_MONO : APEX_FONT_SANS, Bold, Italic, Pixels);
}

PAPXFONT OfcFont(UCHAR Family, UCHAR Points, BOOLEAN Bold, BOOLEAN Italic) { return OfcFontPx(Family, (Points * 4 + 1) / 3, Bold, Italic); }

int OfcFamilyByName(PCSTR Name)
{
    if (!Name || !*Name) return -1;
    CHAR n[64];
    ULONG i = 0;
    for (; Name[i] && i < sizeof(n) - 1; i++) n[i] = (CHAR)tolower_(Name[i]);
    n[i] = 0;
    while (i && n[i - 1] == ' ') n[--i] = 0;
    for (int f = 0; f < DF_COUNT; f++) if (!OfcStrICmp(OfcFamilies[f].Name, n) || !OfcStrICmp(OfcFamilies[f].Stands, n)) return f;
    for (int f = 0; f < DF_COUNT; f++) {
        PCSTR a = OfcFamilies[f].Also;
        while (a && *a) {
            CHAR w[40];
            ULONG k = 0;
            while (a[k] && a[k] != '|' && k < sizeof(w) - 1) { w[k] = a[k]; k++; }
            w[k] = 0;
            if (k && strstr(n, w)) return f;
            a += k;
            if (*a == '|') a++;
        }
    }
    return -1;
}

static PCSTR FontRow(LONG i, PAPXFONT *f)
{
    /* Theme Fonts, then All Fonts */
    if (i == 0) return "#Theme Fonts";
    if (i == 1) { *f = OfcFont(DF_HEADINGS, 12, FALSE, FALSE); return "Apex Headings  (Headings)"; }
    if (i == 2) { *f = OfcFont(DF_BODY, 12, FALSE, FALSE); return "Apex Body  (Body)"; }
    if (i == 3) return "#All Fonts";
    int fam = (int)i - 4;
    if (fam < 0 || fam >= DF_COUNT) return NULL;
    *f = OfcFont((UCHAR)fam, 12, FALSE, FALSE);
    return OfcFamilies[fam].Name;
}
static LONG FontRowOf(UCHAR Family) { return (LONG)Family + 4; }
VOID OfcFontList(PSHWINDOW w, RECT Anchor, int ForId, UCHAR Current)
{
    OfcListOpen(w, Anchor, ForId, DF_COUNT + 4, FontRow, FontRowOf(Current), 24, 250);
}
static PCSTR SizeRow(LONG i, PAPXFONT *f)
{
    static CHAR t[ARRAYSIZE(OfcSizes)][4];
    UNREFERENCED_PARAMETER(f);
    if (i < 0 || i >= (LONG)OfcSizeCount) return NULL;
    _snprintf(t[i], 4, "%u", OfcSizes[i]);
    return t[i];
}
VOID OfcSizeList(PSHWINDOW w, RECT Anchor, int ForId, UCHAR Current)
{
    LONG cur = -1;
    for (ULONG i = 0; i < OfcSizeCount; i++) if (OfcSizes[i] == Current) cur = (LONG)i;
    OfcListOpen(w, Anchor, ForId, (LONG)OfcSizeCount, SizeRow, cur, 19, MAX(Anchor.right - Anchor.left, 48));
}

VOID OfcMenu(PSHWINDOW w, LONG x, LONG y, PCSTR const *Items, ULONG Count, int Base, int Checked)
{
    static SH_MENU_ITEM m[40];
    ULONG n = MIN(Count, 40u);
    for (ULONG i = 0; i < n; i++) {
        m[i] = (SH_MENU_ITEM){ Items[i], Items[i] ? Base + (int)i : 0 };
        m[i].Checked = (int)i == Checked;
        m[i].Radio = Checked >= 0;
    }
    ShShowPopupMenu(w, m, n, x, y);
}

/* ============================================================ start-up */
VOID OfcInit(OFC_BAR *B, PAPEX_PROGRAM_ARGS Args)
{
    UNREFERENCED_PARAMETER(B);
    if (!FontDir[0] && Args && Args->Folder) {
        ShJoinPath(FontDir, ARRAYSIZE(FontDir), Args->Folder, L"FONTS");
        FontsThere = -1;
        if (!OfcFontsInstalled()) {
            /* run from the disc: the fonts are beside the program folder (OFFICE\.. \FONTS) */
            WCHAR up[260];
            wcsncpy(up, Args->Folder, 259);
            up[259] = 0;
            PWCHAR sl = wcsrchr(up, L'\\');
            if (sl) { *sl = 0; ShJoinPath(FontDir, ARRAYSIZE(FontDir), up, L"FONTS"); FontsThere = -1; }
        }
    }
}

/* ============================================================ the splash (Milestone 29)
   Like Office 2010's: a white card with the program's mark in its colour, its name, and
   "Starting..." while it gets ready; then the window. A click on it, or Esc, skips it. */
static SHWINDOW Splash;
static PSHWINDOW SplashMain;
static OFC_BAR *SplashBar;
static ULONGLONG SplashAt;
#define SPLASH_MS 1600

static VOID SplashDone(VOID)
{
    if (!SplashMain) return;
    PSHWINDOW m = SplashMain;
    SplashMain = NULL;
    ShCloseWindow(&Splash);
    ShOpenWindow(m);
    ShBringToFront(m);
}

static VOID SplashPaint(PSHWINDOW w, PSURFACE s, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    const OFC_APP *a = SplashBar ? SplashBar->App : NULL;
    ULONG acc = a ? a->Accent : RGB(43, 87, 154), dark = a ? a->AccentDark : RGB(28, 62, 116);
    for (LONG i = 8; i >= 1; i--)                                     /* its shadow */
        GdiRoundRect(s, (RECT){ c.left + 8 - i, c.top + 8 - i + 3, c.right - 8 + i, c.bottom - 8 + i + 3 }, 6 + i, ARGB(8, 0, 0, 0), ARGB(10, 0, 0, 0));
    RECT card = { c.left + 8, c.top + 8, c.right - 8, c.bottom - 8 };
    GdiRoundRect(s, card, 6, RGB(255, 255, 255), RGB(246, 247, 249));
    GdiRoundFrame(s, card, 6, RGB(200, 204, 212));
    /* a band of the program's colour down the left, with its mark */
    RECT band = { card.left, card.top, card.left + 120, card.bottom };
    GdiRoundRect(s, band, 6, acc, dark);
    GdiFillRect(s, MakeRect(band.right - 6, band.top, 6, band.bottom - band.top), dark);
    GdiSoftGlow(s, band.left + 60, band.top + 70, 70, ARGB(70, 255, 255, 255));
    RECT tile = MakeRect(band.left + 28, band.top + 46, 64, 64);
    GdiRoundRect(s, tile, 8, RGB(255, 255, 255), RGB(236, 240, 246));
    if (a) OfcGlyphLarge(s, MakeRect(tile.left + 16, tile.top + 16, 32, 32), a->Glyph);
    LONG x = band.right + 24;
    FontDraw(s, Apxw.FontUi, x, card.top + 40, "Apex Office", RGB(110, 116, 126));
    FontDraw(s, Apxw.FontDisplay, x, card.top + 84, a ? a->Name : "Apex Office", acc);
    FontDraw(s, Apxw.FontSmall, x, card.top + 106, a && a->Tagline ? a->Tagline : "", RGB(110, 116, 126));
    /* starting: dots that run along */
    FontDraw(s, Apxw.FontUi, x, card.bottom - 30, "Starting...", RGB(70, 76, 86));
    ULONG t = (ULONG)(KeQueryTickCount() - SplashAt);
    for (int k = 0; k < 5; k++) {
        LONG p = (LONG)((t / 6 + (ULONG)k * 18) % 240);
        if (p > 200) continue;
        LONG dx = x + 90 + p;
        GdiRoundRect(s, MakeRect(dx, card.bottom - 38, 5, 5), 2, acc, acc);
    }
    FontDraw(s, Apxw.FontSmall, card.right - 16 - FontMeasure(Apxw.FontSmall, "Copyright (c) Apex Studios"), card.top + 22, "Copyright (c) Apex Studios", RGB(150, 154, 162));
}

static int SplashHit(PSHWINDOW w, LONG x, LONG y, RECT c) { UNREFERENCED_PARAMETER(w); UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(c); return 1; }
static VOID SplashClick(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl) { UNREFERENCED_PARAMETER(w); UNREFERENCED_PARAMETER(id); UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl); SplashDone(); }
static VOID SplashKey(PSHWINDOW w, PKEY_EVENT k) { UNREFERENCED_PARAMETER(w); if (!k->Up) SplashDone(); }
static VOID SplashTick(PSHWINDOW w)
{
    if (!SplashMain) return;
    if (KeQueryTickCount() - SplashAt >= SPLASH_MS) { SplashDone(); return; }
    ShInvalidateWindow(w);
    ShWantFrames();
}

VOID OfcOpen(OFC_BAR *B, PSHWINDOW Main, PAPEX_PROGRAM_ARGS Args)
{
    static BOOLEAN registered;
    if (!Args || !Args->FirstRun || Main->Open || SplashMain) { ShOpenWindow(Main); ShBringToFront(Main); return; }
    if (!registered) {
        registered = TRUE;
        Splash.Title = B && B->App ? B->App->Name : "Apex Office";
        Splash.Icon = Main->Icon;
        Splash.Frameless = TRUE;
        Splash.Dialog = TRUE;
        Splash.FixedSize = TRUE;
        Splash.NoDarkFilter = TRUE;
        Splash.Paint = SplashPaint;
        Splash.HitTest = SplashHit;
        Splash.Click = SplashClick;
        Splash.Key = SplashKey;
        Splash.Tick = SplashTick;
        ShRegisterWindow(&Splash);
    }
    RECT wa = ShWorkArea();
    Splash.Rect = MakeRect(wa.left + (wa.right - wa.left - 476) / 2, wa.top + (wa.bottom - wa.top - 236) / 2, 476, 236);
    SplashBar = B;
    SplashMain = Main;
    SplashAt = KeQueryTickCount();
    ShOpenWindow(&Splash);
    ShBringToFront(&Splash);
}

/* ============================================================ files */
BOOLEAN OfcDocumentsFolder(PWCHAR Out, ULONG Chars)
{
    if (ShGetUserFolder(L"Documents", Out, Chars, TRUE)) return TRUE;
    wcsncpy(Out, L"C:\\", Chars);
    return FALSE;
}

BOOLEAN OfcMakeFolder(PCWSTR Path)
{
    HANDLE h;
    if (!NT_SUCCESS(ZwCreateFile(&h, Path, FILE_OPEN_IF, FILE_DIRECTORY_FILE, 0, NULL))) return FALSE;
    ZwClose(h);
    return TRUE;
}

BOOLEAN OfcDataFolder(PCWSTR Sub, PWCHAR Out, ULONG Chars)
{
    WCHAR d[260];
    if (!OfcDocumentsFolder(d, ARRAYSIZE(d))) return FALSE;
    ShJoinPath(Out, Chars, d, Sub);
    return OfcMakeFolder(Out);
}

VOID OfcLeafUtf8(PCWSTR Path, PCHAR Out, ULONG Size)
{
    PCWSTR leaf = ShLeafName(Path);
    ShUtf16ToUtf8(Out, Size, leaf, (ULONG)wcslen(leaf));
}

BOOLEAN OfcHasExt(PCWSTR Path, PCWSTR Ext)
{
    SIZE_T n = wcslen(Path), e = wcslen(Ext);
    return n > e && !_wcsicmp(Path + n - e, Ext);
}

static OFC_ASK_CALLBACK AskDone;
static VOID AskAnswer(PVOID Ctx, int Button) { UNREFERENCED_PARAMETER(Ctx); if (AskDone) AskDone(Button); }

VOID OfcAskSave(PSHWINDOW w, PCSTR App, PCSTR DocName, OFC_ASK_CALLBACK Done)
{
    CHAR m[240];
    _snprintf(m, sizeof(m), "Do you want to save the changes you made to %s?", DocName ? DocName : "Untitled");
    static PCSTR const b[] = { "Save", "Don't Save", "Cancel" };
    AskDone = Done;
    ShMessageBox(w, App, m, MB_ICON_WARNING, b, 3, 0, 2, AskAnswer, NULL);
}

VOID OfcMessage(PSHWINDOW w, PCSTR Title, PCSTR Text)
{
    static PCSTR const ok[] = { "OK" };
    ShMessageBox(w, Title, Text, MB_ICON_INFO, ok, 1, 0, 0, NULL, NULL);
}

NTSTATUS OfcListFolder(PCWSTR Folder, OFC_EACH_FILE Fn, PVOID Ctx)
{
    HANDLE h;
    NTSTATUS st = ZwOpenFile(&h, Folder, FILE_DIRECTORY_FILE);
    if (!NT_SUCCESS(st)) return st;
    PUCHAR buf = ExAllocatePoolWithTag(NonPagedPool, 8192, 'dlfO');
    if (!buf) { ZwClose(h); return STATUS_INSUFFICIENT_RESOURCES; }
    BOOLEAN restart = TRUE;
    ULONG got;
    while (NT_SUCCESS(ZwQueryDirectoryFile(h, buf, 8192, FALSE, restart, &got)) && got) {
        restart = FALSE;
        for (PFILE_DIRECTORY_INFORMATION d = (PFILE_DIRECTORY_INFORMATION)buf;; d = (PFILE_DIRECTORY_INFORMATION)((PUCHAR)d + d->NextEntryOffset)) {
            WCHAR name[260];
            ULONG n = MIN(d->FileNameLength / 2, 259u);
            memcpy(name, d->FileName, n * 2);
            name[n] = 0;
            if (wcscmp(name, L".") && wcscmp(name, L".."))
                Fn(Ctx, name, (d->FileAttributes & 0x10) != 0, (ULONGLONG)d->EndOfFile.QuadPart, d->LastWriteTime.QuadPart);
            if (!d->NextEntryOffset) break;
        }
    }
    ExFreePool(buf);
    ZwClose(h);
    return STATUS_SUCCESS;
}

NTSTATUS OfcCopyFile(PCWSTR From, PCWSTR To)
{
    PVOID data;
    ULONG size;
    NTSTATUS st = IoReadWholeFile(From, &data, &size);
    if (!NT_SUCCESS(st)) return st;
    st = IoWriteWholeFile(To, data, size);
    ExFreePool(data);
    return st;
}

NTSTATUS OfcDeleteFile(PCWSTR Path) { return ZwDeleteFile(Path); }

/* ============================================================ buffers */
VOID OfcPut(OFC_BUF *B, PCSTR Text, ULONG Len)
{
    if (B->Failed) return;
    if (B->Len + Len + 1 > B->Cap) {
        ULONG cap = MAX(B->Cap * 2, B->Len + Len + 4096);
        PCHAR n = ExAllocatePoolWithTag(NonPagedPool, cap, 'fuBO');
        if (!n) { B->Failed = TRUE; return; }
        if (B->Data) { memcpy(n, B->Data, B->Len); ExFreePool(B->Data); }
        B->Data = n;
        B->Cap = cap;
    }
    memcpy(B->Data + B->Len, Text, Len);
    B->Len += Len;
    B->Data[B->Len] = 0;
}
VOID OfcPuts(OFC_BUF *B, PCSTR Text) { OfcPut(B, Text, (ULONG)strlen(Text)); }
VOID OfcPrintf(OFC_BUF *B, PCSTR Format, ...)
{
    CHAR t[1024];
    va_list ap;
    va_start(ap, Format);
    int n = _vsnprintf(t, sizeof(t), Format, ap);
    va_end(ap);
    if (n > 0) OfcPut(B, t, MIN((ULONG)n, (ULONG)sizeof(t) - 1));
}
VOID OfcBufFree(OFC_BUF *B) { if (B->Data) ExFreePool(B->Data); memset(B, 0, sizeof(*B)); }
VOID OfcPutEscaped(OFC_BUF *B, PCSTR Text, ULONG Len)
{
    ULONG s = 0;
    for (ULONG i = 0; i < Len; i++) {
        PCSTR e = Text[i] == '\\' ? "\\\\" : Text[i] == '\n' ? "\\n" : Text[i] == '\t' ? "\\t" : Text[i] == '\r' ? "" : NULL;
        if (!e) continue;
        OfcPut(B, Text + s, i - s);
        OfcPuts(B, e);
        s = i + 1;
    }
    OfcPut(B, Text + s, Len - s);
}
ULONG OfcUnescape(PCHAR t)
{
    ULONG o = 0;
    for (ULONG i = 0; t[i]; i++) {
        if (t[i] == '\\' && t[i + 1]) {
            i++;
            t[o++] = t[i] == 'n' ? '\n' : t[i] == 't' ? '\t' : t[i];
        } else t[o++] = t[i];
    }
    t[o] = 0;
    return o;
}
PVOID OfcAlloc(ULONG Size)
{
    PVOID p = ExAllocatePoolWithTag(NonPagedPool, Size ? Size : 1, 'cfOA');
    if (p) memset(p, 0, Size ? Size : 1);
    return p;
}
PCHAR OfcStrDupN(PCSTR s, ULONG n)
{
    PCHAR p = ExAllocatePoolWithTag(NonPagedPool, n + 1, 'rtSO');
    if (!p) return NULL;
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}
PCHAR OfcStrDup(PCSTR s) { return OfcStrDupN(s ? s : "", s ? (ULONG)strlen(s) : 0); }

BOOLEAN OfcLinesOpen(OFC_LINES *L, PCWSTR Path)
{
    memset(L, 0, sizeof(*L));
    PVOID d;
    ULONG n;
    if (!NT_SUCCESS(IoReadWholeFile(Path, &d, &n))) return FALSE;
    L->Data = ExAllocatePoolWithTag(NonPagedPool, n + 1, 'nilO');
    if (!L->Data) { ExFreePool(d); return FALSE; }
    memcpy(L->Data, d, n);
    L->Data[n] = 0;
    L->Size = n;
    ExFreePool(d);
    if (n >= 3 && (UCHAR)L->Data[0] == 0xEF && (UCHAR)L->Data[1] == 0xBB && (UCHAR)L->Data[2] == 0xBF) L->Pos = 3;
    return TRUE;
}
PCHAR OfcNextLine(OFC_LINES *L)
{
    if (!L->Data || L->Pos >= L->Size) return NULL;
    PCHAR s = L->Data + L->Pos;
    ULONG i = L->Pos;
    while (i < L->Size && L->Data[i] != '\n') i++;
    ULONG e = i;
    if (e > L->Pos && L->Data[e - 1] == '\r') e--;
    L->Data[e] = 0;
    L->Pos = i + 1;
    return s;
}
VOID OfcLinesClose(OFC_LINES *L) { if (L->Data) ExFreePool(L->Data); memset(L, 0, sizeof(*L)); }
PCHAR OfcField(PCHAR *Line)
{
    PCHAR s = *Line;
    if (!s) return (PCHAR)"";
    PCHAR t = strchr(s, '\t');
    if (t) { *t = 0; *Line = t + 1; } else *Line = NULL;
    OfcUnescape(s);
    return s;
}

int OfcStrICmp(PCSTR a, PCSTR b)
{
    for (;; a++, b++) {
        int x = tolower_((UCHAR)*a), y = tolower_((UCHAR)*b);
        if (x != y || !x) return x - y;
    }
}
PCSTR OfcStrIStr(PCSTR Hay, PCSTR Needle)
{
    if (!*Needle) return Hay;
    for (; *Hay; Hay++) {
        ULONG i = 0;
        while (Needle[i] && tolower_((UCHAR)Hay[i]) == tolower_((UCHAR)Needle[i])) i++;
        if (!Needle[i]) return Hay;
    }
    return NULL;
}

/* ============================================================ UTF-8 */
ULONG OfcNextChar(PCSTR s, ULONG i, ULONG len)
{
    if (i >= len) return len;
    i++;
    while (i < len && ((UCHAR)s[i] & 0xC0) == 0x80) i++;
    return i;
}
ULONG OfcPrevChar(PCSTR s, ULONG i)
{
    if (!i) return 0;
    i--;
    while (i && ((UCHAR)s[i] & 0xC0) == 0x80) i--;
    return i;
}
ULONG OfcDecode(PCSTR s, ULONG i, ULONG len, PULONG next)
{
    UCHAR c = (UCHAR)s[i];
    ULONG cp = c, n = 0;
    if (c >= 0xF0) { cp = c & 7; n = 3; } else if (c >= 0xE0) { cp = c & 15; n = 2; } else if (c >= 0xC0) { cp = c & 31; n = 1; }
    ULONG j = i + 1;
    for (ULONG k = 0; k < n && j < len; k++, j++) cp = (cp << 6) | ((UCHAR)s[j] & 63);
    if (next) *next = j;
    return cp;
}
ULONG OfcEncode(ULONG c, PCHAR o)
{
    if (c < 0x80) { o[0] = (CHAR)c; return 1; }
    if (c < 0x800) { o[0] = (CHAR)(0xC0 | (c >> 6)); o[1] = (CHAR)(0x80 | (c & 63)); return 2; }
    if (c < 0x10000) { o[0] = (CHAR)(0xE0 | (c >> 12)); o[1] = (CHAR)(0x80 | ((c >> 6) & 63)); o[2] = (CHAR)(0x80 | (c & 63)); return 3; }
    o[0] = (CHAR)(0xF0 | (c >> 18)); o[1] = (CHAR)(0x80 | ((c >> 12) & 63)); o[2] = (CHAR)(0x80 | ((c >> 6) & 63)); o[3] = (CHAR)(0x80 | (c & 63));
    return 4;
}

VOID OfcToWide(PWCHAR Out, ULONG Chars, PCSTR s, ULONG Len)
{
    ULONG o = 0;
    for (ULONG i = 0; i < Len && s[i] && o + 1 < Chars;) {
        ULONG n, cp = OfcDecode(s, i, Len, &n);
        Out[o++] = cp < 0x10000 ? (WCHAR)cp : L'?';
        i = n;
    }
    if (Chars) Out[o] = 0;
}

/* ============================================================ dates */
const PCSTR OfcMonthNames[12] = { "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December" };
const PCSTR OfcDayNames[7] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
static BOOLEAN Leap(LONG y) { return (y % 4 == 0 && y % 100) || y % 400 == 0; }
LONG OfcDaysInMonth(LONG y, LONG m) { static const UCHAR d[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 }; return m == 2 && Leap(y) ? 29 : d[(m - 1) % 12]; }
LONG OfcDateMake(LONG y, LONG m, LONG d)
{
    /* days since 1999-12-31, so 1 January 2000 is 1 and 0 means none */
    LONG n = 0;
    if (y < 1900 || y > 2200 || m < 1 || m > 12 || d < 1 || d > OfcDaysInMonth(y, m)) return 0;
    for (LONG k = 2000; k < y; k++) n += Leap(k) ? 366 : 365;
    for (LONG k = y; k < 2000; k++) n -= Leap(k) ? 366 : 365;
    for (LONG k = 1; k < m; k++) n += OfcDaysInMonth(y, k);
    return n + d;
}
VOID OfcDateParts(LONG Day, PLONG Y, PLONG M, PLONG D)
{
    LONG y = 2000, n = Day - 1;
    while (n < 0) { y--; n += Leap(y) ? 366 : 365; }
    while (n >= (Leap(y) ? 366 : 365)) { n -= Leap(y) ? 366 : 365; y++; }
    LONG m = 1;
    while (n >= OfcDaysInMonth(y, m)) { n -= OfcDaysInMonth(y, m); m++; }
    *Y = y; *M = m; *D = n + 1;
}
LONG OfcWeekday(LONG Day) { LONG w = (Day + 5) % 7; return w < 0 ? w + 7 : w; }   /* 1 Jan 2000 was a Saturday */
LONG OfcToday(VOID)
{
    TIME_FIELDS t;
    if (!HalQueryRealTimeClock(&t)) return OfcDateMake(2026, 1, 1);
    return OfcDateMake(t.Year, t.Month, t.Day);
}
LONG OfcNowMinutes(VOID)
{
    TIME_FIELDS t;
    if (!HalQueryRealTimeClock(&t)) return 9 * 60;
    return t.Hour * 60 + t.Minute;
}
VOID OfcDateText(LONG Day, PCHAR Out, ULONG Size)
{
    if (!Day) { if (Size) Out[0] = 0; return; }
    LONG y, m, d;
    OfcDateParts(Day, &y, &m, &d);
    _snprintf(Out, Size, "%ld/%ld/%ld", m, d, y);
}
VOID OfcDateLong(LONG Day, PCHAR Out, ULONG Size)
{
    LONG y, m, d;
    OfcDateParts(Day, &y, &m, &d);
    _snprintf(Out, Size, "%s, %s %ld, %ld", OfcDayNames[OfcWeekday(Day)], OfcMonthNames[m - 1], d, y);
}
LONG OfcParseDate(PCSTR t)
{
    LONG v[3] = { 0 }, n = 0;
    CHAR sep = 0;
    while (*t == ' ') t++;
    for (; *t && n < 3; t++) {
        if (isdigit_(*t)) v[n] = v[n] * 10 + (*t - '0');
        else if ((*t == '/' || *t == '-' || *t == '.') && n < 2) { if (!sep) sep = *t; n++; }
        else if (*t == ' ') break;
        else return 0;
    }
    if (n != 2) return 0;
    if (sep == '-' && v[0] > 31) return OfcDateMake(v[0], v[1], v[2]);
    LONG y = v[2] < 100 ? v[2] + 2000 : v[2];
    return OfcDateMake(y, v[0], v[1]);
}
VOID OfcNowText(PCHAR Out, ULONG Size)
{
    CHAR d[32];
    OfcDateText(OfcToday(), d, sizeof(d));
    LONG m = OfcNowMinutes(), h = m / 60;
    _snprintf(Out, Size, "%s %ld:%02ld %s", d, h % 12 ? h % 12 : 12, m % 60, h < 12 ? "AM" : "PM");
}
