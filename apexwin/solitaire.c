/*
 * solitaire.c - Klondike Solitaire, as Windows has played it since 3.0:
 * seven piles, four foundations, Draw One or Draw Three, Windows' standard
 * scoring, drag and drop, double-click to send a card home, one Undo, and
 * the bouncing-cards finale when you win. The cards are drawn here: pips for
 * 2-10 and a framed letter for the court cards.
 */
#include "shell.h"

SHWINDOW SolitaireWindow;

#define BAR_H    22
#define STATUS_H 22
#define CW       71
#define CH       96
#define GAP      11
#define DOWN_DY  6
#define UP_DY    20
#define MAXPILE  20

typedef struct { UCHAR Card; BOOLEAN Up; } SLOT;
typedef struct {
    SLOT Pile[7][MAXPILE];
    UCHAR PileN[7];
    UCHAR Stock[52], StockN;
    UCHAR Waste[52], WasteN;
    UCHAR Found[4][13], FoundN[4];
    LONG Score;
    ULONG Moves;
} GAME;

static GAME G, Saved;
static BOOLEAN CanUndo, DrawThree, Won;
static ULONG Seed;

/* where cards come from: SRC_WASTE, SRC_FOUND+f, SRC_PILE+col */
enum { SRC_NONE, SRC_STOCK, SRC_WASTE, SRC_FOUND, SRC_PILE = 10 };
enum { SO_MENU = EL_FIRST, SO_STOCK = 20, SO_WASTE, SO_FOUND, SO_PILE = 100, SO_FELT = 400 };
enum { CMD_DEAL = 1, CMD_UNDO, CMD_DRAW1, CMD_DRAW3, CMD_EXIT, CMD_ABOUT };

/* dragging */
static BOOLEAN Dragging, DragMoved;
static int DragSrc, DragIndex, DragCount;
static UCHAR DragCards[MAXPILE];
static LONG DragX, DragY, GrabDX, GrabDY;

/* the finale */
static PSURFACE Trail;
static struct { LONG X, Y, VX, VY; int Card; BOOLEAN Live; } Bouncer;
static int NextFound, NextRank = 12;

static PAPXIMAGE SuitBig[4], SuitSmall[4], SuitMid[4];

static int Suit(int c) { return c / 13; }
static int Rank(int c) { return c % 13; }               /* 0 = ace ... 12 = king */
static BOOLEAN Red(int c) { return Suit(c) == 1 || Suit(c) == 2; }

/* ------------------------------------------------------------ suit pictures */
/* inside test in a 0..S box (S = 64 units), integer maths only */
static BOOLEAN InSuit(int suit, LONG x, LONG y)
{
    #define CIRC(cx, cy, r) (((x) - (cx)) * ((x) - (cx)) + ((y) - (cy)) * ((y) - (cy)) <= (r) * (r))
    switch (suit) {
    case 1: { LONG dx = x > 32 ? x - 32 : 32 - x, dy = y > 32 ? y - 32 : 32 - y; return dx * 32 + dy * 24 <= 24 * 32; }   /* diamond */
    case 2:                                                                                                    /* heart */
        if (CIRC(20, 22, 15) || CIRC(44, 22, 15)) return TRUE;
        return y >= 22 && y <= 60 && (x - 32 >= 0 ? x - 32 : 32 - x) * 38 <= (60 - y) * 29;
    case 3:                                                                                                    /* spade */
        if (CIRC(20, 38, 13) || CIRC(44, 38, 13)) return TRUE;
        if (y <= 38 && y >= 2 && (x - 32 >= 0 ? x - 32 : 32 - x) * 36 <= (y - 2) * 25) return TRUE;
        return y >= 36 && y <= 62 && (x - 32 >= 0 ? x - 32 : 32 - x) * 26 <= (y - 36) * 10 + 26 * 2;
    default:                                                                                                   /* club */
        if (CIRC(32, 17, 13) || CIRC(18, 37, 13) || CIRC(46, 37, 13)) return TRUE;
        if (x >= 28 && x <= 36 && y >= 20 && y <= 46) return TRUE;
        return y >= 44 && y <= 62 && (x - 32 >= 0 ? x - 32 : 32 - x) * 18 <= (y - 44) * 10 + 18 * 2;
    }
    #undef CIRC
}

static PAPXIMAGE MakeSuit(int suit, LONG Size)
{
    PAPXIMAGE img = ExAllocatePoolZero(NonPagedPool, sizeof(APXIMAGE), 'tilS');
    if (!img) return NULL;
    img->Bits = ExAllocatePoolZero(NonPagedPool, Size * Size * 4, 'tilS');
    if (!img->Bits) return NULL;
    img->Width = img->Height = Size;
    ULONG col = (suit == 1 || suit == 2) ? RGB(210, 20, 30) : RGB(20, 20, 24);
    for (LONG y = 0; y < Size; y++)
        for (LONG x = 0; x < Size; x++) {
            ULONG hits = 0;
            for (LONG sy = 0; sy < 4; sy++)
                for (LONG sx = 0; sx < 4; sx++)
                    if (InSuit(suit, ((x * 4 + sx) * 64 + 32) / (Size * 4), ((y * 4 + sy) * 64 + 32) / (Size * 4))) hits++;
            ULONG a = hits * 255 / 16;
            img->Bits[y * Size + x] = (a << 24) | ((GetR(col) * a / 255) << 16) | ((GetG(col) * a / 255) << 8) | (GetB(col) * a / 255);
        }
    return img;
}

/* ------------------------------------------------------------ drawing cards */
static VOID DrawBack(PSURFACE s, LONG x, LONG y)
{
    RECT r = MakeRect(x, y, CW, CH);
    GdiRoundRect(s, r, 5, RGB(255, 255, 255), RGB(245, 245, 245));
    RECT in = InflateRectR(r, -4);
    GdiRoundRect(s, in, 3, RGB(40, 100, 200), RGB(16, 50, 130));
    RECT old = s->Clip, cl;
    if (IntersectRect(&cl, &old, &in)) {
        GdiSetClip(s, &cl);
        for (LONG k = -CH; k < CW + CH; k += 9) {                /* a lattice */
            GdiLine(s, in.left + k, in.top, in.left + k + CH, in.top + CH, ARGB(70, 255, 255, 255));
            GdiLine(s, in.left + k, in.bottom, in.left + k + CH, in.bottom - CH, ARGB(70, 255, 255, 255));
        }
        GdiSetClip(s, &old);
    }
    GdiDrawImageScaled(s, Apxw.Orb, MakeRect(x + CW / 2 - 15, y + CH / 2 - 15, 30, 30), 255);
    GdiRoundFrame(s, r, 5, RGB(90, 96, 110));
}

static VOID DrawFace(PSURFACE s, LONG x, LONG y, int c)
{
    static const PCSTR ranks[] = { "A", "2", "3", "4", "5", "6", "7", "8", "9", "10", "J", "Q", "K" };
    RECT r = MakeRect(x, y, CW, CH);
    GdiRoundRect(s, r, 5, RGB(255, 255, 255), RGB(246, 246, 242));
    GdiRoundFrame(s, r, 5, RGB(90, 96, 110));
    int su = Suit(c), rk = Rank(c);
    ULONG ink = Red(c) ? RGB(210, 20, 30) : RGB(20, 20, 24);
    FontDraw(s, Apxw.FontUiBold, x + 5, y + 15, ranks[rk], ink);
    GdiDrawImage(s, SuitSmall[su], x + 5, y + 19, 255);
    LONG rw = FontMeasure(Apxw.FontUiBold, ranks[rk]);
    FontDraw(s, Apxw.FontUiBold, x + CW - 6 - rw, y + CH - 18, ranks[rk], ink);
    GdiDrawImage(s, SuitSmall[su], x + CW - 15, y + CH - 14, 255);
    if (rk == 0) { GdiDrawImage(s, SuitBig[su], x + CW / 2 - 15, y + CH / 2 - 15, 255); return; }
    if (rk >= 10) {                                         /* court cards: a framed letter */
        RECT f = MakeRect(x + 16, y + 14, CW - 32, CH - 28);
        GdiRoundRect(s, f, 3, Red(c) ? RGB(255, 236, 228) : RGB(232, 238, 250), Red(c) ? RGB(250, 210, 190) : RGB(205, 216, 240));
        GdiRoundFrame(s, f, 3, ink);
        static const PCSTR big[] = { "J", "Q", "K" };
        LONG bw = FontMeasure(Apxw.FontDisplay, big[rk - 10]);
        FontDraw(s, Apxw.FontDisplay, x + CW / 2 - bw / 2, y + CH / 2 + 2, big[rk - 10], ink);
        GdiDrawImage(s, SuitMid[su], x + CW / 2 - 8, y + CH / 2 + 10, 255);
        return;
    }
    /* pips: columns L M R, rows in 1/8ths of the card */
    static const UCHAR layouts[10][10][2] = {
        { { 0 } }, { { 1, 2 }, { 1, 14 } }, { { 1, 2 }, { 1, 8 }, { 1, 14 } },
        { { 0, 2 }, { 2, 2 }, { 0, 14 }, { 2, 14 } }, { { 0, 2 }, { 2, 2 }, { 1, 8 }, { 0, 14 }, { 2, 14 } },
        { { 0, 2 }, { 2, 2 }, { 0, 8 }, { 2, 8 }, { 0, 14 }, { 2, 14 } },
        { { 0, 2 }, { 2, 2 }, { 1, 5 }, { 0, 8 }, { 2, 8 }, { 0, 14 }, { 2, 14 } },
        { { 0, 2 }, { 2, 2 }, { 1, 5 }, { 0, 8 }, { 2, 8 }, { 1, 11 }, { 0, 14 }, { 2, 14 } },
        { { 0, 2 }, { 2, 2 }, { 0, 6 }, { 2, 6 }, { 1, 8 }, { 0, 10 }, { 2, 10 }, { 0, 14 }, { 2, 14 } },
        { { 0, 2 }, { 2, 2 }, { 1, 4 }, { 0, 6 }, { 2, 6 }, { 0, 10 }, { 2, 10 }, { 1, 12 }, { 0, 14 }, { 2, 14 } },
    };
    static const LONG cols[3] = { 20, 35, 50 };
    for (int i = 0; i <= rk; i++) {
        LONG px = x + cols[layouts[rk][i][0]] - 8, py = y + 10 + layouts[rk][i][1] * 76 / 16 - 8 + 4;
        GdiDrawImage(s, SuitMid[su], px, py, 255);
    }
}

static VOID DrawCard(PSURFACE s, LONG x, LONG y, int c, BOOLEAN Up)
{
    if (Up) DrawFace(s, x, y, c); else DrawBack(s, x, y);
}

static VOID DrawSpace(PSURFACE s, LONG x, LONG y, BOOLEAN Ring)
{
    RECT r = MakeRect(x, y, CW, CH);
    GdiRoundRect(s, r, 5, ARGB(40, 0, 0, 0), ARGB(40, 0, 0, 0));
    GdiRoundFrame(s, r, 5, ARGB(120, 255, 255, 255));
    if (Ring) GdiRoundFrame(s, MakeRect(x + 20, y + 32, 31, 31), 15, ARGB(140, 255, 255, 255));
}

/* ------------------------------------------------------------ layout */
static LONG ColX(RECT c, int i) { return c.left + 14 + i * (CW + GAP); }
static LONG TopY(RECT c) { return c.top + BAR_H + 12; }
static LONG PileY(RECT c) { return TopY(c) + CH + 18; }
static RECT StockRect(RECT c) { return MakeRect(ColX(c, 0), TopY(c), CW, CH); }
static RECT FoundRect(RECT c, int f) { return MakeRect(ColX(c, 3 + f), TopY(c), CW, CH); }
static LONG WasteFan(VOID) { return DrawThree ? MIN(G.WasteN, 3) : (G.WasteN ? 1 : 0); }
static RECT WasteTop(RECT c)
{
    LONG n = WasteFan();
    return MakeRect(ColX(c, 1) + (n ? (n - 1) * 14 : 0), TopY(c), CW, CH);
}

/* the offset of card i in pile col; tall piles squeeze */
static LONG CardDY(RECT c, int col, int i)
{
    LONG down = 0, up = 0;
    for (int k = 0; k < i; k++) { if (G.Pile[col][k].Up) up++; else down++; }
    LONG ups = 0;
    for (int k = 0; k < G.PileN[col]; k++) if (G.Pile[col][k].Up) ups++;
    LONG room = c.bottom - STATUS_H - 8 - PileY(c) - CH;
    LONG dy = UP_DY;
    if (ups > 1 && (ups - 1) * UP_DY + G.PileN[col] * DOWN_DY > room) dy = MAX(8, (room - G.PileN[col] * DOWN_DY) / (ups - 1));
    return down * DOWN_DY + up * dy;
}
static RECT PileCard(RECT c, int col, int i) { return MakeRect(ColX(c, col), PileY(c) + CardDY(c, col, i), CW, CH); }

/* ------------------------------------------------------------ the deal */
static ULONG Rand(VOID) { Seed = Seed * 1103515245 + 12345; return (Seed >> 16) & 0x7FFF; }

static VOID Deal(VOID)
{
    UCHAR deck[52];
    for (int i = 0; i < 52; i++) deck[i] = (UCHAR)i;
    Seed ^= (ULONG)KeQueryTickCount() * 2654435761u;
    for (int i = 51; i > 0; i--) { int j = (int)(Rand() % (ULONG)(i + 1)); UCHAR t = deck[i]; deck[i] = deck[j]; deck[j] = t; }
    memset(&G, 0, sizeof(G));
    int n = 0;
    for (int col = 0; col < 7; col++)
        for (int k = 0; k <= col; k++) G.Pile[col][G.PileN[col]++] = (SLOT){ deck[n++], k == col };
    while (n < 52) G.Stock[G.StockN++] = deck[n++];
    G.Score = 0;
    CanUndo = FALSE;
    Won = FALSE;
    Dragging = FALSE;
    if (Trail) { GdiFreeSurface(Trail); Trail = NULL; }
    ShInvalidateWindow(&SolitaireWindow);
}

static VOID Snapshot(VOID) { Saved = G; CanUndo = TRUE; }
static VOID AddScore(LONG d) { G.Score = MAX(0, G.Score + d); }

static BOOLEAN CanFound(int card, int f) { return G.FoundN[f] ? (Suit(G.Found[f][0]) == Suit(card) && Rank(card) == G.FoundN[f]) : Rank(card) == 0; }
static BOOLEAN CanPile(int card, int col)
{
    if (!G.PileN[col]) return Rank(card) == 12;
    SLOT *t = &G.Pile[col][G.PileN[col] - 1];
    return t->Up && Red(t->Card) != Red(card) && Rank(t->Card) == Rank(card) + 1;
}

static VOID CheckWin(VOID);

static VOID FlipIfNeeded(int col)
{
    if (G.PileN[col] && !G.Pile[col][G.PileN[col] - 1].Up) { G.Pile[col][G.PileN[col] - 1].Up = TRUE; AddScore(5); }
}

/* take DragCount cards from DragSrc (already copied into DragCards) */
static VOID RemoveFromSource(VOID)
{
    if (DragSrc == SRC_WASTE) G.WasteN--;
    else if (DragSrc >= SRC_FOUND && DragSrc < SRC_FOUND + 4) G.FoundN[DragSrc - SRC_FOUND]--;
    else if (DragSrc >= SRC_PILE) G.PileN[DragSrc - SRC_PILE] = (UCHAR)DragIndex;
}

static BOOLEAN DropOn(int Target)
{
    if (Target == DragSrc) return FALSE;
    int card = DragCards[0];
    if (Target >= SRC_FOUND && Target < SRC_FOUND + 4) {
        int f = Target - SRC_FOUND;
        if (DragCount != 1 || !CanFound(card, f)) return FALSE;
        Snapshot();
        RemoveFromSource();
        G.Found[f][G.FoundN[f]++] = (UCHAR)card;
        if (DragSrc == SRC_WASTE || DragSrc >= SRC_PILE) AddScore(10);
    } else if (Target >= SRC_PILE) {
        int col = Target - SRC_PILE;
        if (!CanPile(card, col) || G.PileN[col] + DragCount > MAXPILE) return FALSE;
        Snapshot();
        RemoveFromSource();
        for (int k = 0; k < DragCount; k++) G.Pile[col][G.PileN[col]++] = (SLOT){ DragCards[k], TRUE };
        if (DragSrc == SRC_WASTE) AddScore(5);
        else if (DragSrc >= SRC_FOUND && DragSrc < SRC_FOUND + 4) AddScore(-15);
    } else return FALSE;
    if (DragSrc >= SRC_PILE) FlipIfNeeded(DragSrc - SRC_PILE);
    G.Moves++;
    CheckWin();
    return TRUE;
}

/* pick up from a source; FALSE when there's nothing movable there */
static BOOLEAN PickUp(int Src, int Index)
{
    DragSrc = Src;
    DragCount = 0;
    if (Src == SRC_WASTE && G.WasteN) { DragCards[0] = G.Waste[G.WasteN - 1]; DragCount = 1; }
    else if (Src >= SRC_FOUND && Src < SRC_FOUND + 4 && G.FoundN[Src - SRC_FOUND]) {
        int f = Src - SRC_FOUND;
        DragCards[0] = G.Found[f][G.FoundN[f] - 1];
        DragCount = 1;
    } else if (Src >= SRC_PILE) {
        int col = Src - SRC_PILE;
        if (Index < 0 || Index >= G.PileN[col] || !G.Pile[col][Index].Up) return FALSE;
        DragIndex = Index;
        for (int k = Index; k < G.PileN[col]; k++) DragCards[DragCount++] = G.Pile[col][k].Card;
    }
    return DragCount > 0;
}

/* double-click (or right-click): send the card to a foundation if it fits */
static BOOLEAN AutoHome(int Src)
{
    int idx = Src >= SRC_PILE ? G.PileN[Src - SRC_PILE] - 1 : 0;
    if (!PickUp(Src, idx) || DragCount != 1) return FALSE;
    for (int f = 0; f < 4; f++) if (DropOn(SRC_FOUND + f)) return TRUE;
    return FALSE;
}

static VOID DealFromStock(VOID)
{
    Snapshot();
    if (!G.StockN) {
        if (!G.WasteN) { CanUndo = FALSE; return; }
        while (G.WasteN) G.Stock[G.StockN++] = G.Waste[--G.WasteN];
        AddScore(DrawThree ? -20 : -100);
    } else {
        int n = DrawThree ? 3 : 1;
        while (n-- && G.StockN) G.Waste[G.WasteN++] = G.Stock[--G.StockN];
    }
    G.Moves++;
}

/* ------------------------------------------------------------ winning */
static VOID CheckWin(VOID)
{
    if (G.FoundN[0] + G.FoundN[1] + G.FoundN[2] + G.FoundN[3] != 52 || Won) return;
    Won = TRUE;
    NextRank = 12;
    NextFound = 0;
    Bouncer.Live = FALSE;
    DbgPrint("Solitaire: won, score %d in %u moves\n", G.Score, G.Moves);
    ShPlaySound(SND_NOTIFY);
}

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c);
static BOOLEAN Capturing;

static VOID Tick(PSHWINDOW w)
{
    static ULONGLONG last;
    if (!Won || !w->Open || w->Minimized) return;
    ULONGLONG now = KeQueryTickCount();
    if (now - last < 25) return;
    last = now;
    RECT c = ShClientRect(w);
    LONG cw = c.right - c.left, ch = c.bottom - c.top;
    if (!Trail) {                                      /* the cards bounce over a still picture of the table */
        Trail = GdiCreateSurface(cw, ch);
        if (!Trail) return;
        Capturing = TRUE;
        Paint(w, Trail, MakeRect(0, 0, cw, ch));
        Capturing = FALSE;
    }
    for (int step = 0; step < 7; step++) {
        if (!Bouncer.Live) {
            if (NextRank < 0) return;
            int f = NextFound;
            if (G.FoundN[f] > NextRank) {
                RECT fr = FoundRect(c, f);
                Bouncer = (typeof(Bouncer)){ (fr.left - c.left) * 16, (fr.top - c.top) * 16,
                                             (LONG)(Rand() % 2 ? 1 : -1) * (LONG)(60 + Rand() % 110), -(LONG)(Rand() % 160), G.Found[f][NextRank], TRUE };
                G.FoundN[f] = (UCHAR)NextRank;            /* it leaves the foundation */
            }
            if (++NextFound == 4) { NextFound = 0; NextRank--; }
            if (!Bouncer.Live) continue;
        }
        Bouncer.X += Bouncer.VX;
        Bouncer.Y += Bouncer.VY;
        Bouncer.VY += 14;                                 /* gravity, in 1/16 px */
        LONG floor = (ch - STATUS_H - CH) * 16;
        if (Bouncer.Y > floor) { Bouncer.Y = floor; Bouncer.VY = -Bouncer.VY * 3 / 4; }
        if (Bouncer.X < -CW * 16 || Bouncer.X > cw * 16) { Bouncer.Live = FALSE; continue; }
        DrawFace(Trail, Bouncer.X / 16, Bouncer.Y / 16, Bouncer.Card);
    }
    ShInvalidate(MakeRect(c.left, c.top + BAR_H, cw, ch - BAR_H - STATUS_H));
}

/* ------------------------------------------------------------ painting */
static PCSTR const MenuNames[] = { "Game", "Help" };
static RECT MenuRect(RECT c, int i) { return MakeRect(c.left + 4 + i * 50, c.top + 1, 46, BAR_H - 2); }

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    if (!SuitBig[0]) for (int i = 0; i < 4; i++) { SuitBig[i] = MakeSuit(i, 30); SuitMid[i] = MakeSuit(i, 16); SuitSmall[i] = MakeSuit(i, 10); }
    GdiFillRect(s, MakeRect(c.left, c.top, c.right - c.left, BAR_H), RGB(245, 246, 248));
    GdiFillRect(s, MakeRect(c.left, c.top + BAR_H - 1, c.right - c.left, 1), RGB(220, 222, 228));
    for (int i = 0; i < 2; i++) {
        RECT r = MenuRect(c, i);
        if (w->Hot == SO_MENU + i) ShDrawSelection(s, r, FALSE, TRUE);
        FontDraw(s, Apxw.FontUi, r.left + 8, r.top + 14, MenuNames[i], RGB(20, 20, 20));
    }
    RECT felt = { c.left, c.top + BAR_H, c.right, c.bottom - STATUS_H };
    if (Won && Trail && !Capturing) {
        RECT old = s->Clip, cl;
        if (IntersectRect(&cl, &old, &felt)) {
            GdiSetClip(s, &cl);
            GdiBlit(s, c.left, c.top, Trail);
            GdiSetClip(s, &old);
        }
    } else {
        GdiGradientRect(s, felt, RGB(20, 120, 60), RGB(10, 80, 40));
        GdiSoftGlow(s, (c.left + c.right) / 2, c.top + 200, 300, ARGB(40, 120, 255, 160));
        /* stock */
        RECT sr = StockRect(c);
        if (G.StockN) DrawBack(s, sr.left, sr.top);
        else DrawSpace(s, sr.left, sr.top, TRUE);
        /* waste (fanned for Draw Three) */
        LONG fan = WasteFan();
        if (!G.WasteN) DrawSpace(s, ColX(c, 1), TopY(c), FALSE);
        for (LONG k = 0; k < fan; k++) {
            int idx = G.WasteN - fan + (int)k;
            BOOLEAN dragged = Dragging && DragMoved && DragSrc == SRC_WASTE && idx == G.WasteN - 1;
            if (!dragged) DrawFace(s, ColX(c, 1) + k * 14, TopY(c), G.Waste[idx]);
            else if (G.WasteN - fan > 0 && k == 0) DrawFace(s, ColX(c, 1), TopY(c), G.Waste[G.WasteN - fan - 1]);
        }
        /* foundations */
        for (int f = 0; f < 4; f++) {
            RECT r = FoundRect(c, f);
            int n = G.FoundN[f];
            if (Dragging && DragMoved && DragSrc == SRC_FOUND + f) n--;
            if (n > 0) DrawFace(s, r.left, r.top, G.Found[f][n - 1]);
            else DrawSpace(s, r.left, r.top, FALSE);
        }
        /* piles */
        for (int col = 0; col < 7; col++) {
            int n = G.PileN[col];
            if (Dragging && DragMoved && DragSrc == SRC_PILE + col) n = DragIndex;
            if (!G.PileN[col]) DrawSpace(s, ColX(c, col), PileY(c), FALSE);
            for (int k = 0; k < n; k++) { RECT r = PileCard(c, col, k); DrawCard(s, r.left, r.top, G.Pile[col][k].Card, G.Pile[col][k].Up); }
        }
        /* what's being dragged */
        if (Dragging && DragMoved)
            for (int k = 0; k < DragCount; k++) {
                GdiRoundRect(s, MakeRect(DragX - GrabDX + 4, DragY - GrabDY + k * UP_DY + 5, CW, CH), 5, ARGB(50, 0, 0, 0), ARGB(50, 0, 0, 0));
                DrawFace(s, DragX - GrabDX, DragY - GrabDY + k * UP_DY, DragCards[k]);
            }
    }
    RECT sb = { c.left, c.bottom - STATUS_H, c.right, c.bottom };
    GdiFillRect(s, sb, RGB(241, 243, 247));
    GdiFillRect(s, MakeRect(sb.left, sb.top, sb.right - sb.left, 1), RGB(214, 218, 226));
    CHAR t[96];
    _snprintf(t, sizeof(t), "Score: %d     Moves: %u     %s", G.Score, G.Moves, DrawThree ? "Draw Three" : "Draw One");
    FontDraw(s, Apxw.FontUi, c.left + 10, sb.top + 16, t, RGB(60, 70, 85));
    if (Won) FontDraw(s, Apxw.FontUiBold, c.right - 260, sb.top + 16, "You won! Press F2 for a new game.", RGB(20, 110, 50));
}

/* ------------------------------------------------------------ input */
static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    RECT r;
    for (int i = 0; i < 2; i++) { r = MenuRect(c, i); if (PtInRect(&r, x, y)) return SO_MENU + i; }
    if (Won) return y > c.top + BAR_H ? SO_FELT : 0;
    r = StockRect(c); if (PtInRect(&r, x, y)) return SO_STOCK;
    r = WasteTop(c); if (G.WasteN && PtInRect(&r, x, y)) return SO_WASTE;
    for (int f = 0; f < 4; f++) { r = FoundRect(c, f); if (PtInRect(&r, x, y)) return SO_FOUND + f; }
    for (int col = 0; col < 7; col++)
        for (int k = G.PileN[col] - 1; k >= 0; k--) { r = PileCard(c, col, k); if (PtInRect(&r, x, y)) return SO_PILE + col * 32 + k; }
    if (y > c.top + BAR_H && y < c.bottom - STATUS_H) return SO_FELT;
    return 0;
}

static int SourceOf(int id, int *Index)
{
    *Index = 0;
    if (id == SO_WASTE) return SRC_WASTE;
    if (id >= SO_FOUND && id < SO_FOUND + 4) return SRC_FOUND + (id - SO_FOUND);
    if (id >= SO_PILE && id < SO_FELT) { *Index = (id - SO_PILE) % 32; return SRC_PILE + (id - SO_PILE) / 32; }
    return SRC_NONE;
}

/* where the dragged cards land: the pile or foundation under the cards' centre */
static int TargetAt(RECT c, LONG x, LONG y)
{
    LONG cx = x - GrabDX + CW / 2, cy = y - GrabDY + CH / 2;
    for (int f = 0; f < 4; f++) { RECT r = InflateRectR(FoundRect(c, f), 10); if (PtInRect(&r, cx, cy)) return SRC_FOUND + f; }
    for (int col = 0; col < 7; col++) {
        RECT r = MakeRect(ColX(c, col) - GAP / 2, PileY(c) - 20, CW + GAP, c.bottom - PileY(c) + 20);
        if (PtInRect(&r, cx, cy)) return SRC_PILE + col;
    }
    return SRC_NONE;
}

static VOID Drag(PSHWINDOW w, int id, LONG x, LONG y, DRAG_PHASE Phase)
{
    RECT c = ShClientRect(w);
    if (Phase == DRAG_BEGIN) {
        int idx, src = SourceOf(id, &idx);
        Dragging = src != SRC_NONE && !Won && PickUp(src, idx);
        DragMoved = FALSE;
        if (!Dragging) return;
        RECT r = src == SRC_WASTE ? WasteTop(c) : src >= SRC_PILE ? PileCard(c, src - SRC_PILE, idx) : FoundRect(c, src - SRC_FOUND);
        GrabDX = x - r.left;
        GrabDY = y - r.top;
        DragX = x; DragY = y;
        return;
    }
    if (!Dragging) return;
    if (!DragMoved && (x - DragX) * (x - DragX) + (y - DragY) * (y - DragY) < 16 && Phase != DRAG_END) return;
    if (Phase == DRAG_MOVE) { DragMoved = TRUE; DragX = x; DragY = y; ShInvalidateWindow(w); return; }
    /* DRAG_END */
    if (DragMoved) {
        int t = TargetAt(c, x, y);
        if (t != SRC_NONE) DropOn(t);
    }
    Dragging = DragMoved = FALSE;
    ShInvalidateWindow(w);
}

static VOID ShowMenu(PSHWINDOW w, int i);

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y);
    if (id >= SO_MENU && id < SO_MENU + 2) { ShowMenu(w, id - SO_MENU); return; }
    if (Won) return;
    if (id == SO_STOCK) DealFromStock();
    else if (id >= SO_PILE && id < SO_FELT) {
        int col = (id - SO_PILE) / 32, k = (id - SO_PILE) % 32;
        if (k == G.PileN[col] - 1 && !G.Pile[col][k].Up) { Snapshot(); G.Pile[col][k].Up = TRUE; AddScore(5); G.Moves++; }
        else if (Dbl && k == G.PileN[col] - 1) AutoHome(SRC_PILE + col);
    } else if (id == SO_WASTE && Dbl) AutoHome(SRC_WASTE);
    ShInvalidateWindow(w);
}

/* right-click: everything that can go home does, like Windows */
static VOID ContextMenu(PSHWINDOW w, int id, LONG x, LONG y)
{
    UNREFERENCED_PARAMETER(id); UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y);
    if (Won) return;
    BOOLEAN moved;
    do {
        moved = AutoHome(SRC_WASTE);
        for (int col = 0; col < 7 && !moved; col++) moved = G.PileN[col] && AutoHome(SRC_PILE + col);
    } while (moved && !Won);
    ShInvalidateWindow(w);
}

static VOID Command(int Cmd)
{
    switch (Cmd) {
    case CMD_DEAL: Deal(); break;
    case CMD_UNDO: if (CanUndo && !Won) { G = Saved; CanUndo = FALSE; } break;
    case CMD_DRAW1: case CMD_DRAW3: DrawThree = Cmd == CMD_DRAW3; Deal(); break;
    case CMD_EXIT: ShCloseWindow(&SolitaireWindow); break;
    case CMD_ABOUT: {
        static PCSTR const ok[] = { "OK" };
        ShMessageBox(&SolitaireWindow, "About Solitaire", "Solitaire\nApexOS Milestone " APEX_MILESTONE_STR "\n\n"
                     "Build each suit up from Ace to King. Drag cards between piles (red on black, one rank lower), "
                     "double-click to send a card home, right-click to send everything that fits.", MB_ICON_INFO, ok, 1, 0, 0, NULL, NULL);
        break;
    }
    }
    ShInvalidateWindow(&SolitaireWindow);
}

static VOID ShowMenu(PSHWINDOW w, int i)
{
    RECT r = MenuRect(ShClientRect(w), i);
    static SH_MENU_ITEM m[7];
    ULONG n = 0;
    if (i == 0) {
        m[n++] = (SH_MENU_ITEM){ "Deal\tF2", CMD_DEAL };
        m[n++] = (SH_MENU_ITEM){ "Undo\tCtrl+Z", CMD_UNDO, !CanUndo || Won };
        m[n++] = (SH_MENU_ITEM){ NULL, 0 };
        m[n++] = (SH_MENU_ITEM){ "Draw One", CMD_DRAW1, FALSE, !DrawThree, .Radio = TRUE };
        m[n++] = (SH_MENU_ITEM){ "Draw Three", CMD_DRAW3, FALSE, DrawThree, .Radio = TRUE };
        m[n++] = (SH_MENU_ITEM){ NULL, 0 };
        m[n++] = (SH_MENU_ITEM){ "Exit", CMD_EXIT };
    } else m[n++] = (SH_MENU_ITEM){ "About Solitaire", CMD_ABOUT };
    ShShowPopupMenu(w, m, n, r.left, r.bottom);
}

static VOID MenuCommand(PSHWINDOW w, int Cmd) { UNREFERENCED_PARAMETER(w); Command(Cmd); }

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    UNREFERENCED_PARAMETER(w);
    if (k->Code == 0x3C && !k->E0) Command(CMD_DEAL);                      /* F2 */
    else if (k->Ctrl && k->Code == 0x2C) Command(CMD_UNDO);
    else if (k->Code == 0x39 && !Won) { DealFromStock(); ShInvalidateWindow(w); }   /* Space deals */
    else if (k->Alt && k->Shift && k->Code == 0x03 && !Won) {      /* Alt+Shift+2: Windows 7's "win now" */
        memset(&G.PileN, 0, sizeof(G.PileN));
        G.StockN = G.WasteN = 0;
        for (int f = 0; f < 4; f++) { for (int r = 0; r < 13; r++) G.Found[f][r] = (UCHAR)(f * 13 + r); G.FoundN[f] = 13; }
        CheckWin();
        ShInvalidateWindow(w);
    }
}

static VOID Opened(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    Deal();
}

VOID SolitaireInitialize(VOID)
{
    SHWINDOW *w = &SolitaireWindow;
    w->Title = "Solitaire";
    w->Icon = ShIcons.Cards16;
    LONG cw = 14 * 2 + 7 * CW + 6 * GAP;
    w->Rect = MakeRect(150, 50, cw + 2 * FRAME, 560 + TITLE_H + FRAME);
    w->MinW = w->Rect.right - w->Rect.left;
    w->MinH = 420;
    w->Paint = Paint;
    w->HitTest = HitTest;
    w->Click = Click;
    w->Drag = Drag;
    w->Key = Key;
    w->Tick = Tick;
    w->ContextMenu = ContextMenu;
    w->MenuCommand = MenuCommand;
    w->Opened = Opened;
}
