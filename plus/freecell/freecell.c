/*
 * freecell.c - FreeCell (Apex Plus).
 *
 * All 52 cards are dealt face up into eight columns. Build the four
 * foundations up by suit from Ace to King, using the four free cells to hold
 * one card each. In the columns, build down in alternating colours; any card
 * (or, room allowing, a run of cards) can go into an empty column.
 *
 * Games are numbered 1 to 32000 and dealt with the same shuffle the familiar
 * FreeCell uses, so game 11982 is the famous one with no answer. Drag cards,
 * or double-click one to send it home or to a free cell. Cards that can't be
 * needed any more go home by themselves.
 */
#include "pg.h"

static SHWINDOW Win;
static PCSTR const Menus[] = { "Game", "Options", "Help" };
#define MENUS 3
#define GAP   10
#define MAXCOL 24

typedef struct {
    UCHAR Col[8][MAXCOL], ColN[8];
    SHORT Free[4];                          /* -1: empty */
    UCHAR FoundN[4];                        /* per suit: how many are home (the top is rank FoundN-1) */
} STATE;
static STATE G, Undo[200];
static ULONG UndoN, Moves;
static ULONG GameNo;
static BOOLEAN Won, Lost, AutoHome = TRUE;
static ULONG Wins, Played, Streak;
static CHAR Message[96];

/* dragging */
static BOOLEAN Dragging, DragMoved;
static int DragFrom, DragIndex, DragCount;      /* DragFrom: 0..7 a column, 10+f a free cell */
static UCHAR DragCards[MAXCOL];
static LONG DragX, DragY, GrabDX, GrabDY;

enum { EL_FREE = 20, EL_FOUND = 30, EL_COL = 100, EL_TABLE = 400 };
enum { CMD_NEW = 1, CMD_SELECT, CMD_RESTART, CMD_UNDO, CMD_EXIT, CMD_AUTO, CMD_STATS, CMD_HOWTO, CMD_ABOUT };

/* ------------------------------------------------------------ dealing */
static VOID Deal(ULONG Number)
{
    /* the classic FreeCell shuffle: game N is the same deal everywhere */
    ULONG seed = Number;
    UCHAR deck[52];
    for (int i = 0; i < 52; i++) deck[i] = (UCHAR)i;           /* i: rank * 4 + suit (clubs, diamonds, hearts, spades) */
    memset(&G, 0, sizeof(G));
    for (int f = 0; f < 4; f++) G.Free[f] = -1;
    int left = 52;
    for (int k = 0; k < 52; k++) {
        seed = (seed * 214013 + 2531011) & 0x7FFFFFFF;
        int j = (int)((seed >> 16) % (ULONG)left);
        int c = deck[j];
        deck[j] = deck[left - 1];
        left--;
        int card = (c % 4) * 13 + c / 4;
        int col = k % 8;
        G.Col[col][G.ColN[col]++] = (UCHAR)card;
    }
    GameNo = Number;
    UndoN = Moves = 0;
    Won = Lost = FALSE;
    Dragging = FALSE;
    _snprintf(Message, sizeof(Message), "Game #%u", Number);
    static CHAR title[48];
    _snprintf(title, sizeof(title), "FreeCell Game #%u", Number);
    Win.Title = title;
}

static VOID NewGame(VOID)
{
    if (Moves && !Won) { Played++; Streak = 0; }
    PgSeed(0xF4EE);
    Deal(1 + (PgRand() * 32768u + PgRand()) % 32000);
}

/* ------------------------------------------------------------ the rules */
static int FreeCells(VOID) { int n = 0; for (int f = 0; f < 4; f++) if (G.Free[f] < 0) n++; return n; }
static int EmptyCols(VOID) { int n = 0; for (int c = 0; c < 8; c++) if (!G.ColN[c]) n++; return n; }
static BOOLEAN Stacks(int Upper, int Lower) { return CardRank(Lower) == CardRank(Upper) - 1 && CardRed(Lower) != CardRed(Upper); }
static BOOLEAN CanFound(int c) { return G.FoundN[CardSuit(c)] == CardRank(c); }

/* how many cards may move at once onto a column (an empty one: one fewer empty column helps) */
static int MaxRun(BOOLEAN ToEmpty)
{
    int e = EmptyCols() - (ToEmpty ? 1 : 0);
    int n = FreeCells() + 1;
    while (e-- > 0) n *= 2;
    return n;
}

/* the run at the bottom of a column that moves together */
static int RunStart(int col)
{
    int k = G.ColN[col] - 1;
    while (k > 0 && Stacks(G.Col[col][k - 1], G.Col[col][k])) k--;
    return k;
}

static VOID Save(VOID) { if (UndoN == ARRAYSIZE(Undo)) { memmove(Undo, Undo + 1, sizeof(Undo) - sizeof(STATE)); UndoN--; } Undo[UndoN++] = G; }

static VOID CheckWin(VOID)
{
    for (int s = 0; s < 4; s++) if (G.FoundN[s] < 13) return;
    Won = TRUE;
    Wins++; Played++; Streak++;
    _snprintf(Message, sizeof(Message), "You won game #%u in %u moves!", GameNo, Moves);
    ShPlaySound(SND_NOTIFY);
}

/* cards nobody can want any more go home: a card goes when both cards of the other colour one
   rank lower are home (so it can't be needed to hold them) */
static VOID AutoPlay(VOID)
{
    if (!AutoHome) return;
    BOOLEAN moved;
    do {
        moved = FALSE;
        for (int src = 0; src < 12 && !moved; src++) {
            int c;
            if (src < 8) { if (!G.ColN[src]) continue; c = G.Col[src][G.ColN[src] - 1]; }
            else { if (G.Free[src - 8] < 0) continue; c = G.Free[src - 8]; }
            if (!CanFound(c)) continue;
            int r = CardRank(c);
            BOOLEAN safe = r <= 1;
            if (!safe) {
                int o1 = CardRed(c) ? 0 : 1, o2 = CardRed(c) ? 3 : 2;      /* the other colour's suits */
                safe = G.FoundN[o1] >= r && G.FoundN[o2] >= r;
            }
            if (!safe) continue;
            if (src < 8) G.ColN[src]--; else G.Free[src - 8] = -1;
            G.FoundN[CardSuit(c)]++;
            moved = TRUE;
        }
    } while (moved);
    CheckWin();
}

/* any legal move left? (if not, the game is lost) */
static BOOLEAN AnyMove(VOID)
{
    if (FreeCells()) return TRUE;
    for (int c = 0; c < 8; c++) if (!G.ColN[c]) return TRUE;
    for (int src = 0; src < 12; src++) {
        int card;
        if (src < 8) card = G.Col[src][G.ColN[src] - 1]; else card = G.Free[src - 8];
        if (CanFound(card)) return TRUE;
        for (int d = 0; d < 8; d++) if (d != src && Stacks(G.Col[d][G.ColN[d] - 1], card)) return TRUE;
    }
    return FALSE;
}

static VOID AfterMove(VOID)
{
    Moves++;
    AutoPlay();
    if (!Won && !AnyMove()) { Lost = TRUE; strcpy(Message, "There are no more moves. Undo, or press F2 for a new game."); }
    else if (!Won) _snprintf(Message, sizeof(Message), "Game #%u", GameNo);
}

/* move Count cards from a column (or one from a free cell) to Target: 0..7 a column, 10+f a free cell, 20 home */
static BOOLEAN MoveTo(int From, int Index, int Count, int Target)
{
    if (From >= 8 && (From < 10 || From > 13)) return FALSE;
    int first = From < 8 ? G.Col[From][Index] : G.Free[(From - 10) & 3];
    if (Target == 20) {
        if (Count != 1 || !CanFound(first)) return FALSE;
        Save();
        if (From < 8) G.ColN[From]--; else G.Free[(From - 10) & 3] = -1;
        G.FoundN[CardSuit(first)]++;
        AfterMove();
        return TRUE;
    }
    if (Target >= 10) {
        if (Count != 1 || Target > 13 || G.Free[(Target - 10) & 3] >= 0 || From == Target) return FALSE;
        Save();
        if (From < 8) G.ColN[From]--; else G.Free[(From - 10) & 3] = -1;
        G.Free[(Target - 10) & 3] = (SHORT)first;
        AfterMove();
        return TRUE;
    }
    if (Target == From) return FALSE;
    BOOLEAN empty = G.ColN[Target] == 0;
    if (!empty && !Stacks(G.Col[Target][G.ColN[Target] - 1], first)) return FALSE;
    if (Count > MaxRun(empty)) {
        _snprintf(Message, sizeof(Message), "That needs room to move %d cards; there's room for %d.", Count, MaxRun(empty));
        return FALSE;
    }
    if (G.ColN[Target] + Count > MAXCOL) return FALSE;
    Save();
    for (int k = 0; k < Count; k++) G.Col[Target][G.ColN[Target]++] = From < 8 ? G.Col[From][Index + k] : (UCHAR)first;
    if (From < 8) G.ColN[From] = (UCHAR)Index; else G.Free[(From - 10) & 3] = -1;
    AfterMove();
    return TRUE;
}

/* ------------------------------------------------------------ layout */
static LONG ColX(RECT c, int i) { LONG w = 8 * CW + 7 * GAP; return (c.left + c.right - w) / 2 + i * (CW + GAP); }
static LONG TopY(RECT c) { return c.top + PG_BAR_H + 12; }
static LONG ColY(RECT c) { return TopY(c) + CH + 22; }
static RECT FreeRect(RECT c, int f) { return MakeRect(ColX(c, f), TopY(c), CW, CH); }
static RECT FoundRect(RECT c, int f) { return MakeRect(ColX(c, 4 + f), TopY(c), CW, CH); }
static LONG Step(RECT c, int col)
{
    LONG room = c.bottom - PG_STATUS_H - 8 - ColY(c) - CH;
    int n = G.ColN[col];
    if (n <= 1) return 24;
    return MAX(8, MIN(24, room / (n - 1)));
}
static RECT CardAt(RECT c, int col, int k) { return MakeRect(ColX(c, col), ColY(c) + k * Step(c, col), CW, CH); }

/* ------------------------------------------------------------ painting */
static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    PgPaintMenuBar(w, s, c, Menus, MENUS);
    RECT t = PgTable(c);
    PgPaintTable(s, t, RGB(24, 116, 66), RGB(10, 76, 40));
    for (int f = 0; f < 4; f++) {
        RECT r = FreeRect(c, f);
        BOOLEAN dragged = Dragging && DragMoved && DragFrom == 10 + f;
        if (G.Free[f] >= 0 && !dragged) ShDrawCard(s, r.left, r.top, G.Free[f], TRUE);
        else { GdiFillRect(s, r, ARGB(50, 0, 0, 0)); GdiRoundFrame(s, r, 2, ARGB(140, 0, 30, 10)); }
    }
    for (int f = 0; f < 4; f++) {
        RECT r = FoundRect(c, f);
        if (G.FoundN[f]) ShDrawCard(s, r.left, r.top, f * 13 + G.FoundN[f] - 1, TRUE);
        else ShDrawCardSpace(s, r.left, r.top, TRUE);
    }
    for (int col = 0; col < 8; col++) {
        int n = G.ColN[col];
        if (Dragging && DragMoved && DragFrom == col) n = DragIndex;
        if (!G.ColN[col]) { RECT r = MakeRect(ColX(c, col), ColY(c), CW, CH); GdiRoundFrame(s, r, 5, ARGB(90, 255, 255, 255)); }
        for (int k = 0; k < n; k++) { RECT r = CardAt(c, col, k); ShDrawCard(s, r.left, r.top, G.Col[col][k], TRUE); }
    }
    if (Dragging && DragMoved)
        for (int k = 0; k < DragCount; k++) {
            GdiRoundRect(s, MakeRect(DragX - GrabDX + 4, DragY - GrabDY + k * 24 + 5, CW, CH), 5, ARGB(50, 0, 0, 0), ARGB(50, 0, 0, 0));
            ShDrawCard(s, DragX - GrabDX, DragY - GrabDY + k * 24, DragCards[k], TRUE);
        }
    if (Won) PgLabel(s, (t.left + t.right) / 2, (t.top + t.bottom) / 2, "You won! Press F2 to play another.", TRUE);
    CHAR left[96];
    int home = G.FoundN[0] + G.FoundN[1] + G.FoundN[2] + G.FoundN[3];
    _snprintf(left, sizeof(left), "Cards left: %d     Moves: %u     Free cells: %d", 52 - home, Moves, FreeCells());
    PgPaintStatus(s, c, left, Message, Lost ? RGB(170, 60, 30) : RGB(40, 60, 90));
}

/* ------------------------------------------------------------ input */
static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    int m = PgMenuHit(c, Menus, MENUS, x, y);
    if (m) return m;
    RECT r;
    for (int f = 0; f < 4; f++) { r = FreeRect(c, f); if (PtInRect(&r, x, y)) return EL_FREE + f; }
    for (int f = 0; f < 4; f++) { r = FoundRect(c, f); if (PtInRect(&r, x, y)) return EL_FOUND + f; }
    for (int col = 0; col < 8; col++)
        for (int k = G.ColN[col] - 1; k >= 0; k--) { r = CardAt(c, col, k); if (PtInRect(&r, x, y)) return EL_COL + col * 32 + k; }
    return EL_TABLE;
}

static int TargetAt(RECT c, LONG x, LONG y)
{
    LONG cx = x - GrabDX + CW / 2, cy = y - GrabDY + CH / 2;
    for (int f = 0; f < 4; f++) { RECT r = InflateRectR(FreeRect(c, f), GAP / 2); if (PtInRect(&r, cx, cy)) return 10 + f; }
    for (int f = 0; f < 4; f++) { RECT r = InflateRectR(FoundRect(c, f), GAP / 2); if (PtInRect(&r, cx, cy)) return 20; }
    for (int col = 0; col < 8; col++) {
        RECT r = MakeRect(ColX(c, col) - GAP / 2, ColY(c) - 16, CW + GAP, c.bottom - ColY(c) + 16);
        if (PtInRect(&r, cx, cy)) return col;
    }
    return -1;
}

static VOID Drag(PSHWINDOW w, int id, LONG x, LONG y, DRAG_PHASE Phase)
{
    RECT c = ShClientRect(w);
    if (Phase == DRAG_BEGIN) {
        Dragging = FALSE;
        if (Won) return;
        if (id >= EL_FREE && id < EL_FREE + 4 && G.Free[id - EL_FREE] >= 0) {
            DragFrom = 10 + (id - EL_FREE); DragIndex = 0; DragCount = 1; DragCards[0] = (UCHAR)G.Free[id - EL_FREE];
            RECT r = FreeRect(c, id - EL_FREE);
            GrabDX = x - r.left; GrabDY = y - r.top;
        } else if (id >= EL_COL && id < EL_TABLE) {
            int col = (id - EL_COL) / 32, k = (id - EL_COL) % 32;
            if (k < RunStart(col)) return;                     /* only an ordered run moves */
            DragFrom = col; DragIndex = k; DragCount = G.ColN[col] - k;
            memcpy(DragCards, &G.Col[col][k], DragCount);
            RECT r = CardAt(c, col, k);
            GrabDX = x - r.left; GrabDY = y - r.top;
        } else return;
        Dragging = TRUE;
        DragMoved = FALSE;
        DragX = x; DragY = y;
        return;
    }
    if (!Dragging) return;
    if (!DragMoved && (x - DragX) * (x - DragX) + (y - DragY) * (y - DragY) < 16 && Phase != DRAG_END) return;
    if (Phase == DRAG_MOVE) { DragMoved = TRUE; DragX = x; DragY = y; ShInvalidateWindow(w); return; }
    if (DragMoved) {
        int t = TargetAt(c, x, y);
        if (t >= 0) MoveTo(DragFrom, DragIndex, DragCount, t);
    }
    Dragging = DragMoved = FALSE;
    ShInvalidateWindow(w);
}

static VOID Command(int Cmd);
static VOID ShowMenu(PSHWINDOW w, int i)
{
    static SH_MENU_ITEM m[16];
    ULONG n = 0;
    if (i == 0) {
        m[n++] = (SH_MENU_ITEM){ "New Game\tF2", CMD_NEW };
        m[n++] = (SH_MENU_ITEM){ "Select Game...\tF3", CMD_SELECT };
        m[n++] = (SH_MENU_ITEM){ "Restart Game", CMD_RESTART };
        m[n++] = (SH_MENU_ITEM){ "Undo\tCtrl+Z", CMD_UNDO, UndoN == 0 || Won };
        m[n++] = (SH_MENU_ITEM){ NULL, 0 };
        m[n++] = (SH_MENU_ITEM){ "Statistics...\tF4", CMD_STATS };
        m[n++] = (SH_MENU_ITEM){ NULL, 0 };
        m[n++] = (SH_MENU_ITEM){ "Exit", CMD_EXIT };
    } else if (i == 1) {
        m[n++] = (SH_MENU_ITEM){ "Send Cards Home Automatically", CMD_AUTO, FALSE, AutoHome };
    } else {
        m[n++] = (SH_MENU_ITEM){ "How to Play\tF1", CMD_HOWTO };
        m[n++] = (SH_MENU_ITEM){ "About FreeCell", CMD_ABOUT };
    }
    PgShowMenu(w, Menus, i, m, n);
}

static VOID Selected(PVOID Ctx, PCSTR Text, BOOLEAN Checked)
{
    UNREFERENCED_PARAMETER(Ctx); UNREFERENCED_PARAMETER(Checked);
    if (!Text) return;
    ULONG v = 0;
    for (PCSTR p = Text; *p >= '0' && *p <= '9' && v < 100000; p++) v = v * 10 + (ULONG)(*p - '0');
    if (v >= 1 && v <= 32000) { if (Moves && !Won) { Played++; Streak = 0; } Deal(v); }
    else PgMessage(&Win, "FreeCell", "Pick a game number from 1 to 32000.");
    ShInvalidateWindow(&Win);
}

static VOID Command(int Cmd)
{
    switch (Cmd) {
    case CMD_NEW: NewGame(); break;
    case CMD_SELECT: {
        CHAR now[16];
        _snprintf(now, sizeof(now), "%u", GameNo);
        ShInputBox(&Win, "Select Game", "Pick a game number (1 to 32000):", now, "OK", NULL, FALSE, Selected, NULL);
        break;
    }
    case CMD_RESTART: Deal(GameNo); break;
    case CMD_UNDO: if (UndoN && !Won) { G = Undo[--UndoN]; Lost = FALSE; Moves++; _snprintf(Message, sizeof(Message), "Game #%u", GameNo); } break;
    case CMD_AUTO: AutoHome = !AutoHome; if (AutoHome) AutoPlay(); break;
    case CMD_STATS: {
        CHAR b[200];
        _snprintf(b, sizeof(b), "Games played: %u\nGames won: %u (%u%%)\nWinning streak: %u", Played, Wins, Played ? Wins * 100 / Played : 0, Streak);
        PgMessage(&Win, "FreeCell Statistics", b);
        break;
    }
    case CMD_EXIT: ShCloseWindow(&Win); return;
    case CMD_HOWTO:
        PgMessage(&Win, "How to Play FreeCell",
                  "Move every card to the four foundations at the top right, building each suit up from Ace to King.\n\n"
                  "In the eight columns, build down in alternating colours (a red 9 on a black 10). Each free cell at the top left "
                  "holds one card. An empty column takes any card.\n\n"
                  "You can move a run of ordered cards at once when there's room to do it a card at a time: each empty free cell "
                  "and empty column adds to how many can move.\n\n"
                  "Drag cards to move them; double-click a card to send it home or to a free cell. F2 deals a new game, F3 picks one by number.");
        break;
    case CMD_ABOUT: PgMessage(&Win, "About FreeCell", "FreeCell\nApex Plus for ApexOS\n\nAlmost every one of the 32,000 games can be won."); break;
    default: break;
    }
    ShInvalidateWindow(&Win);
}

static VOID MenuCommand(PSHWINDOW w, int Cmd) { UNREFERENCED_PARAMETER(w); Command(Cmd); }

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y);
    if (id >= PG_MENU && id < PG_MENU + MENUS) { ShowMenu(w, id - PG_MENU); return; }
    if (!Dbl || Won) return;
    /* double-click: home if it can go, otherwise into a free cell */
    if (id >= EL_FREE && id < EL_FREE + 4 && G.Free[id - EL_FREE] >= 0) MoveTo(10 + id - EL_FREE, 0, 1, 20);
    else if (id >= EL_COL && id < EL_TABLE) {
        int col = (id - EL_COL) / 32, k = (id - EL_COL) % 32;
        if (k != G.ColN[col] - 1) return;
        if (!MoveTo(col, k, 1, 20))
            for (int f = 0; f < 4; f++) if (G.Free[f] < 0) { MoveTo(col, k, 1, 10 + f); break; }
    }
    ShInvalidateWindow(w);
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    UNREFERENCED_PARAMETER(w);
    if (k->Up) return;
    if (k->Code == 0x3C && !k->E0) Command(CMD_NEW);
    else if (k->Code == 0x3D && !k->E0) Command(CMD_SELECT);
    else if (k->Code == 0x3E && !k->E0) Command(CMD_STATS);
    else if (k->Code == 0x3B && !k->E0) Command(CMD_HOWTO);
    else if (k->Ctrl && k->Code == 0x2C) Command(CMD_UNDO);
}

NTSTATUS ProgramMain(PAPEX_PROGRAM_ARGS Args)
{
    if (Args->FirstRun) {
        Win.Title = "FreeCell";
        Win.Icon = PgIcon(Args, L"FREECE16.AIM");
        if (!Win.Icon) Win.Icon = ShIcons.Cards16;
        RECT wa = ShWorkArea();
        LONG ww = 8 * CW + 7 * GAP + 40 + 2 * FRAME, wh = MIN(640, wa.bottom - wa.top - 20);
        Win.Rect = MakeRect(wa.left + (wa.right - wa.left - ww) / 2, wa.top + MAX(10, (wa.bottom - wa.top - wh) / 2), ww, wh);
        Win.MinW = ww;
        Win.MinH = 460;
        Win.Paint = Paint;
        Win.NoDarkFilter = TRUE;
        Win.HitTest = HitTest;
        Win.Click = Click;
        Win.Drag = Drag;
        Win.Key = Key;
        Win.MenuCommand = MenuCommand;
        ShRegisterWindow(&Win);
    }
    if (!Win.Open) NewGame();
    ShOpenWindow(&Win);
    ShBringToFront(&Win);
    return STATUS_SUCCESS;
}
