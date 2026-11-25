/*
 * setup.c - Apex Live Setup (SETUP.EXE on the Apex Live disc, and in \SystemRoot\EXTRAS\LIVE on
 * ApexOS Ultimate), Milestone 32. Like Windows Live Essentials' installer: pick the programs you
 * want, and they go in C:\Program Files\Apex Live; run it again to add or remove some.
 *
 * Apex Live Toolbar is part of Apex Thundershock: installing it only records it in LIVE.INI,
 * which Thundershock reads (ShLiveHas). Apex Family Controls' rules are kept by ApexOS itself.
 */
#include "lv.h"

static SHWINDOW Win;
#define TARGET SH_LIVE_FOLDER

enum { IT_FILM, IT_SLIDES, IT_WRITER, IT_CHAT, IT_CHATSRV, IT_TOOLBAR, IT_FAMILY, IT_SAM, IT_SCENE, IT_COUNT };
typedef struct {
    PCSTR Name, Text;
    PCSTR Exe, File, Icon, Small, Ext;
    BOOLEAN Have, Want;
} ITEM;
static ITEM Items[IT_COUNT] = {
    { "Apex Film Editor", "Make movies from your videos, photos and music: trim, titles, transitions, colour grading", "filmedit.exe", "FILMEDIT.EXE", "FILMEDIT.AIM", "FILMED16.AIM", ".afp" },
    { "Apex Live Slideshow", "Organise, tag and fix up your photos, and show them with transitions", "slideshow.exe", "SLIDES.EXE", "SLIDES.AIM", "SLIDES16.AIM", NULL },
    { "Apex Journal Writer", "Write your journal (a blog) with pictures and links, and publish it to your own web site", "writer.exe", "WRITER.EXE", "WRITER.AIM", "WRITER16.AIM", ".ajp" },
    { "Apex Chat", "Instant messages with your buddies on the network", "chat.exe", "CHAT.EXE", "CHAT.AIM", "CHAT16.AIM", NULL },
    { "Apex Chat Server", "A chat server of your own, for Apex Chat across networks", "chatserver.exe", "CHATSRV.EXE", "CHATSRV.AIM", "CHATSR16.AIM", NULL },
    { "Apex Live Toolbar", "Search the web and more, right in Apex Thundershock" },
    { "Apex Family Controls", "Time limits, game and film ratings, and more, for your children's accounts", "family.exe", "FAMILY.EXE", "FAMILY.AIM", "FAMILY16.AIM", NULL },
    { "Sam Assistant", "A talking desktop assistant from another era: Claude thinks, Microsoft Sam (or ApexOS's voices) talks", "sam.exe", "SAM.EXE", "SAM.AIM", "SAM16.AIM", ".samchat" },
    { "SceneCraft", "Write screenplays: dialogue and scene beats, laid out as a script, with 79 skins", "scenecraft.exe", "SCENE.EXE", "SCENE.AIM", "SCENE16.AIM", ".scene" },
};

enum { PG_WELCOME, PG_OPTIONS, PG_COPY, PG_DONE, PG_FAILED, PG_NOTHERE };
static int Page;
static WCHAR DiscRoot[260], ProgDir[260];
static PAPXIMAGE BigIcon, ItemIcon[IT_COUNT];
static CHAR FailText[300], Current[160], NotHere[300];
typedef struct { WCHAR From[260], To[260]; } COPY_JOB;
#define MAX_JOBS 80
static COPY_JOB Jobs[MAX_JOBS];
static ULONG JobCount, JobDone, TotalKB;
static BOOLEAN Removing;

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
    BOOLEAN product = ShProductInstalled("Apex Live");
    for (int i = 0; i < IT_COUNT; i++) {
        ITEM *it = &Items[i];
        if (i == IT_TOOLBAR) it->Have = ShLiveHas(LIVE_TOOLBAR);
        else {
            WCHAR p[260], f[40];
            RtlAnsiToUnicode(f, ARRAYSIZE(f), it->File);
            ShJoinPath(p, ARRAYSIZE(p), TARGET, f);
            it->Have = product && Exists(p);
        }
        it->Want = it->Have || !product;          /* first time: everything ticked, like Live Essentials */
    }
}

static BOOLEAN Changes(VOID) { for (int i = 0; i < IT_COUNT; i++) if (Items[i].Want != Items[i].Have) return TRUE; return FALSE; }
static BOOLEAN AnyWanted(VOID) { for (int i = 0; i < IT_COUNT; i++) if (Items[i].Want) return TRUE; return FALSE; }

/* ------------------------------------------------------------ drawing */
static RECT Content(RECT c) { return (RECT){ c.left + 32, c.top + 92, c.right - 32, c.bottom - 60 }; }
static RECT NextRect(RECT c) { return MakeRect(c.right - 124, c.bottom - 44, 108, 30); }
static RECT BackRect(RECT c) { return MakeRect(c.right - 240, c.bottom - 44, 108, 30); }
static RECT CheckRect(RECT c, int k) { RECT r = Content(c); return MakeRect(r.left, r.top + 30 + k * 40, r.right - r.left, 39); }

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    GdiFillRect(s, c, RGB(255, 255, 255));
    LvHeader(s, MakeRect(c.left, c.top, c.right - c.left, 72), BigIcon, "Apex Live", "Essentials for ApexOS");
    RECT r = Content(c);
    LONG mw = r.right - r.left;
    ULONG ink = RGB(50, 60, 74), head2 = RGB(20, 30, 44);
    switch (Page) {
    case PG_WELCOME:
        FontDraw(s, Apxw.FontUiBold, r.left, r.top + 10, "Welcome to Apex Live", head2);
        ShDrawWrapped(s, Apxw.FontUi, r.left, r.top + 40, mw,
            "Apex Live is a set of programs for ApexOS: a movie maker, a photo gallery, a journal writer, instant messaging, "
            "a toolbar for Apex Thundershock and family controls.\n\n"
            "On the next page, pick the ones you want. You can run Setup again later to add or remove programs, and Programs "
            "and Features in Control Panel removes all of Apex Live.", ink, 20);
        if (!ShIsAdmin())
            ShDrawWrapped(s, Apxw.FontSmall, r.left, r.bottom - 22, mw, "Installing needs an administrator. ApexOS will ask for permission.", RGB(130, 100, 40), 2);
        break;
    case PG_OPTIONS:
        FontDraw(s, Apxw.FontUiBold, r.left, r.top + 10, "Choose the programs you want", head2);
        for (int k = 0; k < IT_COUNT; k++) {
            ITEM *it = &Items[k];
            RECT b = CheckRect(c, k);
            BOOLEAN hot = w->Hot == EL_CHECK + k;
            if (hot) GdiRoundRect(s, b, 4, RGB(234, 242, 252), RGB(234, 242, 252));
            ShDrawCheckbox(s, b.left + 8, b.top + 6, it->Want, hot);
            if (ItemIcon[k]) GdiDrawImageScaled(s, ItemIcon[k], MakeRect(b.left + 30, b.top + 4, 20, 20), 255);
            CHAR t[96];
            _snprintf(t, sizeof(t), "%s%s", it->Name, it->Have && it->Want ? "  (installed)" : it->Have ? "  (will be removed)" : "");
            FontDraw(s, Apxw.FontUiBold, b.left + 56, b.top + 17, t, it->Have && !it->Want ? RGB(170, 60, 40) : head2);
            FontDrawFit(s, Apxw.FontSmall, b.left + 56, b.top + 33, it->Text, RGB(100, 110, 122), b.right - b.left - 60);
        }
        break;
    case PG_COPY: {
        FontDraw(s, Apxw.FontUiBold, r.left, r.top + 10, Removing ? "Removing..." : "Installing...", head2);
        LvProgress(s, MakeRect(r.left, r.top + 60, mw, 18), JobDone, MAX(JobCount, 1u));
        FontDrawFit(s, Apxw.FontSmall, r.left, r.top + 100, Current, RGB(110, 120, 132), mw);
        break;
    }
    case PG_DONE:
        FontDraw(s, Apxw.FontUiBold, r.left, r.top + 10, "You're all set", head2);
        ShDrawWrapped(s, Apxw.FontUi, r.left, r.top + 40, mw,
            "The programs are in the Start menu, in the Apex Live folder. Apex Live Toolbar shows under Apex Thundershock's "
            "address bar, and Apex Family Controls is in the Start menu and Control Panel.\n\n"
            "To add or remove programs later, run Apex Live Setup again.", ink, 20);
        break;
    case PG_FAILED:
        FontDraw(s, Apxw.FontUiBold, r.left, r.top + 10, "Apex Live couldn't be installed", RGB(170, 40, 30));
        ShDrawWrapped(s, Apxw.FontUi, r.left, r.top + 40, mw, FailText, ink, 20);
        break;
    case PG_NOTHERE:
        FontDraw(s, Apxw.FontUiBold, r.left, r.top + 10, "Apex Live can't be installed here", RGB(170, 40, 30));
        ShDrawWrapped(s, Apxw.FontUi, r.left, r.top + 40, mw, NotHere, ink, 20);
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
        if (Changes()) ShDrawButton(s, NextRect(c), "Install", w->Hot == EL_NEXT, w->Pressed == EL_NEXT);
        else ShDrawFlatButton(s, NextRect(c), "Install", FALSE, FALSE, FALSE);
        break;
    case PG_COPY: break;
    default:
        ShDrawButton(s, NextRect(c), Page == PG_DONE ? "Close" : "Close", w->Hot == EL_NEXT, w->Pressed == EL_NEXT);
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
        Fail("Apex Live installs on drive C:, and this computer doesn't have one. Install ApexOS on the hard disk first.", STATUS_OBJECT_PATH_NOT_FOUND);
        return;
    }
    for (int i = 0; i < IT_COUNT; i++) {                     /* a new program needs the disc */
        if (!Items[i].Want || Items[i].Have || !Items[i].File) continue;
        WCHAR p[260], f[40];
        RtlAnsiToUnicode(f, ARRAYSIZE(f), Items[i].File);
        ShJoinPath(p, ARRAYSIZE(p), ProgDir, f);
        if (!Exists(p)) {
            CHAR m[200];
            _snprintf(m, sizeof(m), "To add %s, run Setup from the Apex Live disc (or, on ApexOS Ultimate, from the Start menu).", Items[i].Name);
            Fail(m, STATUS_OBJECT_NAME_NOT_FOUND);
            return;
        }
    }
    JobCount = JobDone = TotalKB = 0;
    Removing = FALSE;
    WCHAR icons[260];
    ShJoinPath(icons, ARRAYSIZE(icons), DiscRoot, L"ICONS");
    AddJob(icons, "PRODUCT.AIM", TARGET, "PRODUCT.AIM");
    /* Setup itself isn't copied (Milestone 38): it's run from the disc (or Ultimate's Start menu)
       to add or remove programs, as the other discs' Setups are. On the release's two-architecture
       disc it isn't even called SETUP.EXE (Setup-x86.exe, Setup-x86-64.exe), so copying it failed. */
    static const PCWSTR sets[] = { L"CLASSIC", L"LUNA", L"AERO", L"M8", L"M10" };
    for (int i = 0; i < IT_COUNT; i++) {
        ITEM *it = &Items[i];
        if (!it->Want || !it->File) continue;
        if (!it->Have) AddJob(ProgDir, it->File, TARGET, it->File);
        AddJob(icons, it->Icon, TARGET, it->Icon);
        AddJob(icons, it->Small, TARGET, it->Small);
        for (int k = 0; k < (int)ARRAYSIZE(sets); k++) {
            WCHAR from[260], to[260];
            ShJoinPath(from, ARRAYSIZE(from), icons, sets[k]);
            _snwprintf(to, ARRAYSIZE(to), L"%s\\ICONS\\%s", TARGET, sets[k]);
            AddJob(from, it->Icon, to, it->Icon);
            AddJob(from, it->Small, to, it->Small);
        }
    }
    Page = PG_COPY;
    strcpy(Current, "Getting ready...");
    ShInvalidateWindow(&Win);
}

static NTSTATUS WriteLiveIni(VOID)
{
    CHAR t[300];
    int n = _snprintf(t, sizeof(t), "; Apex Live: what's installed (read by ApexOS; removed with Apex Live)\r\nParts=");
    BOOLEAN first = TRUE;
    for (int i = 0; i < IT_COUNT; i++) {
        if (!Items[i].Want) continue;
        static PCSTR const part[IT_COUNT] = { "FilmEditor", "Slideshow", "JournalWriter", "Chat", "ChatServer", "Toolbar", "FamilyControls", "SamAssistant", "SceneCraft" };
        n += _snprintf(t + n, sizeof(t) - n, "%s%s", first ? "" : ",", part[i]);
        first = FALSE;
    }
    n += _snprintf(t + n, sizeof(t) - n, "\r\n");
    return IoWriteWholeFile(TARGET L"\\LIVE.INI", t, (ULONG)n);
}

static VOID Register(VOID)
{
    MakeFolders(TARGET);
    /* the programs taken away */
    for (int i = 0; i < IT_COUNT; i++)
        if (Items[i].Have && !Items[i].Want && Items[i].File) {
            WCHAR p[260], f[40];
            RtlAnsiToUnicode(f, ARRAYSIZE(f), Items[i].File);
            ShJoinPath(p, ARRAYSIZE(p), TARGET, f);
            ZwDeleteFile(p);
        }
    NTSTATUS st = WriteLiveIni();
    if (!NT_SUCCESS(st)) { Fail("Setup couldn't write LIVE.INI.", st); return; }
    SH_INSTALL_PROGRAM_EX progs[IT_COUNT];
    ULONG n = 0;
    for (int i = 0; i < IT_COUNT; i++)
        if (Items[i].Want && Items[i].File)
            progs[n++] = (SH_INSTALL_PROGRAM_EX){ Items[i].Name, Items[i].Exe, Items[i].File, Items[i].Icon, Items[i].Text, Items[i].Ext, NULL };
    /* an older Apex Live put a copy of Setup in its folder: it goes */
    ZwDeleteFile(TARGET L"\\SETUP.EXE");
    ZwDeleteFile(TARGET L"\\SETUP.AIM");
    ULONG kb = TotalKB;
    for (ULONG k = 0; k < ShProductCount; k++) if (!_stricmp(ShProducts[k].Name, "Apex Live")) kb += ShProducts[k].SizeKB;
    if (!AnyWanted()) {
        st = ShUninstallProduct("Apex Live");
        if (!NT_SUCCESS(st)) { Fail("Apex Live couldn't be removed.", st); return; }
    } else {
        ShInstallOptions(SH_INSTALL_NO_DESKTOP);              /* asked at the end (Milestone 38) */
        st = ShInstallProductEx("Apex Live", "Apex Studios", "2026", TARGET, MAX(kb, 1u), progs, n);
        if (!NT_SUCCESS(st)) { Fail("Apex Live couldn't be added to Programs and Features.", st); return; }
    }
    ShInstalledChanged();
    ShFilesChanged();
    DbgPrint("Live Setup: done (%u programs, %u KB copied)\n", n, TotalKB);
    Page = PG_DONE;
    ShInvalidateWindow(&Win);
    if (AnyWanted()) { static PCSTR const p[] = { "Apex Live" }; ShAskDesktopIcons(&Win, "Apex Live", p, 1); }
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
    if (!NT_SUCCESS(st) && _wcsicmp(j->From, j->To)) {
        CHAR m[200];
        _snprintf(m, sizeof(m), "%s couldn't be copied.", n);
        Fail(m, st);
        return;
    }
    JobDone++;
    ShInvalidateWindow(&Win);
}

static VOID ElevatedFor(PVOID Ctx, BOOLEAN Allowed) { UNREFERENCED_PARAMETER(Ctx); if (Allowed) StartCopy(); }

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
        Items[id - EL_CHECK].Want = !Items[id - EL_CHECK].Want;
        ShInvalidateWindow(w);
        return;
    }
    switch (id) {
    case EL_CANCEL: ShCloseWindow(w); return;
    case EL_BACK: Page = PG_WELCOME; break;
    case EL_NEXT:
        if (Page == PG_WELCOME) Page = PG_OPTIONS;
        else if (Page == PG_OPTIONS) {
            if (!Changes()) break;
            if (ShIsAdmin() || w->Elevated) StartCopy();
            else ShElevate("Apex Live Setup", BigIcon ? BigIcon : ShIcons.Setup, ElevatedFor, NULL);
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
#ifdef __x86_64__
    ShJoinPath(ProgDir, ARRAYSIZE(ProgDir), Args->Folder, L"LIVE64");
#else
    ShJoinPath(ProgDir, ARRAYSIZE(ProgDir), Args->Folder, L"LIVE");
#endif
    if (Args->FirstRun) {
        WCHAR ip[260];
        ShJoinPath(ip, ARRAYSIZE(ip), Args->Folder, L"ICONS\\SETUP.AIM");
        BigIcon = ShLoadImageFile(ip);
        ShJoinPath(ip, ARRAYSIZE(ip), Args->Folder, L"ICONS\\SETUP16.AIM");
        PAPXIMAGE small = ShLoadImageFile(ip);
        for (int i = 0; i < IT_COUNT; i++) {
            WCHAR f[40], rel[60];
            if (!Items[i].Small) { ItemIcon[i] = i == IT_TOOLBAR ? ShIcons.Browser16 : NULL; continue; }
            RtlAnsiToUnicode(f, ARRAYSIZE(f), Items[i].Small);
            _snwprintf(rel, ARRAYSIZE(rel), L"ICONS\\%s", f);
            ShJoinPath(ip, ARRAYSIZE(ip), Args->Folder, rel);
            ItemIcon[i] = ShLoadImageFile(ip);
        }
        if (!ItemIcon[IT_TOOLBAR]) {
            ShJoinPath(ip, ARRAYSIZE(ip), Args->Folder, L"ICONS\\TOOLBA16.AIM");
            ItemIcon[IT_TOOLBAR] = ShLoadImageFile(ip);
        }
        Win.Title = "Apex Live Setup";
        Win.Icon = small ? small : ShIcons.Setup;
        RECT wa = ShWorkArea();
        LONG wh = MIN(660, wa.bottom - wa.top - 10);
        Win.Rect = MakeRect(wa.left + (wa.right - wa.left - 660) / 2, wa.top + (wa.bottom - wa.top - wh) / 2, 660, wh);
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
            strcpy(NotHere, "Apex Live is for the desktop editions of ApexOS.");
        } else {
            WCHAR probe[260];
            ShJoinPath(probe, ARRAYSIZE(probe), ProgDir, L"CHAT.EXE");
            if (!Exists(probe)) {
                WCHAR here[260];
                ShJoinPath(here, ARRAYSIZE(here), Args->Folder, L"CHAT.EXE");     /* run from C:\Program Files\Apex Live */
                if (Exists(here)) wcsncpy(ProgDir, Args->Folder, 259);
                else {
                    Page = PG_NOTHERE;
                    strcpy(NotHere, "This Setup's programs aren't next to it. Run the Setup for your ApexOS from the Apex Live disc: "
                                    "Setup-x86.exe for 32-bit, Setup-x86-64.exe for 64-bit.");
                }
            }
        }
    }
    ShOpenWindow(&Win);
    ShBringToFront(&Win);
    return STATUS_SUCCESS;
}
