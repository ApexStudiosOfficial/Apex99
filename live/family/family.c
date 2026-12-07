/*
 * family.c - Apex Family Controls (FAMILY.EXE, Apex Live), Milestone 32. Like Windows Vista's
 * Parental Controls, for the standard accounts:
 *
 *   Time limits     a grid of the week's hours (drag to block or allow), and hours a day
 *   Games           the highest rating allowed (Early Childhood .. Adults Only), unrated games,
 *                   and each game's rating, which can be changed
 *   Films           the highest rating allowed (G .. NC-17), unrated films, and the ratings of the
 *                   films in the Videos folders (set here; Apex Media Center checks them)
 *   Programs        block any program in the Start menu
 *   Installing      ask for an administrator's password before installing anything on C:
 *   Activity        what the account did: sign-ins refused, games played, films watched, blocks
 *
 * ApexOS keeps the rules (apexwin/family.c); this is where a parent sets them. Changing them needs
 * an administrator, so a standard user is asked for one first.
 */
#include "lv.h"

static SHWINDOW Win;
static PAPXIMAGE Icon, IconSmall;

enum { PG_LIST, PG_ACCOUNT, PG_TIME, PG_GAMES, PG_FILMS, PG_PROGRAMS, PG_INSTALL, PG_ACTIVITY };
enum {
    EL_TILE = 10, EL_ONOFF = 30, EL_LINK = 40, EL_BACK = 60, EL_OK, EL_GRID = 70, EL_DAYMIN = 80,
    EL_RATING = 100, EL_UNRATED = 110, EL_ROW = 120, EL_ROWCOMBO = 300, EL_SCROLL = 500, EL_CHECK = 510, EL_CLEARLOG,
};
static int Page, Acc = -1;
static FAMILY_RULES Edit;                      /* the account's rules being changed */
static BOOLEAN Dirty;

/* lists: games, films, programs */
#define MAX_ROWS 120
static struct { CHAR Name[96]; WCHAR Path[260]; int Rating; BOOLEAN On; } Rows[MAX_ROWS];
static ULONG RowCount;
static LONG Scroll;
static int ComboRow = -1;
#define ROW_H 28

/* the activity log, newest first */
static PCHAR LogText;
static PCHAR LogLines[400];
static ULONG LogCount;

static BOOLEAN Allowed(VOID) { return ShIsAdmin() || Win.Elevated; }

/* ------------------------------------------------------------ rules */
static VOID LoadEdit(VOID)
{
    FamilyLoad();
    FAMILY_RULES *r = FamilyRules(Acc);
    if (r) Edit = *r; else FamilyDefaults(&Edit);
    Dirty = FALSE;
}

static VOID Save(VOID)
{
    FAMILY_RULES *r = FamilyRules(Acc);
    if (!r) return;
    *r = Edit;
    NTSTATUS st = FamilySave();
    if (!NT_SUCCESS(st)) {
        CHAR m[160], why[80];
        ShStatusText(st, why, sizeof(why));
        _snprintf(m, sizeof(m), "The settings couldn't be saved.\n\n%s", why);
        OfcMessage(&Win, "Apex Family Controls", m);
    }
    Dirty = FALSE;
}

/* ------------------------------------------------------------ the lists */
static VOID AddRow(PCSTR Name, PCWSTR Path, int Rating, BOOLEAN On)
{
    if (RowCount >= MAX_ROWS) return;
    strncpy(Rows[RowCount].Name, Name, sizeof(Rows[0].Name) - 1);
    Rows[RowCount].Name[sizeof(Rows[0].Name) - 1] = 0;
    Rows[RowCount].Path[0] = 0;
    if (Path) wcsncpy(Rows[RowCount].Path, Path, 259);
    Rows[RowCount].Rating = Rating;
    Rows[RowCount].On = On;
    RowCount++;
}

static BOOLEAN InBlocked(PCSTR Name)
{
    SIZE_T n = strlen(Name);
    for (PCSTR p = Edit.Blocked; *p; ) {
        PCSTR e = p;
        while (*e && *e != ',') e++;
        if ((SIZE_T)(e - p) == n && !_strnicmp(p, Name, n)) return TRUE;
        p = *e ? e + 1 : e;
    }
    return FALSE;
}

static VOID FillGames(VOID)
{
    RowCount = 0;
    for (ULONG i = 0; i < ShProgramCount; i++)
        if (ShPrograms[i].Category == PC_GAMES) AddRow(ShPrograms[i].Name, NULL, FamilyGameRating(ShPrograms[i].Name), FALSE);
}

static VOID FilmsIn(PCWSTR Folder);
static VOID EachFilm(PVOID Ctx, PCWSTR Name, BOOLEAN Dir, ULONGLONG Size, LONGLONG Written)
{
    UNREFERENCED_PARAMETER(Size); UNREFERENCED_PARAMETER(Written);
    PCWSTR folder = Ctx;
    WCHAR p[260];
    ShJoinPath(p, ARRAYSIZE(p), folder, Name);
    if (Dir) { if (Name[0] != '.') FilmsIn(p); return; }
    if (!OfcHasExt(Name, L".mpg") && !OfcHasExt(Name, L".mpeg") && !OfcHasExt(Name, L".avi")) return;
    CHAR n[96];
    ShUtf16ToUtf8(n, sizeof(n), Name, (ULONG)wcslen(Name));
    AddRow(n, p, FamilyMovieRating(p), FALSE);
}
static VOID FilmsIn(PCWSTR Folder)
{
    static WCHAR stack[4][260];                  /* a few folders deep */
    static int depth;
    if (depth >= 4) return;
    wcsncpy(stack[depth], Folder, 259);
    depth++;
    OfcListFolder(stack[depth - 1], EachFilm, stack[depth - 1]);
    depth--;
}

static VOID FillFilms(VOID)
{
    RowCount = 0;
    WCHAR p[260];
    for (ULONG i = 0; i < ShAccountCount; i++) {
        WCHAR who[48];
        RtlAnsiToUnicode(who, ARRAYSIZE(who), ShAccounts[i].Folder);
        _snwprintf(p, ARRAYSIZE(p), L"C:\\Users\\%s\\Videos", who);
        FilmsIn(p);
    }
    FilmsIn(L"C:\\Users\\Public\\Videos");
    FilmsIn(L"\\SystemRoot\\MEDIA\\VIDEOS");
}

static VOID FillPrograms(VOID)
{
    RowCount = 0;
    for (ULONG i = 0; i < ShProgramCount; i++) {
        const SH_PROGRAM *p = &ShPrograms[i];
        if (p->Category == PC_CONTROL || p->Category == PC_SYSTEM) continue;
        AddRow(p->Name, NULL, -1, InBlocked(p->Name));
    }
}

static VOID SaveBlocked(VOID)
{
    Edit.Blocked[0] = 0;
    for (ULONG i = 0; i < RowCount; i++) {
        if (!Rows[i].On) continue;
        SIZE_T n = strlen(Edit.Blocked);
        if (n + strlen(Rows[i].Name) + 2 >= sizeof(Edit.Blocked)) break;
        _snprintf(Edit.Blocked + n, sizeof(Edit.Blocked) - n, "%s%s", n ? "," : "", Rows[i].Name);
    }
}

static VOID LoadLog(VOID)
{
    if (LogText) { ExFreePool(LogText); LogText = NULL; }
    LogCount = 0;
    PVOID d;
    ULONG n;
    if (!NT_SUCCESS(IoReadWholeFile(L"C:\\ApexOS\\familylog.txt", &d, &n))) return;
    LogText = ExAllocatePoolWithTag(NonPagedPool, n + 1, 'golF');
    if (!LogText) { ExFreePool(d); return; }
    memcpy(LogText, d, n);
    LogText[n] = 0;
    ExFreePool(d);
    /* the lines for this account, newest first */
    PCHAR lines[2000];
    ULONG all = 0;
    for (PCHAR p = LogText; *p && all < ARRAYSIZE(lines); ) {
        lines[all++] = p;
        while (*p && *p != '\n') p++;
        if (*p) { if (p > LogText && p[-1] == '\r') p[-1] = 0; *p++ = 0; }
    }
    for (ULONG i = all; i-- > 0 && LogCount < ARRAYSIZE(LogLines); ) {
        PCHAR tab = strchr(lines[i], '\t');
        if (!tab) continue;
        PCHAR tab2 = strchr(tab + 1, '\t');
        if (!tab2 || (SIZE_T)(tab2 - tab - 1) != strlen(ShAccounts[Acc].Name) || _strnicmp(tab + 1, ShAccounts[Acc].Name, tab2 - tab - 1)) continue;
        LogLines[LogCount++] = lines[i];
    }
}

static VOID Go(int P)
{
    Page = P;
    Scroll = 0;
    ComboRow = -1;
    if (P == PG_GAMES) FillGames();
    else if (P == PG_FILMS) FillFilms();
    else if (P == PG_PROGRAMS) FillPrograms();
    else if (P == PG_ACTIVITY) LoadLog();
    ShInvalidateWindow(&Win);
}

/* ------------------------------------------------------------ layout */
static RECT Body(RECT c) { return (RECT){ c.left + 28, c.top + 92, c.right - 28, c.bottom - 60 }; }
static RECT TileRect(RECT c, int i) { RECT b = Body(c); return MakeRect(b.left + (i % 2) * 300, b.top + 52 + (i / 2) * 80, 288, 72); }
static RECT OnOffRect(RECT c, int k) { RECT b = Body(c); return MakeRect(b.left + 92, b.top + 60 + k * 26, 300, 24); }
static RECT LinkRect(RECT c, int k) { RECT b = Body(c); return MakeRect(b.left + 92, b.top + 150 + k * 30, 360, 26); }
static RECT BackRect(RECT c) { return MakeRect(c.left + 24, c.bottom - 44, 100, 30); }
static RECT OkRect(RECT c) { return MakeRect(c.right - 124, c.bottom - 44, 100, 30); }
#define GRID_X 92
#define GRID_CELL 19
static RECT GridRect(RECT c) { RECT b = Body(c); return MakeRect(b.left + GRID_X, b.top + 52, 24 * GRID_CELL, 7 * GRID_CELL); }
static RECT DayMinRect(RECT c, int d) { RECT g = GridRect(c); return MakeRect(g.right + 12, g.top + d * GRID_CELL, 110, GRID_CELL - 2); }
static RECT RatingRect(RECT c, int k) { RECT b = Body(c); return MakeRect(b.left, b.top + 40 + k * 24, 240, 22); }
static RECT ListRect(RECT c) { RECT b = Body(c); return (RECT){ b.left + 260, b.top + 40, b.right, b.bottom }; }
static RECT FullListRect(RECT c) { RECT b = Body(c); return (RECT){ b.left, b.top + 56, b.right, b.bottom }; }
static RECT ListArea(RECT c) { return Page == PG_PROGRAMS || Page == PG_ACTIVITY ? FullListRect(c) : ListRect(c); }
static RECT ScrollRect(RECT c) { RECT l = ListArea(c); return MakeRect(l.right - 14, l.top + 24, 14, l.bottom - l.top - 24); }
static RECT RowRect(RECT c, int i) { RECT l = ListArea(c); return MakeRect(l.left, l.top + 24 + i * ROW_H - Scroll, l.right - l.left - 16, ROW_H); }
static RECT ComboRect(RECT c, int i) { RECT r = RowRect(c, i); return MakeRect(r.right - 150, r.top + 3, 144, 22); }

static PCSTR const Days[7] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
static PCSTR const LinkNames[] = { "Time limits", "Games", "Films", "Allow and block programs", "Installing programs", "Activity" };

static VOID Header(PSURFACE s, RECT c, PCSTR Title, PCSTR Sub)
{
    GdiGradientRect(s, MakeRect(c.left, c.top, c.right - c.left, 72), RGB(255, 255, 255), RGB(232, 246, 236));
    GdiFillRect(s, MakeRect(c.left, c.top + 71, c.right - c.left, 1), RGB(196, 226, 204));
    if (Icon) GdiDrawImageScaled(s, Icon, MakeRect(c.left + 18, c.top + 14, 44, 44), 255);
    FontDraw(s, Apxw.FontUiBold, c.left + 74, c.top + 32, Title, RGB(20, 80, 40));
    if (Sub) FontDrawFit(s, Apxw.FontUi, c.left + 74, c.top + 52, Sub, RGB(80, 100, 90), c.right - c.left - 100);
}

static VOID Radio(PSURFACE s, RECT r, BOOLEAN On, BOOLEAN Hot, PCSTR Text)
{
    if (Hot) GdiRoundRect(s, r, 3, RGB(234, 242, 252), RGB(234, 242, 252));
    RECT o = MakeRect(r.left + 4, r.top + (r.bottom - r.top - 14) / 2, 14, 14);
    GdiRoundRect(s, o, 7, RGB(255, 255, 255), RGB(232, 236, 242));
    GdiRoundFrame(s, o, 7, Hot ? ShColors.SelBorder : RGB(120, 128, 140));
    if (On) GdiRoundRect(s, MakeRect(o.left + 4, o.top + 4, 6, 6), 3, ShColors.Accent, ShColors.Accent);
    FontDraw(s, Apxw.FontUi, r.left + 26, (r.top + r.bottom) / 2 + 5, Text, RGB(20, 30, 44));
}

static VOID Link(PSURFACE s, RECT r, PCSTR Text, BOOLEAN Hot)
{
    ULONG col = Hot ? RGB(50, 130, 230) : RGB(20, 80, 170);
    FontDraw(s, Apxw.FontUi, r.left, r.top + 17, Text, col);
    if (Hot) GdiFillRect(s, MakeRect(r.left, r.top + 19, FontMeasure(Apxw.FontUi, Text), 1), col);
}

static PCSTR MinutesText(ULONG m, PCHAR b, ULONG n)
{
    if (!m) return "No limit";
    if (m % 60) _snprintf(b, n, "%u h %02u min", m / 60, m % 60); else _snprintf(b, n, "%u hour%s", m / 60, m == 60 ? "" : "s");
    return b;
}

static VOID PaintList(PSHWINDOW w, PSURFACE s, RECT c, PCSTR Title, BOOLEAN Ratings, BOOLEAN Movies)
{
    RECT l = ListArea(c);
    FontDraw(s, Apxw.FontUiBold, l.left, l.top + 16, Title, RGB(20, 30, 44));
    RECT box = { l.left, l.top + 22, l.right, l.bottom };
    GdiFillRect(s, box, RGB(255, 255, 255));
    GdiRoundFrame(s, box, 2, RGB(200, 206, 214));
    GdiSetClip(s, &box);
    for (ULONG i = 0; i < RowCount; i++) {
        RECT r = RowRect(c, (int)i);
        if (r.bottom < box.top || r.top > box.bottom) continue;
        if (w->Hot == EL_ROW + (int)i || w->Hot == EL_ROWCOMBO + (int)i) GdiFillRect(s, r, RGB(238, 244, 252));
        LONG x = r.left + 8;
        if (!Ratings) { ShDrawCheckbox(s, x, r.top + 7, Rows[i].On, w->Hot == EL_ROW + (int)i); x += 22; }
        FontDrawFit(s, Apxw.FontUi, x, r.top + 19, Rows[i].Name, RGB(20, 30, 44), r.right - x - (Ratings ? 160 : 8));
        if (Ratings) {
            int rt = Rows[i].Rating;
            PCSTR t = rt < 0 ? "Not rated" : Movies ? FamilyMovieRatings[rt] : FamilyGameRatings[rt];
            BOOLEAN blocked = rt < 0 ? !(Movies ? Edit.MovieUnrated : Edit.GameUnrated) : rt > (Movies ? Edit.MovieRating : Edit.GameRating);
            ShDrawCombo(s, ComboRect(c, (int)i), t, w->Hot == EL_ROWCOMBO + (int)i, TRUE);
            if (blocked) FontDraw(s, Apxw.FontSmall, ComboRect(c, (int)i).left - 56, r.top + 18, "Blocked", RGB(190, 50, 40));
        }
    }
    if (!RowCount) FontDraw(s, Apxw.FontUi, box.left + 12, box.top + 24, Movies ? "No films were found in the Videos folders." : "Nothing here yet.", RGB(110, 118, 130));
    GdiSetClip(s, NULL);
    LvScrollPaint(s, ScrollRect(c), Scroll, ScrollRect(c).bottom - ScrollRect(c).top, (LONG)RowCount * ROW_H, w->Hot == EL_SCROLL);
}

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    GdiFillRect(s, c, RGB(250, 251, 253));
    RECT b = Body(c);
    CHAR t[256];
    ULONG ink = RGB(40, 50, 64);
    if (Page != PG_LIST && (Acc < 0 || (ULONG)Acc >= ShAccountCount)) Page = PG_LIST;
    switch (Page) {
    case PG_LIST:
        Header(s, c, "Apex Family Controls", "Choose a user and set up Family Controls");
        ShDrawWrapped(s, Apxw.FontUi, b.left, b.top + 14, b.right - b.left,
                      "Family Controls are for standard accounts. Administrators aren't held to them.", ink, 2);
        for (ULONG i = 0; i < ShAccountCount; i++) {
            RECT r = TileRect(c, (int)i);
            BOOLEAN admin = ShAccounts[i].Admin;
            ShDrawSelection(s, r, FALSE, w->Hot == EL_TILE + (int)i && !admin);
            GdiDrawImageScaled(s, ShUserPicture(ShAccounts[i].Picture), MakeRect(r.left + 10, r.top + 10, 52, 52), admin ? 140 : 255);
            FontDraw(s, Apxw.FontUiBold, r.left + 74, r.top + 26, ShAccounts[i].Name, RGB(20, 30, 44));
            FAMILY_RULES *fr = FamilyRules((int)i);
            PCSTR st = admin ? "Administrator: not controlled" : fr && fr->On ? "Family Controls: On" : "Family Controls: Off";
            FontDraw(s, Apxw.FontUi, r.left + 74, r.top + 46, st, admin ? RGB(130, 136, 146) : fr && fr->On ? RGB(30, 130, 60) : RGB(90, 100, 114));
        }
        if (!ShAccountCount) FontDraw(s, Apxw.FontUi, b.left, b.top + 70, "There are no user accounts on this computer yet.", ink);
        if (!Allowed()) ShDrawWrapped(s, Apxw.FontSmall, b.left, b.bottom - 4, b.right - b.left,
                                      "Changing Family Controls needs an administrator: Apex99 will ask for permission.", RGB(130, 100, 40), 2);
        break;
    case PG_ACCOUNT: {
        _snprintf(t, sizeof(t), "Set up how %s will use the computer", ShAccounts[Acc].Name);
        Header(s, c, t, NULL);
        GdiDrawImageScaled(s, ShUserPicture(ShAccounts[Acc].Picture), MakeRect(b.left, b.top + 8, 72, 72), 255);
        FontDraw(s, Apxw.FontUiBold, b.left + 92, b.top + 30, "Family Controls:", RGB(20, 30, 44));
        Radio(s, OnOffRect(c, 0), Edit.On, w->Hot == EL_ONOFF, "On, enforce the current settings");
        Radio(s, OnOffRect(c, 1), !Edit.On, w->Hot == EL_ONOFF + 1, "Off");
        FontDraw(s, Apxw.FontUiBold, b.left + 92, b.top + 140, "Settings", RGB(20, 30, 44));
        for (int k = 0; k < (int)ARRAYSIZE(LinkNames); k++) {
            RECT r = LinkRect(c, k);
            if (!Edit.On && k < 5) { FontDraw(s, Apxw.FontUi, r.left, r.top + 17, LinkNames[k], RGB(150, 156, 166)); continue; }
            Link(s, r, LinkNames[k], w->Hot == EL_LINK + k);
        }
        /* the current settings, on the right */
        LONG x = b.left + 420, y = b.top + 150;
        FontDraw(s, Apxw.FontUiBold, x, y, "Current settings", RGB(20, 30, 44));
        y += 24;
        ULONG used = FamilyMinutesUsed(Acc);
        LONG left = FamilyMinutesLeft(Acc);
        BOOLEAN anyLimit = FALSE;
        for (int d = 0; d < 7; d++) { if (Edit.DayMinutes[d]) anyLimit = TRUE; for (int h = 0; h < 24; h++) if (Edit.Hours[d][h] != '1') anyLimit = TRUE; }
        _snprintf(t, sizeof(t), "Time limits: %s", anyLimit ? "On" : "Off"); FontDraw(s, Apxw.FontUi, x, y, t, ink); y += 20;
        _snprintf(t, sizeof(t), "Used today: %u min%s", used, left > 0 && Edit.On ? "" : ""); FontDraw(s, Apxw.FontUi, x, y, t, ink); y += 20;
        _snprintf(t, sizeof(t), "Games: up to %s", FamilyGameRatings[Edit.GameRating]); FontDraw(s, Apxw.FontUi, x, y, t, ink); y += 20;
        _snprintf(t, sizeof(t), "Films: up to %s", FamilyMovieRatings[Edit.MovieRating]); FontDraw(s, Apxw.FontUi, x, y, t, ink); y += 20;
        ULONG blocked = 0;
        for (PCSTR p = Edit.Blocked; *p; p++) if (*p == ',') blocked++;
        if (Edit.Blocked[0]) blocked++;
        _snprintf(t, sizeof(t), "Programs blocked: %u", blocked); FontDraw(s, Apxw.FontUi, x, y, t, ink); y += 20;
        _snprintf(t, sizeof(t), "Installing: %s", Edit.InstallAsk ? "asks for a password" : "allowed"); FontDraw(s, Apxw.FontUi, x, y, t, ink);
        break;
    }
    case PG_TIME: {
        _snprintf(t, sizeof(t), "Control when %s can use the computer", ShAccounts[Acc].Name);
        Header(s, c, t, "Click or drag the hours you want to block or allow, and how long each day may be");
        RECT g = GridRect(c);
        for (int h = 0; h < 24; h += 3) {
            CHAR hl[8];
            _snprintf(hl, sizeof(hl), "%u%s", h % 12 ? h % 12 : 12, h < 12 ? "a" : "p");
            FontDraw(s, Apxw.FontSmall, g.left + h * GRID_CELL, g.top - 6, hl, RGB(90, 100, 114));
        }
        for (int d = 0; d < 7; d++) {
            FontDraw(s, Apxw.FontUi, b.left + 40, g.top + d * GRID_CELL + 14, Days[d], ink);
            for (int h = 0; h < 24; h++) {
                RECT cell = MakeRect(g.left + h * GRID_CELL, g.top + d * GRID_CELL, GRID_CELL - 1, GRID_CELL - 1);
                BOOLEAN ok = Edit.Hours[d][h] == '1';
                GdiFillRect(s, cell, ok ? RGB(255, 255, 255) : RGB(40, 110, 200));
                GdiRoundFrame(s, cell, 0, ok ? RGB(200, 206, 214) : RGB(30, 90, 170));
            }
            CHAR mb[24];
            ShDrawCombo(s, DayMinRect(c, d), MinutesText(Edit.DayMinutes[d], mb, sizeof(mb)), w->Hot == EL_DAYMIN + d, TRUE);
        }
        FontDraw(s, Apxw.FontSmall, g.right + 14, g.top - 6, "Each day, at most:", RGB(90, 100, 114));
        GdiFillRect(s, MakeRect(g.left, g.bottom + 16, 14, 14), RGB(40, 110, 200));
        FontDraw(s, Apxw.FontUi, g.left + 20, g.bottom + 28, "Blocked", ink);
        GdiFillRect(s, MakeRect(g.left + 100, g.bottom + 16, 14, 14), RGB(255, 255, 255));
        GdiRoundFrame(s, MakeRect(g.left + 100, g.bottom + 16, 14, 14), 0, RGB(200, 206, 214));
        FontDraw(s, Apxw.FontUi, g.left + 120, g.bottom + 28, "Allowed", ink);
        ShDrawWrapped(s, Apxw.FontSmall, b.left, g.bottom + 60, b.right - b.left,
                      "Fifteen, five and one minute before the time is up, Apex99 says so; then it goes back to the Welcome screen, "
                      "with the programs still open, and won't sign in again until the time allows.", RGB(90, 100, 114), 3);
        break;
    }
    case PG_GAMES:
    case PG_FILMS: {
        BOOLEAN films = Page == PG_FILMS;
        _snprintf(t, sizeof(t), films ? "Which films can %s watch?" : "Which games can %s play?", ShAccounts[Acc].Name);
        Header(s, c, t, films ? "In Apex Media Center; set each film's rating in the list" : "By their ratings; change a game's rating in the list");
        FontDraw(s, Apxw.FontUiBold, b.left, b.top + 30, films ? "Films rated up to:" : "Games rated up to:", RGB(20, 30, 44));
        int levels = films ? FAMILY_MOVIE_LEVELS : FAMILY_GAME_LEVELS, cur = films ? Edit.MovieRating : Edit.GameRating;
        for (int k = 0; k < levels; k++) Radio(s, RatingRect(c, k), k == cur, w->Hot == EL_RATING + k, films ? FamilyMovieRatings[k] : FamilyGameRatings[k]);
        RECT u = RatingRect(c, levels);
        u.top += 12; u.bottom += 12;
        ShDrawCheckbox(s, u.left + 4, u.top + 4, films ? Edit.MovieUnrated : Edit.GameUnrated, w->Hot == EL_UNRATED);
        FontDraw(s, Apxw.FontUi, u.left + 26, u.top + 16, films ? "Allow films without a rating" : "Allow games without a rating", ink);
        PaintList(w, s, c, films ? "Films and their ratings" : "Games and their ratings", TRUE, films);
        break;
    }
    case PG_PROGRAMS:
        _snprintf(t, sizeof(t), "Which programs can %s use?", ShAccounts[Acc].Name);
        Header(s, c, t, "Tick the programs to block");
        PaintList(w, s, c, "Programs in the Start menu (ticked: blocked)", FALSE, FALSE);
        break;
    case PG_INSTALL:
        _snprintf(t, sizeof(t), "Installing programs as %s", ShAccounts[Acc].Name);
        Header(s, c, t, NULL);
        ShDrawCheckbox(s, b.left, b.top + 30, Edit.InstallAsk, w->Hot == EL_CHECK);
        FontDraw(s, Apxw.FontUiBold, b.left + 24, b.top + 42, "Ask for an administrator's password before installing programs", RGB(20, 30, 44));
        ShDrawWrapped(s, Apxw.FontUi, b.left + 24, b.top + 70, b.right - b.left - 24,
                      "Setup programs and installers ask for a parent's password before they start, and so does changing "
                      "anything on drive C: outside the account's own folder (where programs are installed).", ink, 6);
        break;
    case PG_ACTIVITY: {
        _snprintf(t, sizeof(t), "What %s has been doing", ShAccounts[Acc].Name);
        Header(s, c, t, "Newest first");
        RECT l = ListArea(c);
        FontDraw(s, Apxw.FontUiBold, l.left, l.top + 16, "Activity", RGB(20, 30, 44));
        RECT box = { l.left, l.top + 22, l.right, l.bottom };
        GdiFillRect(s, box, RGB(255, 255, 255));
        GdiRoundFrame(s, box, 2, RGB(200, 206, 214));
        GdiSetClip(s, &box);
        for (ULONG i = 0; i < LogCount; i++) {
            RECT r = RowRect(c, (int)i);
            if (r.bottom < box.top || r.top > box.bottom) continue;
            PCHAR tab = strchr(LogLines[i], '\t'), tab2 = tab ? strchr(tab + 1, '\t') : NULL;
            FontDrawN(s, Apxw.FontUi, r.left + 8, r.top + 19, LogLines[i], tab ? (ULONG)(tab - LogLines[i]) : 0, RGB(90, 100, 114));
            if (tab2) FontDrawFit(s, Apxw.FontUi, r.left + 150, r.top + 19, tab2 + 1, RGB(20, 30, 44), r.right - r.left - 160);
        }
        if (!LogCount) FontDraw(s, Apxw.FontUi, box.left + 12, box.top + 24, "Nothing yet.", RGB(110, 118, 130));
        GdiSetClip(s, NULL);
        LvScrollPaint(s, ScrollRect(c), Scroll, ScrollRect(c).bottom - ScrollRect(c).top, (LONG)LogCount * ROW_H, w->Hot == EL_SCROLL);
        break;
    }
    }
    RECT foot = { c.left, c.bottom - 56, c.right, c.bottom };
    GdiFillRect(s, foot, RGB(240, 240, 240));
    GdiFillRect(s, MakeRect(foot.left, foot.top, foot.right - foot.left, 1), RGB(223, 223, 223));
    if (Page != PG_LIST) ShDrawButton(s, BackRect(c), Page == PG_ACCOUNT ? "< Users" : "< Back", w->Hot == EL_BACK, w->Pressed == EL_BACK);
    ShDrawButton(s, OkRect(c), Page == PG_LIST ? "Close" : "OK", w->Hot == EL_OK, w->Pressed == EL_OK);
    OfcOverlaysPaint(s, w->Hot);
}

/* ------------------------------------------------------------ input */
static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    if (OfcOverlayOpen()) { int h = OfcOverlaysHit(x, y); if (h) return h; }
    RECT r = OkRect(c);
    if (PtInRect(&r, x, y)) return EL_OK;
    r = BackRect(c);
    if (Page != PG_LIST && PtInRect(&r, x, y)) return EL_BACK;
    switch (Page) {
    case PG_LIST:
        for (ULONG i = 0; i < ShAccountCount; i++) { r = TileRect(c, (int)i); if (PtInRect(&r, x, y)) return EL_TILE + (int)i; }
        break;
    case PG_ACCOUNT:
        for (int k = 0; k < 2; k++) { r = OnOffRect(c, k); if (PtInRect(&r, x, y)) return EL_ONOFF + k; }
        for (int k = 0; k < (int)ARRAYSIZE(LinkNames); k++) {
            r = LinkRect(c, k);
            r.right = r.left + FontMeasure(Apxw.FontUi, LinkNames[k]);
            if (PtInRect(&r, x, y) && (Edit.On || k == 5)) return EL_LINK + k;
        }
        break;
    case PG_TIME:
        r = GridRect(c);
        if (PtInRect(&r, x, y)) return EL_GRID;
        for (int d = 0; d < 7; d++) { r = DayMinRect(c, d); if (PtInRect(&r, x, y)) return EL_DAYMIN + d; }
        break;
    case PG_GAMES: case PG_FILMS: {
        int levels = Page == PG_FILMS ? FAMILY_MOVIE_LEVELS : FAMILY_GAME_LEVELS;
        for (int k = 0; k < levels; k++) { r = RatingRect(c, k); if (PtInRect(&r, x, y)) return EL_RATING + k; }
        r = RatingRect(c, levels);
        r.top += 12; r.bottom += 12;
        if (PtInRect(&r, x, y)) return EL_UNRATED;
    }
    __attribute__((fallthrough));                   /* and then the list */
    case PG_PROGRAMS: case PG_ACTIVITY: {
        r = ScrollRect(c);
        if (PtInRect(&r, x, y)) return EL_SCROLL;
        RECT l = ListArea(c);
        l.top += 22;
        if (!PtInRect(&l, x, y) || Page == PG_ACTIVITY) break;
        for (ULONG i = 0; i < RowCount; i++) {
            r = RowRect(c, (int)i);
            if (!PtInRect(&r, x, y)) continue;
            if (Page != PG_PROGRAMS) { RECT cb = ComboRect(c, (int)i); return PtInRect(&cb, x, y) ? EL_ROWCOMBO + (int)i : 0; }
            return EL_ROW + (int)i;
        }
        break;
    }
    case PG_INSTALL: {
        RECT b = Body(c);
        r = MakeRect(b.left, b.top + 26, b.right - b.left, 24);
        if (PtInRect(&r, x, y)) return EL_CHECK;
        break;
    }
    }
    return 0;
}

static PCSTR ListText(LONG i, PAPXFONT *Font)
{
    UNREFERENCED_PARAMETER(Font);
    BOOLEAN films = Page == PG_FILMS;
    if (Page == PG_TIME) {
        static const ULONG mins[] = { 0, 30, 60, 90, 120, 180, 240, 300, 360, 480, 600, 720 };
        static CHAR b[24];
        return MinutesText(mins[i], b, sizeof(b));
    }
    if (i == 0) return films ? "Not rated" : "Not rated";
    return films ? FamilyMovieRatings[i - 1] : FamilyGameRatings[i - 1];
}

static int ComboDay = -1;

static BOOLEAN GridDragging, GridSet;
static int LastCell = -1;
static VOID GridAt(RECT c, LONG x, LONG y, BOOLEAN Start)
{
    RECT g = GridRect(c);
    int h = (int)((x - g.left) / GRID_CELL), d = (int)((y - g.top) / GRID_CELL);
    if (h < 0 || h > 23 || d < 0 || d > 6) return;
    int cell = d * 24 + h;
    if (Start) { GridSet = Edit.Hours[d][h] != '1'; LastCell = -1; }
    if (cell == LastCell) return;
    LastCell = cell;
    Edit.Hours[d][h] = GridSet ? '1' : '0';
    Dirty = TRUE;
    ShInvalidateWindow(&Win);
}

static VOID Command(int Id, LONG Index);
static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(Dbl);
    RECT c = ShClientRect(w);
    if (id >= OFC_LISTITEM - 1 && id < OFC_LISTITEM + 100 && OfcListIsOpen()) {
        if (id == OFC_LISTITEM - 1) return;
        OfcListClose(w);
        Command(ComboRow >= 0 ? EL_ROWCOMBO : EL_DAYMIN, id - OFC_LISTITEM);
        return;
    }
    if (OfcOverlayOpen()) { OfcOverlaysClose(w); return; }
    if (id >= EL_TILE && id < EL_TILE + SH_MAX_ACCOUNTS) {
        int i = id - EL_TILE;
        if (ShAccounts[i].Admin) {
            OfcMessage(w, "Apex Family Controls", "Administrators can't have Family Controls. Make the account a standard user first, in Control Panel, User Accounts.");
            return;
        }
        Acc = i;
        LoadEdit();
        Go(PG_ACCOUNT);
        return;
    }
    if (id == EL_ONOFF || id == EL_ONOFF + 1) { Edit.On = id == EL_ONOFF; Dirty = TRUE; }
    else if (id >= EL_LINK && id < EL_LINK + 6) Go(PG_TIME + id - EL_LINK);
    else if (id == EL_GRID) { GridDragging = TRUE; GridAt(c, x, y, TRUE); }
    else if (id >= EL_DAYMIN && id < EL_DAYMIN + 7) {
        ComboDay = id - EL_DAYMIN;
        ComboRow = -1;
        OfcListOpen(w, DayMinRect(c, ComboDay), id, 12, ListText, -1, 22, 140);
    } else if (id >= EL_RATING && id < EL_RATING + 6) {
        if (Page == PG_FILMS) Edit.MovieRating = (UCHAR)(id - EL_RATING); else Edit.GameRating = (UCHAR)(id - EL_RATING);
        Dirty = TRUE;
    } else if (id == EL_UNRATED) {
        if (Page == PG_FILMS) Edit.MovieUnrated = !Edit.MovieUnrated; else Edit.GameUnrated = !Edit.GameUnrated;
        Dirty = TRUE;
    } else if (id >= EL_ROWCOMBO && id < EL_ROWCOMBO + MAX_ROWS) {
        ComboRow = id - EL_ROWCOMBO;
        OfcListOpen(w, ComboRect(c, ComboRow), id, (Page == PG_FILMS ? FAMILY_MOVIE_LEVELS : FAMILY_GAME_LEVELS) + 1,
                    ListText, Rows[ComboRow].Rating + 1, 22, 150);
    } else if (id >= EL_ROW && id < EL_ROW + MAX_ROWS) {
        Rows[id - EL_ROW].On = !Rows[id - EL_ROW].On;
        SaveBlocked();
        Dirty = TRUE;
    } else if (id == EL_CHECK) { Edit.InstallAsk = !Edit.InstallAsk; Dirty = TRUE; }
    else if (id == EL_SCROLL) { }
    else if (id == EL_BACK) {
        if (Dirty) Save();
        Go(Page == PG_ACCOUNT ? PG_LIST : PG_ACCOUNT);
    } else if (id == EL_OK) {
        if (Page == PG_LIST) { ShCloseWindow(w); return; }
        if (Dirty) Save();
        Go(Page == PG_ACCOUNT ? PG_LIST : PG_ACCOUNT);
    }
    ShInvalidateWindow(w);
}

static VOID Command(int Id, LONG Index)
{
    static const ULONG mins[] = { 0, 30, 60, 90, 120, 180, 240, 300, 360, 480, 600, 720 };
    if (Id == EL_DAYMIN && ComboDay >= 0 && Index < (LONG)ARRAYSIZE(mins)) { Edit.DayMinutes[ComboDay] = mins[Index]; Dirty = TRUE; }
    else if (Id == EL_ROWCOMBO && ComboRow >= 0 && (ULONG)ComboRow < RowCount) {
        int rating = (int)Index - 1;
        Rows[ComboRow].Rating = rating;
        if (Page == PG_FILMS) FamilySetMovieRating(Rows[ComboRow].Path, rating);
        else FamilySetGameRating(Rows[ComboRow].Name, rating);
        Dirty = TRUE;
    }
    ComboRow = -1;
    ShInvalidateWindow(&Win);
}

static BOOLEAN ScrollDragging;
static LONG ScrollGrab;
static VOID Drag(PSHWINDOW w, int id, LONG x, LONG y, DRAG_PHASE Phase)
{
    BOOLEAN Done = Phase == DRAG_END;
    RECT c = ShClientRect(w);
    if (id == EL_GRID && GridDragging) { GridAt(c, x, y, FALSE); if (Done) GridDragging = FALSE; return; }
    if (id == EL_SCROLL) {
        RECT bar = ScrollRect(c);
        LONG total = (LONG)(Page == PG_ACTIVITY ? LogCount : RowCount) * ROW_H, page = bar.bottom - bar.top;
        if (!ScrollDragging) { ScrollDragging = TRUE; ScrollGrab = 12; }
        Scroll = LvScrollDrag(bar, page, total, ScrollGrab, y);
        if (Done) ScrollDragging = FALSE;
        ShInvalidateWindow(w);
    }
}

static VOID Wheel(PSHWINDOW w, LONG Delta)
{
    if (OfcListWheel(w, Delta)) return;
    RECT c = ShClientRect(w), bar = ScrollRect(c);
    LONG total = (LONG)(Page == PG_ACTIVITY ? LogCount : RowCount) * ROW_H, page = bar.bottom - bar.top;
    Scroll = LvClamp(Scroll - Delta * 3 * ROW_H / 120, 0, MAX(0, total - page));
    ShInvalidateWindow(w);
}


static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Up) return;
    if (k->Code == 0x01) { if (OfcOverlayOpen()) OfcOverlaysClose(w); else if (Page != PG_LIST) Click(w, EL_BACK, 0, 0, FALSE); else ShCloseWindow(w); }
}

static BOOLEAN QueryClose(PSHWINDOW w) { UNREFERENCED_PARAMETER(w); if (Dirty && Page != PG_LIST) Save(); return TRUE; }

static VOID OpenNow(VOID)
{
    FamilyLoad();
    Page = PG_LIST;
    ShOpenWindow(&Win);
    ShBringToFront(&Win);
}
static VOID ElevatedFor(PVOID Ctx, BOOLEAN Allowed) { UNREFERENCED_PARAMETER(Ctx); if (Allowed) { Win.Elevated = TRUE; OpenNow(); } }

NTSTATUS ProgramMain(PAPEX_PROGRAM_ARGS Args)
{
    if (Args->FirstRun) {
        Icon = LvIcon(Args, L"FAMILY.AIM");
        IconSmall = LvIcon(Args, L"FAMILY16.AIM");
        Win.Title = "Apex Family Controls";
        Win.Icon = IconSmall ? IconSmall : ShIcons.Users16;
        RECT wa = ShWorkArea();
        LONG ww = 780, wh = MIN(600, wa.bottom - wa.top - 10);
        Win.Rect = MakeRect(wa.left + (wa.right - wa.left - ww) / 2, wa.top + (wa.bottom - wa.top - wh) / 2, ww, wh);
        Win.FixedSize = TRUE;
        Win.Paint = Paint;
        Win.HitTest = HitTest;
        Win.Click = Click;
        Win.Drag = Drag;
        Win.Wheel = Wheel;
        Win.Key = Key;
        Win.QueryClose = QueryClose;
        ShRegisterWindow(&Win);
    }
    if (Win.Open) { ShBringToFront(&Win); return STATUS_SUCCESS; }
    if (Args->Elevated) Win.Elevated = TRUE;
    if (ShIsAdmin() || Win.Elevated) OpenNow();
    else ShElevate("Apex Family Controls", Icon ? Icon : ShIcons.Users, ElevatedFor, NULL);
    return STATUS_SUCCESS;
}
