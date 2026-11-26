/*
 * setup.c - Apex Plus Setup (SETUP.EXE on the Apex Plus disc, Milestone 28).
 *
 * Lists what Apex Plus brings - the seven themes, four games, Theme Creator
 * and Apex Media Center - and installs the ones picked into
 * C:\Program Files\Apex Plus. Anything this ApexOS already has is shown as
 * such and skipped: Theme Creator on Ultimate, Media Center on Media Center
 * and Ultimate, and whatever an earlier run of this Setup installed.
 *
 * Theme Creator and Media Center are part of ApexOS itself, so installing
 * them only records them in PLUS.INI, which ApexOS reads to know what Apex
 * Plus has added (ShPlusHas); uninstalling Apex Plus takes the folder, and
 * with it everything Apex Plus added.
 */
#include "apexprog.h"

static SHWINDOW Win;
#define TARGET SH_PLUS_FOLDER

typedef struct { PCWSTR Disc, Dest; } PFILE;
enum { IT_THEMES, IT_REVERSI, IT_FREECELL, IT_HEARTS, IT_WAR, IT_THEMECREATOR, IT_MEDIACENTER, IT_COUNT };
enum { HAVE_NO, HAVE_PLUS, HAVE_EDITION, HAVE_NOTHERE };     /* NOTHERE: not for this edition (Starter's themes) */
typedef struct {
    PCSTR Name, Text;
    PCSTR Exe, File, Icon, Small;           /* games */
    int Have;                               /* HAVE_* */
    BOOLEAN Want;
} ITEM;
static ITEM Items[IT_COUNT] = {
    { "Themes", "Helvetica Aqua Aero, Liquid Glass, Technozen, DORFic, Dark Aero, Four Colors and Glass Core (Aero), Vectordelia (Metro), Classic Y2K, Classic 80s, 1984 and 1999 (Classic), Cow Plex, Cow Slate and Cow Jade (Kid's Toy)" },
    { "Reversi", "Turn the computer's pieces over by closing lines around them", "reversi.exe", "REVERSI.EXE", "REVERSI.AIM", "REVERS16.AIM" },
    { "FreeCell", "32,000 numbered games of the solitaire almost every deal of which can be won", "freecell.exe", "FREECELL.EXE", "FREECELL.AIM", "FREECE16.AIM" },
    { "Hearts", "Don't take the hearts or the queen of spades - unless you take them all", "hearts.exe", "HEARTS.EXE", "HEARTS.AIM", "HEARTS16.AIM" },
    { "War", "The card game everyone learns first: the higher card takes both", "war.exe", "WAR.EXE", "WAR.AIM", "WAR16.AIM" },
    { "Theme Creator", "Make your own themes and share them as .apxtheme files" },
    { "Apex Media Center", "Your pictures, music and videos on the big screen, run with the keyboard" },
};
static PCSTR const ThemeFiles[] = { "AQUA.JPG", "AQUA.AIM", "LIQUID.JPG", "LIQUID.AIM", "PLEX.JPG", "PLEX.AIM", "SLATE.JPG", "SLATE.AIM",
                                    "JADE.JPG", "JADE.AIM", "Y2K.AIM", "EIGHTIES.AIM",
                                    /* Milestone 39 */
                                    "TECHNO.JPG", "TECHNO.AIM", "DORFIC.JPG", "DORFIC.AIM", "DARKAERO.JPG", "DARKAERO.AIM",
                                    "FOURCOL.JPG", "FOURCOL.AIM", "GLASSCOR.JPG", "GLASSCOR.AIM", "VECTOR.JPG", "VECTOR.AIM",
                                    "MAC84.AIM", "MAC99.AIM" };

static PCSTR const SoundFiles[] = { "STARTUP.WAV", "SHUTDOWN.WAV", "CRITICAL.WAV", "EXCLAIM.WAV", "ASTERISK.WAV", "QUESTION.WAV",
                                    "DING.WAV", "NOTIFY.WAV", "RECYCLE.WAV", "NAVIGATE.WAV", "MENU.WAV", "LOGON.WAV", "LOGOFF.WAV" };

enum { PG_WELCOME, PG_OPTIONS, PG_COPY, PG_DONE, PG_FAILED, PG_NOTHERE };
static int Page;
static WCHAR DiscRoot[260], ProgDir[260];
static PAPXIMAGE BigIcon, ItemIcon[IT_COUNT];
static CHAR FailText[300], Current[160], NotHere[300];

typedef struct { WCHAR From[260], To[260]; } COPY_JOB;
#define MAX_JOBS 120
static COPY_JOB Jobs[MAX_JOBS];
static ULONG JobCount, JobDone, TotalKB;
static BOOLEAN Auto;

enum { EL_NEXT = 1, EL_BACK, EL_CANCEL, EL_CHECK = 10 };

static BOOLEAN Exists(PCWSTR Path)
{
    HANDLE h;
    if (!NT_SUCCESS(ZwOpenFile(&h, Path, 0))) return FALSE;
    ZwClose(h);
    return TRUE;
}

static VOID Scan(VOID)
{
    for (int i = 0; i < IT_COUNT; i++) {
        ITEM *it = &Items[i];
        it->Have = HAVE_NO;
        if (i == IT_THEMES) {
            /* installed, and with every theme this disc has (an older Apex Plus: these get the new ones) */
            BOOLEAN all = ShPlusHas(PLUS_THEMES);
            for (ULONG f = 0; all && f < ARRAYSIZE(ThemeFiles); f++) {
                WCHAR p[260], n[40];
                RtlAnsiToUnicode(n, ARRAYSIZE(n), ThemeFiles[f]);
                _snwprintf(p, ARRAYSIZE(p), L"%s\\Themes\\%s", TARGET, n);
                all = Exists(p);
            }
            it->Have = all ? HAVE_PLUS : HAVE_NO;
        }
        else if (i == IT_THEMECREATOR) it->Have = ShEditionHas(FEAT_ULTIMATE) ? HAVE_EDITION : ShPlusHas(PLUS_THEMECREATOR) ? HAVE_PLUS : HAVE_NO;
        else if (i == IT_MEDIACENTER) it->Have = ShEditionHas(FEAT_MEDIACENTER) ? HAVE_EDITION : ShPlusHas(PLUS_MEDIACENTER) ? HAVE_PLUS : HAVE_NO;
        else {
            WCHAR p[260], f[40];
            RtlAnsiToUnicode(f, ARRAYSIZE(f), it->File);
            ShJoinPath(p, ARRAYSIZE(p), TARGET, f);
            it->Have = Exists(p) && ShProductInstalled("Apex Plus") ? HAVE_PLUS : HAVE_NO;
        }
        /* ApexOS Starter (Milestone 30) keeps to Fluent Light and Dark: no themes, no Theme Creator */
        /* ...and Enterprise and Embedded (Milestone 38) have their themes set */
        int ed = ShEffectiveEdition();
        if ((i == IT_THEMES || i == IT_THEMECREATOR) && (ed == ED_STARTER || ed == ED_ENTERPRISE || ed == ED_EMBEDDED || ed == ED_STUDENT || ed == ED_EDUCATOR)) it->Have = HAVE_NOTHERE;
        it->Want = it->Have == HAVE_NO;
    }
}

static BOOLEAN AnyWanted(VOID) { for (int i = 0; i < IT_COUNT; i++) if (Items[i].Want) return TRUE; return FALSE; }
static BOOLEAN AnyMissing(VOID) { for (int i = 0; i < IT_COUNT; i++) if (Items[i].Have == HAVE_NO) return TRUE; return FALSE; }

/* ------------------------------------------------------------ drawing */
static LONG Wrapped(PSURFACE s, PAPXFONT f, LONG x, LONG y, LONG MaxW, PCSTR Text, ULONG Color)
{
    CHAR line[256];
    PCSTR p = Text;
    while (*p) {
        ULONG n = 0, lastSpace = 0;
        PCSTR lastP = NULL;
        while (*p && *p != '\n' && n < sizeof(line) - 1) {
            line[n++] = *p;
            line[n] = 0;
            if (*p == ' ') { lastSpace = n - 1; lastP = p; }
            if (FontMeasure(f, line) > MaxW && lastP) { n = lastSpace; line[n] = 0; p = lastP; break; }
            p++;
        }
        line[n] = 0;
        FontDraw(s, f, x, y, line, Color);
        y += f->LineHeight + 2;
        if (*p == ' ' || *p == '\n') p++;
    }
    return y;
}

static RECT Content(RECT c) { return (RECT){ c.left + 32, c.top + 92, c.right - 32, c.bottom - 60 }; }
static RECT NextRect(RECT c) { return MakeRect(c.right - 124, c.bottom - 44, 108, 30); }
static RECT BackRect(RECT c) { return MakeRect(c.right - 240, c.bottom - 44, 108, 30); }
static RECT CheckRect(RECT c, int k) { RECT r = Content(c); return MakeRect(r.left, r.top + 32 + k * 50, r.right - r.left, 46); }

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    GdiFillRect(s, c, RGB(255, 255, 255));
    RECT head = { c.left, c.top, c.right, c.top + 72 };
    GdiGradientRect(s, head, RGB(70, 60, 190), RGB(130, 110, 240));
    GdiSoftGlow(s, c.right - 90, c.top + 20, 120, ARGB(70, 255, 230, 160));
    GdiFillRect(s, MakeRect(c.left, head.bottom, c.right - c.left, 1), RGB(60, 50, 150));
    if (BigIcon) GdiDrawImage(s, BigIcon, c.left + 20, c.top + 12, 255);
    FontDraw(s, Apxw.FontDisplay, c.left + 82, c.top + 46, "Apex Plus Setup", RGB(255, 255, 255));
    RECT r = Content(c);
    LONG mw = r.right - r.left;
    ULONG ink = RGB(50, 60, 74), head2 = RGB(20, 30, 44);
    switch (Page) {
    case PG_WELCOME:
        FontDraw(s, Apxw.FontUiBold, r.left, r.top + 10, "Welcome to Apex Plus", head2);
        Wrapped(s, Apxw.FontUi, r.left, r.top + 40, mw,
                "Apex Plus adds seven themes, four games, and Theme Creator and Apex Media Center for the editions of ApexOS "
                "that don't come with them.\n\n"
                "Setup shows what your ApexOS already has and skips it. Everything goes in C:\\Program Files\\Apex Plus, and "
                "Programs and Features in Control Panel removes it all again.", ink);
        if (!AnyMissing())
            Wrapped(s, Apxw.FontUi, r.left, r.top + 170, mw, "Everything on this disc is already on this computer.", RGB(30, 110, 50));
        if (!ShIsAdmin())
            Wrapped(s, Apxw.FontSmall, r.left, r.bottom - 22, mw, "Installing needs an administrator. ApexOS will ask for permission.", RGB(130, 100, 40));
        break;
    case PG_OPTIONS:
        FontDraw(s, Apxw.FontUiBold, r.left, r.top + 10, "What would you like to install?", head2);
        for (int k = 0; k < IT_COUNT; k++) {
            ITEM *it = &Items[k];
            RECT b = CheckRect(c, k);
            BOOLEAN hot = w->Hot == EL_CHECK + k && it->Have == HAVE_NO;
            if (hot) GdiRoundRect(s, b, 4, RGB(238, 236, 252), RGB(238, 236, 252));
            if (it->Have == HAVE_NO) ShDrawCheckbox(s, b.left + 8, b.top + 6, it->Want, hot);
            else if (it->Have == HAVE_NOTHERE) GdiFillRect(s, MakeRect(b.left + 10, b.top + 13, 11, 2), RGB(160, 166, 176));   /* a dash: not here */
            else {                                      /* already there: a green tick, no box */
                GdiLine(s, b.left + 10, b.top + 13, b.left + 14, b.top + 17, RGB(40, 150, 60));
                GdiLine(s, b.left + 14, b.top + 17, b.left + 21, b.top + 8, RGB(40, 150, 60));
                GdiLine(s, b.left + 10, b.top + 14, b.left + 14, b.top + 18, RGB(40, 150, 60));
                GdiLine(s, b.left + 14, b.top + 18, b.left + 21, b.top + 9, RGB(40, 150, 60));
            }
            if (ItemIcon[k]) GdiDrawImageScaled(s, ItemIcon[k], MakeRect(b.left + 30, b.top + 4, 20, 20), it->Have == HAVE_NO ? 255 : 150);
            CHAR t[96];
            PCSTR why = it->Have == HAVE_EDITION ? "  (comes with your edition of ApexOS)" : it->Have == HAVE_PLUS ? "  (already installed)" :
                        it->Have == HAVE_NOTHERE ? "  (not for ApexOS Starter)" : "";
            _snprintf(t, sizeof(t), "%s%s", it->Name, why);
            FontDraw(s, Apxw.FontUiBold, b.left + 56, b.top + 18, t, it->Have == HAVE_NO ? head2 : RGB(130, 136, 146));
            FontDrawFit(s, Apxw.FontSmall, b.left + 56, b.top + 36, it->Text, RGB(100, 110, 122), b.right - b.left - 60);
        }
        break;
    case PG_COPY: {
        FontDraw(s, Apxw.FontUiBold, r.left, r.top + 10, "Installing...", head2);
        RECT bar = MakeRect(r.left, r.top + 60, mw, 18);
        GdiRoundRect(s, bar, 3, RGB(230, 230, 230), RGB(248, 248, 248));
        GdiRoundFrame(s, bar, 3, RGB(170, 175, 182));
        LONG fw = (LONG)((bar.right - bar.left - 2) * JobDone / MAX(JobCount, 1u));
        if (fw > 0) GdiRoundRect(s, MakeRect(bar.left + 1, bar.top + 1, fw, 16), 2, RGB(150, 140, 250), RGB(80, 60, 200));
        FontDrawFit(s, Apxw.FontSmall, r.left, r.top + 100, Current, RGB(110, 120, 132), mw);
        break;
    }
    case PG_DONE:
        FontDraw(s, Apxw.FontUiBold, r.left, r.top + 10, "Apex Plus is installed", head2);
        Wrapped(s, Apxw.FontUi, r.left, r.top + 40, mw,
                "The new themes are in Personalize, each under its family: Aero, Classic and Kid's Toy. The games are in the "
                "Start menu's Games folder, next to Solitaire. Theme Creator and Apex Media Center are in the Start menu too.\n\n"
                "To remove Apex Plus, use Programs and Features in Control Panel.", ink);
        break;
    case PG_FAILED:
        FontDraw(s, Apxw.FontUiBold, r.left, r.top + 10, "Apex Plus couldn't be installed", RGB(170, 40, 30));
        Wrapped(s, Apxw.FontUi, r.left, r.top + 40, mw, FailText, ink);
        break;
    case PG_NOTHERE:
        FontDraw(s, Apxw.FontUiBold, r.left, r.top + 10, "Apex Plus can't be installed here", RGB(170, 40, 30));
        Wrapped(s, Apxw.FontUi, r.left, r.top + 40, mw, NotHere, ink);
        break;
    }
    RECT foot = { c.left, c.bottom - 56, c.right, c.bottom };
    GdiFillRect(s, foot, RGB(240, 240, 240));
    GdiFillRect(s, MakeRect(foot.left, foot.top, foot.right - foot.left, 1), RGB(223, 223, 223));
    switch (Page) {
    case PG_WELCOME:
        ShDrawButton(s, BackRect(c), "Cancel", w->Hot == EL_CANCEL, w->Pressed == EL_CANCEL);
        ShDrawButton(s, NextRect(c), "Next", w->Hot == EL_NEXT, w->Pressed == EL_NEXT);
        break;
    case PG_OPTIONS:
        ShDrawButton(s, BackRect(c), "Back", w->Hot == EL_BACK, w->Pressed == EL_BACK);
        if (AnyWanted()) ShDrawButton(s, NextRect(c), "Install", w->Hot == EL_NEXT, w->Pressed == EL_NEXT);
        else ShDrawFlatButton(s, NextRect(c), "Install", FALSE, FALSE, FALSE);
        break;
    case PG_COPY: break;
    default:
        ShDrawButton(s, NextRect(c), Page == PG_DONE ? "Finish" : "Close", w->Hot == EL_NEXT, w->Pressed == EL_NEXT);
    }
}

/* ------------------------------------------------------------ installing */
static VOID MakeFolders(PCWSTR Path)
{
    WCHAR p[260];
    wcsncpy(p, Path, 259);
    p[259] = 0;
    for (PWCHAR c = p + 3;; c++) {
        BOOLEAN end = !*c;
        if (*c != '\\' && !end) continue;
        WCHAR save = *c;
        *c = 0;
        HANDLE h;
        if (NT_SUCCESS(ZwCreateFile(&h, p, FILE_OPEN_IF, FILE_DIRECTORY_FILE, 0, NULL))) ZwClose(h);
        *c = save;
        if (end) break;
    }
}

static VOID Fail(PCSTR What, NTSTATUS St)
{
    CHAR why[96];
    ShStatusText(St, why, sizeof(why));
    _snprintf(FailText, sizeof(FailText), "%s\n\n%s", What, why);
    Page = PG_FAILED;
    ShInvalidateWindow(&Win);
}

static VOID AddJob(PCWSTR FromDir, PCSTR FromName, PCWSTR ToDir, PCSTR ToName)
{
    if (JobCount >= MAX_JOBS) return;
    WCHAR a[64], b[64];
    RtlAnsiToUnicode(a, ARRAYSIZE(a), FromName);
    RtlAnsiToUnicode(b, ARRAYSIZE(b), ToName);
    ShJoinPath(Jobs[JobCount].From, 260, FromDir, a);
    ShJoinPath(Jobs[JobCount].To, 260, ToDir, b);
    JobCount++;
}

static VOID StartCopy(VOID)
{
    if (IoQueryDriveKind('C') != DRIVE_KIND_FIXED) {
        Fail("Apex Plus installs on drive C:, and this computer doesn't have one. Install ApexOS on the hard disk first.", STATUS_OBJECT_PATH_NOT_FOUND);
        return;
    }
    JobCount = JobDone = TotalKB = 0;
    WCHAR icons[260], themes[260], themesTo[260];
    ShJoinPath(icons, ARRAYSIZE(icons), DiscRoot, L"ICONS");
    ShJoinPath(themes, ARRAYSIZE(themes), DiscRoot, L"THEMES");
    ShJoinPath(themesTo, ARRAYSIZE(themesTo), TARGET, L"Themes");
    AddJob(icons, "PRODUCT.AIM", TARGET, "PRODUCT.AIM");
    /* the games' icons in each era's style (Milestone 29): ICONS\<set> */
    static const PCWSTR sets[] = { L"CLASSIC", L"LUNA", L"AERO", L"M8", L"M10" };
    for (int k = 0; k < (int)ARRAYSIZE(sets); k++) {
        WCHAR from[260], to[260];
        ShJoinPath(from, ARRAYSIZE(from), icons, sets[k]);
        _snwprintf(to, ARRAYSIZE(to), L"%s\\ICONS\\%s", TARGET, sets[k]);
        for (int g = IT_REVERSI; g <= IT_WAR; g++) {
            if (!Items[g].Want) continue;
            AddJob(from, Items[g].Icon, to, Items[g].Icon);
            AddJob(from, Items[g].Small, to, Items[g].Small);
        }
    }
    if (Items[IT_THEMES].Want) {
        for (ULONG f = 0; f < ARRAYSIZE(ThemeFiles); f++) AddJob(themes, ThemeFiles[f], themesTo, ThemeFiles[f]);
        /* the Metro 2015 sound scheme (Milestone 38): SOUNDS -> Apex Plus\Sounds */
        WCHAR sounds[260];
        ShJoinPath(sounds, ARRAYSIZE(sounds), DiscRoot, L"SOUNDS");
        for (ULONG f = 0; f < ARRAYSIZE(SoundFiles); f++) AddJob(sounds, SoundFiles[f], TARGET L"\\Sounds", SoundFiles[f]);
    }
    for (int g = IT_REVERSI; g <= IT_WAR; g++) {
        if (!Items[g].Want) continue;
        AddJob(ProgDir, Items[g].File, TARGET, Items[g].File);
        AddJob(icons, Items[g].Icon, TARGET, Items[g].Icon);
        AddJob(icons, Items[g].Small, TARGET, Items[g].Small);
    }
    Page = PG_COPY;
    strcpy(Current, "Getting ready...");
    ShInvalidateWindow(&Win);
}

/* PLUS.INI: everything Apex Plus has added, this time and before */
static NTSTATUS WritePlusIni(VOID)
{
    CHAR t[400];
    int n = _snprintf(t, sizeof(t), "; Apex Plus: what it has added to this ApexOS (read by ApexOS; removed with Apex Plus)\r\nParts=");
    BOOLEAN first = TRUE, games = FALSE;
    #define PART(cond, name) if (cond) { n += _snprintf(t + n, sizeof(t) - n, "%s%s", first ? "" : ",", name); first = FALSE; }
    for (int g = IT_REVERSI; g <= IT_WAR; g++) games |= Items[g].Want || Items[g].Have == HAVE_PLUS;
    PART(Items[IT_THEMES].Want || Items[IT_THEMES].Have == HAVE_PLUS, "Themes");
    PART(games, "Games");
    PART(Items[IT_THEMECREATOR].Want || Items[IT_THEMECREATOR].Have == HAVE_PLUS, "ThemeCreator");
    PART(Items[IT_MEDIACENTER].Want || Items[IT_MEDIACENTER].Have == HAVE_PLUS, "MediaCenter");
    #undef PART
    n += _snprintf(t + n, sizeof(t) - n, "\r\nGames=");
    first = TRUE;
    for (int g = IT_REVERSI; g <= IT_WAR; g++)
        if (Items[g].Want || Items[g].Have == HAVE_PLUS) { n += _snprintf(t + n, sizeof(t) - n, "%s%s", first ? "" : ",", Items[g].Name); first = FALSE; }
    n += _snprintf(t + n, sizeof(t) - n, "\r\n");
    return IoWriteWholeFile(TARGET L"\\PLUS.INI", t, (ULONG)n);
}

static VOID Register(VOID)
{
    MakeFolders(TARGET);
    NTSTATUS st = WritePlusIni();
    if (!NT_SUCCESS(st)) { Fail("Setup couldn't write PLUS.INI.", st); return; }
    SH_INSTALL_PROGRAM_EX progs[4];
    ULONG n = 0;
    for (int g = IT_REVERSI; g <= IT_WAR; g++)
        if (Items[g].Want || Items[g].Have == HAVE_PLUS)
            progs[n++] = (SH_INSTALL_PROGRAM_EX){ Items[g].Name, Items[g].Exe, Items[g].File, Items[g].Icon, Items[g].Text, NULL, "games" };
    ULONG kb = TotalKB;
    for (ULONG k = 0; k < ShProductCount; k++) if (!_stricmp(ShProducts[k].Name, "Apex Plus")) kb += ShProducts[k].SizeKB;
    if (!Auto) ShInstallOptions(SH_INSTALL_NO_DESKTOP);
    st = ShInstallProductEx("Apex Plus", "Apex Studios", "1.0", TARGET, MAX(kb, 1u), progs, n);
    if (!NT_SUCCESS(st)) { Fail("Apex Plus couldn't be added to Programs and Features.", st); return; }
    ShThemesChanged();
    ShFilesChanged();
    DbgPrint("Plus Setup: installed (%u KB)%s%s%s%s\n", TotalKB, Items[IT_THEMES].Want ? " themes" : "", n ? " games" : "",
             Items[IT_THEMECREATOR].Want ? " themecreator" : "", Items[IT_MEDIACENTER].Want ? " mediacenter" : "");
    Page = PG_DONE;
    ShInvalidateWindow(&Win);
    if (Auto) { Auto = FALSE; ShCloseWindow(&Win); }
    else if (n) { static PCSTR const p[] = { "Apex Plus" }; ShAskDesktopIcons(&Win, "the Apex Plus games", p, 1); }   /* asked at the end (Milestone 38) */
}

static VOID CopyNext(VOID)
{
    if (JobDone >= JobCount) { Register(); return; }
    COPY_JOB *j = &Jobs[JobDone];
    PCWSTR leaf = wcsrchr(j->To, L'\\');
    CHAR n[96];
    ShUtf16ToUtf8(n, sizeof(n), leaf ? leaf + 1 : j->To, (ULONG)wcslen(leaf ? leaf + 1 : j->To));
    _snprintf(Current, sizeof(Current), "Copying %s", n);
    WCHAR dir[260];
    wcsncpy(dir, j->To, 259);
    dir[259] = 0;
    PWCHAR sl = wcsrchr(dir, L'\\');
    if (sl) { *sl = 0; MakeFolders(dir); }
    PVOID data;
    ULONG size;
    NTSTATUS st = IoReadWholeFile(j->From, &data, &size);
    if (NT_SUCCESS(st)) {
        st = IoWriteWholeFile(j->To, data, size);
        ExFreePool(data);
        TotalKB += (size + 1023) / 1024;
    }
    if (!NT_SUCCESS(st)) {
        CHAR m[200];
        _snprintf(m, sizeof(m), "%s couldn't be copied.", n);
        Fail(m, st);
        return;
    }
    JobDone++;
    ShInvalidateWindow(&Win);
}

static VOID ElevatedFor(PVOID Ctx, BOOLEAN Allowed)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (Allowed) StartCopy();
}

/* ------------------------------------------------------------ input */
static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    if (Page == PG_COPY) return 0;
    RECT n = NextRect(c), b = BackRect(c);
    if (PtInRect(&n, x, y)) return EL_NEXT;
    if (PtInRect(&b, x, y)) return Page == PG_WELCOME ? EL_CANCEL : Page == PG_OPTIONS ? EL_BACK : 0;
    if (Page == PG_OPTIONS) for (int k = 0; k < IT_COUNT; k++) { RECT r = CheckRect(c, k); if (PtInRect(&r, x, y)) return EL_CHECK + k; }
    return 0;
}

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl);
    if (id >= EL_CHECK && id < EL_CHECK + IT_COUNT) {
        ITEM *it = &Items[id - EL_CHECK];
        if (it->Have == HAVE_NO) it->Want = !it->Want;
        ShInvalidateWindow(w);
        return;
    }
    switch (id) {
    case EL_CANCEL: ShCloseWindow(w); return;
    case EL_BACK: Page = PG_WELCOME; break;
    case EL_NEXT:
        if (Page == PG_WELCOME) Page = PG_OPTIONS;
        else if (Page == PG_OPTIONS) {
            if (!AnyWanted()) break;
            if (ShIsAdmin()) StartCopy();
            else ShElevate("Apex Plus Setup", BigIcon ? BigIcon : ShIcons.Setup, ElevatedFor, NULL);
        } else ShCloseWindow(w);
        break;
    }
    ShInvalidateWindow(w);
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Up) return;
    if (k->Ch == '\n' && Page != PG_COPY) Click(w, EL_NEXT, 0, 0, FALSE);
    else if (k->Code == 0x01 && Page != PG_COPY) ShCloseWindow(w);
}

static VOID Tick(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    if (Page == PG_COPY) { CopyNext(); ShWantFrames(); }
}

static BOOLEAN QueryClose(PSHWINDOW w) { UNREFERENCED_PARAMETER(w); return Page != PG_COPY; }

NTSTATUS ProgramMain(PAPEX_PROGRAM_ARGS Args)
{
    wcsncpy(DiscRoot, Args->Folder, 259);
    /* this Setup's games: PLUS (Setup-x86.exe) or PLUS64 (Setup-x86-64.exe) */
#ifdef __x86_64__
    ShJoinPath(ProgDir, ARRAYSIZE(ProgDir), Args->Folder, L"PLUS64");
#else
    ShJoinPath(ProgDir, ARRAYSIZE(ProgDir), Args->Folder, L"PLUS");
#endif
    if (Args->FirstRun) {
        WCHAR ip[260];
        ShJoinPath(ip, ARRAYSIZE(ip), Args->Folder, L"ICONS\\SETUP.AIM");
        BigIcon = ShLoadImageFile(ip);
        ShJoinPath(ip, ARRAYSIZE(ip), Args->Folder, L"ICONS\\SETUP16.AIM");
        PAPXIMAGE small = ShLoadImageFile(ip);
        for (int g = IT_REVERSI; g <= IT_WAR; g++) {
            WCHAR f[40];
            RtlAnsiToUnicode(f, ARRAYSIZE(f), Items[g].Small);
            WCHAR rel[60];
            _snwprintf(rel, ARRAYSIZE(rel), L"ICONS\\%s", f);
            ShJoinPath(ip, ARRAYSIZE(ip), Args->Folder, rel);
            ItemIcon[g] = ShLoadImageFile(ip);
        }
        ItemIcon[IT_THEMES] = ShIcons.Palette;
        ItemIcon[IT_THEMECREATOR] = ShIcons.Palette;
        ItemIcon[IT_MEDIACENTER] = ShIcons.MediaCenter;
        Win.Title = "Apex Plus Setup";
        Win.Icon = small ? small : ShIcons.Setup;
        RECT wa = ShWorkArea();
        LONG wh = MIN(580, wa.bottom - wa.top - 10);
        Win.Rect = MakeRect(wa.left + (wa.right - wa.left - 640) / 2, wa.top + (wa.bottom - wa.top - wh) / 2, 640, wh);
        Win.FixedSize = TRUE;
        Win.Paint = Paint;
        Win.HitTest = HitTest;
        Win.Click = Click;
        Win.Key = Key;
        Win.Tick = Tick;
        Win.QueryClose = QueryClose;
        ShRegisterWindow(&Win);
    }
    if (!Win.Open) {
        Scan();
        Page = PG_WELCOME;
        if (ShEditionHas(FEAT_SERVER)) {
            Page = PG_NOTHERE;
            strcpy(NotHere, "Apex Plus is for the desktop editions of ApexOS. ApexOS Server doesn't have the games, themes or media "
                            "programs it builds on.");
        } else {
            WCHAR probe[260];
            ShJoinPath(probe, ARRAYSIZE(probe), ProgDir, L"WAR.EXE");
            if (!Exists(probe)) {
                Page = PG_NOTHERE;
                strcpy(NotHere, "This Setup's games aren't on the disc next to it. Run the Setup for your ApexOS: Setup-x86.exe for 32-bit, "
                                "Setup-x86-64.exe for 64-bit.");
            }
        }
    }
    ShOpenWindow(&Win);
    ShBringToFront(&Win);
    if (Args->Document && !_wcsicmp(Args->Document, L"/auto") && Page == PG_WELCOME && AnyWanted()) {
        Auto = TRUE;
        StartCopy();
    }
    return STATUS_SUCCESS;
}
