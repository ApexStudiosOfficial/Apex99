/*
 * reversi.c - Reversi (Apex Plus).
 *
 * You play black, the computer white, on a green 8 x 8 board. Place a piece
 * so that it closes a line of the other colour between it and one of yours,
 * and that whole line turns over. A player with no move passes; when neither
 * can move the one with more pieces wins.
 *
 * The computer looks ahead (Beginner: one move, choosing a little at random;
 * Intermediate: three; Expert: five, with alpha-beta) and values corners,
 * edges, mobility and, near the end, the count itself.
 */
#include "pg.h"

static SHWINDOW Win;
static PCSTR const Menus[] = { "Game", "Skill", "Help" };
#define MENUS 3

enum { EMPTY, BLACK, WHITE };
typedef struct { UCHAR B[64]; } BOARD;
static BOARD Board, History[64];
static int HistoryN;
static int Turn = BLACK, Skill = 1;
static BOOLEAN ShowMoves = TRUE, Over, ComputerFirst;
static ULONGLONG ComputerAt;                 /* when the computer plays (a short pause, to see it) */
static int LastMove = -1, Hover = -1, HintSq = -1;
static CHAR Message[96];
/* the pieces that just turned: they flip over for a moment */
static UCHAR Flipping[64];
static ULONGLONG FlipStart;

static const signed char Dirs[8][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 }, { 1, 1 }, { 1, -1 }, { -1, 1 }, { -1, -1 } };
static const signed char Weights[64] = {
    100, -20, 10,  5,  5, 10, -20, 100,
    -20, -50, -2, -2, -2, -2, -50, -20,
     10,  -2,  1,  1,  1,  1,  -2,  10,
      5,  -2,  1,  0,  0,  1,  -2,   5,
      5,  -2,  1,  0,  0,  1,  -2,   5,
     10,  -2,  1,  1,  1,  1,  -2,  10,
    -20, -50, -2, -2, -2, -2, -50, -20,
    100, -20, 10,  5,  5, 10, -20, 100,
};

enum { EL_CELL = 100, EL_TABLE = 200 };
enum { CMD_NEW = 1, CMD_UNDO, CMD_HINT, CMD_PASS, CMD_EXIT, CMD_SKILL = 10, CMD_SHOWMOVES = 20, CMD_COMPFIRST, CMD_HOWTO, CMD_ABOUT };

/* ------------------------------------------------------------ the rules */
static int Flips(const BOARD *b, int sq, int who, UCHAR *Out)     /* how many pieces a move turns (and which) */
{
    if (b->B[sq] != EMPTY) return 0;
    int other = 3 - who, n = 0, x0 = sq % 8, y0 = sq / 8;
    for (int d = 0; d < 8; d++) {
        int x = x0 + Dirs[d][0], y = y0 + Dirs[d][1], run = 0;
        while (x >= 0 && x < 8 && y >= 0 && y < 8 && b->B[y * 8 + x] == other) { x += Dirs[d][0]; y += Dirs[d][1]; run++; }
        if (!run || x < 0 || x >= 8 || y < 0 || y >= 8 || b->B[y * 8 + x] != who) continue;
        if (Out) for (int k = 1; k <= run; k++) Out[n + k - 1] = (UCHAR)((y0 + Dirs[d][1] * k) * 8 + x0 + Dirs[d][0] * k);
        n += run;
    }
    return n;
}

static int Moves(const BOARD *b, int who, UCHAR *Out)
{
    int n = 0;
    for (int sq = 0; sq < 64; sq++) if (Flips(b, sq, who, NULL)) { if (Out) Out[n] = (UCHAR)sq; n++; }
    return n;
}

static VOID Apply(BOARD *b, int sq, int who, UCHAR *Turned, int *TurnedN)
{
    UCHAR f[64];
    int n = Flips(b, sq, who, f);
    b->B[sq] = (UCHAR)who;
    for (int i = 0; i < n; i++) b->B[f[i]] = (UCHAR)who;
    if (Turned) { memcpy(Turned, f, n); *TurnedN = n; }
}

static VOID Count(const BOARD *b, int *Black, int *White)
{
    *Black = *White = 0;
    for (int i = 0; i < 64; i++) { if (b->B[i] == BLACK) (*Black)++; else if (b->B[i] == WHITE) (*White)++; }
}

/* ------------------------------------------------------------ the computer */
static int Evaluate(const BOARD *b, int who)
{
    int other = 3 - who, pos = 0, mine = 0, theirs = 0;
    for (int i = 0; i < 64; i++) {
        if (b->B[i] == who) { pos += Weights[i]; mine++; }
        else if (b->B[i] == other) { pos -= Weights[i]; theirs++; }
    }
    if (mine + theirs > 54) return (mine - theirs) * 10 + pos / 4;             /* the end: just count */
    int mob = Moves(b, who, NULL) - Moves(b, other, NULL);
    return pos + mob * 6;
}

static int Search(const BOARD *b, int who, int depth, int alpha, int beta, BOOLEAN passed)
{
    UCHAR mv[32];
    int n = Moves(b, who, mv);
    if (!n) {
        if (passed) { int bl, wh; Count(b, &bl, &wh); int d = who == BLACK ? bl - wh : wh - bl; return d * 1000; }
        return -Search(b, 3 - who, depth, -beta, -alpha, TRUE);
    }
    if (depth == 0) return Evaluate(b, who);
    /* corners first: better cut-offs */
    for (int i = 0; i < n; i++) if (Weights[mv[i]] == 100) { UCHAR t = mv[0]; mv[0] = mv[i]; mv[i] = t; }
    for (int i = 0; i < n; i++) {
        BOARD c = *b;
        Apply(&c, mv[i], who, NULL, NULL);
        int v = -Search(&c, 3 - who, depth - 1, -beta, -alpha, FALSE);
        if (v > alpha) alpha = v;
        if (alpha >= beta) break;
    }
    return alpha;
}

static int BestMove(int who)
{
    UCHAR mv[32];
    int n = Moves(&Board, who, mv);
    if (!n) return -1;
    if (Skill == 0) {                                /* Beginner: the best by position, often not */
        int best = mv[0], bv = -100000;
        for (int i = 0; i < n; i++) {
            int v = Weights[mv[i]] + Flips(&Board, mv[i], who, NULL) * 2 + (int)(PgRand() % 60);
            if (v > bv) { bv = v; best = mv[i]; }
        }
        return best;
    }
    int depth = Skill == 1 ? 3 : 4, best = mv[0], bv = -1000000;
    for (int i = 0; i < n; i++) {
        BOARD c = Board;
        Apply(&c, mv[i], who, NULL, NULL);
        int v = -Search(&c, 3 - who, depth - 1, -1000000, -bv, FALSE) + (int)(PgRand() % 3);
        if (v > bv) { bv = v; best = mv[i]; }
    }
    return best;
}

/* ------------------------------------------------------------ the game */
static VOID CheckEnd(VOID);

static VOID NewGame(VOID)
{
    memset(&Board, 0, sizeof(Board));
    Board.B[27] = Board.B[36] = WHITE;
    Board.B[28] = Board.B[35] = BLACK;
    HistoryN = 0;
    HintSq = -1;
    Over = FALSE;
    LastMove = -1;
    memset(Flipping, 0, sizeof(Flipping));
    PgSeed(0x5EED);
    Turn = ComputerFirst ? WHITE : BLACK;
    strcpy(Message, Turn == BLACK ? "Your move: you're black." : "The computer is thinking...");
    ComputerAt = KeQueryTickCount() + 500;
}

static VOID Play(int sq, int who)
{
    UCHAR turned[64];
    int tn = 0;
    if (who == BLACK && HistoryN < 64) History[HistoryN++] = Board;
    Apply(&Board, sq, who, turned, &tn);
    memset(Flipping, 0, sizeof(Flipping));
    for (int i = 0; i < tn; i++) Flipping[turned[i]] = 1;
    FlipStart = KeQueryTickCount();
    LastMove = sq;
    ShPlaySound(SND_NAVIGATE);
    Turn = 3 - who;
    CheckEnd();
}

static VOID CheckEnd(VOID)
{
    if (Moves(&Board, Turn, NULL)) {
        if (Turn == WHITE) { strcpy(Message, "The computer is thinking..."); ComputerAt = KeQueryTickCount() + 450; }
        else strcpy(Message, "Your move.");
        return;
    }
    if (Moves(&Board, 3 - Turn, NULL)) {            /* a pass */
        if (Turn == BLACK) strcpy(Message, "You have no move, so you pass.");
        else strcpy(Message, "The computer has no move and passes. Your move.");
        Turn = 3 - Turn;
        if (Turn == WHITE) ComputerAt = KeQueryTickCount() + 1200;
        return;
    }
    int bl, wh;
    Count(&Board, &bl, &wh);
    Over = TRUE;
    if (bl > wh) _snprintf(Message, sizeof(Message), "You win, %d to %d!", bl, wh);
    else if (wh > bl) _snprintf(Message, sizeof(Message), "The computer wins, %d to %d.", wh, bl);
    else _snprintf(Message, sizeof(Message), "A draw, %d all.", bl);
    ShPlaySound(bl >= wh ? SND_NOTIFY : SND_EXCLAIM);
}

/* ------------------------------------------------------------ painting */
static LONG Cell(RECT c) { RECT t = PgTable(c); return MAX(32, MIN((t.right - t.left - 200) / 8, (t.bottom - t.top - 36) / 8)); }
static RECT BoardRect(RECT c)
{
    RECT t = PgTable(c);
    LONG cs = Cell(c), side = cs * 8;
    return MakeRect(t.left + 18, t.top + (t.bottom - t.top - side) / 2, side, side);
}
static RECT CellRect(RECT c, int sq) { RECT b = BoardRect(c); LONG cs = Cell(c); return MakeRect(b.left + (sq % 8) * cs, b.top + (sq / 8) * cs, cs, cs); }

static VOID Piece(PSURFACE s, RECT r, int Color, LONG Squash)
{
    LONG cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2, rad = (r.right - r.left) * 2 / 5;
    LONG rx = MAX(2, rad * Squash / 100);
    RECT p = MakeRect(cx - rx, cy - rad, rx * 2, rad * 2);
    GdiRoundRect(s, MakeRect(p.left + 1, p.top + 3, p.right - p.left, p.bottom - p.top), MIN(rx, rad), ARGB(90, 0, 20, 0), ARGB(90, 0, 20, 0));
    if (Color == BLACK) GdiRoundRect(s, p, MIN(rx, rad), RGB(70, 72, 80), RGB(14, 14, 18));
    else GdiRoundRect(s, p, MIN(rx, rad), RGB(255, 255, 252), RGB(208, 208, 200));
    GdiRoundFrame(s, p, MIN(rx, rad), Color == BLACK ? RGB(0, 0, 0) : RGB(150, 150, 140));
    if (rx > 6) GdiSoftGlow(s, cx - rx / 3, cy - rad / 2, rad / 2, ARGB(Color == BLACK ? 70 : 140, 255, 255, 255));
}

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    PgPaintMenuBar(w, s, c, Menus, MENUS);
    RECT t = PgTable(c);
    GdiGradientRect(s, t, RGB(92, 66, 44), RGB(60, 40, 26));                 /* a wooden table */
    RECT b = BoardRect(c);
    LONG cs = Cell(c);
    GdiRoundRect(s, InflateRectR(b, 8), 6, RGB(40, 30, 20), RGB(30, 22, 14));
    GdiGradientRect(s, b, RGB(36, 146, 78), RGB(22, 112, 58));
    for (int i = 0; i <= 8; i++) {
        GdiFillRect(s, MakeRect(b.left + i * cs, b.top, 1, cs * 8), RGB(12, 70, 34));
        GdiFillRect(s, MakeRect(b.left, b.top + i * cs, cs * 8, 1), RGB(12, 70, 34));
    }
    for (int k = 0; k < 4; k++) {                    /* the four dots */
        LONG dx = b.left + (k & 1 ? 6 : 2) * cs, dy = b.top + (k & 2 ? 6 : 2) * cs;
        GdiRoundRect(s, MakeRect(dx - 3, dy - 3, 6, 6), 3, RGB(12, 70, 34), RGB(12, 70, 34));
    }
    UCHAR legal[64] = { 0 };
    if (!Over && Turn == BLACK) { UCHAR mv[32]; int n = Moves(&Board, BLACK, mv); for (int i = 0; i < n; i++) legal[mv[i]] = 1; }
    ULONGLONG now = KeQueryTickCount();
    LONG flipT = (LONG)MIN(now - FlipStart, 300ull);
    for (int sq = 0; sq < 64; sq++) {
        RECT r = CellRect(c, sq);
        if (Board.B[sq]) {
            int col = Board.B[sq];
            LONG squash = 100;
            if (Flipping[sq] && flipT < 300) {                /* turning over: narrow to an edge and back */
                squash = flipT < 150 ? 100 - flipT * 100 / 150 : (flipT - 150) * 100 / 150;
                if (flipT < 150) col = 3 - col;
            }
            Piece(s, r, col, MAX(squash, 8));
            if (sq == LastMove) GdiRoundRect(s, MakeRect((r.left + r.right) / 2 - 3, (r.top + r.bottom) / 2 - 3, 6, 6), 3, RGB(230, 60, 50), RGB(200, 40, 30));
        } else if (legal[sq] && (ShowMoves || sq == Hover)) {
            BOOLEAN hot = sq == Hover;
            LONG rad = hot ? cs * 2 / 5 : cs / 8;
            LONG cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
            GdiRoundRect(s, MakeRect(cx - rad, cy - rad, rad * 2, rad * 2), rad, hot ? ARGB(110, 0, 0, 0) : ARGB(70, 0, 0, 0), hot ? ARGB(110, 0, 0, 0) : ARGB(70, 0, 0, 0));
        }
        if (sq == HintSq && !Board.B[sq]) {
            GdiRoundFrame(s, InflateRectR(r, -3), 4, RGB(255, 210, 60));
            GdiRoundFrame(s, InflateRectR(r, -4), 3, RGB(255, 210, 60));
        }
    }
    /* the score panel */
    int bl, wh;
    Count(&Board, &bl, &wh);
    LONG px = b.right + 30, pw = t.right - px - 16;
    if (pw > 100) {
        CHAR line[48];
        RECT you = MakeRect(px, b.top + 10, pw, 54), cpu = MakeRect(px, b.top + 74, pw, 54);
        for (int k = 0; k < 2; k++) {
            RECT r = k ? cpu : you;
            BOOLEAN turn = !Over && Turn == (k ? WHITE : BLACK);
            GdiRoundRect(s, r, 8, turn ? ARGB(150, 255, 240, 200) : ARGB(60, 0, 0, 0), turn ? ARGB(150, 240, 210, 150) : ARGB(60, 0, 0, 0));
            Piece(s, MakeRect(r.left + 6, r.top + 7, 40, 40), k ? WHITE : BLACK, 100);
            _snprintf(line, sizeof(line), "%s: %d", k ? "Computer" : "You", k ? wh : bl);
            FontDraw(s, Apxw.FontUiBold, r.left + 54, r.top + 32, line, turn ? RGB(60, 40, 0) : RGB(250, 240, 220));
        }
        static PCSTR const skills[] = { "Beginner", "Intermediate", "Expert" };
        _snprintf(line, sizeof(line), "Skill: %s", skills[Skill]);
        FontDraw(s, Apxw.FontUi, px + 4, b.top + 156, line, RGB(236, 220, 196));
    }
    PgPaintStatus(s, c, Message, NULL, 0);
}

/* ------------------------------------------------------------ input */
static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    int m = PgMenuHit(c, Menus, MENUS, x, y);
    if (m) return m;
    RECT b = BoardRect(c);
    if (PtInRect(&b, x, y)) {
        LONG cs = Cell(c);
        return EL_CELL + (int)((y - b.top) / cs) * 8 + (int)((x - b.left) / cs);
    }
    return EL_TABLE;
}

static VOID Command(int Cmd);
static VOID ShowMenu(PSHWINDOW w, int i)
{
    static SH_MENU_ITEM m[16];
    ULONG n = 0;
    if (i == 0) {
        m[n++] = (SH_MENU_ITEM){ "New Game\tF2", CMD_NEW };
        m[n++] = (SH_MENU_ITEM){ "Undo\tCtrl+Z", CMD_UNDO, HistoryN == 0 };
        m[n++] = (SH_MENU_ITEM){ "Hint\tH", CMD_HINT, Over || Turn != BLACK };
        m[n++] = (SH_MENU_ITEM){ NULL, 0 };
        m[n++] = (SH_MENU_ITEM){ "Show Possible Moves", CMD_SHOWMOVES, FALSE, ShowMoves };
        m[n++] = (SH_MENU_ITEM){ "Computer Plays First", CMD_COMPFIRST, FALSE, ComputerFirst };
        m[n++] = (SH_MENU_ITEM){ NULL, 0 };
        m[n++] = (SH_MENU_ITEM){ "Exit", CMD_EXIT };
    } else if (i == 1) {
        m[n++] = (SH_MENU_ITEM){ "Beginner", CMD_SKILL + 0, FALSE, Skill == 0, .Radio = TRUE };
        m[n++] = (SH_MENU_ITEM){ "Intermediate", CMD_SKILL + 1, FALSE, Skill == 1, .Radio = TRUE };
        m[n++] = (SH_MENU_ITEM){ "Expert", CMD_SKILL + 2, FALSE, Skill == 2, .Radio = TRUE };
    } else {
        m[n++] = (SH_MENU_ITEM){ "How to Play\tF1", CMD_HOWTO };
        m[n++] = (SH_MENU_ITEM){ "About Reversi", CMD_ABOUT };
    }
    PgShowMenu(w, Menus, i, m, n);
}

static VOID Command(int Cmd)
{
    switch (Cmd) {
    case CMD_NEW: NewGame(); break;
    case CMD_UNDO:
        if (HistoryN) { HintSq = -1; Board = History[--HistoryN]; Turn = BLACK; Over = FALSE; LastMove = -1; memset(Flipping, 0, sizeof(Flipping)); strcpy(Message, "Your move."); }
        break;
    case CMD_HINT:
        if (!Over && Turn == BLACK) {
            int save = Skill;
            Skill = 2;
            HintSq = BestMove(BLACK);
            Skill = save;
            strcpy(Message, HintSq >= 0 ? "Try the square in gold." : "You have no move.");
        }
        break;
    case CMD_SHOWMOVES: ShowMoves = !ShowMoves; break;
    case CMD_COMPFIRST: ComputerFirst = !ComputerFirst; NewGame(); break;
    case CMD_EXIT: ShCloseWindow(&Win); return;
    case CMD_HOWTO:
        PgMessage(&Win, "How to Play Reversi",
                  "You play black. Click an empty square that closes one or more lines of white pieces between it and another black "
                  "piece - across, up and down or diagonally - and every white piece in those lines turns black.\n\n"
                  "If you can't move, you pass. When neither of you can move, whoever has more pieces wins.\n\n"
                  "Corners can never be turned back, so they're worth having; the squares next to them often give them away.");
        break;
    case CMD_ABOUT: PgMessage(&Win, "About Reversi", "Reversi\nApex Plus for ApexOS\n\nThe board game of turning lines, against the computer."); break;
    default:
        if (Cmd >= CMD_SKILL && Cmd < CMD_SKILL + 3) Skill = Cmd - CMD_SKILL;
        break;
    }
    ShInvalidateWindow(&Win);
}

static VOID MenuCommand(PSHWINDOW w, int Cmd) { UNREFERENCED_PARAMETER(w); Command(Cmd); }

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl);
    if (id >= PG_MENU && id < PG_MENU + MENUS) { ShowMenu(w, id - PG_MENU); return; }
    if (id >= EL_CELL && id < EL_CELL + 64 && !Over && Turn == BLACK) {
        int sq = id - EL_CELL;
        if (Flips(&Board, sq, BLACK, NULL)) { HintSq = -1; Play(sq, BLACK); }
        else ShPlaySound(SND_DING);
    }
    ShInvalidateWindow(w);
}

static VOID Tick(PSHWINDOW w)
{
    if (!w->Open) return;
    ULONGLONG now = KeQueryTickCount();
    int h = (w->Hot >= EL_CELL && w->Hot < EL_CELL + 64) ? w->Hot - EL_CELL : -1;
    if (h != Hover) { Hover = h; ShInvalidateWindow(w); }
    if (now - FlipStart < 320) { ShInvalidateWindow(w); ShWantFrames(); }
    if (!Over && Turn == WHITE) {
        if (now < ComputerAt) { ShWantFrames(); return; }
        int sq = BestMove(WHITE);
        if (sq >= 0) Play(sq, WHITE);
        ShInvalidateWindow(w);
    }
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    UNREFERENCED_PARAMETER(w);
    if (k->Up) return;
    if (k->Code == 0x3C && !k->E0) Command(CMD_NEW);
    else if (k->Code == 0x3B && !k->E0) Command(CMD_HOWTO);
    else if (k->Ctrl && k->Code == 0x2C) Command(CMD_UNDO);
    else if (k->Ch == 'h' || k->Ch == 'H') Command(CMD_HINT);
}

NTSTATUS ProgramMain(PAPEX_PROGRAM_ARGS Args)
{
    if (Args->FirstRun) {
        Win.Title = "Reversi";
        Win.Icon = PgIcon(Args, L"REVERS16.AIM");
        if (!Win.Icon) Win.Icon = ShIcons.Cards16;
        RECT wa = ShWorkArea();
        LONG ww = 700, wh = MIN(600, wa.bottom - wa.top - 20);
        Win.Rect = MakeRect(wa.left + (wa.right - wa.left - ww) / 2, wa.top + MAX(10, (wa.bottom - wa.top - wh) / 2), ww, wh);
        Win.MinW = 560;
        Win.MinH = 440;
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
