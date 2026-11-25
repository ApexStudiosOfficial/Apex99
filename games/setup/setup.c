/*
 * setup.c - Setup for the Apex Games disc (SETUP.EXE).
 *
 * Each game on the disc installs as a program of its own: its files go to
 * C:\Program Files\<game>, it gets a Start menu folder and an entry in Programs
 * and Features. Setup lists the games found on the disc; ones already installed
 * are copied again (repaired) when picked.
 */
#include "ofc.h"

static SHWINDOW Win;
#define PUBLISHER_DEFAULT "Apex Studios"

typedef struct { PCWSTR Disc, Dest; BOOLEAN Optional; } GFILE;
typedef struct {
    PCSTR Name, Text, Publisher, Version;
    PCWSTR Folder;                      /* on the disc */
    PCWSTR Target;                      /* under C:\Program Files */
    SH_INSTALL_PROGRAM Program;
    const GFILE *Files;
    ULONG FileCount;
    BOOLEAN OnDisc, Installed, Want;
} GAME;

static const GFILE CcFiles[] = {
    { L"CCUBE.EXE", L"ClassiCube.exe", FALSE },
    { L"CCUBE.AIM", L"CCUBE.AIM", TRUE },
    { L"CCUBE16.AIM", L"CCUBE16.AIM", TRUE },
    { L"CCTEX.ZIP", L"texpacks\\classicube.zip", TRUE },
    { L"CCAUDIO.ZIP", L"audio\\classicube.zip", TRUE },
    { L"FONTS\\DEJAVU.TTF", L"FONTS\\DejaVuSans.ttf", TRUE },
    { L"FONTS\\DEJAVUB.TTF", L"FONTS\\DejaVuSans-Bold.ttf", TRUE },
    { L"LICENSE.TXT", L"License.txt", TRUE },
    { L"SOUNDS.TXT", L"Sound credits.txt", TRUE },
};
static const GFILE RaFiles[] = {
    { L"RETROARC.EXE", L"RetroArch.exe", FALSE },
    { L"RETROARC.AIM", L"RETROARC.AIM", TRUE },
    { L"RETROA16.AIM", L"RETROA16.AIM", TRUE },
    { L"CORES\\FCEUMM.SO", L"cores\\fceumm_libretro.so", FALSE },
    { L"CORES\\SNES9X.SO", L"cores\\snes9x2005_libretro.so", FALSE },
    { L"CORES\\GPGX.SO", L"cores\\genesis_plus_gx_libretro.so", FALSE },
    { L"CORES\\MGBA.SO", L"cores\\mgba_libretro.so", FALSE },
    { L"CORES\\PCSX.SO", L"cores\\pcsx_rearmed_libretro.so", FALSE },
    { L"INFO\\FCEUMM.INF", L"info\\fceumm_libretro.info", TRUE },
    { L"INFO\\SNES9X.INF", L"info\\snes9x2005_libretro.info", TRUE },
    { L"INFO\\GPGX.INF", L"info\\genesis_plus_gx_libretro.info", TRUE },
    { L"INFO\\MGBA.INF", L"info\\mgba_libretro.info", TRUE },
    { L"INFO\\PCSX.INF", L"info\\pcsx_rearmed_libretro.info", TRUE },
    { L"LICENSE.TXT", L"License.txt", TRUE },
    { L"README.TXT", L"Read me.txt", TRUE },
};
static const GFILE DosFiles[] = {
    { L"DOSBOX.EXE", L"DOSBox.exe", FALSE },
    { L"CORES\\DOSBOX.SO", L"cores\\dosbox_pure_libretro.so", FALSE },
    { L"INFO\\DOSBOX.INF", L"info\\dosbox_pure_libretro.info", TRUE },
    { L"DOSBOX.AIM", L"DOSBOX.AIM", TRUE },
    { L"DOSBOX16.AIM", L"DOSBOX16.AIM", TRUE },
    { L"LICENSE.TXT", L"License.txt", TRUE },
    { L"README.TXT", L"Read me.txt", TRUE },
};
static const GFILE DoomFiles[] = {
    { L"UZDOOM.EXE", L"UZDoom.exe", FALSE },
    { L"UZDOOM.PK3", L"uzdoom.pk3", FALSE },
    { L"GAMESUPP.PK3", L"game_support.pk3", FALSE },
    { L"WIDEGFX.PK3", L"game_widescreen_gfx.pk3", TRUE },
    { L"UZDOOM.SF2", L"soundfonts\\uzdoom.sf2", TRUE },
    { L"GENMIDI.WPL", L"fm_banks\\GENMIDI.GS.wopl", TRUE },
    { L"UZDOOM.AIM", L"UZDOOM.AIM", TRUE },
    { L"UZDOOM16.AIM", L"UZDOOM16.AIM", TRUE },
    { L"LICENSE.TXT", L"License.txt", TRUE },
    { L"README.TXT", L"Read me.txt", TRUE },
};
#define G(f) f, ARRAYSIZE(f)
static GAME Games[] = {
    { "ClassiCube", "Build with blocks, alone or on ClassiCube servers (a Minecraft Classic client).",
      "ClassiCube", "1.3.9", L"CCUBE", L"ClassiCube",
      { "ClassiCube", "classicube.exe", "ClassiCube.exe", "CCUBE.AIM", "Build with blocks, alone or with friends online", NULL }, G(CcFiles) },
    { "RetroArch", "Play games for the NES, SNES, Game Boy, Genesis and PlayStation (bring your own games).",
      "libretro", "1.22.2", L"RETROARC", L"RetroArch",
      { "RetroArch", "retroarch.exe", "RetroArch.exe", "RETROARC.AIM", "Play console games with emulators", NULL }, G(RaFiles) },
    { "DOSBox", "Play games and run programs made for MS-DOS (bring your own; DOSBox Pure).",
      "libretro", "1.0", L"DOSBOX", L"DOSBox",
      { "DOSBox", "dosbox.exe", "DOSBox.exe", "DOSBOX.AIM", "Play MS-DOS games", NULL }, G(DosFiles) },
    { "UZDoom", "Doom, Heretic, Hexen and more (needs your own game files, such as DOOM.WAD).",
      "UZDoom", "5.1", L"UZDOOM", L"UZDoom",
      { "UZDoom", "uzdoom.exe", "UZDoom.exe", "UZDOOM.AIM", "Play Doom and the games made with its engine", ".wad" }, G(DoomFiles) },
};
#define GAME_COUNT ((int)ARRAYSIZE(Games))

enum { PG_WELCOME, PG_OPTIONS, PG_COPY, PG_DONE, PG_FAILED, PG_NOGAMES };
static int Page;
static WCHAR DiscRoot[260];
static PAPXIMAGE BigIcon;

typedef struct { WCHAR From[260], To[260]; BOOLEAN Optional; int Game; } COPY_JOB;
#define MAX_JOBS 64
static COPY_JOB Jobs[MAX_JOBS];
static ULONG JobCount, JobDone, GameKB[8];
static CHAR Current[160], FailText[300];
static BOOLEAN PlayWhenDone = TRUE;
static int FirstInstalled = -1;

enum { EL_NEXT = 1, EL_BACK, EL_CANCEL, EL_CHECK = 10, EL_PLAY = 30 };

static BOOLEAN IsInstalled(PCSTR Name)
{
    for (ULONG i = 0; i < ShProductCount; i++) if (!_stricmp(ShProducts[i].Name, Name)) return TRUE;
    return FALSE;
}

static BOOLEAN Exists(PCWSTR Path)
{
    HANDLE h;
    if (!NT_SUCCESS(ZwOpenFile(&h, Path, 0))) return FALSE;
    ZwClose(h);
    return TRUE;
}

static VOID Scan(VOID)
{
    for (int i = 0; i < GAME_COUNT; i++) {
        WCHAR d[260], f[260];
        ShJoinPath(d, ARRAYSIZE(d), DiscRoot, Games[i].Folder);
        ShJoinPath(f, ARRAYSIZE(f), d, Games[i].Files[0].Disc);
        Games[i].OnDisc = Exists(f);
        Games[i].Installed = IsInstalled(Games[i].Name);
        Games[i].Want = Games[i].OnDisc && !Games[i].Installed;
    }
    BOOLEAN any = FALSE, anyNew = FALSE;
    for (int i = 0; i < GAME_COUNT; i++) { any |= Games[i].OnDisc; anyNew |= Games[i].Want; }
    if (any && !anyNew) for (int i = 0; i < GAME_COUNT; i++) Games[i].Want = Games[i].OnDisc;
}

static int Shown(int k)                 /* the k-th game on the disc */
{
    for (int i = 0; i < GAME_COUNT; i++) if (Games[i].OnDisc && !k--) return i;
    return -1;
}

static BOOLEAN AnyWanted(VOID) { for (int i = 0; i < GAME_COUNT; i++) if (Games[i].Want) return TRUE; return FALSE; }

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
static RECT CheckRect(RECT c, int k) { RECT r = Content(c); return MakeRect(r.left, r.top + 40 + k * 64, r.right - r.left, 58); }
static RECT PlayRect(RECT c) { RECT r = Content(c); return MakeRect(r.left, r.top + 110, 300, 24); }

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    GdiFillRect(s, c, RGB(255, 255, 255));
    RECT head = { c.left, c.top, c.right, c.top + 72 };
    GdiGradientRect(s, head, RGB(214, 236, 214), RGB(168, 210, 170));
    GdiFillRect(s, MakeRect(c.left, head.bottom, c.right - c.left, 1), RGB(120, 170, 125));
    if (BigIcon) GdiDrawImage(s, BigIcon, c.left + 20, c.top + 12, 255);
    FontDraw(s, Apxw.FontDisplay, c.left + 82, c.top + 46, "Apex Games Setup", RGB(30, 90, 40));
    RECT r = Content(c);
    LONG mw = r.right - r.left;
    ULONG ink = RGB(50, 60, 74), head2 = RGB(20, 30, 44);
    switch (Page) {
    case PG_WELCOME:
        FontDraw(s, Apxw.FontUiBold, r.left, r.top + 10, "Welcome", head2);
        Wrapped(s, Apxw.FontUi, r.left, r.top + 40, mw,
                "This disc has games ported to ApexOS. Setup installs the ones you pick, each in its own folder in "
                "C:\\Program Files, and adds them to the Start menu.\n\n"
                "The games draw their 3D pictures with Apex GL, ApexOS's OpenGL. Press Ctrl+Alt to get the mouse "
                "back when a game has captured it.", ink);
        if (!ShIsAdmin())
            Wrapped(s, Apxw.FontSmall, r.left, r.bottom - 22, mw,
                    "Installing programs needs an administrator. ApexOS will ask for permission.", RGB(130, 100, 40));
        break;
    case PG_OPTIONS:
        FontDraw(s, Apxw.FontUiBold, r.left, r.top + 10, "Which games would you like to install?", head2);
        for (int k = 0; Shown(k) >= 0; k++) {
            GAME *g = &Games[Shown(k)];
            RECT b = CheckRect(c, k);
            BOOLEAN hot = w->Hot == EL_CHECK + k;
            if (hot) GdiRoundRect(s, b, 4, RGB(234, 246, 234), RGB(234, 246, 234));
            ShDrawCheckbox(s, b.left + 8, b.top + 8, g->Want, hot);
            CHAR t[96];
            _snprintf(t, sizeof(t), "%s%s", g->Name, g->Installed ? "  (installed: picking it repairs it)" : "");
            FontDraw(s, Apxw.FontUiBold, b.left + 32, b.top + 19, t, head2);
            Wrapped(s, Apxw.FontSmall, b.left + 32, b.top + 36, b.right - b.left - 40, g->Text, RGB(100, 110, 122));
        }
        break;
    case PG_COPY: {
        FontDraw(s, Apxw.FontUiBold, r.left, r.top + 10, "Installing...", head2);
        RECT bar = MakeRect(r.left, r.top + 60, mw, 18);
        GdiRoundRect(s, bar, 3, RGB(230, 230, 230), RGB(248, 248, 248));
        GdiRoundFrame(s, bar, 3, RGB(170, 175, 182));
        LONG fw = (LONG)((bar.right - bar.left - 2) * JobDone / MAX(JobCount, 1u));
        if (fw > 0) GdiRoundRect(s, MakeRect(bar.left + 1, bar.top + 1, fw, 16), 2, RGB(110, 190, 110), RGB(40, 140, 60));
        FontDrawFit(s, Apxw.FontSmall, r.left, r.top + 100, Current, RGB(110, 120, 132), mw);
        break;
    }
    case PG_DONE: {
        FontDraw(s, Apxw.FontUiBold, r.left, r.top + 10, "All done", head2);
        Wrapped(s, Apxw.FontUi, r.left, r.top + 40, mw,
                "Find the games on the Start menu under All Programs. To remove one, use Programs and Features "
                "in Control Panel.", ink);
        if (FirstInstalled >= 0) {
            RECT p = PlayRect(c);
            CHAR t[80];
            _snprintf(t, sizeof(t), "Play %s now", Games[FirstInstalled].Name);
            ShDrawCheckbox(s, p.left, p.top + 2, PlayWhenDone, w->Hot == EL_PLAY);
            FontDraw(s, Apxw.FontUi, p.left + 24, p.top + 16, t, ink);
        }
        break;
    }
    case PG_FAILED:
        FontDraw(s, Apxw.FontUiBold, r.left, r.top + 10, "A game couldn't be installed", RGB(170, 40, 30));
        Wrapped(s, Apxw.FontUi, r.left, r.top + 40, mw, FailText, ink);
        break;
    case PG_NOGAMES:
        FontDraw(s, Apxw.FontUiBold, r.left, r.top + 10, "No games found", RGB(170, 40, 30));
        Wrapped(s, Apxw.FontUi, r.left, r.top + 40, mw, "Setup didn't find any games next to it on this disc.", ink);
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

static VOID TargetOf(int g, PWCHAR Out, ULONG Chars)
{
    _snwprintf(Out, Chars, L"C:\\Program Files\\%s", Games[g].Target);
}

static BOOLEAN Auto;                   /* "/auto": ApexOS Ultimate's Setup installing them at First Boot */
static BOOLEAN AutoDesktop;            /* "/auto-desktop": and icons on the desktop (Setup asked) */
static VOID StartCopy(VOID)
{
    if (IoQueryDriveKind('C') != DRIVE_KIND_FIXED) {
        Fail("Games install on drive C:, and this computer doesn't have one. Install ApexOS on the hard disk first.",
             STATUS_OBJECT_PATH_NOT_FOUND);
        return;
    }
    JobCount = JobDone = 0;
    memset(GameKB, 0, sizeof(GameKB));
    for (int g = 0; g < GAME_COUNT; g++) {
        if (!Games[g].Want) continue;
        WCHAR src[260], dst[260];
        ShJoinPath(src, ARRAYSIZE(src), DiscRoot, Games[g].Folder);
        TargetOf(g, dst, ARRAYSIZE(dst));
        for (ULONG f = 0; f < Games[g].FileCount && JobCount < MAX_JOBS; f++) {
            COPY_JOB *j = &Jobs[JobCount++];
            ShJoinPath(j->From, ARRAYSIZE(j->From), src, Games[g].Files[f].Disc);
            ShJoinPath(j->To, ARRAYSIZE(j->To), dst, Games[g].Files[f].Dest);
            j->Optional = Games[g].Files[f].Optional;
            j->Game = g;
        }
    }
    Page = PG_COPY;
    strcpy(Current, "Getting ready...");
    ShInvalidateWindow(&Win);
}

static VOID Register(VOID)
{
    FirstInstalled = -1;
    for (int g = 0; g < GAME_COUNT; g++) {
        if (!Games[g].Want) continue;
        WCHAR dst[260];
        TargetOf(g, dst, ARRAYSIZE(dst));
        ShInstallOptions(SH_INSTALL_NO_DESKTOP);              /* asked at the end, or by ApexOS Setup (Milestone 38) */
        NTSTATUS st = ShInstallProduct(Games[g].Name, Games[g].Publisher, Games[g].Version, dst, MAX(GameKB[g], 1u), &Games[g].Program, 1);
        if (!NT_SUCCESS(st)) {
            CHAR m[160];
            _snprintf(m, sizeof(m), "%s couldn't be added to the Start menu.", Games[g].Name);
            Fail(m, st);
            return;
        }
        if (Auto && AutoDesktop) ShProductDesktopShortcuts(Games[g].Name);
        if (FirstInstalled < 0) FirstInstalled = g;
        DbgPrint("Games Setup: installed %s (%u KB)\n", Games[g].Name, GameKB[g]);
    }
    ShFilesChanged();
    Page = PG_DONE;
    ShInvalidateWindow(&Win);
    if (Auto) { Auto = AutoDesktop = FALSE; ShCloseWindow(&Win); }
    else {
        PCSTR names[GAME_COUNT];
        ULONG n = 0;
        for (int g = 0; g < GAME_COUNT; g++) if (Games[g].Want) names[n++] = Games[g].Name;
        ShAskDesktopIcons(&Win, n == 1 ? names[0] : "the games", names, n);
    }
}

static VOID CopyNext(VOID)
{
    if (JobDone >= JobCount) { Register(); return; }
    COPY_JOB *j = &Jobs[JobDone];
    PCWSTR leaf = wcsrchr(j->To, L'\\');
    CHAR n[96];
    ShUtf16ToUtf8(n, sizeof(n), leaf ? leaf + 1 : j->To, (ULONG)wcslen(leaf ? leaf + 1 : j->To));
    _snprintf(Current, sizeof(Current), "%s: copying %s", Games[j->Game].Name, n);
    WCHAR dir[260];
    wcsncpy(dir, j->To, 259);
    PWCHAR sl = wcsrchr(dir, L'\\');
    if (sl) { *sl = 0; MakeFolders(dir); }
    PVOID data;
    ULONG size;
    NTSTATUS st = IoReadWholeFile(j->From, &data, &size);
    if (NT_SUCCESS(st)) {
        st = IoWriteWholeFile(j->To, data, size);
        ExFreePool(data);
        GameKB[j->Game] += (size + 1023) / 1024;
    }
    if (!NT_SUCCESS(st) && !j->Optional) {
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
    if (Page == PG_OPTIONS) for (int k = 0; Shown(k) >= 0; k++) { RECT r = CheckRect(c, k); if (PtInRect(&r, x, y)) return EL_CHECK + k; }
    if (Page == PG_DONE && FirstInstalled >= 0) { RECT p = PlayRect(c); if (PtInRect(&p, x, y)) return EL_PLAY; }
    return 0;
}

static VOID Finish(VOID)
{
    BOOLEAN play = Page == PG_DONE && PlayWhenDone && FirstInstalled >= 0;
    ShCloseWindow(&Win);
    if (play) {
        WCHAR dst[260], exe[300], name[64];
        TargetOf(FirstInstalled, dst, ARRAYSIZE(dst));
        RtlAnsiToUnicode(name, ARRAYSIZE(name), Games[FirstInstalled].Program.File);
        ShJoinPath(exe, ARRAYSIZE(exe), dst, name);
        ShRunProgramFile(exe, NULL, FALSE);
    }
}

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl);
    if (id >= EL_CHECK && id < EL_CHECK + GAME_COUNT) {
        int g = Shown(id - EL_CHECK);
        if (g >= 0) Games[g].Want = !Games[g].Want;
        ShInvalidateWindow(w);
        return;
    }
    switch (id) {
    case EL_CANCEL: ShCloseWindow(w); return;
    case EL_BACK: Page = PG_WELCOME; break;
    case EL_PLAY: PlayWhenDone = !PlayWhenDone; break;
    case EL_NEXT:
        if (Page == PG_WELCOME) Page = PG_OPTIONS;
        else if (Page == PG_OPTIONS) {
            if (!AnyWanted()) break;
            if (ShIsAdmin()) StartCopy();
            else ShElevate("Apex Games Setup", BigIcon ? BigIcon : ShIcons.Setup, ElevatedFor, NULL);
        } else Finish();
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
    if (Args->FirstRun) {
        WCHAR ip[260];
        ShJoinPath(ip, ARRAYSIZE(ip), Args->Folder, L"SETUP.AIM");
        BigIcon = ShLoadImageFile(ip);
        ShJoinPath(ip, ARRAYSIZE(ip), Args->Folder, L"SETUP16.AIM");
        PAPXIMAGE small = ShLoadImageFile(ip);
        Win.Title = "Apex Games Setup";
        Win.Icon = small ? small : ShIcons.Setup;
        RECT wa = ShWorkArea();
        Win.Rect = MakeRect(wa.left + (wa.right - wa.left - 620) / 2, wa.top + (wa.bottom - wa.top - 520) / 2, 620, 520);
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
        BOOLEAN any = FALSE;
        for (int i = 0; i < GAME_COUNT; i++) any |= Games[i].OnDisc;
        Page = any ? PG_WELCOME : PG_NOGAMES;
        PlayWhenDone = TRUE;
    }
    ShOpenWindow(&Win);
    ShBringToFront(&Win);
    if (Args->Document && !_wcsnicmp(Args->Document, L"/auto", 5) && Page == PG_WELCOME) {
        Auto = TRUE;
        AutoDesktop = !_wcsicmp(Args->Document, L"/auto-desktop");
        PlayWhenDone = FALSE;
        StartCopy();
    }
    return STATUS_SUCCESS;
}
