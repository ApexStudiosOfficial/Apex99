/*
 * smlayout.c - three more Start menus (startmenu.c has Windows 7's and XP's):
 *
 *   Classic   Windows 95's: grey, a banner up the left side with the logo and "ApexOS <edition>"
 *             in white, and menus that cascade out to the side (Programs > Accessories > ...)
 *   Windows 10 (Metro): a narrow rail of buttons on the left, the list of every app from A to Z,
 *             and tiles in the accent colour, in groups
 *   Windows 11 (Fluent): centred and rounded; a search box, a grid of pinned apps, Recommended,
 *             and your name and the power button along the bottom; "All apps" swaps in the list
 *
 * Typing searches in every one of them. Ids are private to each layout, except SM_THUMB (the scroll
 * box shell.c lets you drag) and the page up and down ids of the scroll bar.
 */
#include "shell.h"
#include "smint.h"

/* ================================================================ shared */
static ULONG A(ULONG c, ULONG Alpha) { return (c & 0xFFFFFF) | (Alpha << 24); }

static PCSTR FolderName(int f)
{
    static const PCSTR n[] = { NULL, "Accessories", "Games", "System Tools" };
    return f >= 8 ? ShProgramFolders[f - 8] : n[f];
}

static BOOLEAN FolderHasPrograms(int f)
{
    for (ULONG i = 0; i < ShProgramCount; i++) {
        const SH_PROGRAM *p = &ShPrograms[i];
        if (!ShProgramAvailable(p)) continue;
        if (f >= 8 ? (p->Category == PC_INSTALLED && p->Folder == f - 8) : p->Category == (ULONG)f) return TRUE;
    }
    return FALSE;
}

static BOOLEAN InFolder(const SH_PROGRAM *p, int f)
{
    return f >= 8 ? (p->Category == PC_INSTALLED && p->Folder == f - 8) : p->Category == (ULONG)f;
}

static CHAR Upper(CHAR c) { return c >= 'a' && c <= 'z' ? (CHAR)(c - 32) : c; }
static CHAR LetterOf(PCSTR s)
{
    CHAR c = Upper(s[0]);
    return c >= 'A' && c <= 'Z' ? c : '#';
}

static int CompareNames(PCSTR a, PCSTR b)
{
    for (;; a++, b++) {
        CHAR x = Upper(*a), y = Upper(*b);
        if (x != y || !x) return x - y;
    }
}

/* ---------------------------------------------------------------- the A-to-Z list of apps */
enum { AL_HEADER, AL_PROGRAM, AL_FOLDER, AL_SECTION, AL_EMPTY };
typedef struct { UCHAR Kind, Indent; SHORT Index; CHAR Letter; } AL_ENTRY;
#define AL_MAX 200
static AL_ENTRY Al[AL_MAX];
static int AlCount;
static BOOLEAN AlOpen[8 + SH_MAX_FOLDERS];

static VOID AlAdd(UCHAR Kind, UCHAR Indent, SHORT Index, CHAR Letter)
{
    if (AlCount < AL_MAX) Al[AlCount++] = (AL_ENTRY){ Kind, Indent, Index, Letter };
}

static PCSTR SectionName(int i)
{
    static const PCSTR n[] = { "Most used", "Best match", "Apps", "Settings" };
    return n[i];
}

/* Recent: Windows 10's "Most used" first. Search: the matches instead, best one on top. */
static VOID BuildAppList(PCSTR Search, int Recent)
{
    AlCount = 0;
    if (Search && Search[0]) {
        int best = -1;
        for (ULONG i = 0; i < ShProgramCount && best < 0; i++)            /* a name that starts with it */
            if (ShProgramAvailable(&ShPrograms[i]) && SmMatch(ShPrograms[i].Name, Search) &&
                Upper(ShPrograms[i].Name[0]) == Upper(Search[0])) best = (int)i;
        for (ULONG i = 0; i < ShProgramCount && best < 0; i++)
            if (ShProgramAvailable(&ShPrograms[i]) && (SmMatch(ShPrograms[i].Name, Search) || SmMatch(ShPrograms[i].Exe, Search))) best = (int)i;
        if (best < 0) { AlAdd(AL_EMPTY, 0, 0, 0); return; }
        AlAdd(AL_SECTION, 0, 1, 0);
        AlAdd(AL_PROGRAM, 0, (SHORT)best, 0);
        for (int g = 0; g < 2; g++) {
            BOOLEAN head = FALSE;
            for (ULONG i = 0; i < ShProgramCount; i++) {
                const SH_PROGRAM *p = &ShPrograms[i];
                if ((int)i == best || !ShProgramAvailable(p) || (p->Category == PC_CONTROL) != (g == 1)) continue;
                if (!SmMatch(p->Name, Search) && !SmMatch(p->Exe, Search) && !SmMatch(p->Description, Search)) continue;
                if (!head) { AlAdd(AL_SECTION, 0, (SHORT)(2 + g), 0); head = TRUE; }
                AlAdd(AL_PROGRAM, 0, (SHORT)i, 0);
            }
        }
        return;
    }
    if (Recent) {
        SHORT r[8];
        int n = SmRecent(r, Recent);
        AlAdd(AL_SECTION, 0, 0, 0);
        for (int i = 0; i < n; i++) AlAdd(AL_PROGRAM, 0, r[i], 0);
    }
    /* the top level: the main programs and the folders, by name */
    struct { PCSTR Name; SHORT Index; UCHAR Kind; } top[96];
    int n = 0;
    for (ULONG i = 0; i < ShProgramCount && n < 96; i++)
        if (ShPrograms[i].Category == PC_MAIN && ShProgramAvailable(&ShPrograms[i])) { top[n].Name = ShPrograms[i].Name; top[n].Index = (SHORT)i; top[n++].Kind = AL_PROGRAM; }
    for (int f = 1; f < 8 + (int)ShProgramFolderCount && n < 96; f++) {
        if (f > 3 && f < 8) continue;
        if (!FolderHasPrograms(f)) continue;
        top[n].Name = FolderName(f); top[n].Index = (SHORT)f; top[n++].Kind = AL_FOLDER;
    }
    for (int i = 1; i < n; i++)                                       /* insertion sort, by name */
        for (int j = i; j > 0 && CompareNames(top[j - 1].Name, top[j].Name) > 0; j--) {
            __typeof__(top[0]) t = top[j]; top[j] = top[j - 1]; top[j - 1] = t;
        }
    CHAR last = 0;
    for (int i = 0; i < n; i++) {
        CHAR L = LetterOf(top[i].Name);
        if (L != last) { AlAdd(AL_HEADER, 0, 0, L); last = L; }
        AlAdd(top[i].Kind, 0, top[i].Index, 0);
        if (top[i].Kind == AL_FOLDER && AlOpen[top[i].Index]) {
            SHORT kids[48];
            int k = 0;
            for (ULONG j = 0; j < ShProgramCount && k < 48; j++)
                if (ShProgramAvailable(&ShPrograms[j]) && InFolder(&ShPrograms[j], top[i].Index)) kids[k++] = (SHORT)j;
            for (int a = 1; a < k; a++)
                for (int b = a; b > 0 && CompareNames(ShPrograms[kids[b - 1]].Name, ShPrograms[kids[b]].Name) > 0; b--) {
                    SHORT t = kids[b]; kids[b] = kids[b - 1]; kids[b - 1] = t;
                }
            for (int a = 0; a < k; a++) AlAdd(AL_PROGRAM, 1, kids[a], 0);
        }
    }
}

/* ---------------------------------------------------------------- a scrolled list */
typedef struct {
    LONG Top;                   /* pixels scrolled */
    LONG Total, View;           /* content and window heights */
    LONG Grab;
} SCROLLER;

static VOID ScrollClamp(SCROLLER *S) { S->Top = CLAMP(S->Top, 0, MAX(S->Total - S->View, 0)); }
static BOOLEAN ScrollNeeded(const SCROLLER *S) { return S->Total > S->View; }
static RECT ScrollThumb(const SCROLLER *S, RECT Track)
{
    LONG len = Track.bottom - Track.top, th = MAX(28, len * S->View / MAX(S->Total, 1));
    LONG range = MAX(S->Total - S->View, 1), y = Track.top + (len - th) * S->Top / range;
    return MakeRect(Track.left, y, Track.right - Track.left, th);
}
static VOID ScrollDrag(SCROLLER *S, RECT Track, LONG y)
{
    RECT th = ScrollThumb(S, Track);
    LONG len = Track.bottom - Track.top - (th.bottom - th.top);
    if (len > 0) S->Top = (y - S->Grab - Track.top) * MAX(S->Total - S->View, 0) / len;
    ScrollClamp(S);
}

/* ---------------------------------------------------------------- little glyphs */
static VOID Ring(PSURFACE s, LONG cx, LONG cy, LONG r, ULONG c, BOOLEAN GapTop)
{
    LONG r2o = (2 * r + 1) * (2 * r + 1), r2i = (2 * r - 3) * (2 * r - 3);
    for (LONG dy = -r; dy <= r; dy++)
        for (LONG dx = -r; dx <= r; dx++) {
            LONG d = (2 * dx) * (2 * dx) + (2 * dy) * (2 * dy);
            if (d > r2o || d < r2i) continue;
            if (GapTop && dy < -r / 3 && dx >= -r / 2 && dx <= r / 2) continue;
            GdiFillRect(s, MakeRect(cx + dx, cy + dy, 1, 1), c);
        }
}

static VOID GlyphPower(PSURFACE s, LONG cx, LONG cy, ULONG c)
{
    Ring(s, cx, cy, 7, c, TRUE);
    GdiFillRect(s, MakeRect(cx, cy - 8, 1, 8), c);
}

static VOID GlyphGear(PSURFACE s, LONG cx, LONG cy, ULONG c)
{
    Ring(s, cx, cy, 5, c, FALSE);
    Ring(s, cx, cy, 2, c, FALSE);
    static const signed char t[8][2] = { { 0, -7 }, { 0, 7 }, { -7, 0 }, { 7, 0 }, { -5, -5 }, { 5, 5 }, { -5, 5 }, { 5, -5 } };
    for (int i = 0; i < 8; i++) GdiFillRect(s, MakeRect(cx + t[i][0] - 1, cy + t[i][1] - 1, 3, 3), c);
}

static VOID GlyphDoc(PSURFACE s, LONG cx, LONG cy, ULONG c)
{
    LONG x = cx - 5, y = cy - 7;
    GdiFillRect(s, MakeRect(x, y, 7, 1), c);
    GdiFillRect(s, MakeRect(x, y, 1, 15), c);
    GdiFillRect(s, MakeRect(x, y + 14, 11, 1), c);
    GdiFillRect(s, MakeRect(x + 10, y + 4, 1, 11), c);
    GdiLine(s, x + 6, y, x + 10, y + 4, c);
}

static VOID GlyphPicture(PSURFACE s, LONG cx, LONG cy, ULONG c)
{
    LONG x = cx - 8, y = cy - 6;
    GdiRoundFrame(s, MakeRect(x, y, 16, 12), 0, c);
    GdiLine(s, x + 2, y + 9, x + 6, y + 5, c);
    GdiLine(s, x + 6, y + 5, x + 9, y + 8, c);
    GdiLine(s, x + 9, y + 8, x + 11, y + 6, c);
    GdiLine(s, x + 11, y + 6, x + 14, y + 9, c);
    GdiFillRect(s, MakeRect(x + 11, y + 2, 2, 2), c);
}

static VOID GlyphMenu(PSURFACE s, LONG cx, LONG cy, ULONG c)
{
    for (int i = -1; i <= 1; i++) GdiFillRect(s, MakeRect(cx - 8, cy + i * 5, 16, 1), c);
}

enum { CH_RIGHT, CH_DOWN, CH_UP, CH_LEFT };
static VOID GlyphChevron(PSURFACE s, LONG x, LONG y, int Dir, ULONG c)
{
    for (LONG i = 0; i < 4; i++) {
        switch (Dir) {
        case CH_DOWN: GdiFillRect(s, MakeRect(x + i, y + i, 1, 1), c); GdiFillRect(s, MakeRect(x + 7 - i, y + i, 1, 1), c); break;
        case CH_UP: GdiFillRect(s, MakeRect(x + i, y + 3 - i, 1, 1), c); GdiFillRect(s, MakeRect(x + 7 - i, y + 3 - i, 1, 1), c); break;
        case CH_LEFT: GdiFillRect(s, MakeRect(x + 3 - i, y + i, 1, 1), c); GdiFillRect(s, MakeRect(x + 3 - i, y + 7 - i, 1, 1), c); break;
        default: GdiFillRect(s, MakeRect(x + i, y + i, 1, 1), c); GdiFillRect(s, MakeRect(x + i, y + 7 - i, 1, 1), c); break;
        }
    }
}

static VOID GlyphSearch(PSURFACE s, LONG x, LONG y, ULONG c)
{
    Ring(s, x + 5, y + 5, 5, c, FALSE);
    for (LONG i = 0; i < 4; i++) GdiFillRect(s, MakeRect(x + 9 + i, y + 9 + i, 2, 2), c);
}

/* the user's picture, round-cornered */
static VOID UserPicture(PSURFACE s, RECT r)
{
    GdiDrawImageScaled(s, ShUserPicture(ShUserPictureIndex), r, 255);
    GdiRoundFrame(s, InflateRectR(r, 1), (r.right - r.left) / 2, ARGB(90, 128, 128, 128));
}

static VOID LaunchIndex(int Program)
{
    if (Program < 0 || (ULONG)Program >= ShProgramCount) return;
    ShCloseStartMenu();
    ShLaunchProgram(&ShPrograms[Program]);
}

/* typing goes to the search box: TRUE when the key was text editing */
static BOOLEAN SearchKey(SH_EDIT *E, PKEY_EVENT k)
{
    ULONG before = E->Len;
    CHAR old[260];
    strcpy(old, E->Text);
    if (!ShEditKey(E, k)) return FALSE;
    return E->Len != before || strcmp(old, E->Text) || TRUE;
}

static VOID RunSearchText(SH_EDIT *E)
{
    if (!E->Len) return;
    CHAR cmd[260];
    strcpy(cmd, E->Text);
    ShCloseStartMenu();
    if (!ShLaunch(cmd)) {
        CHAR m[320];
        _snprintf(m, sizeof(m), "ApexOS cannot find '%s'. Make sure you typed the name correctly, and then try again.", cmd);
        ShErrorBox(NULL, "Run", m);
    }
}

/* ================================================================ Classic: Windows 95's */
#define C9_BANNER   21
#define C9_MAINW    200
#define C9_ROW      34
#define C9_SUBROW   22
#define C9_SEP      8
#define C9_LEVELS   4
#define C9_ITEMS    48

enum { C9_PROGRAMS, C9_DOCUMENTS, C9_SETTINGS, C9_FIND, C9_HELP, C9_RUN, C9_SEP1, C9_LOGOFF, C9_SHUTDOWN, C9_MAINCOUNT };
enum { CI_PROGRAM, CI_FOLDER, CI_SUB, CI_ACTION, CI_SEP };             /* what an item is */
enum { CA_DOCS, CA_PICS, CA_COMPUTER, CA_CPANEL, CA_TASKBAR, CA_THEMES, CA_PRINT, CA_FINDFILES, CA_FINDPROG, CA_HELP };

typedef struct { UCHAR Kind; SHORT Index; } C9_ITEM;     /* Index: a program, a folder (category, 8+), a submenu or an action */
typedef struct { int Count; C9_ITEM I[C9_ITEMS]; LONG Width, Height; RECT Rect; int Parent; } C9_MENU;

static C9_MENU C9[C9_LEVELS];          /* [0] the main menu, [1..] the open cascades */
static int C9Open[C9_LEVELS];          /* in each menu, the item whose cascade is open (-1 none) */
static int C9Levels;                   /* menus shown */
static int C9KeyLevel, C9KeySel;       /* the keyboard's place */

enum { C9S_PROGRAMS = 1, C9S_DOCUMENTS, C9S_SETTINGS, C9S_FIND };    /* submenu kinds (CI_SUB) */

static PCSTR C9ActionText(int a)
{
    static const PCSTR t[] = { "Documents", "Pictures", "Computer", "Control Panel", "Taskbar & Start Menu...", "Themes...",
                               "Printers", "Files or Folders...", "Programs...", "Help" };
    return t[a];
}

static PAPXIMAGE C9ActionIcon(int a)
{
    switch (a) {
    case CA_DOCS: return ShIcons.Folder16;
    case CA_PICS: return ShIcons.Picture16;
    case CA_COMPUTER: return ShIcons.Pc16;
    case CA_CPANEL: return ShIcons.CPanel16;
    case CA_TASKBAR: return ShIcons.Taskbar16;
    case CA_THEMES: return ShIcons.Palette16;
    case CA_FINDFILES: return ShIcons.Folder16;
    case CA_FINDPROG: return ShIcons.Cmd16;
    default: return ShIcons.Doc16;
    }
}

static PCSTR C9MainText(int i)
{
    static CHAR logoff[64];
    switch (i) {
    case C9_PROGRAMS: return "Programs";
    case C9_DOCUMENTS: return "Documents";
    case C9_SETTINGS: return "Settings";
    case C9_FIND: return "Find";
    case C9_HELP: return "Help";
    case C9_RUN: return "Run...";
    case C9_LOGOFF: _snprintf(logoff, sizeof(logoff), "Log Off %s...", SmUserName()); return logoff;
    case C9_SHUTDOWN: return "Shut Down...";
    }
    return "";
}

static PAPXIMAGE C9MainIcon(int i)
{
    switch (i) {
    case C9_PROGRAMS: return ShIcons.Folder;
    case C9_DOCUMENTS: return ShIcons.Doc;
    case C9_SETTINGS: return ShIcons.CPanel;
    case C9_FIND: return ShIcons.Folder;
    case C9_HELP: return ShIcons.MbQuestion ? ShIcons.MbQuestion : ShIcons.Doc;
    case C9_RUN: return ShIcons.Cmd;
    case C9_LOGOFF: return ShIcons.Users;
    case C9_SHUTDOWN: return ShIcons.Pc;
    }
    return NULL;
}

static PCSTR C9ItemText(const C9_ITEM *it)
{
    switch (it->Kind) {
    case CI_PROGRAM: return ShPrograms[it->Index].Name;
    case CI_FOLDER: return FolderName(it->Index);
    case CI_ACTION: return C9ActionText(it->Index);
    }
    return "";
}

static VOID C9Fill(C9_MENU *M, int Kind, int Folder)
{
    M->Count = 0;
#define ADD(k, i) do { if (M->Count < C9_ITEMS) M->I[M->Count++] = (C9_ITEM){ (UCHAR)(k), (SHORT)(i) }; } while (0)
    if (Kind == C9S_PROGRAMS || Folder) {
        /* folders first, then the programs, each by name (Windows 95's order) */
        if (Kind == C9S_PROGRAMS)
            for (int f = 1; f < 8 + (int)ShProgramFolderCount; f++) {
                if (f > 3 && f < 8) continue;
                if (FolderHasPrograms(f)) ADD(CI_FOLDER, f);
            }
        int first = M->Count;
        for (ULONG i = 0; i < ShProgramCount; i++) {
            const SH_PROGRAM *p = &ShPrograms[i];
            if (!ShProgramAvailable(p)) continue;
            if (Kind == C9S_PROGRAMS ? p->Category == PC_MAIN : InFolder(p, Folder)) ADD(CI_PROGRAM, i);
        }
        for (int a = first + 1; a < M->Count; a++)
            for (int b = a; b > first && CompareNames(ShPrograms[M->I[b - 1].Index].Name, ShPrograms[M->I[b].Index].Name) > 0; b--) {
                C9_ITEM t = M->I[b]; M->I[b] = M->I[b - 1]; M->I[b - 1] = t;
            }
    } else if (Kind == C9S_DOCUMENTS) {
        ADD(CI_ACTION, CA_DOCS); ADD(CI_ACTION, CA_PICS); ADD(CI_SEP, 0); ADD(CI_ACTION, CA_COMPUTER);
    } else if (Kind == C9S_SETTINGS) {
        ADD(CI_ACTION, CA_CPANEL); ADD(CI_ACTION, CA_TASKBAR); ADD(CI_ACTION, CA_THEMES);
    } else if (Kind == C9S_FIND) {
        ADD(CI_ACTION, CA_FINDFILES); ADD(CI_ACTION, CA_FINDPROG);
    }
#undef ADD
    LONG w = 150;
    M->Height = 4;
    for (int i = 0; i < M->Count; i++) {
        if (M->I[i].Kind == CI_SEP) { M->Height += C9_SEP; continue; }
        M->Height += C9_SUBROW;
        w = MAX(w, FontMeasure(Apxw.FontUi, C9ItemText(&M->I[i])) + 64);
    }
    if (!M->Count) M->Height += C9_SUBROW;                  /* "(Empty)" */
    M->Width = MIN(w, 300);
}

static LONG C9MainHeight(VOID)
{
    LONG h = 6;
    for (int i = 0; i < C9_MAINCOUNT; i++) h += i == C9_SEP1 ? C9_SEP : C9_ROW;
    return h;
}

/* where each menu is: the main one at the bottom left, each cascade beside its item, kept on screen */
static VOID C9Layout(RECT m)
{
    C9[0].Width = C9_MAINW;
    C9[0].Height = C9MainHeight();
    C9[0].Rect = MakeRect(m.left, m.bottom - C9[0].Height, C9_MAINW, C9[0].Height);
    for (int l = 1; l < C9Levels; l++) {
        C9_MENU *P = &C9[l - 1], *M = &C9[l];
        int item = C9Open[l - 1];
        LONG y = P->Rect.top + 3;
        if (l == 1) for (int i = 0; i < item; i++) y += i == C9_SEP1 ? C9_SEP : C9_ROW;
        else for (int i = 0; i < item; i++) y += P->I[i].Kind == CI_SEP ? C9_SEP : C9_SUBROW;
        y -= 3;
        if (y + M->Height > m.bottom) y = m.bottom - M->Height;
        if (y < m.top) y = m.top;
        M->Rect = MakeRect(P->Rect.right - 3, y, M->Width, M->Height);
    }
}

static int C9Width(VOID)
{
    LONG w = C9_MAINW;
    for (int l = 1; l < C9Levels; l++) w += C9[l].Width - 3;
    return w + 2;
}

static LONG C9Height(VOID)
{
    /* tall enough for every cascade, wherever it opens */
    LONG h = C9MainHeight();
    for (int l = 1; l < C9Levels; l++) h = MAX(h, C9[l].Height);
    return MIN(h, (LONG)Apxw.Height - 40);
}

static LONG C9W(VOID) { return C9Width(); }
static LONG C9H(VOID) { return C9Height(); }

static VOID C9CloseFrom(int Level)
{
    if (Level < 1) Level = 1;
    if (C9Levels > Level) { ShInvalidateStartMenu(); C9Levels = Level; }
    for (int l = Level - 1; l < C9_LEVELS; l++) C9Open[l] = -1;
}

/* open the cascade of item i in menu l */
static BOOLEAN C9OpenSub(int l, int i)
{
    if (l + 1 >= C9_LEVELS) return FALSE;
    int kind = 0, folder = 0;
    if (l == 0) {
        if (i == C9_PROGRAMS) kind = C9S_PROGRAMS;
        else if (i == C9_DOCUMENTS) kind = C9S_DOCUMENTS;
        else if (i == C9_SETTINGS) kind = C9S_SETTINGS;
        else if (i == C9_FIND) kind = C9S_FIND;
        else return FALSE;
    } else {
        if (C9[l].I[i].Kind != CI_FOLDER) return FALSE;
        folder = C9[l].I[i].Index;
    }
    if (C9Open[l] == i && C9Levels > l + 1) return TRUE;
    ShInvalidateStartMenu();                       /* the old cascades' place */
    C9Levels = l + 1;
    for (int k = l; k < C9_LEVELS; k++) C9Open[k] = -1;
    C9Open[l] = i;
    C9Fill(&C9[l + 1], kind, folder);
    C9[l + 1].Parent = i;
    C9Levels = l + 2;
    ShInvalidateStartMenu();                       /* the new size */
    return TRUE;
}

static RECT C9ItemRect(int l, int i)
{
    C9_MENU *M = &C9[l];
    LONG y = M->Rect.top + 3;
    if (l == 0) {
        for (int k = 0; k < i; k++) y += k == C9_SEP1 ? C9_SEP : C9_ROW;
        return MakeRect(M->Rect.left + C9_BANNER + 3, y, M->Rect.right - M->Rect.left - C9_BANNER - 6, i == C9_SEP1 ? C9_SEP : C9_ROW);
    }
    for (int k = 0; k < i; k++) y += M->I[k].Kind == CI_SEP ? C9_SEP : C9_SUBROW;
    return MakeRect(M->Rect.left + 3, y, M->Rect.right - M->Rect.left - 6, M->I[i].Kind == CI_SEP ? C9_SEP : C9_SUBROW);
}

static int C9Count(int l) { return l == 0 ? C9_MAINCOUNT : C9[l].Count; }
static BOOLEAN C9IsSep(int l, int i) { return l == 0 ? i == C9_SEP1 : C9[l].I[i].Kind == CI_SEP; }
static BOOLEAN C9HasSub(int l, int i)
{
    if (l == 0) return i <= C9_FIND;
    return C9[l].I[i].Kind == CI_FOLDER;
}
static BOOLEAN C9Disabled(int l, int i)
{
    if (l == 0) return i == C9_LOGOFF && !ShAccountsAvailable();
    return C9[l].I[i].Kind == CI_ACTION && (C9[l].I[i].Index == CA_PRINT);
}

static VOID C9Opened(VOID)
{
    C9Levels = 1;
    for (int l = 0; l < C9_LEVELS; l++) C9Open[l] = -1;
    C9KeyLevel = 0;
    C9KeySel = -1;
}

static int C9HitTest(RECT m, LONG x, LONG y)
{
    C9Layout(m);
    for (int l = C9Levels - 1; l >= 0; l--) {
        if (!PtInRect(&C9[l].Rect, x, y)) continue;
        for (int i = 0; i < C9Count(l); i++) {
            RECT r = C9ItemRect(l, i);
            if (!PtInRect(&r, x, y) || C9IsSep(l, i)) continue;
            /* pointing opens a cascade, and closes the ones further out (like Windows 95, minus the delay) */
            if (C9HasSub(l, i)) C9OpenSub(l, i);
            else if (C9Levels > l + 1) C9CloseFrom(l + 1);
            C9KeyLevel = l;
            C9KeySel = i;
            return 1000 + l * 100 + i;
        }
        return 0;
    }
    return 0;
}

static VOID C9Invalidate(RECT m, int Id)
{
    C9Layout(m);
    if (Id < 1000) return;
    int l = (Id - 1000) / 100, i = (Id - 1000) % 100;
    if (l < C9Levels && i < C9Count(l)) ShInvalidate(C9ItemRect(l, i));
}

/* "ApexOS Ultimate" up the banner, bottom to top, in white */
static VOID C9Banner(PSURFACE s, RECT b)
{
    if (ShLook == LOOK_80S) GdiFillRect(s, b, RGB(0, 0, 170));
    else if (ShLook == LOOK_MAC84) GdiFillRect(s, b, RGB(0, 0, 0));
    else if (ShLook == LOOK_Y2K) GdiGradientRect(s, b, RGB(58, 110, 165), RGB(10, 36, 106));
    else GdiGradientRect(s, b, RGB(16, 132, 208), RGB(0, 0, 128));
    PCSTR ed = ShEffectiveEdition() >= 0 ? ShEditionNames[ShEffectiveEdition()] : NULL;
    LONG w1 = FontMeasure(Apxw.FontUiBold, "ApexOS"), w2 = ed ? FontMeasure(Apxw.FontUi, ed) + 6 : 0;
    LONG tw = w1 + w2 + 4, th = b.right - b.left;
    PSURFACE t = GdiCreateSurface(tw, th);
    if (t) {
        GdiFillRect(t, MakeRect(0, 0, tw, th), RGB(0, 0, 0));
        FontDraw(t, Apxw.FontUiBold, 0, th - 6, "ApexOS", RGB(255, 255, 255));
        if (ed) FontDraw(t, Apxw.FontUi, w1 + 6, th - 6, ed, RGB(255, 255, 255));
        /* turned a quarter to the left: the text's x goes up the banner from just above the logo */
        LONG baseY = b.bottom - 26;
        for (LONG ty = 0; ty < th; ty++)
            for (LONG tx = 0; tx < tw; tx++) {
                ULONG cov = t->Bits[ty * t->Stride + tx] & 0xFF;
                if (!cov) continue;
                LONG dx = b.left + ty, dy = baseY - tx;
                if (dy < b.top + 2) continue;
                GdiFillRect(s, MakeRect(dx, dy, 1, 1), ARGB(cov, 255, 255, 255));
            }
        GdiFreeSurface(t);
    }
    /* the logo, white, at the foot */
    PAPXIMAGE logo = NULL;
    {
        static PAPXIMAGE white;
        static BOOLEAN tried;
        if (!tried) {
            tried = TRUE;
            PVOID d; ULONG n;
            if (NT_SUCCESS(IoReadWholeFile(L"\\SystemRoot\\SYSTEM32\\LOGOS\\METRO.AIM", &d, &n)) && !(white = ImgFromBuffer(d, n))) ExFreePool(d);
        }
        logo = white;
    }
    if (logo) GdiDrawImageScaled(s, logo, MakeRect(b.left + 2, b.bottom - 20, 17, 17), 255);
}

static VOID C9Etch(PSURFACE s, RECT r)
{
    LONG y = (r.top + r.bottom) / 2 - 1;
    GdiFillRect(s, MakeRect(r.left + 2, y, r.right - r.left - 4, 1), RGB(128, 128, 128));
    GdiFillRect(s, MakeRect(r.left + 2, y + 1, r.right - r.left - 4, 1), RGB(255, 255, 255));
}

static VOID C9Arrow(PSURFACE s, LONG x, LONG cy, ULONG c)
{
    for (LONG i = 0; i < 4; i++) GdiFillRect(s, MakeRect(x + i, cy - 3 + i, 1, 7 - 2 * i), c);
}

static VOID C9Text(PSURFACE s, PAPXFONT f, LONG x, LONG y, PCSTR t, BOOLEAN Hot, BOOLEAN Disabled, LONG MaxW)
{
    if (Disabled && !Hot) {                          /* Windows 95's embossed grey */
        FontDrawFit(s, f, x + 1, y + 1, t, RGB(255, 255, 255), MaxW);
        FontDrawFit(s, f, x, y, t, RGB(128, 128, 128), MaxW);
    } else FontDrawFit(s, f, x, y, t, Disabled ? RGB(160, 160, 160) : Hot ? RGB(255, 255, 255) : RGB(0, 0, 0), MaxW);
}

static VOID C9Paint(PSURFACE s, RECT m, int Hot, int Pressed)
{
    UNREFERENCED_PARAMETER(Pressed);
    C9Layout(m);
    for (int l = 0; l < C9Levels; l++) {
        C9_MENU *M = &C9[l];
        RECT r = M->Rect;
        GdiFillRect(s, r, StyClassicFace());
        StyBevel(s, r, TRUE);
        if (l == 0) C9Banner(s, MakeRect(r.left + 3, r.top + 3, C9_BANNER, r.bottom - r.top - 6));
        if (l > 0 && !M->Count) {
            FontDraw(s, Apxw.FontUi, r.left + 30, r.top + 18, "(Empty)", RGB(128, 128, 128));
            continue;
        }
        for (int i = 0; i < C9Count(l); i++) {
            RECT ir = C9ItemRect(l, i);
            if (C9IsSep(l, i)) { C9Etch(s, ir); continue; }
            BOOLEAN hot = Hot == 1000 + l * 100 + i || C9Open[l] == i || (C9KeyLevel == l && C9KeySel == i);
            BOOLEAN dis = C9Disabled(l, i);
            if (hot) GdiFillRect(s, ir, StyClassicHot());
            if (l == 0) {
                PAPXIMAGE ic = C9MainIcon(i);
                if (ic) GdiDrawImageScaled(s, ic, MakeRect(ir.left + 4, ir.top + 1, 32, 32), dis ? 120 : 255);
                C9Text(s, Apxw.FontUi, ir.left + 44, ir.top + 21, C9MainText(i), hot, dis, ir.right - ir.left - 60);
            } else {
                const C9_ITEM *it = &M->I[i];
                PAPXIMAGE ic = it->Kind == CI_PROGRAM ? *ShPrograms[it->Index].Icon : it->Kind == CI_FOLDER ? ShIcons.Folder16 : C9ActionIcon(it->Index);
                if (ic) GdiDrawImageScaled(s, ic, MakeRect(ir.left + 3, ir.top + 3, 16, 16), dis ? 120 : 255);
                C9Text(s, Apxw.FontUi, ir.left + 26, ir.top + 16, C9ItemText(it), hot, dis, ir.right - ir.left - 44);
            }
            if (C9HasSub(l, i)) C9Arrow(s, ir.right - 12, (ir.top + ir.bottom) / 2, hot ? RGB(255, 255, 255) : RGB(0, 0, 0));
        }
    }
}

static VOID C9Action(int a)
{
    ShCloseStartMenu();
    switch (a) {
    case CA_DOCS: SmOpenUserFolder(L"Documents"); break;
    case CA_PICS: SmOpenUserFolder(L"Pictures"); break;
    case CA_COMPUTER: ShLaunchProgram(ShFindProgram("explorer.exe")); break;
    case CA_CPANEL: ShLaunchProgram(ShFindProgram("control.exe")); break;
    case CA_TASKBAR: ShLaunchProgram(ShFindProgram("taskbar")); break;
    case CA_THEMES: ShLaunchProgram(ShFindProgram("personalize")); break;
    case CA_FINDFILES: ShLaunchProgram(ShFindProgram("explorer.exe")); break;
    case CA_FINDPROG: ShShowRunDialog(); break;
    }
}

static BOOLEAN C9Activate(RECT m, int l, int i)
{
    if (l < 0 || l >= C9Levels || i < 0 || i >= C9Count(l) || C9IsSep(l, i) || C9Disabled(l, i)) return TRUE;
    if (C9HasSub(l, i)) { C9OpenSub(l, i); C9KeyLevel = l + 1; C9KeySel = -1; return TRUE; }
    if (l == 0) {
        switch (i) {
        case C9_HELP: ShCloseStartMenu(); ShLaunchProgram(ShFindProgram("msinfo32.exe")); break;
        case C9_RUN: ShCloseStartMenu(); ShShowRunDialog(); break;
        case C9_LOGOFF: ShCloseStartMenu(); ShPowerCommand(SM_CMD_LOGOFF); break;
        case C9_SHUTDOWN: {
            C9Layout(m);
            RECT r = C9ItemRect(0, i);
            SmPowerMenu(r.right - 4, r.top);
            break;
        }
        }
        return TRUE;
    }
    const C9_ITEM *it = &C9[l].I[i];
    if (it->Kind == CI_PROGRAM) LaunchIndex(it->Index);
    else if (it->Kind == CI_ACTION) C9Action(it->Index);
    return TRUE;
}

static BOOLEAN C9Click(RECT m, int Id)
{
    if (Id < 1000) return FALSE;
    return C9Activate(m, (Id - 1000) / 100, (Id - 1000) % 100);
}

static BOOLEAN C9Key(RECT m, PKEY_EVENT k)
{
    C9Layout(m);
    int l = MIN(C9KeyLevel, C9Levels - 1), n = C9Count(l);
    if (k->Code == 0x01 && !k->E0) {                       /* Esc: back out one menu, then close */
        if (C9Levels > 1) { C9KeyLevel = C9Levels - 2; C9KeySel = C9Open[C9KeyLevel]; C9CloseFrom(C9Levels - 1); ShInvalidateStartMenu(); return TRUE; }
        return FALSE;
    }
    if (k->E0 && (k->Code == 0x48 || k->Code == 0x50)) {   /* Up, Down */
        int dir = k->Code == 0x48 ? -1 : 1, i = C9KeySel;
        for (int t = 0; t < n; t++) {
            i = i < 0 ? (dir > 0 ? 0 : n - 1) : (i + dir + n) % n;
            if (!C9IsSep(l, i)) break;
        }
        C9KeyLevel = l;
        C9KeySel = i;
        if (C9Levels > l + 1) C9CloseFrom(l + 1);
        ShInvalidateStartMenu();
        return TRUE;
    }
    if (k->E0 && k->Code == 0x4D) {                        /* Right: into a cascade */
        if (C9KeySel >= 0 && C9HasSub(l, C9KeySel)) { C9OpenSub(l, C9KeySel); C9KeyLevel = l + 1; C9KeySel = 0; ShInvalidateStartMenu(); }
        return TRUE;
    }
    if (k->E0 && k->Code == 0x4B) {                        /* Left: out of one */
        if (l > 0) { C9KeyLevel = l - 1; C9KeySel = C9Open[l - 1]; C9CloseFrom(l); ShInvalidateStartMenu(); }
        return TRUE;
    }
    if (k->Code == 0x1C) return C9Activate(m, l, C9KeySel);
    /* a letter: the next item starting with it */
    CHAR ch = k->Ch;
    if (ch >= 'a' && ch <= 'z') ch -= 32;
    if (ch >= 'A' && ch <= 'Z') {
        for (int t = 1; t <= n; t++) {
            int i = ((C9KeySel < 0 ? -1 : C9KeySel) + t + n) % n;
            if (C9IsSep(l, i)) continue;
            PCSTR text = l == 0 ? C9MainText(i) : C9ItemText(&C9[l].I[i]);
            if (Upper(text[0]) == ch) { C9KeySel = i; C9KeyLevel = l; ShInvalidateStartMenu(); break; }
        }
        return TRUE;
    }
    return FALSE;
}

static VOID C9Context(RECT m, int Id, LONG x, LONG y)
{
    UNREFERENCED_PARAMETER(m);
    if (Id < 1000) return;
    int l = (Id - 1000) / 100, i = (Id - 1000) % 100;
    if (l > 0 && l < C9Levels && i < C9[l].Count && C9[l].I[i].Kind == CI_PROGRAM) SmProgramMenu(C9[l].I[i].Index, x, y);
}

static VOID C9Wheel(RECT m, LONG d) { UNREFERENCED_PARAMETER(m); UNREFERENCED_PARAMETER(d); }
static VOID C9Thumb(RECT m, LONG y) { UNREFERENCED_PARAMETER(m); UNREFERENCED_PARAMETER(y); }

const SM_LAYOUT SmClassicLayout = { C9W, C9H, C9Opened, C9Paint, C9HitTest, C9Invalidate, C9Click, C9Key, C9Context, C9Wheel, C9Thumb, C9Thumb };

/* ================================================================ Windows 10 (Metro) */
#define W10_W       668
#define W10_H       560
#define W10_RAIL    48
#define W10_LIST    252
#define W10_ROW     36
#define W10_HEAD    34
#define W10_TILE    98
#define W10_GAP     4

enum { W10_RAILBTN = 2000, W10_ROWS = 2100, W10_TILES = 2400 };
enum { RB_MENU, RB_USER, RB_DOCS, RB_PICS, RB_SETTINGS, RB_POWER, RB_COUNT };

static SH_EDIT W10Search;
static SCROLLER W10Scroll;
static BOOLEAN W10Wide;                 /* the rail opened out, with its labels */
static int W10Sel = -1;

static BOOLEAN W10Dark(VOID) { return ShDark; }
static ULONG W10Back(VOID) { return W10Dark() ? RGB(31, 31, 31) : RGB(228, 228, 228); }
static ULONG W10Ink(VOID) { return W10Dark() ? RGB(255, 255, 255) : RGB(0, 0, 0); }
static ULONG W10Dim(VOID) { return W10Dark() ? RGB(170, 170, 170) : RGB(90, 90, 90); }
static ULONG W10HotFill(VOID) { return W10Dark() ? ARGB(40, 255, 255, 255) : ARGB(28, 0, 0, 0); }

static RECT W10ListRect(RECT m) { return (RECT){ m.left + W10_RAIL, m.top + (W10Search.Len ? 52 : 8), m.left + W10_RAIL + W10_LIST, m.bottom - 4 }; }
static RECT W10Track(RECT m) { RECT l = W10ListRect(m); return MakeRect(l.right - 6, l.top + 2, 4, l.bottom - l.top - 4); }
static RECT W10RailButton(RECT m, int k)
{
    LONG y = k == RB_MENU ? m.top + 4 : m.bottom - (RB_COUNT - k) * 48;
    return MakeRect(m.left, y, W10Wide ? 200 : W10_RAIL, 46);
}

static LONG W10RowHeight(int i) { return Al[i].Kind == AL_HEADER || Al[i].Kind == AL_SECTION ? W10_HEAD : W10_ROW; }

/* the tiles: two groups of pinned apps */
static const PCSTR W10TileExes[2][6] = {
    { "explorer.exe", "iexplore.exe", "notepad.exe", "mspaint.exe", "control.exe", "taskmgr.exe" },
    { "wmplayer.exe", "photos.exe", "ehshell.exe", "sol.exe", "winmine.exe", "pinball.exe" },
};
static const PCSTR W10Groups[2] = { "Productivity", "Play & explore" };
static int W10Tiles[2][6];
static int W10TileCount[2];

static VOID W10BuildTiles(VOID)
{
    for (int g = 0; g < 2; g++) {
        W10TileCount[g] = 0;
        for (int i = 0; i < 6; i++) {
            const SH_PROGRAM *p = ShFindProgram(W10TileExes[g][i]);
            if (p && ShProgramAvailable(p)) W10Tiles[g][W10TileCount[g]++] = (int)(p - ShPrograms);
        }
    }
}

static RECT W10TileRect(RECT m, int g, int i)
{
    LONG x0 = m.left + W10_RAIL + W10_LIST + 16, y = m.top + 14;
    for (int k = 0; k < g; k++) y += 30 + ((W10TileCount[k] + 2) / 3) * (W10_TILE + W10_GAP) + 10;
    y += 30;
    return MakeRect(x0 + (i % 3) * (W10_TILE + W10_GAP), y + (i / 3) * (W10_TILE + W10_GAP), W10_TILE, W10_TILE);
}

static VOID W10Build(RECT m)
{
    BuildAppList(W10Search.Text, W10Search.Len ? 0 : 5);
    RECT l = W10ListRect(m);
    W10Scroll.View = l.bottom - l.top;
    W10Scroll.Total = 0;
    for (int i = 0; i < AlCount; i++) W10Scroll.Total += W10RowHeight(i);
    ScrollClamp(&W10Scroll);
    W10BuildTiles();
}

static RECT W10RowRect(RECT m, int i)
{
    RECT l = W10ListRect(m);
    LONG y = l.top - W10Scroll.Top;
    for (int k = 0; k < i; k++) y += W10RowHeight(k);
    return MakeRect(l.left + 4, y, l.right - l.left - 14, W10RowHeight(i));
}

static LONG W10W(VOID) { return W10_W; }
static LONG W10H(VOID) { return MIN(W10_H, (LONG)Apxw.Height - 60); }

static VOID W10Opened(VOID)
{
    ShEditSet(&W10Search, "", FALSE);
    W10Scroll.Top = 0;
    W10Wide = FALSE;
    W10Sel = -1;
}

static int W10HitTest(RECT m, LONG x, LONG y)
{
    W10Build(m);
    for (int k = 0; k < RB_COUNT; k++) {
        RECT r = W10RailButton(m, k);
        if (PtInRect(&r, x, y)) return W10_RAILBTN + k;
    }
    if (W10Wide && x < m.left + 200) return 0;
    RECT l = W10ListRect(m);
    if (ScrollNeeded(&W10Scroll)) {
        RECT t = W10Track(m), th = ScrollThumb(&W10Scroll, t);
        t.left -= 4; t.right += 2;
        if (PtInRect(&t, x, y)) return y < th.top ? SM_PAGEUP : y >= th.bottom ? SM_PAGEDOWN : SM_THUMB;
    }
    if (PtInRect(&l, x, y))
        for (int i = 0; i < AlCount; i++) {
            RECT r = W10RowRect(m, i);
            if (PtInRect(&r, x, y)) return Al[i].Kind == AL_PROGRAM || Al[i].Kind == AL_FOLDER ? W10_ROWS + i : 0;
        }
    for (int g = 0; g < 2; g++)
        for (int i = 0; i < W10TileCount[g]; i++) {
            RECT r = W10TileRect(m, g, i);
            if (PtInRect(&r, x, y)) return W10_TILES + g * 10 + i;
        }
    return 0;
}

static VOID W10Invalidate(RECT m, int Id) { UNREFERENCED_PARAMETER(Id); ShInvalidate(m); }

static VOID W10Paint(PSURFACE s, RECT m, int Hot, int Pressed)
{
    UNREFERENCED_PARAMETER(Pressed);
    W10Build(m);
    ULONG ink = W10Ink(), dim = W10Dim();
    /* the background: acrylic, the wallpaper blurred through the dark (or light) grey */
    for (LONG i = 8; i >= 1; i--) GdiFillRect(s, (RECT){ m.left - i + 2, m.top - i + 2, m.right + i, m.bottom }, ARGB(6, 0, 0, 0));
    GdiGlass(s, Apxw.WallBlur, m, 0, ShColors.MenuGlass, 80);
    GdiFillRect(s, m, A(W10Back(), ShSettings.Transparency ? 225 : 255));
    GdiFillRect(s, MakeRect(m.left, m.top, W10_RAIL, m.bottom - m.top), W10Dark() ? ARGB(40, 0, 0, 0) : ARGB(16, 0, 0, 0));

    /* the list of apps */
    RECT l = W10ListRect(m), clip = s->Clip, lc;
    if (W10Search.Len) {
        RECT sb = MakeRect(l.left + 8, m.top + 10, l.right - l.left - 16, 32);
        GdiFillRect(s, sb, W10Dark() ? RGB(60, 60, 60) : RGB(255, 255, 255));
        GdiFillRect(s, MakeRect(sb.left, sb.bottom - 2, sb.right - sb.left, 2), ShColors.Accent | 0xFF000000);
        GlyphSearch(s, sb.left + 8, sb.top + 9, dim);
        FontDrawFit(s, Apxw.FontUi, sb.left + 30, sb.top + 21, W10Search.Text, ink, sb.right - sb.left - 40);
    }
    if (IntersectRect(&lc, &clip, &l)) {
        GdiSetClip(s, &lc);
        for (int i = 0; i < AlCount; i++) {
            RECT r = W10RowRect(m, i);
            if (r.bottom < l.top || r.top > l.bottom) continue;
            const AL_ENTRY *e = &Al[i];
            BOOLEAN hot = Hot == W10_ROWS + i || W10Sel == i;
            if (e->Kind == AL_HEADER) {
                CHAR t[2] = { e->Letter, 0 };
                FontDraw(s, Apxw.FontUi, r.left + 12, r.top + 22, t, ink);
                continue;
            }
            if (e->Kind == AL_SECTION) { FontDraw(s, Apxw.FontUiBold, r.left + 12, r.top + 22, SectionName(e->Index), ink); continue; }
            if (e->Kind == AL_EMPTY) { FontDraw(s, Apxw.FontUi, r.left + 12, r.top + 22, "No results.", dim); continue; }
            if (hot) GdiFillRect(s, r, W10HotFill());
            LONG x = r.left + 8 + e->Indent * 20;
            if (e->Kind == AL_FOLDER) {
                GdiFillRect(s, MakeRect(x, r.top + 3, 30, 30), ShColors.Accent | 0xFF000000);
                GdiDrawImageScaled(s, ShIcons.Folder, MakeRect(x + 5, r.top + 8, 20, 20), 255);
                FontDrawFit(s, Apxw.FontUi, x + 42, r.top + 23, FolderName(e->Index), ink, r.right - x - 70);
                GlyphChevron(s, r.right - 22, r.top + 15, AlOpen[e->Index] ? CH_UP : CH_DOWN, dim);
                continue;
            }
            const SH_PROGRAM *p = &ShPrograms[e->Index];
            GdiDrawImageScaled(s, *p->Icon, MakeRect(x + 3, r.top + 6, 24, 24), 255);
            FontDrawFit(s, Apxw.FontUi, x + 42, r.top + 23, p->Name, ink, r.right - x - 46);
        }
        if (ScrollNeeded(&W10Scroll)) {
            RECT th = ScrollThumb(&W10Scroll, W10Track(m));
            BOOLEAN hb = Hot == SM_THUMB || Pressed == SM_THUMB;
            GdiFillRect(s, th, W10Dark() ? ARGB(hb ? 200 : 110, 255, 255, 255) : ARGB(hb ? 160 : 90, 0, 0, 0));
        }
        GdiSetClip(s, &clip);
    }

    /* the tiles */
    for (int g = 0; g < 2; g++) {
        if (!W10TileCount[g]) continue;
        RECT t0 = W10TileRect(m, g, 0);
        FontDraw(s, Apxw.FontUi, t0.left, t0.top - 10, W10Groups[g], ink);
        for (int i = 0; i < W10TileCount[g]; i++) {
            RECT r = W10TileRect(m, g, i);
            const SH_PROGRAM *p = &ShPrograms[W10Tiles[g][i]];
            BOOLEAN hot = Hot == W10_TILES + g * 10 + i;
            ULONG acc = ShColors.Accent | 0xFF000000;
            GdiFillRect(s, r, A(acc, ShSettings.Transparency ? 220 : 255));
            if (hot) {
                GdiFillRect(s, r, ARGB(40, 255, 255, 255));
                GdiRoundFrame(s, r, 0, ARGB(170, 255, 255, 255));
                GdiRoundFrame(s, InflateRectR(r, -1), 0, ARGB(90, 255, 255, 255));
            }
            GdiDrawImageScaled(s, *p->Icon, MakeRect(r.left + (W10_TILE - 40) / 2, r.top + 18, 40, 40), 255);
            FontDrawFit(s, Apxw.FontSmall, r.left + 6, r.bottom - 8, p->Name, RGB(255, 255, 255), W10_TILE - 12);
        }
    }

    /* the rail: over the list when opened out */
    if (W10Wide) {
        RECT wr = MakeRect(m.left, m.top, 200, m.bottom - m.top);
        GdiFillRect(s, (RECT){ wr.right, wr.top, wr.right + 6, wr.bottom }, ARGB(40, 0, 0, 0));
        GdiFillRect(s, wr, A(W10Dark() ? RGB(43, 43, 43) : RGB(242, 242, 242), 250));
    }
    static const PCSTR labels[RB_COUNT] = { "START", NULL, "Documents", "Pictures", "Settings", "Power" };
    for (int k = 0; k < RB_COUNT; k++) {
        RECT r = W10RailButton(m, k);
        if (Hot == W10_RAILBTN + k) GdiFillRect(s, r, W10HotFill());
        LONG cx = r.left + W10_RAIL / 2, cy = (r.top + r.bottom) / 2;
        switch (k) {
        case RB_MENU: GlyphMenu(s, cx, cy, ink); break;
        case RB_USER: UserPicture(s, MakeRect(cx - 12, cy - 12, 24, 24)); break;
        case RB_DOCS: GlyphDoc(s, cx, cy, ink); break;
        case RB_PICS: GlyphPicture(s, cx, cy, ink); break;
        case RB_SETTINGS: GlyphGear(s, cx, cy, ink); break;
        case RB_POWER: GlyphPower(s, cx, cy + 1, ink); break;
        }
        if (W10Wide) FontDraw(s, k == RB_MENU ? Apxw.FontUiBold : Apxw.FontUi, r.left + W10_RAIL + 4, cy + 5, k == RB_USER ? SmUserName() : labels[k], ink);
    }
}

static BOOLEAN W10Click(RECT m, int Id)
{
    W10Build(m);
    if (Id >= W10_TILES) {
        int g = (Id - W10_TILES) / 10, i = (Id - W10_TILES) % 10;
        if (g < 2 && i < W10TileCount[g]) LaunchIndex(W10Tiles[g][i]);
        return TRUE;
    }
    if (Id >= W10_ROWS) {
        int i = Id - W10_ROWS;
        if (i >= AlCount) return TRUE;
        if (Al[i].Kind == AL_FOLDER) { AlOpen[Al[i].Index] = !AlOpen[Al[i].Index]; ShInvalidateStartMenu(); }
        else if (Al[i].Kind == AL_PROGRAM) LaunchIndex(Al[i].Index);
        return TRUE;
    }
    if (Id >= W10_RAILBTN) {
        int k = Id - W10_RAILBTN;
        RECT r = W10RailButton(m, k);
        switch (k) {
        case RB_MENU: W10Wide = !W10Wide; ShInvalidateStartMenu(); break;
        case RB_USER: {
            static SH_MENU_ITEM items[4];
            BOOLEAN acc = ShAccountsAvailable();
            items[0] = (SH_MENU_ITEM){ "Change account settings", SM_CMD_ACCOUNT };
            items[1] = (SH_MENU_ITEM){ "Lock", SM_CMD_LOCK, !acc };
            items[2] = (SH_MENU_ITEM){ "Sign out", SM_CMD_LOGOFF, !acc };
            items[3] = (SH_MENU_ITEM){ "Switch user", SM_CMD_SWITCH, !acc };
            ShShowPopupMenu(NULL, items, 4, r.left + 8, r.top - 4 * 26);
            break;
        }
        case RB_DOCS: ShCloseStartMenu(); SmOpenUserFolder(L"Documents"); break;
        case RB_PICS: ShCloseStartMenu(); SmOpenUserFolder(L"Pictures"); break;
        case RB_SETTINGS: ShCloseStartMenu(); ShLaunchProgram(ShFindProgram("control.exe")); break;
        case RB_POWER: SmPowerMenu(r.left + 8, r.top - 6 * 26); break;
        }
        return TRUE;
    }
    if (Id == SM_PAGEUP || Id == SM_PAGEDOWN) {
        W10Scroll.Top += (Id == SM_PAGEUP ? -1 : 1) * (W10Scroll.View - 40);
        ScrollClamp(&W10Scroll);
        ShInvalidateStartMenu();
        return TRUE;
    }
    return Id == SM_THUMB;
}

static BOOLEAN ListKey(RECT m, PKEY_EVENT k, SH_EDIT *E, int *Sel, SCROLLER *S, RECT (*RowRect)(RECT, int), RECT List, BOOLEAN (*Activate)(int))
{
    if (k->Code == 0x01 && !k->E0) {
        if (E->Len) { ShEditSet(E, "", FALSE); *Sel = -1; S->Top = 0; ShInvalidateStartMenu(); return TRUE; }
        return FALSE;
    }
    if (k->E0 && (k->Code == 0x48 || k->Code == 0x50)) {
        int dir = k->Code == 0x48 ? -1 : 1, i = *Sel;
        for (int t = 0; t < AlCount; t++) {
            i = i < 0 ? (dir > 0 ? 0 : AlCount - 1) : (i + dir + AlCount) % AlCount;
            if (Al[i].Kind == AL_PROGRAM || Al[i].Kind == AL_FOLDER) break;
        }
        *Sel = i;
        RECT r = RowRect(m, i);                                  /* keep it in view */
        if (r.top < List.top) S->Top -= List.top - r.top;
        else if (r.bottom > List.bottom) S->Top += r.bottom - List.bottom;
        ScrollClamp(S);
        ShInvalidateStartMenu();
        return TRUE;
    }
    if (k->Code == 0x1C) {
        if ((*Sel < 0 || *Sel >= AlCount) && E->Len)
            for (int i = 0; i < AlCount; i++) if (Al[i].Kind == AL_PROGRAM) { *Sel = i; break; }
        if (*Sel >= 0 && *Sel < AlCount && Activate(*Sel)) return TRUE;
        RunSearchText(E);
        return TRUE;
    }
    if (SearchKey(E, k)) {
        S->Top = 0;
        *Sel = -1;
        ShInvalidateStartMenu();
        return TRUE;
    }
    return FALSE;
}

static BOOLEAN W10ActivateRow(int i)
{
    if (Al[i].Kind == AL_FOLDER) { AlOpen[Al[i].Index] = !AlOpen[Al[i].Index]; ShInvalidateStartMenu(); return TRUE; }
    if (Al[i].Kind == AL_PROGRAM) { LaunchIndex(Al[i].Index); return TRUE; }
    return FALSE;
}

static BOOLEAN W10Key(RECT m, PKEY_EVENT k)
{
    W10Build(m);
    BOOLEAN had = W10Search.Len != 0;
    BOOLEAN r = ListKey(m, k, &W10Search, &W10Sel, &W10Scroll, W10RowRect, W10ListRect(m), W10ActivateRow);
    if (had != (W10Search.Len != 0)) ShInvalidateStartMenu();
    return r;
}

static VOID W10Context(RECT m, int Id, LONG x, LONG y)
{
    W10Build(m);
    if (Id >= W10_TILES) {
        int g = (Id - W10_TILES) / 10, i = (Id - W10_TILES) % 10;
        if (g < 2 && i < W10TileCount[g]) SmProgramMenu(W10Tiles[g][i], x, y);
    } else if (Id >= W10_ROWS && Id - W10_ROWS < AlCount && Al[Id - W10_ROWS].Kind == AL_PROGRAM) SmProgramMenu(Al[Id - W10_ROWS].Index, x, y);
}

static VOID W10Wheel(RECT m, LONG Delta)
{
    W10Build(m);
    LONG old = W10Scroll.Top;
    W10Scroll.Top -= Delta / 120 * W10_ROW * 3;
    ScrollClamp(&W10Scroll);
    if (W10Scroll.Top != old) ShInvalidateStartMenu();
}

static VOID W10ThumbDown(RECT m, LONG y) { W10Build(m); W10Scroll.Grab = y - ScrollThumb(&W10Scroll, W10Track(m)).top; }
static VOID W10ThumbDrag(RECT m, LONG y)
{
    W10Build(m);
    LONG old = W10Scroll.Top;
    ScrollDrag(&W10Scroll, W10Track(m), y);
    if (old != W10Scroll.Top) ShInvalidateStartMenu();
}

const SM_LAYOUT SmWin10Layout = { W10W, W10H, W10Opened, W10Paint, W10HitTest, W10Invalidate, W10Click, W10Key, W10Context, W10Wheel,
                                  W10ThumbDown, W10ThumbDrag };

/* ================================================================ Windows 11 (Fluent) */
#define W11_W       600
#define W11_H       640
#define W11_COLS    6
#define W11_CELLW   88
#define W11_CELLH   80
#define W11_FOOT    64

enum { W11_SEARCH = 3000, W11_ALLAPPS, W11_BACK, W11_USER, W11_POWER, W11_PINNED = 3100, W11_RECOMMENDED = 3200, W11_ROWS = 3300 };

static SH_EDIT W11Search;
static BOOLEAN W11All;                 /* "All apps" instead of Pinned and Recommended */
static SCROLLER W11Scroll;
static int W11Sel = -1;
static int W11Pins[18], W11PinCount;
static SHORT W11Rec[6];
static int W11RecCount;

static BOOLEAN W11Dark(VOID) { return ShDark; }
static ULONG W11Ink(VOID) { return W11Dark() ? RGB(255, 255, 255) : RGB(26, 26, 26); }
static ULONG W11Dim(VOID) { return W11Dark() ? RGB(170, 170, 170) : RGB(96, 96, 96); }
static ULONG W11Hot(VOID) { return W11Dark() ? ARGB(26, 255, 255, 255) : ARGB(170, 255, 255, 255); }

static const PCSTR W11PinExes[] = { "iexplore.exe", "explorer.exe", "notepad.exe", "mspaint.exe", "photos.exe", "wmplayer.exe",
                                    "control.exe", "taskmgr.exe", "cmd.exe", "sol.exe", "winmine.exe", "pinball.exe",
                                    "ehshell.exe", "msinfo32.exe", "apexsec.exe", "eventvwr.exe", "setup.exe", "garbage" };

static VOID W11BuildPins(VOID)
{
    W11PinCount = 0;
    for (ULONG i = 0; i < ARRAYSIZE(W11PinExes) && W11PinCount < 18; i++) {
        const SH_PROGRAM *p = ShFindProgram(W11PinExes[i]);
        if (p && ShProgramAvailable(p)) {
            BOOLEAN dup = FALSE;
            for (int k = 0; k < W11PinCount; k++) if (W11Pins[k] == (int)(p - ShPrograms)) dup = TRUE;
            if (!dup) W11Pins[W11PinCount++] = (int)(p - ShPrograms);
        }
    }
    W11RecCount = SmRecent(W11Rec, 6);
}

static RECT W11SearchRect(RECT m) { return MakeRect(m.left + 32, m.top + 28, m.right - m.left - 64, 36); }
static RECT W11HeadButton(RECT m) { return MakeRect(m.right - 32 - 92, m.top + 84, 92, 26); }
static RECT W11PinRect(RECT m, int i)
{
    LONG x0 = m.left + (m.right - m.left - W11_COLS * W11_CELLW) / 2;
    return MakeRect(x0 + (i % W11_COLS) * W11_CELLW, m.top + 120 + (i / W11_COLS) * W11_CELLH, W11_CELLW - 4, W11_CELLH - 4);
}
static RECT W11RecRect(RECT m, int i)
{
    LONG w = (m.right - m.left - 64) / 2;
    return MakeRect(m.left + 32 + (i % 2) * w, m.top + 120 + 3 * W11_CELLH + 48 + (i / 2) * 52, w - 8, 48);
}
static RECT W11Foot(RECT m) { return MakeRect(m.left, m.bottom - W11_FOOT, m.right - m.left, W11_FOOT); }
static RECT W11UserRect(RECT m) { RECT f = W11Foot(m); return MakeRect(f.left + 40, f.top + 12, 200, 40); }
static RECT W11PowerRect(RECT m) { RECT f = W11Foot(m); return MakeRect(f.right - 40 - 40, f.top + 12, 40, 40); }
static BOOLEAN W11Listing(VOID) { return W11All || W11Search.Len; }
static RECT W11ListRect(RECT m) { return (RECT){ m.left + 24, m.top + (W11Search.Len ? 80 : 120), m.right - 24, m.bottom - W11_FOOT - 8 }; }
static RECT W11Track(RECT m) { RECT l = W11ListRect(m); return MakeRect(l.right - 4, l.top + 2, 4, l.bottom - l.top - 4); }
static LONG W11RowHeight(int i) { return Al[i].Kind == AL_HEADER || Al[i].Kind == AL_SECTION ? 36 : 42; }
static RECT W11RowRect(RECT m, int i)
{
    RECT l = W11ListRect(m);
    LONG y = l.top - W11Scroll.Top;
    for (int k = 0; k < i; k++) y += W11RowHeight(k);
    return MakeRect(l.left + 8, y, l.right - l.left - 24, W11RowHeight(i));
}

static VOID W11Build(RECT m)
{
    W11BuildPins();
    if (W11Listing()) {
        BuildAppList(W11Search.Text, 0);
        RECT l = W11ListRect(m);
        W11Scroll.View = l.bottom - l.top;
        W11Scroll.Total = 0;
        for (int i = 0; i < AlCount; i++) W11Scroll.Total += W11RowHeight(i);
        ScrollClamp(&W11Scroll);
    }
}

static LONG W11W(VOID) { return W11_W; }
static LONG W11H(VOID) { return MIN(W11_H, (LONG)Apxw.Height - 70); }

static VOID W11Opened(VOID)
{
    ShEditSet(&W11Search, "", FALSE);
    W11All = FALSE;
    W11Scroll.Top = 0;
    W11Sel = -1;
}

static int W11HitTest(RECT m, LONG x, LONG y)
{
    W11Build(m);
    RECT r = W11SearchRect(m);
    if (PtInRect(&r, x, y)) return W11_SEARCH;
    r = W11UserRect(m); if (PtInRect(&r, x, y)) return W11_USER;
    r = W11PowerRect(m); if (PtInRect(&r, x, y)) return W11_POWER;
    if (!W11Search.Len) { r = W11HeadButton(m); if (PtInRect(&r, x, y)) return W11All ? W11_BACK : W11_ALLAPPS; }
    if (W11Listing()) {
        if (ScrollNeeded(&W11Scroll)) {
            RECT t = W11Track(m), th = ScrollThumb(&W11Scroll, t);
            t.left -= 6; t.right += 2;
            if (PtInRect(&t, x, y)) return y < th.top ? SM_PAGEUP : y >= th.bottom ? SM_PAGEDOWN : SM_THUMB;
        }
        RECT l = W11ListRect(m);
        if (PtInRect(&l, x, y))
            for (int i = 0; i < AlCount; i++) {
                RECT rr = W11RowRect(m, i);
                if (PtInRect(&rr, x, y)) return Al[i].Kind == AL_PROGRAM || Al[i].Kind == AL_FOLDER ? W11_ROWS + i : 0;
            }
        return 0;
    }
    for (int i = 0; i < W11PinCount; i++) { r = W11PinRect(m, i); if (r.bottom <= W11Foot(m).top - 4 && PtInRect(&r, x, y)) return W11_PINNED + i; }
    for (int i = 0; i < W11RecCount; i++) { r = W11RecRect(m, i); if (r.bottom <= W11Foot(m).top - 4 && PtInRect(&r, x, y)) return W11_RECOMMENDED + i; }
    return 0;
}

static VOID W11Invalidate(RECT m, int Id) { UNREFERENCED_PARAMETER(Id); ShInvalidate(InflateRectR(m, 12)); }

static VOID W11Pill(PSURFACE s, RECT r, PCSTR Text, BOOLEAN Back, BOOLEAN Hot)
{
    ULONG f = W11Dark() ? ARGB(Hot ? 40 : 22, 255, 255, 255) : ARGB(Hot ? 255 : 200, 255, 255, 255);
    GdiRoundRect(s, r, 5, f, f);
    GdiRoundFrame(s, r, 5, W11Dark() ? ARGB(40, 255, 255, 255) : ARGB(30, 0, 0, 0));
    LONG tw = FontMeasure(Apxw.FontUi, Text), x = r.left + (r.right - r.left - tw - 14) / 2;
    if (Back) GlyphChevron(s, x + 2, r.top + 9, CH_LEFT, W11Ink());
    FontDraw(s, Apxw.FontUi, Back ? x + 12 : x, r.top + 18, Text, W11Ink());
    if (!Back) GlyphChevron(s, x + tw + 8, r.top + 9, CH_RIGHT, W11Ink());
}

static VOID W11Paint(PSURFACE s, RECT m, int Hot, int Pressed)
{
    UNREFERENCED_PARAMETER(Pressed);
    W11Build(m);
    ULONG ink = W11Ink(), dim = W11Dim();
    /* mica: rounded, the wallpaper faintly through it, a soft shadow */
    for (LONG i = 12; i >= 1; i--)
        GdiRoundRect(s, (RECT){ m.left - i, m.top - i + 4, m.right + i, m.bottom + i + 4 }, 8 + i, ARGB(5, 0, 0, 0), ARGB(7, 0, 0, 0));
    GdiGlass(s, Apxw.WallBlur, m, 8, ShColors.MenuGlass, 120);
    GdiRoundRect(s, m, 8, W11Dark() ? ARGB(232, 36, 36, 38) : ARGB(232, 242, 243, 246), W11Dark() ? ARGB(240, 32, 32, 34) : ARGB(240, 238, 239, 243));
    GdiRoundFrame(s, m, 8, W11Dark() ? RGB(68, 68, 70) : RGB(206, 206, 210));

    /* the search box: a rounded field with a magnifier */
    RECT sr = W11SearchRect(m);
    ULONG sf = W11Dark() ? RGB(44, 44, 46) : RGB(251, 251, 252);
    GdiRoundRect(s, sr, 18, sf, sf);
    GdiRoundFrame(s, sr, 18, W11Dark() ? RGB(70, 70, 72) : RGB(214, 214, 218));
    if (W11Search.Len) GdiFillRect(s, MakeRect(sr.left + 18, sr.bottom - 2, sr.right - sr.left - 36, 2), ShColors.Accent | 0xFF000000);
    GlyphSearch(s, sr.left + 16, sr.top + 11, dim);
    if (W11Search.Len) FontDrawFit(s, Apxw.FontUi, sr.left + 42, sr.top + 23, W11Search.Text, ink, sr.right - sr.left - 60);
    else FontDraw(s, Apxw.FontUi, sr.left + 42, sr.top + 23, "Search for apps, settings, and documents", dim);

    if (W11Listing()) {
        if (!W11Search.Len) {
            FontDraw(s, Apxw.FontUiBold, m.left + 40, m.top + 103, "All apps", ink);
            W11Pill(s, W11HeadButton(m), "Back", TRUE, Hot == W11_BACK);
        }
        RECT l = W11ListRect(m), clip = s->Clip, lc;
        if (IntersectRect(&lc, &clip, &l)) {
            GdiSetClip(s, &lc);
            for (int i = 0; i < AlCount; i++) {
                RECT r = W11RowRect(m, i);
                if (r.bottom < l.top || r.top > l.bottom) continue;
                const AL_ENTRY *e = &Al[i];
                BOOLEAN hot = Hot == W11_ROWS + i || W11Sel == i;
                if (e->Kind == AL_HEADER) { CHAR t[2] = { e->Letter, 0 }; FontDraw(s, Apxw.FontUiBold, r.left + 12, r.top + 24, t, ink); continue; }
                if (e->Kind == AL_SECTION) { FontDraw(s, Apxw.FontUiBold, r.left + 12, r.top + 24, SectionName(e->Index), ink); continue; }
                if (e->Kind == AL_EMPTY) { FontDraw(s, Apxw.FontUi, r.left + 12, r.top + 24, "No results found.", dim); continue; }
                if (hot) GdiRoundRect(s, r, 4, W11Hot(), W11Hot());
                LONG x = r.left + 10 + e->Indent * 24;
                if (e->Kind == AL_FOLDER) {
                    GdiDrawImageScaled(s, ShIcons.Folder, MakeRect(x, r.top + 9, 24, 24), 255);
                    FontDrawFit(s, Apxw.FontUi, x + 38, r.top + 26, FolderName(e->Index), ink, r.right - x - 70);
                    GlyphChevron(s, r.right - 24, r.top + 18, AlOpen[e->Index] ? CH_UP : CH_DOWN, dim);
                    continue;
                }
                const SH_PROGRAM *p = &ShPrograms[e->Index];
                GdiDrawImageScaled(s, *p->Icon, MakeRect(x, r.top + 9, 24, 24), 255);
                FontDrawFit(s, Apxw.FontUi, x + 38, r.top + 26, p->Name, ink, r.right - x - 44);
            }
            if (ScrollNeeded(&W11Scroll)) {
                RECT th = ScrollThumb(&W11Scroll, W11Track(m));
                ULONG tc = W11Dark() ? ARGB(Hot == SM_THUMB ? 200 : 120, 255, 255, 255) : ARGB(Hot == SM_THUMB ? 150 : 90, 0, 0, 0);
                GdiRoundRect(s, th, 2, tc, tc);
            }
            GdiSetClip(s, &clip);
        }
    } else {
        /* Pinned */
        FontDraw(s, Apxw.FontUiBold, m.left + 40, m.top + 103, "Pinned", ink);
        W11Pill(s, W11HeadButton(m), "All apps", FALSE, Hot == W11_ALLAPPS);
        LONG room = W11Foot(m).top - 4;            /* a short screen (display scaling): what fits */
        for (int i = 0; i < W11PinCount; i++) {
            RECT r = W11PinRect(m, i);
            if (r.bottom > room) break;
            const SH_PROGRAM *p = &ShPrograms[W11Pins[i]];
            if (Hot == W11_PINNED + i) GdiRoundRect(s, r, 4, W11Hot(), W11Hot());
            GdiDrawImageScaled(s, *p->Icon, MakeRect(r.left + (r.right - r.left - 32) / 2, r.top + 10, 32, 32), 255);
            LONG tw = MIN(FontMeasure(Apxw.FontSmall, p->Name), r.right - r.left - 6);
            FontDrawFit(s, Apxw.FontSmall, r.left + (r.right - r.left - tw) / 2, r.top + 60, p->Name, ink, r.right - r.left - 6);
        }
        /* Recommended */
        RECT r0 = W11RecRect(m, 0);
        if (r0.bottom <= room) FontDraw(s, Apxw.FontUiBold, m.left + 40, r0.top - 14, "Recommended", ink);
        for (int i = 0; i < W11RecCount; i++) {
            RECT r = W11RecRect(m, i);
            if (r.bottom > room) break;
            const SH_PROGRAM *p = &ShPrograms[W11Rec[i]];
            if (Hot == W11_RECOMMENDED + i) GdiRoundRect(s, r, 4, W11Hot(), W11Hot());
            GdiDrawImageScaled(s, *p->Icon, MakeRect(r.left + 10, r.top + 8, 32, 32), 255);
            FontDrawFit(s, Apxw.FontUi, r.left + 54, r.top + 21, p->Name, ink, r.right - r.left - 60);
            FontDrawFit(s, Apxw.FontSmall, r.left + 54, r.top + 38, ShProgramUses[W11Rec[i]] ? "Recently used" : p->Description, dim, r.right - r.left - 60);
        }
    }

    /* the bottom: you, and the power button */
    RECT f = W11Foot(m);
    GdiFillRect(s, MakeRect(f.left + 1, f.top, f.right - f.left - 2, 1), W11Dark() ? ARGB(40, 255, 255, 255) : ARGB(26, 0, 0, 0));
    GdiRoundRect(s, MakeRect(f.left + 1, f.top + 1, f.right - f.left - 2, f.bottom - f.top - 2), 7,
                 W11Dark() ? ARGB(40, 0, 0, 0) : ARGB(12, 0, 0, 0), W11Dark() ? ARGB(50, 0, 0, 0) : ARGB(16, 0, 0, 0));
    RECT u = W11UserRect(m), pw = W11PowerRect(m);
    if (Hot == W11_USER) GdiRoundRect(s, u, 4, W11Hot(), W11Hot());
    if (Hot == W11_POWER) GdiRoundRect(s, pw, 4, W11Hot(), W11Hot());
    UserPicture(s, MakeRect(u.left + 8, u.top + 6, 28, 28));
    FontDrawFit(s, Apxw.FontUi, u.left + 46, u.top + 25, SmUserName(), ink, u.right - u.left - 50);
    GlyphPower(s, (pw.left + pw.right) / 2, (pw.top + pw.bottom) / 2 + 1, ink);
}

static BOOLEAN W11ActivateRow(int i)
{
    if (Al[i].Kind == AL_FOLDER) { AlOpen[Al[i].Index] = !AlOpen[Al[i].Index]; ShInvalidateStartMenu(); return TRUE; }
    if (Al[i].Kind == AL_PROGRAM) { LaunchIndex(Al[i].Index); return TRUE; }
    return FALSE;
}

static BOOLEAN W11Click(RECT m, int Id)
{
    W11Build(m);
    if (Id >= W11_ROWS) { if (Id - W11_ROWS < AlCount) W11ActivateRow(Id - W11_ROWS); return TRUE; }
    if (Id >= W11_RECOMMENDED) { if (Id - W11_RECOMMENDED < W11RecCount) LaunchIndex(W11Rec[Id - W11_RECOMMENDED]); return TRUE; }
    if (Id >= W11_PINNED) { if (Id - W11_PINNED < W11PinCount) LaunchIndex(W11Pins[Id - W11_PINNED]); return TRUE; }
    switch (Id) {
    case W11_ALLAPPS: W11All = TRUE; W11Scroll.Top = 0; W11Sel = -1; ShInvalidateStartMenu(); return TRUE;
    case W11_BACK: W11All = FALSE; W11Sel = -1; ShInvalidateStartMenu(); return TRUE;
    case W11_SEARCH: ShEditClick(&W11Search, W11SearchRect(m), ShMouseX); ShInvalidateStartMenu(); return TRUE;
    case W11_USER: {
        static SH_MENU_ITEM items[4];
        BOOLEAN acc = ShAccountsAvailable();
        RECT u = W11UserRect(m);
        items[0] = (SH_MENU_ITEM){ "Change account settings", SM_CMD_ACCOUNT };
        items[1] = (SH_MENU_ITEM){ "Lock", SM_CMD_LOCK, !acc };
        items[2] = (SH_MENU_ITEM){ "Sign out", SM_CMD_LOGOFF, !acc };
        items[3] = (SH_MENU_ITEM){ "Switch user", SM_CMD_SWITCH, !acc };
        ShShowPopupMenu(NULL, items, 4, u.left, u.top - 4 * 26 - 8);
        return TRUE;
    }
    case W11_POWER: { RECT p = W11PowerRect(m); SmPowerMenu(p.left - 120, p.top - 6 * 26 - 8); return TRUE; }
    case SM_PAGEUP: case SM_PAGEDOWN:
        W11Scroll.Top += (Id == SM_PAGEUP ? -1 : 1) * (W11Scroll.View - 40);
        ScrollClamp(&W11Scroll);
        ShInvalidateStartMenu();
        return TRUE;
    }
    return Id == SM_THUMB;
}

static BOOLEAN W11Key(RECT m, PKEY_EVENT k)
{
    W11Build(m);
    if (k->Code == 0x01 && !k->E0 && !W11Search.Len && W11All) { W11All = FALSE; ShInvalidateStartMenu(); return TRUE; }
    if (!W11Listing() && k->E0 && (k->Code == 0x48 || k->Code == 0x50)) { W11All = TRUE; ShInvalidateStartMenu(); W11Build(m); }
    return ListKey(m, k, &W11Search, &W11Sel, &W11Scroll, W11RowRect, W11ListRect(m), W11ActivateRow);
}

static VOID W11Context(RECT m, int Id, LONG x, LONG y)
{
    W11Build(m);
    if (Id >= W11_ROWS) { if (Id - W11_ROWS < AlCount && Al[Id - W11_ROWS].Kind == AL_PROGRAM) SmProgramMenu(Al[Id - W11_ROWS].Index, x, y); }
    else if (Id >= W11_RECOMMENDED) { if (Id - W11_RECOMMENDED < W11RecCount) SmProgramMenu(W11Rec[Id - W11_RECOMMENDED], x, y); }
    else if (Id >= W11_PINNED && Id - W11_PINNED < W11PinCount) SmProgramMenu(W11Pins[Id - W11_PINNED], x, y);
}

static VOID W11Wheel(RECT m, LONG Delta)
{
    W11Build(m);
    if (!W11Listing()) return;
    LONG old = W11Scroll.Top;
    W11Scroll.Top -= Delta / 120 * 42 * 3;
    ScrollClamp(&W11Scroll);
    if (old != W11Scroll.Top) ShInvalidateStartMenu();
}

static VOID W11ThumbDown(RECT m, LONG y) { W11Build(m); W11Scroll.Grab = y - ScrollThumb(&W11Scroll, W11Track(m)).top; }
static VOID W11ThumbDrag(RECT m, LONG y)
{
    W11Build(m);
    LONG old = W11Scroll.Top;
    ScrollDrag(&W11Scroll, W11Track(m), y);
    if (old != W11Scroll.Top) ShInvalidateStartMenu();
}

const SM_LAYOUT SmWin11Layout = { W11W, W11H, W11Opened, W11Paint, W11HitTest, W11Invalidate, W11Click, W11Key, W11Context, W11Wheel,
                                  W11ThumbDown, W11ThumbDrag };
