/*
 * pg.h - what the Apex Plus games share: the menu bar and status bar they draw
 * in their windows, the green table, a random number source, shuffling, the
 * card backs (Solitaire's, shared through ShCardBack) and a little About box.
 *
 * Cards are numbered as the shell's ShDrawCard numbers them: suit * 13 + rank,
 * suits clubs, diamonds, hearts, spades and rank 0 = ace .. 12 = king.
 */
#pragma once
#include "apexprog.h"

#define PG_BAR_H    22
#define PG_STATUS_H 22
#define CW SH_CARD_W
#define CH SH_CARD_H

static inline int CardSuit(int c) { return c / 13; }
static inline int CardRank(int c) { return c % 13; }              /* 0 = ace .. 12 = king */
static inline BOOLEAN CardRed(int c) { return CardSuit(c) == 1 || CardSuit(c) == 2; }
static inline int CardHigh(int c) { return CardRank(c) == 0 ? 13 : CardRank(c); }   /* aces high: 1..13 */

/* the menu bar: element ids PG_MENU + i */
enum { PG_MENU = 2, PG_MENU_MAX = 6 };
RECT PgMenuRect(RECT c, PCSTR const *Names, int i);
VOID PgPaintMenuBar(PSHWINDOW w, PSURFACE s, RECT c, PCSTR const *Names, int Count);
int  PgMenuHit(RECT c, PCSTR const *Names, int Count, LONG x, LONG y);     /* PG_MENU + i, or 0 */
VOID PgShowMenu(PSHWINDOW w, PCSTR const *Names, int i, const SH_MENU_ITEM *Items, ULONG Count);

RECT PgTable(RECT c);                       /* between the menu bar and the status bar */
VOID PgPaintTable(PSURFACE s, RECT Table, ULONG Top, ULONG Bottom);
VOID PgPaintStatus(PSURFACE s, RECT c, PCSTR Left, PCSTR Right, ULONG RightColor);

VOID  PgSeed(ULONG Extra);
ULONG PgRand(VOID);                         /* 0..32767 */
VOID  PgShuffle(UCHAR *Cards, int N);

/* "Card back" for an Options menu: Items needs ShCardBackCount() slots, commands CmdBase + i */
ULONG PgCardBackItems(SH_MENU_ITEM *Items, int CmdBase);
BOOLEAN PgCardBackCommand(int Cmd, int CmdBase);

VOID PgMessage(PSHWINDOW w, PCSTR Title, PCSTR Text);
PAPXIMAGE PgIcon(PAPEX_PROGRAM_ARGS Args, PCWSTR Name);    /* ICONS\<Name> next to the program */
VOID PgTextCentered(PSURFACE s, PAPXFONT f, RECT r, PCSTR Text, ULONG Color);
/* a pill-shaped label on the table (scores, names, messages) */
VOID PgLabel(PSURFACE s, LONG cx, LONG y, PCSTR Text, BOOLEAN Strong);
