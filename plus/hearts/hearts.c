/*
 * hearts.c - Hearts (Apex Plus): you and three computer players.
 *
 * Each hand starts with passing three cards (to the left, the right, across,
 * then keeping them, in turn). The 2 of clubs leads the first trick; you must
 * follow suit if you can, and the highest card of the suit led takes the
 * trick. Every heart taken costs a point and the queen of spades thirteen,
 * unless one player takes them all - shooting the moon - and everyone else
 * gets 26 instead. Hearts can't be led until one has been played, and no
 * points go on the first trick. When someone reaches 100, the lowest score
 * wins.
 */
#include "pg.h"

static SHWINDOW Win;
static PCSTR const Menus[] = { "Game", "Options", "Help" };
#define MENUS 3

#define QSPADES (3 * 13 + 11)
#define TWOCLUBS 1
static PCSTR const Names[4] = { "You", "Willow", "Nico", "Ezra" };   /* south, west, north, east: play goes round that way */

enum { PH_PASS, PH_PLAY, PH_TRICK, PH_HANDOVER, PH_GAMEOVER };
static int Phase;
static UCHAR Hand[4][13];
static int HandN[4];
static BOOLEAN Picked[13];                  /* your cards chosen to pass */
static int Round;                           /* 0, 1, 2, ...: the pass goes left, right, across, none */
static int Trick[4], Leader, Turn, TrickN, Tricks;
static BOOLEAN HeartsBroken;
static int Points[4], Score[4], LastHand[4];
static ULONGLONG NextAt;
static CHAR Message[120];
static int Speed = 1;                       /* 0 slow, 1 normal, 2 fast */
static UCHAR Received[3];                    /* the cards passed to you: raised for a moment */
static BOOLEAN ShowReceived;

enum { EL_CARD = 20, EL_PASS = 40, EL_TABLE = 50 };
enum { CMD_NEW = 1, CMD_EXIT, CMD_SCORE, CMD_SLOW = 10, CMD_HOWTO = 20, CMD_ABOUT, CMD_BACK = 50 };

static int PassDir(VOID) { return Round % 4 == 0 ? 1 : Round % 4 == 1 ? 3 : Round % 4 == 2 ? 2 : 0; }   /* to (player + dir) % 4 */
static int Delay(int Normal) { return Speed == 0 ? Normal * 2 : Speed == 2 ? Normal / 3 : Normal; }

/* cards sorted for showing: by suit (clubs, diamonds, spades, hearts) then rank (2..A) */
static int SortKey(int c) { static const int order[4] = { 0, 1, 3, 2 }; return order[CardSuit(c)] * 16 + CardHigh(c); }
static VOID SortHand(int p)
{
    for (int i = 1; i < HandN[p]; i++)
        for (int j = i; j > 0 && SortKey(Hand[p][j - 1]) > SortKey(Hand[p][j]); j--) { UCHAR t = Hand[p][j]; Hand[p][j] = Hand[p][j - 1]; Hand[p][j - 1] = t; }
}
static VOID Remove(int p, int i) { for (int k = i; k < HandN[p] - 1; k++) Hand[p][k] = Hand[p][k + 1]; HandN[p]--; }
static int CardPoints(int c) { return c == QSPADES ? 13 : CardSuit(c) == 2 ? 1 : 0; }
static BOOLEAN Has(int p, int Suit) { for (int i = 0; i < HandN[p]; i++) if (CardSuit(Hand[p][i]) == Suit) return TRUE; return FALSE; }
static BOOLEAN OnlyHearts(int p) { for (int i = 0; i < HandN[p]; i++) if (CardSuit(Hand[p][i]) != 2) return FALSE; return TRUE; }

/* ------------------------------------------------------------ the rules */
static BOOLEAN Legal(int p, int c)
{
    if (Tricks == 0 && TrickN == 0) return c == TWOCLUBS;                 /* the 2 of clubs leads */
    if (TrickN == 0) return CardSuit(c) != 2 || HeartsBroken || OnlyHearts(p);
    int led = CardSuit(Trick[Leader]);
    if (Has(p, led)) return CardSuit(c) == led;
    if (Tricks == 0) {                                                  /* no points on the first trick, if you can help it */
        BOOLEAN clean = FALSE;
        for (int i = 0; i < HandN[p]; i++) if (!CardPoints(Hand[p][i])) clean = TRUE;
        if (clean && CardPoints(c)) return FALSE;
    }
    return TRUE;
}

static int TrickWinner(VOID)
{
    int led = CardSuit(Trick[Leader]), best = Leader;
    for (int k = 1; k < 4; k++) {
        int p = (Leader + k) % 4;
        if (CardSuit(Trick[p]) == led && CardHigh(Trick[p]) > CardHigh(Trick[best])) best = p;
    }
    return best;
}

/* ------------------------------------------------------------ the computer players */
static int PickPass(int p, UCHAR *Out)
{
    /* the queen, ace and king of spades unless well guarded, then high hearts, then the highest */
    int spades = 0, n = 0;
    BOOLEAN used[13] = { 0 };
    for (int i = 0; i < HandN[p]; i++) if (CardSuit(Hand[p][i]) == 3) spades++;
    for (int pass = 0; pass < 3 && n < 3; pass++)
        for (int i = HandN[p] - 1; i >= 0 && n < 3; i--) {
            int c = Hand[p][i];
            BOOLEAN want = pass == 0 ? (CardSuit(c) == 3 && CardHigh(c) >= 12 && spades < 5) :
                           pass == 1 ? (CardSuit(c) == 2 && CardHigh(c) >= 10) : TRUE;
            if (!want || used[i]) continue;
            if (pass == 2) {                                   /* the highest left */
                int best = -1;
                for (int k = 0; k < HandN[p]; k++) if (!used[k] && (best < 0 || CardHigh(Hand[p][k]) > CardHigh(Hand[p][best]))) best = k;
                i = best;
            }
            used[i] = TRUE;
            Out[n++] = (UCHAR)i;
        }
    return n;
}

static int ChooseCard(int p)
{
    int legal[13] = { 0 }, n = 0;
    for (int i = 0; i < HandN[p]; i++) if (Legal(p, Hand[p][i])) legal[n++] = i;
    if (n <= 1) return legal[0];
    #define C(i) Hand[p][legal[i]]
    if (TrickN == 0) {                                   /* leading: the lowest card, not a spade above the jack while the queen's out */
        int best = -1, pick = legal[0];
        for (int i = 0; i < n; i++) {
            int c = C(i), v = CardHigh(c) * 4 + (CardSuit(c) == 2 ? 30 : 0) + (CardSuit(c) == 3 && CardHigh(c) >= 12 ? 40 : 0);
            if (best < 0 || v < best) { best = v; pick = legal[i]; }
        }
        return pick;
    }
    int led = CardSuit(Trick[Leader]);
    int win = Trick[TrickWinner()];
    int pts = 0;
    for (int k = 0; k < TrickN; k++) pts += CardPoints(Trick[(Leader + k) % 4]);
    BOOLEAN last = TrickN == 3;
    if (CardSuit(C(0)) == led) {                          /* following suit */
        /* the queen of spades onto an ace or king that's winning */
        if (led == 3 && CardHigh(win) > 12) for (int i = 0; i < n; i++) if (C(i) == QSPADES) return legal[i];
        int under = -1, lowest = 0, highest = 0;
        for (int i = 0; i < n; i++) {
            if (CardHigh(C(i)) < CardHigh(win) && (under < 0 || CardHigh(C(i)) > CardHigh(C(under)))) under = i;
            if (CardHigh(C(i)) < CardHigh(C(lowest))) lowest = i;
            if (CardHigh(C(i)) > CardHigh(C(highest))) highest = i;
        }
        if (under >= 0 && (pts || !last)) return legal[under];            /* duck under the winner */
        if (last && !pts) {                                              /* it's safe to take: shed the highest (not the queen) */
            if (C(highest) == QSPADES && n > 1) return legal[highest == 0 ? 1 : 0];
            return legal[highest];
        }
        if (led == 3) for (int i = 0; i < n; i++) if (C(i) != QSPADES && CardHigh(C(i)) < 12) return legal[i];
        return legal[lowest];
    }
    /* can't follow: get rid of the queen, then the ace and king of spades, then the highest heart, then the highest card */
    for (int i = 0; i < n; i++) if (C(i) == QSPADES) return legal[i];
    for (int i = 0; i < n; i++) if (CardSuit(C(i)) == 3 && CardHigh(C(i)) > 12) return legal[i];
    int best = 0;
    for (int i = 0; i < n; i++) {
        int v = CardHigh(C(i)) + (CardSuit(C(i)) == 2 ? 20 : 0);
        int bv = CardHigh(C(best)) + (CardSuit(C(best)) == 2 ? 20 : 0);
        if (v > bv) best = i;
    }
    return legal[best];
    #undef C
}

/* ------------------------------------------------------------ the game */
static VOID StartHand(VOID)
{
    UCHAR deck[52];
    for (int i = 0; i < 52; i++) deck[i] = (UCHAR)i;
    PgShuffle(deck, 52);
    for (int p = 0; p < 4; p++) { memcpy(Hand[p], deck + p * 13, 13); HandN[p] = 13; SortHand(p); }
    memset(Picked, 0, sizeof(Picked));
    memset(Points, 0, sizeof(Points));
    for (int p = 0; p < 4; p++) Trick[p] = -1;
    TrickN = Tricks = 0;
    HeartsBroken = FALSE;
    ShowReceived = FALSE;
    if (PassDir()) {
        static PCSTR const to[] = { "", "left, to Willow", "across, to Nico", "right, to Ezra" };
        Phase = PH_PASS;
        _snprintf(Message, sizeof(Message), "Pick three cards to pass %s.", to[PassDir()]);
    } else {
        Phase = PH_PLAY;
        strcpy(Message, "No passing this hand.");
    }
}

static VOID BeginPlay(VOID)
{
    Phase = PH_PLAY;
    for (int p = 0; p < 4; p++) for (int i = 0; i < HandN[p]; i++) if (Hand[p][i] == TWOCLUBS) Leader = p;
    Turn = Leader;
    NextAt = KeQueryTickCount() + Delay(600);
    if (Turn == 0) strcpy(Message, "You have the 2 of clubs: lead it.");
    else _snprintf(Message, sizeof(Message), "%s leads.", Names[Turn]);
}

static VOID NewGame(VOID)
{
    PgSeed(0x4EA2);
    memset(Score, 0, sizeof(Score));
    Round = 0;
    StartHand();
    if (Phase == PH_PLAY) BeginPlay();
}

static VOID DoPass(VOID)
{
    UCHAR give[4][3];
    int mine = 0;
    for (int i = 0; i < 13 && mine < 3; i++) if (Picked[i]) give[0][mine++] = Hand[0][i];
    if (mine != 3) return;
    for (int p = 1; p < 4; p++) { UCHAR idx[3]; PickPass(p, idx); for (int k = 0; k < 3; k++) give[p][k] = Hand[p][idx[k]]; }
    /* take the cards out, then hand them on */
    for (int p = 0; p < 4; p++)
        for (int k = 0; k < 3; k++)
            for (int i = 0; i < HandN[p]; i++) if (Hand[p][i] == give[p][k]) { Remove(p, i); break; }
    int d = PassDir();
    for (int p = 0; p < 4; p++) {
        int to = (p + d) % 4;
        for (int k = 0; k < 3; k++) Hand[to][HandN[to]++] = give[p][k];
        if (to == 0) memcpy(Received, give[p], 3);
    }
    for (int p = 0; p < 4; p++) SortHand(p);
    memset(Picked, 0, sizeof(Picked));
    ShowReceived = TRUE;
    BeginPlay();
}

static VOID PlayCard(int p, int i)
{
    int c = Hand[p][i];
    Remove(p, i);
    Trick[p] = c;
    if (CardSuit(c) == 2) HeartsBroken = TRUE;
    TrickN++;
    ShowReceived = FALSE;
    if (TrickN == 4) {
        Phase = PH_TRICK;
        int w = TrickWinner(), pts = 0;
        for (int k = 0; k < 4; k++) pts += CardPoints(Trick[k]);
        Points[w] += pts;
        if (pts) _snprintf(Message, sizeof(Message), "%s take%s the trick and %d point%s.", Names[w], w ? "s" : "", pts, pts == 1 ? "" : "s");
        else _snprintf(Message, sizeof(Message), "%s take%s the trick.", Names[w], w ? "s" : "");
        Leader = Turn = w;
        NextAt = KeQueryTickCount() + Delay(1100);
        return;
    }
    Turn = (Turn + 1) % 4;
    NextAt = KeQueryTickCount() + Delay(500);
    if (Turn == 0) strcpy(Message, "Your turn.");
}

static VOID EndTrick(VOID)
{
    for (int p = 0; p < 4; p++) Trick[p] = -1;
    TrickN = 0;
    Tricks++;
    if (Tricks < 13) {
        Phase = PH_PLAY;
        if (Turn == 0) strcpy(Message, "You took it: your lead.");
        NextAt = KeQueryTickCount() + Delay(400);
        return;
    }
    /* the hand is over: shooting the moon? */
    int moon = -1;
    for (int p = 0; p < 4; p++) if (Points[p] == 26) moon = p;
    for (int p = 0; p < 4; p++) { LastHand[p] = moon < 0 ? Points[p] : (p == moon ? 0 : 26); Score[p] += LastHand[p]; }
    int top = 0;
    for (int p = 0; p < 4; p++) if (Score[p] > Score[top]) top = p;
    if (Score[top] >= 100) {
        int low = 0;
        for (int p = 0; p < 4; p++) if (Score[p] < Score[low]) low = p;
        Phase = PH_GAMEOVER;
        if (low == 0) strcpy(Message, "You win the game! Press F2 to play again.");
        else _snprintf(Message, sizeof(Message), "%s wins the game. Press F2 to play again.", Names[low]);
        ShPlaySound(low == 0 ? SND_NOTIFY : SND_EXCLAIM);
    } else {
        Phase = PH_HANDOVER;
        if (moon >= 0) _snprintf(Message, sizeof(Message), "%s shot the moon! Click to deal the next hand.", moon ? Names[moon] : "You");
        else strcpy(Message, "Click to deal the next hand.");
    }
}

/* ------------------------------------------------------------ layout */
#define STEP 26
#define SIDESTEP 15
static RECT Table(RECT c) { return PgTable(c); }
static LONG HandX(RECT c) { RECT t = Table(c); return (t.left + t.right) / 2 - (CW + (HandN[0] - 1) * STEP) / 2; }
static LONG HandY(RECT c) { return Table(c).bottom - CH - 14; }
static RECT YourCard(RECT c, int i)
{
    LONG y = HandY(c);
    if (Phase == PH_PASS && Picked[i]) y -= 22;
    if (ShowReceived) for (int k = 0; k < 3; k++) if (Hand[0][i] == Received[k]) y -= 22;
    return MakeRect(HandX(c) + i * STEP, y, i == HandN[0] - 1 ? CW : STEP, CH);
}
static RECT PassButton(RECT c) { RECT t = Table(c); return MakeRect((t.left + t.right) / 2 - 60, HandY(c) - 62, 120, 28); }
static VOID TrickPos(RECT c, int p, LONG *x, LONG *y)
{
    RECT t = Table(c);
    LONG cx = (t.left + t.right) / 2 - CW / 2, cy = (t.top + t.bottom) / 2 - CH / 2 - 26;
    static const int dx[4] = { 0, -1, 0, 1 }, dy[4] = { 1, 0, -1, 0 };
    *x = cx + dx[p] * (CW / 2 + 22);
    *y = cy + dy[p] * (CH / 2 + 6);
}

/* ------------------------------------------------------------ painting */
static VOID PaintOthers(PSURFACE s, RECT c)
{
    RECT t = Table(c);
    CHAR b[48];
    /* west and east: backs down the sides; north: across the top */
    for (int side = 1; side < 4; side++) {
        int n = HandN[side];
        LONG x, y;
        if (side == 2) {
            x = (t.left + t.right) / 2 - (CW + (n - 1) * SIDESTEP) / 2; y = t.top + 14;
            for (int i = 0; i < n; i++) ShDrawCard(s, x + i * SIDESTEP, y, 0, FALSE);
            _snprintf(b, sizeof(b), "%s  %d", Names[side], Score[side]);
            PgLabel(s, (t.left + t.right) / 2, y + CH + 6, b, Turn == side && Phase == PH_PLAY);
        } else {
            LONG colH = CH + MAX(n - 1, 0) * SIDESTEP;
            x = side == 1 ? t.left + 16 : t.right - 16 - CW;
            y = (t.top + t.bottom) / 2 - colH / 2 - 30;
            for (int i = 0; i < n; i++) ShDrawCard(s, x, y + i * SIDESTEP, 0, FALSE);
            _snprintf(b, sizeof(b), "%s  %d", Names[side], Score[side]);
            PgLabel(s, x + CW / 2, MAX(y + colH + 8, (t.top + t.bottom) / 2 + 40), b, Turn == side && Phase == PH_PLAY);
        }
    }
}

static VOID PaintScores(PSURFACE s, RECT c)
{
    RECT t = Table(c);
    RECT box = MakeRect((t.left + t.right) / 2 - 170, (t.top + t.bottom) / 2 - 110, 340, 200);
    GdiRoundRect(s, box, 10, ARGB(235, 252, 250, 242), ARGB(235, 238, 232, 214));
    GdiRoundFrame(s, box, 10, RGB(120, 100, 60));
    FontDraw(s, Apxw.FontUiBold, box.left + 18, box.top + 28, Phase == PH_GAMEOVER ? "Final scores" : "Scores", RGB(60, 40, 10));
    FontDraw(s, Apxw.FontSmall, box.left + 180, box.top + 28, "This hand", RGB(110, 90, 60));
    FontDraw(s, Apxw.FontSmall, box.left + 268, box.top + 28, "Total", RGB(110, 90, 60));
    int low = 0;
    for (int p = 0; p < 4; p++) if (Score[p] < Score[low]) low = p;
    for (int p = 0; p < 4; p++) {
        CHAR a[16], b[16];
        LONG y = box.top + 62 + p * 30;
        if (p == low) GdiRoundRect(s, MakeRect(box.left + 10, y - 19, box.right - box.left - 20, 26), 5, ARGB(90, 255, 210, 80), ARGB(90, 255, 200, 60));
        FontDraw(s, p == 0 ? Apxw.FontUiBold : Apxw.FontUi, box.left + 22, y, Names[p], RGB(30, 30, 30));
        _snprintf(a, sizeof(a), "%d", LastHand[p]);
        _snprintf(b, sizeof(b), "%d", Score[p]);
        FontDraw(s, Apxw.FontUi, box.left + 196, y, a, RGB(60, 60, 60));
        FontDraw(s, Apxw.FontUiBold, box.left + 274, y, b, RGB(30, 30, 30));
    }
}

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    PgPaintMenuBar(w, s, c, Menus, MENUS);
    RECT t = Table(c);
    PgPaintTable(s, t, RGB(26, 104, 74), RGB(12, 66, 44));
    PaintOthers(s, c);
    /* the trick */
    for (int k = 0; k < 4; k++) {
        int p = (Leader + k) % 4;
        if (Trick[p] < 0) continue;
        LONG x, y;
        TrickPos(c, p, &x, &y);
        GdiRoundRect(s, MakeRect(x + 3, y + 4, CW, CH), 5, ARGB(50, 0, 0, 0), ARGB(50, 0, 0, 0));
        ShDrawCard(s, x, y, Trick[p], TRUE);
        if (Phase == PH_TRICK && p == TrickWinner()) GdiRoundFrame(s, MakeRect(x - 2, y - 2, CW + 4, CH + 4), 7, RGB(255, 210, 60));
    }
    /* your hand: the cards you can't play now are dimmed */
    BOOLEAN yourTurn = Phase == PH_PLAY && Turn == 0;
    for (int i = 0; i < HandN[0]; i++) {
        RECT r = YourCard(c, i);
        ShDrawCard(s, r.left, r.top, Hand[0][i], TRUE);
        RECT full = MakeRect(r.left, r.top, i == HandN[0] - 1 ? CW : STEP, CH);
        if (yourTurn && !Legal(0, Hand[0][i])) GdiFillRect(s, full, ARGB(70, 0, 0, 0));
        else if ((yourTurn || Phase == PH_PASS) && w->Hot == EL_CARD + i) GdiFillRect(s, full, ARGB(40, 255, 255, 200));
    }
    CHAR b[32];
    _snprintf(b, sizeof(b), "You  %d", Score[0]);
    PgLabel(s, HandX(c) + CW + (HandN[0] - 1) * STEP + 60, HandY(c) + CH - 30, b, yourTurn);
    if (Phase == PH_PASS) {
        int n = 0;
        for (int i = 0; i < 13; i++) n += Picked[i];
        static PCSTR const lbl[] = { "", "Pass Left", "Pass Across", "Pass Right" };
        if (n == 3) ShDrawButton(s, PassButton(c), lbl[PassDir()], w->Hot == EL_PASS, w->Pressed == EL_PASS);
        else ShDrawFlatButton(s, PassButton(c), lbl[PassDir()], FALSE, FALSE, FALSE);
    }
    if (Phase == PH_HANDOVER || Phase == PH_GAMEOVER) PaintScores(s, c);
    CHAR left[64];
    _snprintf(left, sizeof(left), "Hand %d     Points this hand: %d", Round + 1, Points[0]);
    PgPaintStatus(s, c, left, Message, RGB(40, 60, 90));
}

/* ------------------------------------------------------------ input and the clock */
static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    int m = PgMenuHit(c, Menus, MENUS, x, y);
    if (m) return m;
    if (Phase == PH_PASS) { RECT p = PassButton(c); if (PtInRect(&p, x, y)) return EL_PASS; }
    for (int i = HandN[0] - 1; i >= 0; i--) { RECT r = YourCard(c, i); r.right = r.left + (i == HandN[0] - 1 ? CW : STEP); if (PtInRect(&r, x, y)) return EL_CARD + i; }
    RECT t = Table(c);
    return PtInRect(&t, x, y) ? EL_TABLE : 0;
}

static VOID Command(int Cmd);
static VOID ShowMenu(PSHWINDOW w, int i)
{
    static SH_MENU_ITEM m[16], backs[8];
    ULONG n = 0;
    if (i == 0) {
        m[n++] = (SH_MENU_ITEM){ "New Game\tF2", CMD_NEW };
        m[n++] = (SH_MENU_ITEM){ "Score...\tF4", CMD_SCORE };
        m[n++] = (SH_MENU_ITEM){ NULL, 0 };
        m[n++] = (SH_MENU_ITEM){ "Exit", CMD_EXIT };
    } else if (i == 1) {
        m[n++] = (SH_MENU_ITEM){ "Slow play", CMD_SLOW + 0, FALSE, Speed == 0, .Radio = TRUE };
        m[n++] = (SH_MENU_ITEM){ "Normal play", CMD_SLOW + 1, FALSE, Speed == 1, .Radio = TRUE };
        m[n++] = (SH_MENU_ITEM){ "Fast play", CMD_SLOW + 2, FALSE, Speed == 2, .Radio = TRUE };
        m[n++] = (SH_MENU_ITEM){ NULL, 0 };
        ULONG nb = PgCardBackItems(backs, CMD_BACK);
        m[n++] = (SH_MENU_ITEM){ "Card back", 0, .Sub = backs, .SubCount = nb };
    } else {
        m[n++] = (SH_MENU_ITEM){ "How to Play\tF1", CMD_HOWTO };
        m[n++] = (SH_MENU_ITEM){ "About Hearts", CMD_ABOUT };
    }
    PgShowMenu(w, Menus, i, m, n);
}

static VOID Command(int Cmd)
{
    switch (Cmd) {
    case CMD_NEW: NewGame(); break;
    case CMD_SCORE: {
        CHAR b[200];
        _snprintf(b, sizeof(b), "You: %d\nWillow: %d\nNico: %d\nEzra: %d\n\nThe game ends when someone reaches 100; the lowest score wins.",
                  Score[0], Score[1], Score[2], Score[3]);
        PgMessage(&Win, "Hearts Score", b);
        break;
    }
    case CMD_EXIT: ShCloseWindow(&Win); return;
    case CMD_HOWTO:
        PgMessage(&Win, "How to Play Hearts",
                  "Try not to take hearts (a point each) or the queen of spades (13 points).\n\n"
                  "Each hand begins with passing three cards: click three, then the Pass button. Every fourth hand there's no pass.\n\n"
                  "The 2 of clubs leads the first trick. Follow the suit led if you can (the cards you can't play are dimmed); "
                  "otherwise play anything. The highest card of the suit led takes the trick and leads the next. Hearts can't be led "
                  "until one has been played.\n\n"
                  "Take every heart and the queen - shoot the moon - and everyone else gets 26 points instead. "
                  "At 100 the game ends, and the lowest score wins.");
        break;
    case CMD_ABOUT: PgMessage(&Win, "About Hearts", "Hearts\nApex Plus for ApexOS\n\nWith Willow, Nico and Ezra, who are happy to play any time."); break;
    default:
        if (Cmd >= CMD_SLOW && Cmd < CMD_SLOW + 3) Speed = Cmd - CMD_SLOW;
        else PgCardBackCommand(Cmd, CMD_BACK);
        break;
    }
    ShInvalidateWindow(&Win);
}

static VOID MenuCommand(PSHWINDOW w, int Cmd) { UNREFERENCED_PARAMETER(w); Command(Cmd); }

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl);
    if (id >= PG_MENU && id < PG_MENU + MENUS) { ShowMenu(w, id - PG_MENU); return; }
    if (Phase == PH_HANDOVER) {
        Round++;
        StartHand();
        if (Phase == PH_PLAY) BeginPlay();
    } else if (Phase == PH_PASS) {
        if (id == EL_PASS) DoPass();
        else if (id >= EL_CARD && id < EL_CARD + 13) {
            int i = id - EL_CARD, n = 0;
            for (int k = 0; k < 13; k++) n += Picked[k];
            if (Picked[i]) Picked[i] = FALSE;
            else if (n < 3) Picked[i] = TRUE;
        }
    } else if (Phase == PH_PLAY && Turn == 0 && id >= EL_CARD && id < EL_CARD + 13) {
        int i = id - EL_CARD;
        if (Legal(0, Hand[0][i])) PlayCard(0, i);
        else {
            ShPlaySound(SND_DING);
            if (Tricks == 0 && TrickN == 0) strcpy(Message, "The 2 of clubs has to lead the first trick.");
            else if (TrickN == 0) strcpy(Message, "Hearts can't be led until one has been played.");
            else if (Has(0, CardSuit(Trick[Leader]))) strcpy(Message, "You have to follow the suit that was led.");
            else strcpy(Message, "No points on the first trick if you can help it.");
        }
    }
    ShInvalidateWindow(w);
}

static VOID Tick(PSHWINDOW w)
{
    if (!w->Open || w->Minimized) return;
    if (Phase != PH_PLAY && Phase != PH_TRICK) return;
    if (Phase == PH_PLAY && Turn == 0) return;
    ULONGLONG now = KeQueryTickCount();
    if (now < NextAt) { ShWantFrames(); return; }
    if (Phase == PH_TRICK) EndTrick();
    else PlayCard(Turn, ChooseCard(Turn));
    ShInvalidateWindow(w);
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    UNREFERENCED_PARAMETER(w);
    if (k->Up) return;
    if (k->Code == 0x3C && !k->E0) Command(CMD_NEW);
    else if (k->Code == 0x3E && !k->E0) Command(CMD_SCORE);
    else if (k->Code == 0x3B && !k->E0) Command(CMD_HOWTO);
}

NTSTATUS ProgramMain(PAPEX_PROGRAM_ARGS Args)
{
    if (Args->FirstRun) {
        Win.Title = "Hearts";
        Win.Icon = PgIcon(Args, L"HEARTS16.AIM");
        if (!Win.Icon) Win.Icon = ShIcons.Cards16;
        RECT wa = ShWorkArea();
        LONG ww = MIN(860, wa.right - wa.left - 20), wh = MIN(680, wa.bottom - wa.top - 20);
        Win.Rect = MakeRect(wa.left + (wa.right - wa.left - ww) / 2, wa.top + MAX(10, (wa.bottom - wa.top - wh) / 2), ww, wh);
        Win.MinW = 720;
        Win.MinH = 560;
        Win.Paint = Paint;
        Win.NoDarkFilter = TRUE;
        Win.HitTest = HitTest;
        Win.Click = Click;
        Win.Key = Key;
        Win.Tick = Tick;
        Win.MenuCommand = MenuCommand;
        ShRegisterWindow(&Win);
    }
    if (!Win.Open) NewGame();
    ShOpenWindow(&Win);
    ShBringToFront(&Win);
    return STATUS_SUCCESS;
}
