/*
 * pg.c - the Apex Plus games' shared parts (pg.h).
 */
#include "pg.h"

/* ------------------------------------------------------------ the menu bar */
RECT PgMenuRect(RECT c, PCSTR const *Names, int i)
{
    LONG x = c.left + 4;
    for (int k = 0; k < i; k++) x += FontMeasure(Apxw.FontUi, Names[k]) + 18;
    return MakeRect(x, c.top + 1, FontMeasure(Apxw.FontUi, Names[i]) + 16, PG_BAR_H - 2);
}

VOID PgPaintMenuBar(PSHWINDOW w, PSURFACE s, RECT c, PCSTR const *Names, int Count)
{
    GdiFillRect(s, MakeRect(c.left, c.top, c.right - c.left, PG_BAR_H), RGB(245, 246, 248));
    GdiFillRect(s, MakeRect(c.left, c.top + PG_BAR_H - 1, c.right - c.left, 1), RGB(220, 222, 228));
    for (int i = 0; i < Count; i++) {
        RECT r = PgMenuRect(c, Names, i);
        if (w->Hot == PG_MENU + i) ShDrawSelection(s, r, FALSE, TRUE);
        FontDraw(s, Apxw.FontUi, r.left + 8, r.top + 14, Names[i], RGB(20, 20, 20));
    }
}

int PgMenuHit(RECT c, PCSTR const *Names, int Count, LONG x, LONG y)
{
    for (int i = 0; i < Count; i++) { RECT r = PgMenuRect(c, Names, i); if (PtInRect(&r, x, y)) return PG_MENU + i; }
    return 0;
}

VOID PgShowMenu(PSHWINDOW w, PCSTR const *Names, int i, const SH_MENU_ITEM *Items, ULONG Count)
{
    RECT r = PgMenuRect(ShClientRect(w), Names, i);
    ShShowPopupMenu(w, Items, Count, r.left, r.bottom);
}

/* ------------------------------------------------------------ the table and the status bar */
RECT PgTable(RECT c) { return (RECT){ c.left, c.top + PG_BAR_H, c.right, c.bottom - PG_STATUS_H }; }

VOID PgPaintTable(PSURFACE s, RECT t, ULONG Top, ULONG Bottom)
{
    GdiGradientRect(s, t, Top, Bottom);
    GdiSoftGlow(s, (t.left + t.right) / 2, t.top + (t.bottom - t.top) / 3, (t.right - t.left) / 2, ARGB(36, 160, 255, 190));
}

VOID PgPaintStatus(PSURFACE s, RECT c, PCSTR Left, PCSTR Right, ULONG RightColor)
{
    RECT sb = { c.left, c.bottom - PG_STATUS_H, c.right, c.bottom };
    GdiFillRect(s, sb, RGB(241, 243, 247));
    GdiFillRect(s, MakeRect(sb.left, sb.top, sb.right - sb.left, 1), RGB(214, 218, 226));
    if (Left) FontDrawFit(s, Apxw.FontUi, c.left + 10, sb.top + 16, Left, RGB(60, 70, 85), (c.right - c.left) / 2);
    if (Right) {
        LONG rw = FontMeasure(Apxw.FontUiBold, Right);
        FontDraw(s, Apxw.FontUiBold, c.right - 12 - rw, sb.top + 16, Right, RightColor);
    }
}

VOID PgTextCentered(PSURFACE s, PAPXFONT f, RECT r, PCSTR Text, ULONG Color)
{
    LONG tw = FontMeasure(f, Text);
    FontDraw(s, f, r.left + (r.right - r.left - tw) / 2, r.top + (r.bottom - r.top) / 2 + f->LineHeight / 3, Text, Color);
}

VOID PgLabel(PSURFACE s, LONG cx, LONG y, PCSTR Text, BOOLEAN Strong)
{
    PAPXFONT f = Strong ? Apxw.FontUiBold : Apxw.FontUi;
    LONG tw = FontMeasure(f, Text);
    RECT r = MakeRect(cx - tw / 2 - 10, y, tw + 20, 22);
    GdiRoundRect(s, r, 11, Strong ? ARGB(200, 255, 248, 210) : ARGB(110, 0, 0, 0), Strong ? ARGB(200, 250, 230, 160) : ARGB(110, 0, 0, 0));
    FontDraw(s, f, r.left + 10, r.top + 16, Text, Strong ? RGB(70, 50, 0) : RGB(255, 255, 255));
}

/* ------------------------------------------------------------ chance */
static ULONG Seed = 1;
VOID PgSeed(ULONG Extra) { Seed = (ULONG)KeQueryTickCount() * 2654435761u ^ Extra ^ 0x9E3779B9; if (!Seed) Seed = 1; }
ULONG PgRand(VOID) { Seed = Seed * 1103515245 + 12345; return (Seed >> 16) & 0x7FFF; }
VOID PgShuffle(UCHAR *Cards, int N)
{
    for (int i = N - 1; i > 0; i--) {
        int j = (int)(((PgRand() << 15) | PgRand()) % (ULONG)(i + 1));
        UCHAR t = Cards[i]; Cards[i] = Cards[j]; Cards[j] = t;
    }
}

/* ------------------------------------------------------------ card backs */
ULONG PgCardBackItems(SH_MENU_ITEM *Items, int CmdBase)
{
    ULONG n = ShCardBackCount(), cur = ShCardBack();
    for (ULONG b = 0; b < n; b++) Items[b] = (SH_MENU_ITEM){ ShCardBackName(b), CmdBase + (int)b, FALSE, b == cur, .Radio = TRUE };
    return n;
}

BOOLEAN PgCardBackCommand(int Cmd, int CmdBase)
{
    if (Cmd < CmdBase || Cmd >= CmdBase + (int)ShCardBackCount()) return FALSE;
    ShSetCardBack((ULONG)(Cmd - CmdBase));
    return TRUE;
}

/* ------------------------------------------------------------ odds and ends */
VOID PgMessage(PSHWINDOW w, PCSTR Title, PCSTR Text)
{
    static PCSTR const ok[] = { "OK" };
    ShMessageBox(w, Title, Text, MB_ICON_INFO, ok, 1, 0, 0, NULL, NULL);
}

PAPXIMAGE PgIcon(PAPEX_PROGRAM_ARGS Args, PCWSTR Name)
{
    WCHAR p[260];
    _snwprintf(p, ARRAYSIZE(p), L"%s\\ICONS\\%s", Args->Folder, Name);
    PAPXIMAGE i = ShLoadImageFile(p);
    if (i) return i;
    _snwprintf(p, ARRAYSIZE(p), L"%s\\%s", Args->Folder, Name);     /* installed: next to it */
    return ShLoadImageFile(p);
}
