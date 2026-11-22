/*
 * war.c - War, the card game everyone learns first (Apex Plus).
 *
 * The deck is split between you and the computer. Each turn you both turn
 * over your top card and the higher one (aces high) takes both. A tie is a
 * war: three cards each go down face down and a fourth face up, and the
 * higher of those takes the lot. Whoever ends up with every card wins.
 * Click your deck (or press Space) to play a turn; Auto Play plays on by
 * itself until the game is decided.
 */
#include "pg.h"

static SHWINDOW Win;
static PCSTR const Menus[] = { "Game", "Options", "Help" };
#define MENUS 3

/* each deck is a queue: Cards[Head..Head+N) wrapping round */
typedef struct { UCHAR Cards[52]; int Head, N; } DECK;
static DECK Deck[2];                        /* 0 = you, 1 = the computer */
static UCHAR Pot[2][52];                    /* what's on the table this turn, each side's in order */
static BOOLEAN PotUp[2][52];
static int PotN[2];
static int Winner = -1;                     /* of this turn, once it's settled: shown until the next */
static int GameOver = -1;                   /* who won the game */
static int Wars, Turns, LongestWar;
static BOOLEAN AutoPlay, Fast;
static ULONGLONG NextAuto;
static CHAR Message[96];

enum { EL_YOURDECK = 20, EL_TABLE };
enum { CMD_NEW = 1, CMD_TURN, CMD_AUTO, CMD_EXIT, CMD_FAST, CMD_HOWTO, CMD_ABOUT, CMD_BACK = 50 };

static int Take(DECK *d) { int c = d->Cards[d->Head]; d->Head = (d->Head + 1) % 52; d->N--; return c; }
static VOID Give(DECK *d, int c) { d->Cards[(d->Head + d->N) % 52] = (UCHAR)c; d->N++; }

static VOID NewGame(VOID)
{
    UCHAR all[52];
    for (int i = 0; i < 52; i++) all[i] = (UCHAR)i;
    PgSeed(0x3A12);
    PgShuffle(all, 52);
    memset(Deck, 0, sizeof(Deck));
    for (int i = 0; i < 52; i++) Give(&Deck[i & 1], all[i]);
    PotN[0] = PotN[1] = 0;
    Winner = GameOver = -1;
    Wars = Turns = LongestWar = 0;
    AutoPlay = FALSE;
    strcpy(Message, "Click your deck to turn over a card.");
}

/* the winner takes the pot, shuffled a little so a game can't go round for ever */
static VOID Collect(int w)
{
    UCHAR won[104];
    int n = 0;
    for (int p = 0; p < 2; p++) for (int i = 0; i < PotN[p]; i++) won[n++] = Pot[p][i];
    if (PgRand() & 1) for (int i = 0; i < n / 2; i++) { UCHAR t = won[i]; won[i] = won[n - 1 - i]; won[n - 1 - i] = t; }
    for (int i = 0; i < n; i++) Give(&Deck[w], won[i]);
}

static VOID PlayTurn(VOID)
{
    if (GameOver >= 0) return;
    PotN[0] = PotN[1] = 0;
    Winner = -1;
    Turns++;
    int wars = 0;
    for (;;) {
        /* each turns over a card (a player who has run out uses their last card already down) */
        for (int p = 0; p < 2; p++)
            if (Deck[p].N) { Pot[p][PotN[p]] = (UCHAR)Take(&Deck[p]); PotUp[p][PotN[p]++] = TRUE; }
        int a = CardHigh(Pot[0][PotN[0] - 1]), b = CardHigh(Pot[1][PotN[1] - 1]);
        if (a != b) { Winner = a > b ? 0 : 1; break; }
        if (!Deck[0].N || !Deck[1].N) { Winner = Deck[0].N ? 0 : 1; break; }   /* a war someone can't fight */
        wars++;
        Wars++;
        /* war: three face down (fewer if that's all they have; keep one to turn over) */
        for (int p = 0; p < 2; p++)
            for (int k = 0; k < 3 && Deck[p].N > 1; k++) { Pot[p][PotN[p]] = (UCHAR)Take(&Deck[p]); PotUp[p][PotN[p]++] = FALSE; }
    }
    if (wars > LongestWar) LongestWar = wars;
    static PCSTR const names[] = { "A", "2", "3", "4", "5", "6", "7", "8", "9", "10", "J", "Q", "K" };
    int total = PotN[0] + PotN[1];
    if (wars) _snprintf(Message, sizeof(Message), "%s! %s take%s all %d cards.", wars > 1 ? "Double war" : "War", Winner ? "The computer" : "You", Winner ? "s" : "", total);
    else _snprintf(Message, sizeof(Message), "%s %s %s: %s take%s them.", names[CardRank(Pot[0][PotN[0] - 1])], Winner ? "loses to" : "beats",
                   names[CardRank(Pot[1][PotN[1] - 1])], Winner ? "the computer" : "you", Winner ? "s" : "");
    Collect(Winner);
    if (!Deck[0].N || !Deck[1].N) {
        GameOver = Deck[0].N ? 0 : 1;
        AutoPlay = FALSE;
        _snprintf(Message, sizeof(Message), GameOver ? "The computer has all the cards. Press F2 to play again." : "You have all 52 cards - you win!");
        ShPlaySound(GameOver ? SND_EXCLAIM : SND_NOTIFY);
    }
    ShInvalidateWindow(&Win);
}

/* ------------------------------------------------------------ painting */
static RECT YourDeck(RECT t) { return MakeRect(t.left + 40, t.bottom - CH - 40, CW, CH); }
static RECT TheirDeck(RECT t) { return MakeRect(t.left + 40, t.top + 40, CW, CH); }
static LONG PotX(RECT t) { return t.left + 40 + CW + 70; }

static VOID PaintDeck(PSURFACE s, RECT r, int N, BOOLEAN Hot)
{
    if (!N) { ShDrawCardSpace(s, r.left, r.top, FALSE); return; }
    for (int k = MIN(N - 1, 6) / 2; k >= 0; k--) ShDrawCard(s, r.left + k * 2, r.top - k * 2, 0, FALSE);   /* a little thickness */
    if (Hot) GdiRoundFrame(s, InflateRectR(r, 2), 7, RGB(255, 220, 90));
}

static VOID PaintPot(PSURFACE s, RECT t, int p, LONG y)
{
    LONG x = PotX(t), lastX = x;
    for (int i = 0; i < PotN[p]; i++) {
        BOOLEAN last = i == PotN[p] - 1;
        ShDrawCard(s, x, y, Pot[p][i], PotUp[p][i]);
        lastX = x;
        x += PotUp[p][i] && !last ? CW + 8 : 16;
    }
    if (PotN[p] && Winner == p) {
        GdiRoundFrame(s, MakeRect(lastX - 2, y - 2, CW + 4, CH + 4), 7, RGB(255, 210, 60));
        GdiRoundFrame(s, MakeRect(lastX - 3, y - 3, CW + 6, CH + 6), 8, RGB(255, 210, 60));
    }
}

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    PgPaintMenuBar(w, s, c, Menus, MENUS);
    RECT t = PgTable(c);
    PgPaintTable(s, t, RGB(28, 112, 62), RGB(10, 70, 38));
    CHAR b[64];
    RECT td = TheirDeck(t), yd = YourDeck(t);
    PaintDeck(s, td, Deck[1].N, FALSE);
    PaintDeck(s, yd, Deck[0].N, w->Hot == EL_YOURDECK && GameOver < 0);
    _snprintf(b, sizeof(b), "Computer: %d", Deck[1].N);
    PgLabel(s, td.left + CW / 2, td.bottom + 8, b, FALSE);
    _snprintf(b, sizeof(b), "You: %d", Deck[0].N);
    PgLabel(s, yd.left + CW / 2, yd.top - 34, b, FALSE);
    PaintPot(s, t, 1, td.top);
    PaintPot(s, t, 0, yd.top);
    /* the score of the game so far, as a bar: your share of the deck */
    RECT bar = MakeRect(PotX(t), (td.bottom + yd.top) / 2 - 5, t.right - 40 - PotX(t), 10);
    if (bar.right > bar.left + 40) {
        GdiRoundRect(s, bar, 5, ARGB(90, 0, 0, 0), ARGB(90, 0, 0, 0));
        LONG fw = (bar.right - bar.left) * Deck[0].N / 52;
        if (fw > 4) GdiRoundRect(s, MakeRect(bar.left, bar.top, fw, 10), 5, RGB(255, 226, 120), RGB(230, 180, 50));
    }
    if (GameOver >= 0) PgLabel(s, (t.left + t.right) / 2, bar.top - 40, GameOver ? "The computer wins" : "You win!", TRUE);
    CHAR left[96];
    _snprintf(left, sizeof(left), "Turns: %d     Wars: %d%s", Turns, Wars, AutoPlay ? "     Auto Play" : "");
    PgPaintStatus(s, c, left, Message, RGB(40, 60, 90));
}

/* ------------------------------------------------------------ input */
static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    int m = PgMenuHit(c, Menus, MENUS, x, y);
    if (m) return m;
    RECT t = PgTable(c), yd = YourDeck(t);
    if (PtInRect(&yd, x, y)) return EL_YOURDECK;
    return PtInRect(&t, x, y) ? EL_TABLE : 0;
}

static VOID Command(int Cmd);
static VOID ShowMenu(PSHWINDOW w, int i)
{
    static SH_MENU_ITEM m[16], backs[8];
    ULONG n = 0;
    if (i == 0) {
        m[n++] = (SH_MENU_ITEM){ "New Game\tF2", CMD_NEW };
        m[n++] = (SH_MENU_ITEM){ "Play a Turn\tSpace", CMD_TURN, GameOver >= 0 };
        m[n++] = (SH_MENU_ITEM){ AutoPlay ? "Stop Auto Play\tA" : "Auto Play\tA", CMD_AUTO, GameOver >= 0 };
        m[n++] = (SH_MENU_ITEM){ NULL, 0 };
        m[n++] = (SH_MENU_ITEM){ "Exit", CMD_EXIT };
    } else if (i == 1) {
        m[n++] = (SH_MENU_ITEM){ "Fast Auto Play", CMD_FAST, FALSE, Fast };
        m[n++] = (SH_MENU_ITEM){ NULL, 0 };
        ULONG nb = PgCardBackItems(backs, CMD_BACK);
        m[n++] = (SH_MENU_ITEM){ "Card back", 0, .Sub = backs, .SubCount = nb };
    } else {
        m[n++] = (SH_MENU_ITEM){ "How to Play\tF1", CMD_HOWTO };
        m[n++] = (SH_MENU_ITEM){ "About War", CMD_ABOUT };
    }
    PgShowMenu(w, Menus, i, m, n);
}

static VOID Command(int Cmd)
{
    switch (Cmd) {
    case CMD_NEW: NewGame(); break;
    case CMD_TURN: PlayTurn(); break;
    case CMD_AUTO: if (GameOver < 0) { AutoPlay = !AutoPlay; NextAuto = 0; } break;
    case CMD_FAST: Fast = !Fast; break;
    case CMD_EXIT: ShCloseWindow(&Win); return;
    case CMD_HOWTO:
        PgMessage(&Win, "How to Play War",
                  "You and the computer each have half the deck. Click your deck (or press Space): you both turn over your top card, "
                  "and the higher card takes both. Aces are high.\n\n"
                  "When the cards tie, it's war: each of you puts three cards face down and one face up, and the higher of the new "
                  "cards takes everything on the table. Ties again mean another war.\n\n"
                  "The game ends when one of you has all 52 cards. Auto Play (A) plays the turns for you.");
        break;
    case CMD_ABOUT:
        PgMessage(&Win, "About War", "War\nApex Plus for ApexOS\n\nThe oldest card game there is, against the computer.");
        break;
    default: PgCardBackCommand(Cmd, CMD_BACK); break;
    }
    ShInvalidateWindow(&Win);
}

static VOID MenuCommand(PSHWINDOW w, int Cmd) { UNREFERENCED_PARAMETER(w); Command(Cmd); }

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl);
    if (id >= PG_MENU && id < PG_MENU + MENUS) { ShowMenu(w, id - PG_MENU); return; }
    if (id == EL_YOURDECK) { AutoPlay = FALSE; PlayTurn(); }
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    UNREFERENCED_PARAMETER(w);
    if (k->Up) return;
    if (k->Code == 0x3C && !k->E0) Command(CMD_NEW);
    else if (k->Code == 0x3B && !k->E0) Command(CMD_HOWTO);
    else if (k->Code == 0x39 || k->Ch == '\n') { AutoPlay = FALSE; PlayTurn(); }
    else if (k->Ch == 'a' || k->Ch == 'A') Command(CMD_AUTO);
}

static VOID Tick(PSHWINDOW w)
{
    if (!AutoPlay || !w->Open || w->Minimized) return;
    ULONGLONG now = KeQueryTickCount();
    if (now < NextAuto) { ShWantFrames(); return; }
    NextAuto = now + (Fast ? 60 : 450);
    PlayTurn();
    ShWantFrames();
}

NTSTATUS ProgramMain(PAPEX_PROGRAM_ARGS Args)
{
    if (Args->FirstRun) {
        Win.Title = "War";
        Win.Icon = PgIcon(Args, L"WAR16.AIM");
        if (!Win.Icon) Win.Icon = ShIcons.Cards16;
        RECT wa = ShWorkArea();
        LONG ww = 700, wh = 520;
        Win.Rect = MakeRect(wa.left + (wa.right - wa.left - ww) / 2, wa.top + MAX(10, (wa.bottom - wa.top - wh) / 2), ww, wh);
        Win.MinW = 560;
        Win.MinH = 480;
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
