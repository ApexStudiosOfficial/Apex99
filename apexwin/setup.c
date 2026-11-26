/*
 * setup.c - ApexOS Setup, the counterpart of Windows Setup.
 *
 * Started from the disc, ApexOS comes up in the Setup environment (like Windows PE):
 * no taskbar, desktop or Start menu, only this wizard on the Setup background.
 * Shift+F10 opens a Command Prompt. "Try ApexOS without installing" goes on to
 * the desktop, where an icon brings Setup back as an ordinary window.
 *
 *   Welcome        Install now / Repair your computer / Try ApexOS
 *   Product key    25 characters; the key picks the edition (prodkey.c)
 *   License        the terms, to accept
 *   Type           Upgrade (an ApexOS found on disk 0) or Custom
 *   Where          the disk utility: disks, partitions and unallocated space;
 *                  New, Delete, Format, Refresh
 *   Features       what to install besides the core
 *   Account        user name, password, picture, computer name
 *   Personalize    theme and desktop background, with a preview
 *   Summary        ready to install
 *   Installing     copy, features, boot manager, settings
 *   Restart        counts down from 10 and restarts into the installed system
 *
 *   Repair: Startup Repair (rewrites the boot manager for an installed ApexOS),
 *           Disk Utility, Command Prompt, Restart.
 *
 * Disk layout after Setup (disk 0, MBR):
 *
 *   sector 0              ApexOS MBR code + the partition table
 *   sectors 1..63         APXLDR, its boot table rewritten for the hard disk
 *   sectors 64..          the boot modules (kernel, fonts, cursor, orb), compressed
 *   partitions            the one ApexOS is on is marked active; its \ApexOS is
 *                         \SystemRoot and it becomes C: when ApexOS starts
 *
 * The boot area is the gap in front of the first partition (4 MB when ApexOS made
 * the partition), which nothing else uses. ApexOS installs to disk 0, the disk the
 * computer starts from.
 */
#include "shell.h"

/* Setup shows the ApexOS logo in black (the disc's boot files); an older disc: the orb */
#define SETUP_LOGO       (Apxw.LogoBlack ? Apxw.LogoBlack : Apxw.OrbBig)
#define SETUP_LOGO_SMALL (Apxw.LogoBlack ? Apxw.LogoBlack : Apxw.Orb)
#include "../boot/inc/apxlz.h"

enum {
    PG_WELCOME, PG_KEY, PG_LICENSE, PG_TYPE, PG_DISK, PG_FEATURES, PG_ICONS, PG_ACCOUNT, PG_PERSONALIZE, PG_SUMMARY,
    PG_INSTALL, PG_DONE, PG_FAILED, PG_REPAIR, PG_REPAIRING,
    PG_FB_WELCOME, PG_FB_NETWORK, PG_FB_THANKS,         /* First Boot (with PG_ACCOUNT and PG_PERSONALIZE) */
    PG_FB_EXTRAS                                        /* Ultimate: Apex Office and Apex Games going in (Milestone 38) */
};
enum {
    E_NEXT = EL_FIRST, E_BACK, E_INSTALLNOW, E_REPAIR, E_TRY, E_KEY, E_ACCEPT, E_LICTEXT, E_UPGRADE, E_CUSTOM,
    E_REFRESH, E_DELETE, E_FORMAT, E_NEW, E_SIZE, E_APPLY, E_CANCELNEW, E_USER, E_PW, E_PW2, E_PC,
    E_REP_STARTUP, E_REP_CMD, E_REP_DISK, E_REP_RESTART, E_TABLE, E_NETLOC, E_NETLOC2, E_NETLOC3, E_NETRETRY,
    E_ICON_OFFICE, E_ICON_GAMES, E_FS_FAT32, E_FS_EXFAT, E_FS_NTFS,
    E_ROW = EL_FIRST + 100, E_FEAT = EL_FIRST + 140, E_PIC = EL_FIRST + 160, E_THEME = EL_FIRST + 180,
    E_WALL = EL_FIRST + 240,                /* after E_THEME's SH_THEME_COUNT */
};

#define LDR_LBA         1
#define LDR_MAX_SECTORS 62
#define MODULES_LBA     64
#define MIN_PART_SECTORS 70000          /* ~34 MB: the smallest FAT32 volume */
#define NEW_FIRST_LBA   65536           /* a partition at the start of a disk leaves 32 MB for the boot manager (4 MB before
                                           Milestone 38; disks partitioned then still fit, tools/chkbootarea.py checks) */

SHWINDOW SetupWindow;

static int Page;
static BOOLEAN DiskUtilityOnly;         /* the disk page opened from Repair */
static BOOLEAN CaretOn = TRUE;
static ULONGLONG LastBlink, LastPoll;
static ULONG Frame;

/* product key */
static CHAR KeyRaw[26];
static int KeyEdition = ED_NONE;
static BOOLEAN KeyWrongDisc;            /* a good key, for another edition's disc (or the other architecture) */
static int KeyFoundEdition = ED_NONE, KeyFoundArch;   /* what a key that doesn't fit this disc is for */

/* the features ApexOS Server doesn't have (Paint, Browser, Media, Games) */
static int SetupEdition(VOID);
static BOOLEAN NotInEdition(int i);
/* Apex Office and Apex Games: only ApexOS Ultimate's disc has them */
static BOOLEAN UltimateMissing(int i);
/* Embedded (Milestone 38) leaves out everything but the core: Paint, Browser, Media, Games,
   the pictures, sounds and voices */
static BOOLEAN NotInEdition(int i)
{
    BOOLEAN school = KeyEdition == ED_STUDENT || KeyEdition == ED_EDUCATOR;      /* Milestone 39: Thundershock, not the rest */
    return (KeyEdition == ED_SERVER && i >= 1 && i <= 4) || (KeyEdition == ED_EMBEDDED && i >= 1 && i <= 7) ||
           (school && i >= 1 && i <= 7 && i != 2) || UltimateMissing(i);
}
/* an extra this edition builds in: Apex Office on Ultimate and Business, Apex Games on Ultimate */
static BOOLEAN ExtraAllowed(int i);

/* why a good key doesn't fit this disc */
static VOID KeyWrongText(PCHAR b, ULONG Size)
{
    CHAR disc[48];
    if (ShDiscEdition != ED_NONE) _snprintf(disc, sizeof(disc), "ApexOS %s (%s)", ShEditionNames[ShDiscEdition], ShArchNames[ShDiscArch]);
    else _snprintf(disc, sizeof(disc), "ApexOS (%s)", ShArchNames[ShDiscArch]);
    if (KeyFoundArch == ARCH_LEGACY)
        _snprintf(b, Size, "The product key is incorrect. It's a key from an older ApexOS (Milestone 19 or before); "
                  "type a key for %s from docs\\ProductKeys.txt.", disc);
    else
        _snprintf(b, Size, "The product key is incorrect. It's for ApexOS %s (%s), and this disc installs %s. "
                  "Type a key for %s, or use the %s disc.", ShEditionNames[KeyFoundEdition], ShArchNames[KeyFoundArch], disc, disc,
                  ShEditionNames[KeyFoundEdition]);
}

/* license */
static BOOLEAN Accepted;
static LONG LicScroll, LicHeight;

/* install type */
static BOOLEAN Upgrade;

/* the disks: one row per partition and per stretch of unallocated space */
typedef struct _DROW {
    UCHAR Disk;
    BOOLEAN Free;                       /* unallocated space */
    BOOLEAN DiskHeader;                 /* a disk without a partition table: all unallocated */
    ULONG Part;                         /* partition slot (1..4) */
    ULONGLONG Start, Sectors;
    UCHAR Type;
    BOOLEAN Active;
    WCHAR Letter;
    CHAR Label[16];
    BOOLEAN Formatted;                  /* has a file system ApexOS reads */
    ULONGLONG FreeBytes;
    BOOLEAN HasApex;
    CHAR Fs[8];                         /* its file system: FAT32, exFAT, NTFS... */
} DROW;
#define MAX_ROWS 24
static DROW Rows[MAX_ROWS];
static int RowCount, RowSel = -1, RowTop;
static ULONG DiskCount;
static BOOLEAN NewOpen;                 /* the size box for "New" is showing */
static SH_EDIT SizeEdit;
static CHAR DiskMsg[240];
static BOOLEAN DiskMsgBad;
static int Target = -1;                 /* the row ApexOS goes to */
static DROW TargetRow;

/* features */
typedef struct _FEATURE {
    PCSTR Key, Name, Description;
    PCWSTR Paths[3];                    /* under \APEX, for the size */
    BOOLEAN Required;
    BOOLEAN Ultimate;                   /* ApexOS Ultimate's (Milestone 38): from \APEX\EXTRAS, set up at First Boot */
    PCSTR Product;                      /* ...and the product its Setup installs */
    PCWSTR Setup;                       /* ...and that Setup, under \APEX (and \SystemRoot once copied) */
} FEATURE;
static const FEATURE Features[] = {
    { "Core", "ApexOS", "The system, fonts, icons, the desktop and the themes' sounds",
      { L"SYSTEM32", L"FONTS", L"CURSORS" }, TRUE },
    { "Paint", "Apex Paint", "Draw pictures and save them as BMP files", { NULL }, FALSE },
    { "Browser", "Apex Thundershock", "Browse the web", { NULL }, FALSE },
    { "Media", "Photos and Media Player", "With the Sample Pictures, Music and Videos", { L"MEDIA\\PICTURES", L"MEDIA\\MUSIC", L"MEDIA\\VIDEOS" }, FALSE },
    { "Games", "Games", "Solitaire, Minesweeper and 3D Pinball", { L"PINBALL" }, FALSE },
    { "Backgrounds", "Desktop backgrounds", "All the pictures; without them, only the background you pick", { L"WEB" }, FALSE },
    { "Sounds", "More sound schemes", "Space, Underwater and Field", { L"MEDIA\\SPACE", L"MEDIA\\SEA", L"MEDIA\\FIELD" }, FALSE },
    { "Speech", "Voices", "Rick, Sally and Alan, for Narrator and speaking programs (Kal is always there)", { L"SPEECH" }, FALSE },
    { "Office", "Apex Office", "Write, Sheets, Show, Mail and the rest of Apex Office Complete", { L"EXTRAS\\OFFICE" }, FALSE,
      TRUE, "Apex Office", L"EXTRAS\\OFFICE\\SETUP.EXE" },
    { "ApexGames", "Apex Games", "ClassiCube, RetroArch and UZDoom", { L"EXTRAS\\GAMES" }, FALSE,
      TRUE, "ClassiCube", L"EXTRAS\\GAMES\\SETUP.EXE" },
};
#define FEATURE_COUNT ((int)ARRAYSIZE(Features))
static BOOLEAN FeatOn[FEATURE_COUNT];
static ULONGLONG FeatBytes[FEATURE_COUNT];
static BOOLEAN FeatMeasured;
static BOOLEAN FeatOnDisc[16];          /* an Ultimate feature: is its Setup on this disc? */
static BOOLEAN DeskIcon[16];            /* an Ultimate feature: its icons on the desktop when Setup is done? */
static int ExtraNow = -1;               /* First Boot: the Ultimate feature being set up */
static ULONGLONG ExtraSince;
static BOOLEAN ExtraPending[16], ExtraDesk[16];
static BOOLEAN FeatWanted(int i);
static VOID NextExtra(VOID);

/* account */
static SH_EDIT UserEdit, PwEdit, Pw2Edit, PcEdit;
static int Focus = E_USER;
static BOOLEAN PcTouched;
static ULONG Picture = 1;
static CHAR AccountMsg[160];

/* personalize */
static ULONG ThemeSel = SH_DEFAULT_THEME;
static int SetupEdition(VOID);
/* the themes the edition being installed comes with, one after another (Server: only Classic) */
static int SlotTheme(int Slot)
{
    for (ULONG i = 0; i < SH_THEME_COUNT; i++)
        if (ShThemeAllowedFor(SetupEdition(), i) && !Slot--) return (int)i;
    return -1;
}
static VOID FixThemeSel(VOID) { if (!ShThemeAllowedFor(SetupEdition(), ThemeSel)) ThemeSel = ShFirstAllowedTheme(SetupEdition()); }
static int WallSel = -1;                /* -1 the theme's own, 0..11 a picture, 100+ a colour */
static PAPXIMAGE Thumbs[SH_THEME_COUNT];
static const ULONG WallColors[4] = { RGB(26, 72, 128), RGB(0, 110, 120), RGB(90, 40, 120), RGB(60, 60, 70) };

/* the work, run by a worker thread */
enum { OP_NONE, OP_INSTALL, OP_DELETE, OP_FORMAT, OP_CREATE, OP_REPAIR };
static volatile int Op;
static volatile BOOLEAN Busy, OpDone;
static volatile NTSTATUS OpStatus;
static int OpRow;
static ULONGLONG OpSectors;
/* the file system Setup formats with (Milestone 38): FAT32, exFAT or NTFS (IO_FS_*) */
static ULONG FsChoice = IO_FS_FAT32;
static PCSTR const FsNames[] = { "FAT32", "exFAT", "NTFS" };
#define ESP_SECTORS (100 * 2048)        /* "System Reserved" in front of an exFAT or NTFS ApexOS: FAT32 for UEFI PCs */
static BOOLEAN IsFatType(UCHAR t) { return t == 0x0B || t == 0x0C || t == 0x0E || t == 0x06 || t == 0xEF; }
static volatile int Step;
static volatile ULONG Permille;
static CHAR Current[160];
static CHAR FailText[300];
static CHAR RepairText[300];
static ULONGLONG TotalBytes, CopiedBytes;
static WCHAR TargetLetter;
static ULONGLONG DoneAt;
static BOOLEAN Restarting;              /* Setup restarts the computer: let it close */
static BOOLEAN FirstBoot;               /* the First Boot pages (account, theme, network, thank you) */
static int SetupEdition(VOID) { return FirstBoot ? ShEffectiveEdition() : KeyEdition; }
static int NetLocation;                 /* First Boot: 0 Home, 1 Work, 2 Public */
static volatile BOOLEAN NetChecking;
static ULONGLONG FinishAt;

/* ================================================================ helpers */
static LONG Wrapped(PSURFACE s, PAPXFONT f, LONG x, LONG y, LONG MaxW, PCSTR Text, ULONG Color)
{
    CHAR line[200];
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
        if (*p == '\n' || *p == ' ') p++;
        if (s) FontDraw(s, f, x, y, line, Color);
        y += f->LineHeight + 4;
    }
    return y;
}

static BOOLEAN FileExists(PCWSTR P)
{
    HANDLE h;
    if (!NT_SUCCESS(ZwOpenFile(&h, P, FILE_NON_DIRECTORY_FILE))) return FALSE;
    ZwClose(h);
    return TRUE;
}

static BOOLEAN DirExists(PCWSTR P)
{
    HANDLE h;
    if (!NT_SUCCESS(ZwOpenFile(&h, P, FILE_DIRECTORY_FILE))) return FALSE;
    ZwClose(h);
    return TRUE;
}

static VOID Join(PWCHAR Out, PCWSTR Dir, PCWSTR Name)
{
    wcscpy(Out, Dir);
    SIZE_T n = wcslen(Out);
    if (n && Out[n - 1] != '\\') { Out[n++] = '\\'; Out[n] = 0; }
    if (wcslen(Out) + wcslen(Name) < 259) wcscat(Out, Name);
}

static VOID LetterPath(PWCHAR Out, WCHAR Letter, PCWSTR Rest)
{
    Out[0] = Letter;
    Out[1] = ':';
    Out[2] = '\\';
    wcscpy(Out + 3, Rest);
}

/* the drive the system is running from (it has \BOOT\APXLDR.BIN and \APEX) */
static BOOLEAN FindMedia(PWCHAR Root)
{
    for (WCHAR l = 'D'; l <= 'Z'; l++) {
        WCHAR a[40] = L"X:\\BOOT\\APXLDR.BIN", b[48] = L"X:\\APEX\\SYSTEM32\\APEXKRNL.EXE";
        a[0] = b[0] = l;
        if (FileExists(a) && FileExists(b)) { Root[0] = l; Root[1] = ':'; Root[2] = '\\'; Root[3] = 0; return TRUE; }
    }
    return FALSE;
}

static VOID MsgBox(PCSTR Text, SH_MB_ICON Icon)
{
    static PCSTR const ok[] = { "OK" };
    ShMessageBox(&SetupWindow, "Install ApexOS", Text, Icon, ok, 1, 0, 0, NULL, NULL);
}

static ULONG Mb(ULONGLONG Sectors) { return (ULONG)(Sectors / 2048); }

static VOID SizeText(PCHAR Out, ULONG Size, ULONGLONG Bytes)
{
    if (Bytes >= 1024ull * 1024 * 1024) {
        ULONG t = (ULONG)(Bytes * 10 / (1024ull * 1024 * 1024));
        _snprintf(Out, Size, "%u.%u GB", t / 10, t % 10);
    } else {
        ULONG t = (ULONG)(Bytes * 10 / (1024 * 1024));
        _snprintf(Out, Size, "%u.%u MB", t / 10, t % 10);
    }
}

/* ================================================================ the disks */
static VOID FillVolumeInfo(DROW *r)
{
    if (!r->Letter) return;
    WCHAR root[8] = L"X:\\";
    root[0] = r->Letter;
    HANDLE h;
    if (!NT_SUCCESS(ZwOpenFile(&h, root, FILE_DIRECTORY_FILE))) return;
    r->Formatted = TRUE;
    FILE_FS_SIZE_INFORMATION si;
    if (NT_SUCCESS(ZwQueryVolumeInformationFile(h, &si, sizeof(si), FileFsSizeInformation)))
        r->FreeBytes = si.AvailableAllocationUnits.QuadPart * si.SectorsPerAllocationUnit * si.BytesPerSector;
    UCHAR vb[sizeof(FILE_FS_VOLUME_INFORMATION) + 64];
    FILE_FS_VOLUME_INFORMATION *vi = (PVOID)vb;
    if (NT_SUCCESS(ZwQueryVolumeInformationFile(h, vi, sizeof(vb), FileFsVolumeInformation)))
        ShUtf16ToUtf8(r->Label, sizeof(r->Label), vi->VolumeLabel, MIN(vi->VolumeLabelLength / 2, 15u));
    FILE_FS_ATTRIBUTE_INFORMATION ai;
    if (NT_SUCCESS(ZwQueryVolumeInformationFile(h, &ai, sizeof(ai), FileFsAttributeInformation)))
        ShUtf16ToUtf8(r->Fs, sizeof(r->Fs), ai.FileSystemName, MIN(ai.FileSystemNameLength / 2, 7u));
    ZwClose(h);
    WCHAR k[48];
    LetterPath(k, r->Letter, L"ApexOS\\SYSTEM32\\APEXKRNL.EXE");
    r->HasApex = FileExists(k);
}

static VOID AddFree(UCHAR Disk, ULONGLONG Start, ULONGLONG End, BOOLEAN AtStart)
{
    if (RowCount >= MAX_ROWS) return;
    ULONGLONG s = AtStart ? MAX(Start, (ULONGLONG)NEW_FIRST_LBA) : (Start + 2047) & ~2047ull;
    if (End > 0xFFFFFFFFull) End = 0xFFFFFFFFull;
    if (End <= s || End - s < 16 * 2048) return;            /* less than 16 MB: not worth showing */
    DROW *r = &Rows[RowCount++];
    memset(r, 0, sizeof(*r));
    r->Disk = Disk;
    r->Free = TRUE;
    r->Start = s;
    r->Sectors = End - s;
}

static VOID ScanDisks(VOID)
{
    /* keep the selection where it was */
    DROW keep = RowSel >= 0 && RowSel < RowCount ? Rows[RowSel] : (DROW){ 0 };
    BOOLEAN hadSel = RowSel >= 0 && RowSel < RowCount;
    RowCount = 0;
    DiskCount = 0;
    if (KeHasBootOption("/NODISK")) { RowSel = -1; return; }
    DISK_LAYOUT *lay = ExAllocatePoolWithTag(NonPagedPool, sizeof(DISK_LAYOUT), 'tuSA');
    if (!lay) return;
    for (ULONG d = 0; d < 4; d++) {
        if (!NT_SUCCESS(IoQueryDiskLayout(d, lay))) continue;
        DiskCount = d + 1;
        if (!lay->Initialized || !lay->Count) {
            AddFree((UCHAR)d, 0, lay->Sectors, TRUE);
            continue;
        }
        ULONGLONG at = 0;
        BOOLEAN first = TRUE;
        for (ULONG i = 0; i < lay->Count && RowCount < MAX_ROWS; i++) {
            DISK_PARTITION *p = &lay->Partitions[i];
            AddFree((UCHAR)d, at, p->StartLba, first);
            first = FALSE;
            DROW *r = &Rows[RowCount++];
            memset(r, 0, sizeof(*r));
            r->Disk = (UCHAR)d;
            r->Part = p->Number;
            r->Start = p->StartLba;
            r->Sectors = p->Sectors;
            r->Type = p->Type;
            r->Active = p->Active;
            r->Letter = p->Letter;
            FillVolumeInfo(r);
            at = p->StartLba + p->Sectors;
        }
        AddFree((UCHAR)d, at, lay->Sectors, FALSE);
    }
    ExFreePool(lay);
    RowSel = -1;
    if (hadSel)
        for (int i = 0; i < RowCount; i++)
            if (Rows[i].Disk == keep.Disk && (Rows[i].Start == keep.Start || (keep.Free && Rows[i].Free &&
                Rows[i].Start <= keep.Start && keep.Start < Rows[i].Start + Rows[i].Sectors))) { RowSel = i; break; }
    if (RowSel < 0)
        for (int i = 0; i < RowCount; i++)
            if (Rows[i].Disk == 0) { RowSel = i; break; }
}

/* the first sector of the first partition on disk 0: the boot manager lives in front of it */
static ULONGLONG BootGap(VOID)
{
    ULONGLONG lowest = ~0ull;
    for (int i = 0; i < RowCount; i++)
        if (Rows[i].Disk == 0 && !Rows[i].Free && Rows[i].Start < lowest) lowest = Rows[i].Start;
    return lowest;
}

/* the FAT volume on disk 0 that UEFI PCs start ApexOS from (\EFI\BOOT and \BOOT): ApexOS's own partition when
   it's FAT32, else a System Reserved (EFI system) partition or another FAT one; 0 if there's none */
static WCHAR EfiVolume(const DROW *Target)
{
    if (Target && !Target->Free && IsFatType(Target->Type) && Target->Letter) return Target->Letter;
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < RowCount; i++) {
            const DROW *r = &Rows[i];
            if (r->Disk || r->Free || !r->Letter || !r->Formatted || (Target && r->Part == Target->Part)) continue;
            if (pass == 0 ? r->Type == 0xEF : IsFatType(r->Type)) return r->Letter;
        }
    return 0;
}

static ULONGLONG NeededBytes(VOID)
{
    ULONGLONG n = 4ull * 1024 * 1024;                       /* the user's folder, settings, room to breathe */
    for (int i = 0; i < FEATURE_COUNT; i++) if (FeatWanted(i)) n += FeatBytes[i];
    if (!FeatOn[5]) n += 4ull * 1024 * 1024;                 /* one background picture */
    return n;
}

/* can ApexOS go to the selected row? sets DiskMsg either way */
static BOOLEAN CheckTarget(VOID)
{
    DiskMsg[0] = 0;
    DiskMsgBad = TRUE;
    if (KeHasBootOption("/NODISK")) { strcpy(DiskMsg, "Disk drivers are turned off (Advanced Boot Options). Restart normally to install."); return FALSE; }
    if (!DiskCount) { strcpy(DiskMsg, "No hard disks were found. Add a hard disk to the computer's IDE controller, then restart from the disc."); return FALSE; }
    if (RowSel < 0 || RowSel >= RowCount) { strcpy(DiskMsg, "Select where to install ApexOS."); return FALSE; }
    DROW *r = &Rows[RowSel];
    CHAR need[24];
    SizeText(need, sizeof(need), NeededBytes());
    if (DiskUtilityOnly) {
        DiskMsgBad = FALSE;
        if (r->Free) _snprintf(DiskMsg, sizeof(DiskMsg), "Unallocated space. Click New to make a partition here.");
        else if (!r->Formatted) _snprintf(DiskMsg, sizeof(DiskMsg), "This partition isn't formatted. Click Format to put a %s file system on it.", FsNames[FsChoice]);
        else _snprintf(DiskMsg, sizeof(DiskMsg), "Partition %u on disk %u%s.", r->Part, r->Disk, r->HasApex ? ", with ApexOS installed" : "");
        return TRUE;
    }
    if (r->Disk != 0) {
        _snprintf(DiskMsg, sizeof(DiskMsg), "ApexOS can't be installed to disk %u. ApexOS installs on disk 0, the disk the computer "
                  "starts from. You can use this disk for files after installing.", r->Disk);
        return FALSE;
    }
    if (r->Free) {
        if (r->Sectors < MIN_PART_SECTORS + NEW_FIRST_LBA) { strcpy(DiskMsg, "This space is too small. ApexOS needs a partition of at least 64 MB."); return FALSE; }
        if (r->Sectors * 512 < NeededBytes() + (FsChoice != IO_FS_FAT32 ? ESP_SECTORS * 512ull : 0)) { _snprintf(DiskMsg, sizeof(DiskMsg), "This space is too small. ApexOS with the features you picked needs %s.", need); return FALSE; }
        ULONGLONG gap = BootGap();
        if (gap != ~0ull && gap < 2048 && gap < r->Start) { strcpy(DiskMsg, "The first partition on this disk starts too close to the beginning of the disk to leave room for the ApexOS boot manager."); return FALSE; }
        DiskMsgBad = FALSE;
        if (FsChoice == IO_FS_FAT32)
            _snprintf(DiskMsg, sizeof(DiskMsg), "Setup will make a new partition in this space (%u MB), format it as FAT32 and install ApexOS there.", Mb(r->Sectors));
        else
            _snprintf(DiskMsg, sizeof(DiskMsg), "Setup will make a new %s partition in this space (%u MB) and install ApexOS there, with a 100 MB "
                      "System Reserved partition (FAT32) after it that UEFI PCs start from.", FsNames[FsChoice], Mb(r->Sectors) - 100);
        return TRUE;
    }
    if (r->Type == 0xEF) { strcpy(DiskMsg, "This is the System Reserved partition UEFI PCs start from. Install ApexOS to another partition."); return FALSE; }
    if (!IsFatType(r->Type) && r->Type != 0x07) {
        _snprintf(DiskMsg, sizeof(DiskMsg), "ApexOS can't be installed to this partition: it's a type %02X partition from another system. "
                  "Delete it, or format it as %s.", r->Type, FsNames[FsChoice]);
        return FALSE;
    }
    if (!r->Formatted) { _snprintf(DiskMsg, sizeof(DiskMsg), "This partition isn't formatted. Click Format to put a %s file system on it first.", FsNames[FsChoice]); return FALSE; }
    if (r->Fs[0] && _stricmp(r->Fs, "FAT32") && _stricmp(r->Fs, "FAT") && _stricmp(r->Fs, "exFAT") && _stricmp(r->Fs, "NTFS")) {
        _snprintf(DiskMsg, sizeof(DiskMsg), "ApexOS can't be installed on a %s partition. Format it as FAT32, exFAT or NTFS first.", r->Fs);
        return FALSE;
    }
    if (r->Type == 0x07 && KeBootedFromUefi() && !EfiVolume(r)) {
        strcpy(DiskMsg, "This PC starts with UEFI, which needs a FAT32 partition to start ApexOS from, and this disk has none besides. "
               "Install ApexOS in unallocated space (Setup adds a System Reserved partition), or format this partition as FAT32.");
        return FALSE;
    }
    if (BootGap() < 1024) { strcpy(DiskMsg, "The first partition on this disk starts too close to the beginning of the disk to leave room for the ApexOS boot manager."); return FALSE; }
    if (r->FreeBytes < NeededBytes()) { _snprintf(DiskMsg, sizeof(DiskMsg), "There isn't enough free space on this partition. ApexOS with the features you picked needs %s.", need); return FALSE; }
    DiskMsgBad = FALSE;
    if (r->HasApex)
        strcpy(DiskMsg, "This partition already has ApexOS. A new installation moves it to the folder ApexOS.old; your files in Users stay.");
    else
        strcpy(DiskMsg, "ApexOS will be installed in the folder ApexOS on this partition. The files already on it are kept.");
    return TRUE;
}

/* an installed ApexOS on disk 0: the active partition's, else the first */
static int FindInstalled(VOID)
{
    int found = -1;
    for (int i = 0; i < RowCount; i++)
        if (Rows[i].Disk == 0 && Rows[i].HasApex && (found < 0 || Rows[i].Active)) found = i;
    return found;
}

/* ================================================================ features */
static ULONGLONG MeasureTree(PCWSTR Dir, ULONG Depth)
{
    if (Depth > 8) return 0;
    ULONGLONG total = 0;
    HANDLE h;
    if (!NT_SUCCESS(ZwOpenFile(&h, Dir, FILE_DIRECTORY_FILE))) return 0;
    PUCHAR buf = ExAllocatePoolWithTag(NonPagedPool, 4096, 'tuSA');
    WCHAR *child = ExAllocatePoolWithTag(NonPagedPool, 520, 'tuSA');
    ULONG got;
    BOOLEAN restart = TRUE;
    while (buf && child && NT_SUCCESS(ZwQueryDirectoryFile(h, buf, 4096, FALSE, restart, &got))) {
        restart = FALSE;
        for (PFILE_DIRECTORY_INFORMATION d = (PVOID)buf;; d = (PVOID)((PUCHAR)d + d->NextEntryOffset)) {
            WCHAR name[128];
            ULONG n = MIN(d->FileNameLength / 2, 127u);
            memcpy(name, d->FileName, n * 2);
            name[n] = 0;
            if (wcscmp(name, L".") && wcscmp(name, L"..")) {
                if (d->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) { Join(child, Dir, name); total += MeasureTree(child, Depth + 1); }
                else total += d->EndOfFile.QuadPart;
            }
            if (!d->NextEntryOffset) break;
        }
    }
    if (buf) ExFreePool(buf);
    if (child) ExFreePool(child);
    ZwClose(h);
    return total;
}

static BOOLEAN ExtraAllowed(int i)
{
    if (!Features[i].Ultimate) return TRUE;
    if (KeyEdition == ED_ULTIMATE) return TRUE;
    return KeyEdition == ED_BUSINESS && !_stricmp(Features[i].Key, "Office");
}
static BOOLEAN UltimateMissing(int i) { return Features[i].Ultimate && (!ExtraAllowed(i) || !FeatOnDisc[i]); }
static int LastShownFeature(VOID)
{
    int last = 0;
    for (int i = 0; i < FEATURE_COUNT; i++) if (ExtraAllowed(i)) last = i;
    return last;
}
static BOOLEAN FeatWanted(int i) { return (FeatOn[i] || Features[i].Required) && !NotInEdition(i); }
/* the page after Features: icons for Apex Office and Apex Games on the desktop? */
static BOOLEAN IconsPage(VOID)
{
    for (int i = 0; i < FEATURE_COUNT; i++) if (Features[i].Ultimate && FeatWanted(i)) return TRUE;
    return FALSE;
}

static VOID MeasureFeatures(VOID)
{
    if (FeatMeasured) return;
    WCHAR media[8], p[260], base[16];
    if (!FindMedia(media)) return;
    wcscpy(base, media);
    wcscat(base, L"APEX");
    for (int i = 0; i < FEATURE_COUNT; i++)
        if (Features[i].Ultimate) {
            HANDLE h;
            Join(p, base, Features[i].Setup);
            FeatOnDisc[i] = NT_SUCCESS(ZwOpenFile(&h, p, 0));
            if (FeatOnDisc[i]) ZwClose(h);
        }
    for (int i = 0; i < FEATURE_COUNT; i++)
        for (int k = 0; k < 3 && Features[i].Paths[k]; k++) {
            Join(p, base, Features[i].Paths[k]);
            FeatBytes[i] += MeasureTree(p, 0);
        }
    /* the core also has the default sounds */
    Join(p, base, L"MEDIA\\APEX");
    FeatBytes[0] += MeasureTree(p, 0) + 1024 * 1024;
    FeatMeasured = TRUE;
}

static int FeatureIndex(PCSTR Key)
{
    for (int i = 0; i < FEATURE_COUNT; i++) if (!_stricmp(Features[i].Key, Key)) return i;
    return -1;
}

/* the wallpaper files the chosen background needs (when the pictures aren't all copied) */
static PCWSTR WantedWallpaper(VOID)
{
    if (WallSel >= 0 && WallSel < 100) return ShThemes[WallSel].Wallpaper;
    if (WallSel < 0) return ShThemes[ThemeSel].Wallpaper;
    return NULL;
}

/* relative path under \APEX: leave it out? */
static BOOLEAN SkipPath(PCWSTR Rel, BOOLEAN Dir)
{
    if (!_wcsicmp(Rel, L"WEB\\EDITIONS")) return TRUE;   /* the Full disc's edition wallpapers: one is installed after the copy */
    if (!_wcsicmp(Rel, L"MEDIA\\PICTURES") || !_wcsicmp(Rel, L"MEDIA\\MUSIC") || !_wcsicmp(Rel, L"MEDIA\\VIDEOS")) return !FeatOn[FeatureIndex("Media")];
    if (!_wcsicmp(Rel, L"MEDIA\\SPACE") || !_wcsicmp(Rel, L"MEDIA\\SEA") || !_wcsicmp(Rel, L"MEDIA\\FIELD")) return !FeatOn[FeatureIndex("Sounds")];
    if (!_wcsicmp(Rel, L"PINBALL")) return !FeatOn[FeatureIndex("Games")];
    if (!_wcsicmp(Rel, L"SPEECH")) return !FeatOn[FeatureIndex("Speech")];
    if (!_wcsicmp(Rel, L"EXTRAS\\OFFICE")) return !FeatWanted(FeatureIndex("Office"));          /* Ultimate's, if chosen */
    if (!_wcsicmp(Rel, L"EXTRAS\\GAMES")) return !FeatWanted(FeatureIndex("ApexGames"));
    if (!Dir && !_wcsnicmp(Rel, L"WEB\\", 4) && !FeatOn[FeatureIndex("Backgrounds")]) {
        PCWSTR name = Rel + 4;
        SIZE_T n = wcslen(name);
        if (n < 4 || (_wcsicmp(name + n - 4, L".BMP") && _wcsicmp(name + n - 4, L".JPG"))) return FALSE;     /* the thumbnails stay */
        if (!_wcsicmp(name, L"AURORA.BMP")) return FALSE;               /* what the boot screen falls back to */
        if (!_wcsicmp(name, L"LOGON.JPG")) return FALSE;                /* the Welcome screen's */
        if (!_wcsicmp(name, L"EDITION.JPG")) return FALSE;              /* the edition's own wallpaper */
        PCWSTR want = WantedWallpaper();
        if (want) {
            PCWSTR slash = want + wcslen(want);
            while (slash > want && slash[-1] != '\\') slash--;
            if (!_wcsicmp(slash, name)) return FALSE;
        }
        return TRUE;
    }
    return FALSE;
}

/* ================================================================ the work */
static VOID Fail(PCSTR Text, NTSTATUS St)
{
    _snprintf(FailText, sizeof(FailText), "%s (status %08X)", Text, St);
    DbgPrint("Setup: %s\n", FailText);
    OpStatus = St ? St : STATUS_UNSUCCESSFUL;
}

static ULONGLONG CountTree(PCWSTR Src, PCWSTR Rel, ULONG Depth)
{
    if (Depth > 8) return 0;
    ULONGLONG total = 0;
    HANDLE h;
    if (!NT_SUCCESS(ZwOpenFile(&h, Src, FILE_DIRECTORY_FILE))) return 0;
    PUCHAR buf = ExAllocatePoolWithTag(NonPagedPool, 4096, 'tuSA');
    WCHAR *a = ExAllocatePoolWithTag(NonPagedPool, 520, 'tuSA'), *r = ExAllocatePoolWithTag(NonPagedPool, 520, 'tuSA');
    ULONG got;
    BOOLEAN restart = TRUE;
    while (buf && a && r && NT_SUCCESS(ZwQueryDirectoryFile(h, buf, 4096, FALSE, restart, &got))) {
        restart = FALSE;
        for (PFILE_DIRECTORY_INFORMATION d = (PVOID)buf;; d = (PVOID)((PUCHAR)d + d->NextEntryOffset)) {
            WCHAR name[128];
            ULONG n = MIN(d->FileNameLength / 2, 127u);
            memcpy(name, d->FileName, n * 2);
            name[n] = 0;
            if (wcscmp(name, L".") && wcscmp(name, L"..")) {
                BOOLEAN dir = (d->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                if (Rel[0]) Join(r, Rel, name); else wcscpy(r, name);
                if (!SkipPath(r, dir)) {
                    if (dir) { Join(a, Src, name); total += CountTree(a, r, Depth + 1); }
                    else total += d->EndOfFile.QuadPart;
                }
            }
            if (!d->NextEntryOffset) break;
        }
    }
    if (buf) ExFreePool(buf);
    if (a) ExFreePool(a);
    if (r) ExFreePool(r);
    ZwClose(h);
    return total;
}

static NTSTATUS CopyTree(PCWSTR Src, PCWSTR Dst, PCWSTR Rel, ULONG Depth)
{
    if (Depth > 8) return STATUS_SUCCESS;
    HANDLE h;
    NTSTATUS st = ZwCreateFile(&h, Dst, FILE_OPEN_IF, FILE_DIRECTORY_FILE, 0, NULL);
    if (!NT_SUCCESS(st)) return st;
    ZwClose(h);
    st = ZwOpenFile(&h, Src, FILE_DIRECTORY_FILE);
    if (!NT_SUCCESS(st)) return st;
    PUCHAR buf = ExAllocatePoolWithTag(NonPagedPool, 4096, 'tuSA');
    WCHAR *a = ExAllocatePoolWithTag(NonPagedPool, 520, 'tuSA'), *b = ExAllocatePoolWithTag(NonPagedPool, 520, 'tuSA');
    WCHAR *r = ExAllocatePoolWithTag(NonPagedPool, 520, 'tuSA');
    ULONG got;
    BOOLEAN restart = TRUE;
    while (NT_SUCCESS(st) && buf && a && b && r && NT_SUCCESS(ZwQueryDirectoryFile(h, buf, 4096, FALSE, restart, &got))) {
        restart = FALSE;
        for (PFILE_DIRECTORY_INFORMATION d = (PVOID)buf; NT_SUCCESS(st); d = (PVOID)((PUCHAR)d + d->NextEntryOffset)) {
            WCHAR name[128];
            ULONG n = MIN(d->FileNameLength / 2, 127u);
            memcpy(name, d->FileName, n * 2);
            name[n] = 0;
            if (wcscmp(name, L".") && wcscmp(name, L"..")) {
                BOOLEAN dir = (d->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                if (Rel[0]) Join(r, Rel, name); else wcscpy(r, name);
                if (!SkipPath(r, dir)) {
                    Join(a, Src, name);
                    Join(b, Dst, name);
                    if (dir) st = CopyTree(a, b, r, Depth + 1);
                    else {
                        ShUtf16ToUtf8(Current, sizeof(Current), r, (ULONG)wcslen(r));
                        PVOID data;
                        ULONG size;
                        st = IoReadWholeFile(a, &data, &size);
                        if (NT_SUCCESS(st)) {
                            st = IoWriteWholeFile(b, data, size);
                            ExFreePool(data);
                            CopiedBytes += size;
                            if (TotalBytes) Permille = (ULONG)(80 + MIN(CopiedBytes, TotalBytes) * 760 / TotalBytes);
                            /* the features come after the core files */
                            if (Step == 1 && (!_wcsnicmp(r, L"MEDIA\\", 6) || !_wcsnicmp(r, L"WEB\\", 4))) Step = 2;
                        }
                        if (!NT_SUCCESS(st)) DbgPrint("Setup: copying %S failed %08X\n", a, st);
                    }
                }
            }
            if (!d->NextEntryOffset) break;
        }
    }
    if (buf) ExFreePool(buf);
    if (a) ExFreePool(a);
    if (b) ExFreePool(b);
    if (r) ExFreePool(r);
    ZwClose(h);
    return st;
}

/* write Length bytes (padded to whole sectors) at sector Lba */
static NTSTATUS WriteSectors(PDEVICE_OBJECT Dev, ULONG Lba, PVOID Data, ULONG Length)
{
    ULONG padded = (Length + 511) & ~511u;
    PUCHAR buf = ExAllocatePoolWithTag(NonPagedPool, padded, 'tuSA');
    if (!buf) return STATUS_INSUFFICIENT_RESOURCES;
    memset(buf, 0, padded);
    memcpy(buf, Data, Length);
    NTSTATUS st = STATUS_SUCCESS;
    for (ULONG off = 0; off < padded && NT_SUCCESS(st); off += 65536) {
        ULONG n = MIN(padded - off, 65536u);
        st = IoReadWriteDevice(Dev, TRUE, (ULONGLONG)Lba * 512 + off, buf + off, n);
    }
    ExFreePool(buf);
    return st;
}

/* UEFI PCs start from the partition's \EFI\BOOT (the removable-media path every firmware looks
   at, Milestone 31): the shim, the 32-bit loader, ApexOS's loader and the key enroller */
static PVOID PatchedLdr;                /* APXLDR.BIN with the boot table InstallBootManager filled in */
static ULONG PatchedLdrSize;

static VOID InstallUefiBootFiles(PCWSTR Media, WCHAR Letter)
{
    static const PCWSTR names[] = { L"BOOTX64.EFI", L"BOOTIA32.EFI", L"grubx64.efi", L"mmx64.efi" };
    if (!Letter) return;
    WCHAR path[260], to[64];
    HANDLE h;
    LetterPath(to, Letter, L"EFI");
    if (NT_SUCCESS(ZwCreateFile(&h, to, FILE_OPEN_IF, FILE_DIRECTORY_FILE, 0, 0))) ZwClose(h);
    LetterPath(to, Letter, L"EFI\\BOOT");
    if (NT_SUCCESS(ZwCreateFile(&h, to, FILE_OPEN_IF, FILE_DIRECTORY_FILE, 0, 0))) ZwClose(h);
    NTSTATUS result = STATUS_SUCCESS;
    for (ULONG i = 0; i < ARRAYSIZE(names); i++) {
        Join(path, Media, L"EFI\\BOOT");
        wcscat(path, L"\\");
        wcscat(path, names[i]);
        PVOID data;
        ULONG size;
        if (!NT_SUCCESS(IoReadWholeFile(path, &data, &size))) { result = STATUS_NOT_FOUND; continue; }
        LetterPath(to, Letter, L"EFI\\BOOT\\");
        wcscat(to, names[i]);
        NTSTATUS st = IoWriteWholeFile(to, data, size);
        if (!NT_SUCCESS(st)) result = st;
        ExFreePool(data);
    }
    /* \BOOT\APXLDR.BIN with the boot table: the UEFI boot manager reads the boot files from the disk with it */
    if (PatchedLdr) {
        LetterPath(to, Letter, L"BOOT");
        if (NT_SUCCESS(ZwCreateFile(&h, to, FILE_OPEN_IF, FILE_DIRECTORY_FILE, 0, 0))) ZwClose(h);
        LetterPath(to, Letter, L"BOOT\\APXLDR.BIN");
        NTSTATUS st = IoWriteWholeFile(to, PatchedLdr, PatchedLdrSize);
        if (!NT_SUCCESS(st)) result = st;
    }
    DbgPrint("Setup: UEFI boot manager in %c:\\EFI\\BOOT: %08x\n", (CHAR)Letter, result);
}

/* the boot manager on disk 0, in front of its first partition; Partition is made active. Edition
   ("Professional") goes in as \APEX\EDITION.INI, a boot module, for the boot screen's colours. */
static NTSTATUS InstallBootManager(PCWSTR Media, ULONG Partition, PCSTR Edition)
{
    static const PCSTR modules[] = {
        "\\APEX\\SYSTEM32\\APEXKRNL.EXE", "\\APEX\\FONTS\\APXUI.FNT", "\\APEX\\FONTS\\APXUIB.FNT",
        "\\APEX\\FONTS\\APXDISP.FNT", "\\APEX\\FONTS\\APXSMALL.FNT", "\\APEX\\FONTS\\APXMONO.FNT",
        "\\APEX\\CURSORS\\ARROW.AIM", "\\APEX\\SYSTEM32\\ORB.AIM", "\\APEX\\SYSTEM32\\ORBHOT.AIM",
        "\\APEX\\SYSTEM32\\ORBBIG.AIM", "\\APEX\\SYSTEM32\\LOGO.AIM", "\\APEX\\SYSTEM32\\LOGOBLK.AIM" };
    WCHAR path[260];
    PVOID ldr = NULL, mbrCode = NULL;
    ULONG ldrSize, mbrSize;
    NTSTATUS st;
    PDEVICE_OBJECT dev;
    if (!NT_SUCCESS(IoGetDeviceObjectPointer(L"\\Device\\Harddisk0\\Partition0", &dev))) return STATUS_NO_SUCH_DEVICE;
    PVOID work = ExAllocatePoolWithTag(NonPagedPool, APXLZ_WORK_BYTES, 'tuSA');
    DISK_LAYOUT *lay = ExAllocatePoolWithTag(NonPagedPool, sizeof(DISK_LAYOUT), 'tuSA');
    ULONG partStart = 0xFFFFFFFF;
    if (!lay || !NT_SUCCESS(IoQueryDiskLayout(0, lay)) || !lay->Count) { st = STATUS_UNRECOGNIZED_VOLUME; goto out; }
    for (ULONG i = 0; i < lay->Count; i++) partStart = MIN(partStart, (ULONG)lay->Partitions[i].StartLba);

    Join(path, Media, L"BOOT\\APXLDR.BIN");
    st = IoReadWholeFile(path, &ldr, &ldrSize);
    if (!NT_SUCCESS(st)) goto out;
    Join(path, Media, L"BOOT\\APXMBR.BIN");
    st = IoReadWholeFile(path, &mbrCode, &mbrSize);
    if (!NT_SUCCESS(st)) goto out;
    ULONG ldrSectors = (ldrSize + 511) / 512;
    if (ldrSectors > LDR_MAX_SECTORS || mbrSize > 440) { st = STATUS_INVALID_IMAGE_FORMAT; goto out; }

    /* the boot table inside APXLDR: 'APXBOOTTABLE', count, sector shift, reserved, entries */
    PUCHAR tbl = NULL;
    for (ULONG i = 0; i + 24 < ldrSize; i++)
        if (!memcmp((PUCHAR)ldr + i, "APXBOOTTABLE", 12)) { tbl = (PUCHAR)ldr + i; break; }
    if (!tbl) { st = STATUS_INVALID_IMAGE_FORMAT; goto out; }
    ULONG maxEntries = *(PULONG)(tbl + 12);
    if (maxEntries < ARRAYSIZE(modules) + 1 || (ULONG)(tbl - (PUCHAR)ldr) + 24 + maxEntries * 48 > ldrSize) {
        st = STATUS_INVALID_IMAGE_FORMAT;
        goto out;
    }
    *(PULONG)(tbl + 16) = 9;                              /* 512-byte sectors */
    PUCHAR entries = tbl + 24;
    memset(entries, 0, maxEntries * 48);

    ULONG lba = MODULES_LBA;
    for (ULONG i = 0; i < ARRAYSIZE(modules); i++) {
        WCHAR wrel[64];
        RtlAnsiToUnicode(wrel, ARRAYSIZE(wrel), modules[i] + 1);
        Join(path, Media, wrel);
        PVOID data;
        ULONG size;
        st = IoReadWholeFile(path, &data, &size);
        if (!NT_SUCCESS(st)) goto out;
        PUCHAR packed = work ? ExAllocatePoolWithTag(NonPagedPool, APXLZ_BOUND(size), 'tuSA') : NULL;
        if (packed) {
            ULONG psize = apxlz_compress(data, size, packed, work);
            if (psize < size) { ExFreePool(data); data = packed; size = psize; }
            else ExFreePool(packed);
        }
        ULONG sectors = (size + 511) / 512;
        if (lba + sectors >= partStart) {
            DbgPrint("Setup: no room for %s (sector %u + %u, first partition at %u)\n", modules[i], lba, sectors, partStart);
            ExFreePool(data);
            st = STATUS_DISK_FULL;
            goto out;
        }
        st = WriteSectors(dev, lba, data, size);
        ExFreePool(data);
        if (!NT_SUCCESS(st)) goto out;
        PUCHAR e = entries + i * 48;
        *(PULONG)(e + 0) = lba;
        *(PULONG)(e + 4) = size;
        strncpy((PCHAR)e + 8, modules[i], 39);
        lba += (sectors + 7) & ~7u;
        Permille = 860 + i * 8;
    }
    if (lba + 1 < partStart) {
        /* 256 bytes, so Personalize can change the boot screen in place later (bootstyle.c) */
        CHAR ini[512];
        memset(ini, ' ', sizeof(ini));
        ULONG n = (ULONG)_snprintf(ini, sizeof(ini), "Edition=%s\r\nBootScreen=%u\r\n", Edition ? Edition : "", ShBootScreenStyle());
        ini[n] = ' ';
        ini[254] = '\r'; ini[255] = '\n';
        n = 256;
        st = WriteSectors(dev, lba, ini, n);
        if (!NT_SUCCESS(st)) goto out;
        PUCHAR e = entries + ARRAYSIZE(modules) * 48;
        *(PULONG)(e + 0) = lba;
        *(PULONG)(e + 4) = n;
        strcpy((PCHAR)e + 8, "\\APEX\\EDITION.INI");
        lba += 8;
    }
    st = WriteSectors(dev, LDR_LBA, ldr, ldrSize);
    if (!NT_SUCCESS(st)) goto out;
    if (PatchedLdr) ExFreePool(PatchedLdr);
    PatchedLdr = ldr;                                     /* kept for the UEFI copy (InstallUefiBootFiles) */
    PatchedLdrSize = ldrSize;
    ldr = NULL;

    /* the MBR: our code in front of the partition table, the ApexOS partition active */
    UCHAR mbr[512];
    st = IoReadWriteDevice(dev, FALSE, 0, mbr, 512);
    if (!NT_SUCCESS(st)) goto out;
    memcpy(mbr, mbrCode, mbrSize);
    for (ULONG i = 0; i + 12 < 440; i++)
        if (!memcmp(mbr + i, "APXMBR", 6)) { *(PUSHORT)(mbr + i + 8 + 2) = (USHORT)ldrSectors; break; }
    for (ULONG p = 0; p < 4; p++) mbr[446 + p * 16] = p + 1 == Partition ? 0x80 : 0x00;
    mbr[510] = 0x55;
    mbr[511] = 0xAA;
    st = IoReadWriteDevice(dev, TRUE, 0, mbr, 512);
    if (!NT_SUCCESS(st)) goto out;
    UCHAR check[512];
    st = IoReadWriteDevice(dev, FALSE, 0, check, 512);
    if (NT_SUCCESS(st) && memcmp(check, mbr, 512)) st = STATUS_DEVICE_DATA_ERROR;
    CcPurgeDevice(dev);
    DbgPrint("Setup: boot manager written (%u loader sectors, modules up to sector %u, first partition at %u, partition %u active)\n",
             ldrSectors, lba, partStart, Partition);
out:
    if (ldr) ExFreePool(ldr);
    if (mbrCode) ExFreePool(mbrCode);
    if (work) ExFreePool(work);
    if (lay) ExFreePool(lay);
    ObDereferenceObject(dev);
    return st;
}

static NTSTATUS RenameFolder(PCWSTR Path, PCWSTR NewName)
{
    HANDLE h;
    NTSTATUS st = ZwOpenFile(&h, Path, 0);
    if (!NT_SUCCESS(st)) return st;
    UCHAR buf[sizeof(FILE_RENAME_INFORMATION) + 128];
    FILE_RENAME_INFORMATION *r = (FILE_RENAME_INFORMATION *)buf;
    r->ReplaceIfExists = FALSE;
    r->RootDirectory = NULL;
    r->FileNameLength = (ULONG)wcslen(NewName) * 2;
    memcpy(r->FileName, NewName, r->FileNameLength);
    st = ZwSetInformationFile(h, r, sizeof(buf), FileRenameInformation);
    ZwClose(h);
    return st;
}

static VOID MkDir(PCWSTR Path)
{
    HANDLE h;
    if (NT_SUCCESS(ZwCreateFile(&h, Path, FILE_OPEN_IF, FILE_DIRECTORY_FILE, 0, NULL))) ZwClose(h);
}

static VOID FolderName(PCSTR Name, PCHAR Out, ULONG Size)
{
    strncpy(Out, Name, Size - 1);
    Out[Size - 1] = 0;
    for (PCHAR c = Out; *c; c++) if (strchr("\\/:*?\"<>|", *c)) *c = '_';
}

static VOID ComponentsText(PCHAR Out, ULONG Size)
{
    ULONG n = 0;
    Out[0] = 0;
    for (int i = 1; i < FEATURE_COUNT; i++)
        if (FeatWanted(i)) n += _snprintf(Out + n, Size - n, "%s%s", n ? "," : "", Features[i].Key);
    if (!n) _snprintf(Out, Size, "None");
}

static NTSTATUS SaveSettingsFiles(WCHAR L)
{
    WCHAR path[260];
    CHAR text[1200], key[32], comps[200];
    TIME_FIELDS tf;
    HalQueryRealTimeClock(&tf);
    ShFormatProductKey(KeyRaw, key);
    ComponentsText(comps, sizeof(comps));
    NTSTATUS st;

    if (Upgrade) {
        /* keep what's there (names, components), with the new key and build */
        PVOID old = NULL;
        ULONG size = 0, n = 0;
        LetterPath(path, L, L"ApexOS\\setup.ini");
        if (NT_SUCCESS(IoReadWholeFile(path, &old, &size))) {
            PCHAR p = old, end = p + size;
            while (p < end && n < sizeof(text) - 200) {
                PCHAR line = p;
                while (p < end && *p != '\n') p++;
                ULONG ln = (ULONG)(p - line);
                if (p < end) p++;
                if (!_strnicmp(line, "Build=", 6) || !_strnicmp(line, "ProductKey=", 11) || !_strnicmp(line, "Edition=", 8) ||
                    !_strnicmp(line, "UpgradedOn=", 11)) continue;
                ln = MIN(ln, (ULONG)sizeof(text) - 200 - n);
                memcpy(text + n, line, ln);
                n += ln;
                if (!ln || text[n - 1] != '\r') text[n++] = '\r';
                text[n++] = '\n';
            }
            ExFreePool(old);
        } else {
            n = _snprintf(text, sizeof(text), "; ApexOS Setup\r\n[Setup]\r\n");
        }
        n += _snprintf(text + n, sizeof(text) - n, "ProductKey=%s\r\nEdition=%s\r\nUpgradedOn=%u/%u/%u\r\nBuild=%u\r\n", key,
                       ShEditionNames[KeyEdition], tf.Month, tf.Day, tf.Year, NtBuildNumber);
        return IoWriteWholeFile(path, text, n);
    }

    /* setup.ini: the account, theme and network are chosen at the first start (First Boot, like Windows' OOBE) */
    int n = _snprintf(text, sizeof(text),
                      "; ApexOS Setup\r\n[Setup]\r\nComputerName=%s\r\nInstalledOn=%u/%u/%u\r\nBuild=%u\r\n"
                      "ProductKey=%s\r\nEdition=%s\r\nComponents=%s\r\nFirstBoot=1\r\n",
                      PcEdit.Text, tf.Month, tf.Day, tf.Year, NtBuildNumber, key, ShEditionNames[KeyEdition], comps);
    /* Ultimate: the extras First Boot sets up, and whether they go on the desktop (Milestone 38) */
    if (IconsPage()) {
        n += _snprintf(text + n, sizeof(text) - n, "ExtrasDesktop=");
        BOOLEAN any = FALSE;
        for (int i = 0; i < FEATURE_COUNT; i++)
            if (Features[i].Ultimate && FeatWanted(i) && DeskIcon[i]) { n += _snprintf(text + n, sizeof(text) - n, "%s%s", any ? "," : "", Features[i].Key); any = TRUE; }
        n += _snprintf(text + n, sizeof(text) - n, "%s\r\n", any ? "" : "None");
    }
    LetterPath(path, L, L"ApexOS\\setup.ini");
    st = IoWriteWholeFile(path, text, (ULONG)n);
    if (!NT_SUCCESS(st)) return st;
    /* settings.ini: the default theme until First Boot picks one */
    n = _snprintf(text, sizeof(text), "; ApexOS settings (from Setup)\r\n[Personalize]\r\nTheme=%u\r\nThemeName=%s\r\n",
                  ThemeSel, ShThemes[ThemeSel].Name);
    LetterPath(path, L, L"ApexOS\\settings.ini");
    return IoWriteWholeFile(path, text, (ULONG)n);
}

/* First Boot: the account (users.ini), theme (settings.ini) and the user's folder on drive L */
static NTSTATUS SaveAccountFiles(WCHAR L)
{
    WCHAR path[260];
    CHAR text[1200];
    NTSTATUS st;
    int n;

    /* users.ini: the account, an administrator */
    CHAR folder[40], hash[17] = "";
    FolderName(UserEdit.Text, folder, sizeof(folder));
    if (PwEdit.Len) ShHashPassword(folder, PwEdit.Text, hash);
    n = _snprintf(text, sizeof(text), "; ApexOS user accounts. Change them in Control Panel > User Accounts.\r\n"
                  "[User]\r\nName=%s\r\nFolder=%s\r\nType=Administrator\r\nPassword=%s\r\nPicture=%u\r\n",
                  UserEdit.Text, folder, hash, Picture);
    LetterPath(path, L, L"ApexOS\\users.ini");
    st = IoWriteWholeFile(path, text, (ULONG)n);
    if (!NT_SUCCESS(st)) return st;

    /* settings.ini: the theme and background (every new account starts from it) */
    ULONG src = WallSel < 0 ? WS_THEME : WallSel < 100 ? WS_BUILTIN : WS_COLOR;
    ULONG idx = WallSel >= 0 && WallSel < 100 ? (ULONG)WallSel : 0;
    ULONG color = WallSel >= 100 ? WallColors[WallSel - 100] & 0xFFFFFF : 0x1A4880;
    n = _snprintf(text, sizeof(text), "; ApexOS settings (from Setup)\r\n[Personalize]\r\nTheme=%u\r\nThemeName=%s\r\n"
                  "GlassIntensity=%u\r\nGlassTransparency=1\r\n[Appearance]\r\nCustomColor=0\r\nColor=000000\r\nBackground=%u\r\n"
                  "BackgroundPicture=%u\r\nBackgroundFile=\r\nBackgroundColor=%06X\r\nPicturePosition=0\r\n",
                  ThemeSel, ShThemes[ThemeSel].Name, ShSettings.Intensity, src, idx, color);
    LetterPath(path, L, L"ApexOS\\settings.ini");
    st = IoWriteWholeFile(path, text, (ULONG)n);
    if (!NT_SUCCESS(st)) return st;

    /* the user's folder, with a note on the desktop */
    WCHAR wf[40], rel[128];
    RtlAnsiToUnicode(wf, ARRAYSIZE(wf), folder);
    LetterPath(path, L, L"Users");
    MkDir(path);
    _snwprintf(rel, ARRAYSIZE(rel), L"Users\\%s", wf);
    LetterPath(path, L, rel);
    MkDir(path);
    _snwprintf(rel, ARRAYSIZE(rel), L"Users\\%s\\Desktop", wf);
    LetterPath(path, L, rel);
    MkDir(path);
    _snwprintf(rel, ARRAYSIZE(rel), L"Users\\%s\\Desktop\\Welcome to ApexOS.txt", wf);
    LetterPath(path, L, rel);
    n = _snprintf(text, sizeof(text),
        "Welcome to ApexOS %s, %s!\r\n\r\n"
        "This file lives in your Desktop folder (C:\\Users\\%s\\Desktop), so it shows up on the desktop.\r\n\r\n"
        "A few things to try:\r\n"
        "  - Right-click the desktop for View, Sort by, Paste and New > Folder.\r\n"
        "  - Open Control Panel for Personalization, User Accounts and Programs and Features.\r\n"
        "  - Right-click Local Disk (C:) in Computer and choose Properties to see the free space.\r\n"
        "  - Click the speaker next to the clock for the volume.\r\n\r\n"
        "You can delete this file whenever you like.\r\n", ShEditionNames[ShEffectiveEdition()], UserEdit.Text, folder);
    IoWriteWholeFile(path, text, (ULONG)n);
    return STATUS_SUCCESS;
}

static VOID InstallWork(VOID)
{
    NTSTATUS st;
    WCHAR media[8], path[260];
    Step = 0;
    Permille = 10;
    strcpy(Current, "Checking the disc");
    if (!FindMedia(media)) { Fail("The ApexOS disc can't be read", STATUS_NO_MEDIA_IN_DEVICE); return; }

    /* the partition */
    ULONG part = TargetRow.Part;
    WCHAR efiLetter = 0;
    if (TargetRow.Free) {
        /* exFAT and NTFS (Milestone 38): ApexOS's partition, then System Reserved (FAT32) after it for UEFI */
        BOOLEAN esp = FsChoice != IO_FS_FAT32;
        ULONGLONG main = esp ? ((TargetRow.Sectors - ESP_SECTORS) & ~2047ull) : TargetRow.Sectors;
        strcpy(Current, "Creating a partition");
        st = IoCreatePartition(0, TargetRow.Start, main, &part);
        if (!NT_SUCCESS(st)) { Fail("The new partition could not be created", st); return; }
        _snprintf(Current, sizeof(Current), "Formatting the partition (%s)", FsNames[FsChoice]);
        Permille = 40;
        st = IoFormatPartitionEx(0, part, "APEXOS", FsChoice);
        if (!NT_SUCCESS(st)) { Fail("The new partition could not be formatted", st); return; }
        if (esp) {
            ULONG sys;
            strcpy(Current, "Creating the System Reserved partition");
            st = IoCreatePartition(0, TargetRow.Start + main, TargetRow.Sectors - main, &sys);
            if (NT_SUCCESS(st)) st = IoFormatPartitionEx(0, sys, "SYSTEM", IO_FS_EFI);
            if (!NT_SUCCESS(st)) { Fail("The System Reserved partition could not be made", st); return; }
            DISK_LAYOUT sl;
            if (NT_SUCCESS(IoQueryDiskLayout(0, &sl)))
                for (ULONG i = 0; i < sl.Count; i++) if (sl.Partitions[i].Number == sys) efiLetter = sl.Partitions[i].Letter;
        }
    } else if (!IsFatType(TargetRow.Type)) efiLetter = EfiVolume(&TargetRow);
    DISK_LAYOUT lay;
    TargetLetter = 0;
    if (NT_SUCCESS(IoQueryDiskLayout(0, &lay)))
        for (ULONG i = 0; i < lay.Count; i++) if (lay.Partitions[i].Number == part) TargetLetter = lay.Partitions[i].Letter;
    if (!TargetLetter) { Fail("The partition for ApexOS has no drive letter", STATUS_OBJECT_NAME_NOT_FOUND); return; }
    LetterPath(path, TargetLetter, L"");
    if (!DirExists(path)) { Fail("The partition for ApexOS can't be read; format it first", STATUS_UNRECOGNIZED_VOLUME); return; }
    DbgPrint("Setup: installing to %c: (disk 0 partition %u)%s\n", (CHAR)TargetLetter, part, Upgrade ? ", upgrade" : "");

    /* a new installation over an old one: keep the old as ApexOS.old, like Windows.old */
    LetterPath(path, TargetLetter, L"ApexOS");
    if (!Upgrade && DirExists(path)) {
        strcpy(Current, "Moving the old ApexOS to ApexOS.old");
        WCHAR name[16] = L"ApexOS.old", probe[32];
        for (int k = 2; k < 10; k++) {
            LetterPath(probe, TargetLetter, name);
            if (!DirExists(probe)) break;
            _snwprintf(name, ARRAYSIZE(name), L"ApexOS.old%u", k);
        }
        st = RenameFolder(path, name);
        if (!NT_SUCCESS(st)) { Fail("The ApexOS already on this partition could not be moved to ApexOS.old", st); return; }
    }
    Permille = 80;

    /* the files */
    Step = 1;
    WCHAR src[16];
    wcscpy(src, media);
    wcscat(src, L"APEX");
    TotalBytes = CountTree(src, L"", 0);
    CopiedBytes = 0;
    st = CopyTree(src, path, L"", 0);
    if (!NT_SUCCESS(st)) { Fail("Copying the ApexOS files failed", st); return; }
    /* installed from the Full disc with an edition's key: that edition's own wallpaper (the Full disc
       carries all of them in \APEX\WEB\EDITIONS; an edition disc has only its own, already copied) */
    if (KeyEdition >= 0 && KeyEdition < ED_COUNT) {
        static const PCWSTR files[ED_COUNT] = { L"HOME", L"PRO", L"WORKSTN", L"SERVER", L"MEDIACTR", L"ULTIMATE", L"STARTER",
                                                L"ENTERPR", L"BUSINESS", L"EMBEDDED", L"STUDENT", L"EDUCATOR" };
        static const PCWSTR ext[2] = { L".JPG", L".AIM" }, dst[2] = { L"\\WEB\\EDITION.JPG", L"\\WEB\\EDTHUMB.AIM" };
        for (int i = 0; i < 2; i++) {
            WCHAR from[96], to[300];
            wcscpy(from, src);
            wcscat(from, L"\\WEB\\EDITIONS\\");
            wcscat(from, files[KeyEdition]);
            wcscat(from, ext[i]);
            wcscpy(to, path);
            wcscat(to, dst[i]);
            PVOID data;
            ULONG size;
            if (NT_SUCCESS(IoReadWholeFile(from, &data, &size))) {
                NTSTATUS ws = IoWriteWholeFile(to, data, size);
                ExFreePool(data);
                DbgPrint("Setup: %S -> %S (%08x)\n", from, to, ws);
            }
        }
    }

    Step = 3;
    Permille = 860;
    strcpy(Current, "Writing the boot manager");
    st = InstallBootManager(media, part, KeyEdition != ED_NONE ? ShEditionNames[KeyEdition] : NULL);
    InstallUefiBootFiles(media, efiLetter ? efiLetter : TargetLetter);
    if (st == STATUS_DISK_FULL) {
        Fail("There isn't room for the boot manager in front of the first partition. This disk was partitioned by "
             "another system; delete its partitions in Setup's disk page and try again", st);
        return;
    }
    if (!NT_SUCCESS(st)) { Fail("The boot manager could not be written", st); return; }

    Step = 4;
    Permille = 950;
    strcpy(Current, "Saving your settings");
    st = SaveSettingsFiles(TargetLetter);
    if (!NT_SUCCESS(st)) { Fail("Your settings could not be saved", st); return; }

    Step = 5;
    Permille = 980;
    strcpy(Current, "Completing installation");
    KeSleepMs(600);
    Permille = 1000;
    Step = 6;
    DbgPrint("Setup: ApexOS installed\n");
}

static VOID RepairWork(VOID)
{
    WCHAR media[8];
    ScanDisks();
    int i = FindInstalled();
    if (i < 0) {
        strcpy(RepairText, "Startup Repair couldn't find an ApexOS installation on disk 0. Install ApexOS first.");
        OpStatus = STATUS_NOT_FOUND;
        return;
    }
    if (!FindMedia(media)) { strcpy(RepairText, "The ApexOS disc can't be read."); OpStatus = STATUS_NO_MEDIA_IN_DEVICE; return; }
    /* the installed edition, from its SETUP.INI, for the boot screen */
    CHAR edition[32] = "";
    if (Rows[i].Letter) {
        WCHAR ini[] = L"X:\\ApexOS\\SETUP.INI";
        ini[0] = Rows[i].Letter;
        PCHAR d;
        ULONG len;
        if (NT_SUCCESS(IoReadWholeFile(ini, (PVOID *)&d, &len))) {
            for (ULONG k = 0; k + 8 < len; k++) {
                if ((k && d[k - 1] != '\n') || _strnicmp(d + k, "Edition=", 8)) continue;
                ULONG m = 0;
                for (ULONG j = k + 8; j < len && d[j] != '\r' && d[j] != '\n' && m + 1 < sizeof(edition); j++) edition[m++] = d[j];
                edition[m] = 0;
                break;
            }
            ExFreePool(d);
        }
    }
    NTSTATUS st = InstallBootManager(media, Rows[i].Part, edition);
    WCHAR efi = EfiVolume(&Rows[i]);
    InstallUefiBootFiles(media, efi ? efi : Rows[i].Letter);
    if (NT_SUCCESS(st))
        _snprintf(RepairText, sizeof(RepairText), "Startup Repair rewrote the ApexOS boot manager on disk 0 and marked partition %u "
                  "(the one with ApexOS) as the one to start from. Restart to start ApexOS.", Rows[i].Part);
    else
        _snprintf(RepairText, sizeof(RepairText), "Startup Repair couldn't fix the boot manager (status %08X).", st);
    OpStatus = st;
}

static VOID Worker(PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    OpStatus = STATUS_SUCCESS;
    DROW *r = &Rows[OpRow];
    switch (Op) {
    case OP_INSTALL: InstallWork(); break;
    case OP_REPAIR: RepairWork(); break;
    case OP_DELETE: OpStatus = IoDeletePartition(r->Disk, r->Part); break;
    case OP_FORMAT: OpStatus = IoFormatPartitionEx(r->Disk, r->Part, r->Label[0] ? r->Label : NULL, r->Type == 0xEF ? IO_FS_EFI : FsChoice); break;
    case OP_CREATE: {
        ULONG num;
        OpStatus = IoCreatePartition(r->Disk, r->Start, OpSectors, &num);
        if (NT_SUCCESS(OpStatus)) OpStatus = IoFormatPartitionEx(r->Disk, num, NULL, FsChoice);
        break;
    }
    }
    Busy = FALSE;
    OpDone = TRUE;
}

static VOID StartOp(int What, int Row)
{
    if (Busy) return;
    Op = What;
    OpRow = Row;
    Busy = TRUE;
    OpDone = FALSE;
    PsCreateSystemThread(NULL, Worker, NULL, 9, "Setup");
    ShInvalidateWindow(&SetupWindow);
}

/* ================================================================ the background */
PSURFACE SetupBuildBackground(LONG W, LONG H)
{
    PSURFACE s = GdiCreateSurface(W, H);
    if (!s) return NULL;
    GdiGradientRect(s, MakeRect(0, 0, W, H), RGB(10, 44, 104), RGB(3, 14, 40));
    GdiSoftGlow(s, W / 4, H / 3, H * 3 / 4, ARGB(110, 40, 130, 230));
    GdiSoftGlow(s, W * 4 / 5, H * 4 / 5, H * 2 / 3, ARGB(80, 20, 170, 210));
    GdiSoftGlow(s, W * 3 / 5, H / 6, H / 3, ARGB(60, 120, 180, 255));
    /* light ribbons across the screen */
    for (int k = 0; k < 18; k++) {
        LONG amp = H / 10 + k * 3, base = H * 2 / 3 - k * 6;
        ULONG a = 14 + (k % 6) * 5;
        LONG px = 0, py = base;
        for (LONG x = 0; x <= W; x += 6) {
            LONG y = base + amp * GdiSin((x * 1024 / (W + 300)) + k * 9) / 4096 - (x * H / 6) / W;
            if (x) GdiLine(s, px, py, x, y, ARGB(a, 160, 210, 255));
            px = x;
            py = y;
        }
    }
    if (Apxw.LogoBlack) GdiSoftGlow(s, 52, H - 52, 46, ARGB(170, 200, 225, 255));   /* the black logo on a pool of light */
    if (SETUP_LOGO) GdiDrawImageScaled(s, SETUP_LOGO, MakeRect(28, H - 76, 48, 48), 230);
    FontDrawGlow(s, Apxw.FontDisplay, 86, H - 40, "ApexOS", RGB(255, 255, 255), ARGB(120, 0, 30, 80));
    FontDraw(s, Apxw.FontSmall, 88, H - 20, "Setup", ARGB(200, 190, 210, 235));
    return s;
}

/* ================================================================ layout */
static RECT ContentRect(RECT c) { return (RECT){ c.left + 32, c.top + 80, c.right - 32, c.bottom - 60 }; }
static RECT NextRect(RECT c) { return MakeRect(c.right - 124, c.bottom - 44, 108, 30); }
static RECT BackRect(RECT c) { return MakeRect(c.right - 240, c.bottom - 44, 108, 30); }
static RECT InstallNowRect(RECT c) { RECT r = ContentRect(c); return MakeRect((r.left + r.right) / 2 - 110, r.top + 120, 220, 52); }
static RECT RepairRect(RECT c) { RECT r = ContentRect(c); return MakeRect(r.left, r.bottom - 64, 210, 26); }
static RECT TryRect(RECT c) { RECT r = ContentRect(c); return MakeRect(r.left, r.bottom - 34, 270, 26); }
static RECT KeyRect(RECT c) { RECT r = ContentRect(c); return MakeRect(r.left, r.top + 100, 420, 34); }
static RECT LicRect(RECT c) { RECT r = ContentRect(c); return MakeRect(r.left, r.top + 30, r.right - r.left, r.bottom - r.top - 74); }
static RECT AcceptRect(RECT c) { RECT r = ContentRect(c); return MakeRect(r.left, r.bottom - 32, 300, 24); }
static RECT TypeRect(RECT c, int i) { RECT r = ContentRect(c); return MakeRect(r.left, r.top + 40 + i * 110, r.right - r.left, 96); }
#define ROW_H  30
#define TABLE_ROWS 7
static RECT TableRect(RECT c) { RECT r = ContentRect(c); return MakeRect(r.left, r.top + 28, r.right - r.left, 26 + ROW_H * TABLE_ROWS + 4); }
static RECT RowRect(RECT c, int i) { RECT t = TableRect(c); return MakeRect(t.left + 2, t.top + 26 + (i - RowTop) * ROW_H, t.right - t.left - 4, ROW_H); }
static RECT DiskBtnRect(RECT c, int i) { RECT t = TableRect(c); return MakeRect(t.left + i * 104, t.bottom + 10, 96, 28); }
static RECT SizeRect(RECT c) { RECT t = TableRect(c); return MakeRect(t.left + 4 * 104 + 44, t.bottom + 10, 80, 28); }
static RECT ApplyRect(RECT c) { RECT t = TableRect(c); return MakeRect(t.left + 4 * 104 + 164, t.bottom + 10, 70, 28); }
static RECT CancelNewRect(RECT c) { RECT t = TableRect(c); return MakeRect(t.left + 4 * 104 + 240, t.bottom + 10, 70, 28); }
static RECT FsRect(RECT c, int i) { RECT t = TableRect(c); return MakeRect(t.left + 84 + i * 84, t.bottom + 10 + 28 + 12, 76, 20); }
static RECT FeatRect(RECT c, int i) { RECT r = ContentRect(c); return MakeRect(r.left, r.top + 30 + i * 34, r.right - r.left, 32); }
static RECT UserRect(RECT c) { RECT r = ContentRect(c); return MakeRect(r.left, r.top + 52, 280, 28); }
static RECT PwRect(RECT c) { RECT r = ContentRect(c); return MakeRect(r.left, r.top + 120, 280, 28); }
static RECT Pw2Rect(RECT c) { RECT r = ContentRect(c); return MakeRect(r.left, r.top + 180, 280, 28); }
static RECT PcRect(RECT c) { RECT r = ContentRect(c); return MakeRect(r.left, r.top + 248, 280, 28); }
static RECT PicRect(RECT c, int i) { RECT r = ContentRect(c); return MakeRect(r.left + 330 + (i % 5) * 58, r.top + 52 + (i / 5) * 58, 52, 52); }
#define TH_W 74                         /* six to a row: the 16 themes in three rows (Milestone 38) */
#define TH_H 50
static RECT ThemeRect(RECT c, int i) { RECT r = ContentRect(c); return MakeRect(r.left + (i % 6) * (TH_W + 6), r.top + 26 + (i / 6) * (TH_H + 26), TH_W, TH_H + 22); }
static RECT WallRect(RECT c, int i)  /* i: 0 = the theme's, 1..13 pictures, 14..17 colours */
{
    RECT r = ContentRect(c);
    return MakeRect(r.left + i * 38, r.top + 300, 34, 26);
}
static RECT PreviewRect(RECT c) { RECT r = ContentRect(c); return MakeRect(r.right - 216, r.top + 30, 216, 150); }
static RECT RepOptRect(RECT c, int i) { RECT r = ContentRect(c); return MakeRect(r.left, r.top + 40 + i * 64, r.right - r.left, 56); }

/* ================================================================ painting */
#define INK       RGB(20, 30, 44)
#define TEXT      RGB(50, 60, 74)
#define DIM       RGB(110, 120, 132)
#define LINK      RGB(0, 102, 204)

static VOID Select(PSURFACE s, RECT r, BOOLEAN Sel, BOOLEAN Hot)
{
    if (!Sel && !Hot) return;
    GdiRoundRect(s, r, 3, Sel ? RGB(220, 236, 252) : RGB(236, 244, 253), Sel ? RGB(196, 224, 250) : RGB(226, 238, 252));
    GdiRoundFrame(s, r, 3, Sel ? RGB(125, 175, 230) : RGB(184, 214, 251));
}

static VOID Check(PSURFACE s, LONG x, LONG y, BOOLEAN On, BOOLEAN Hot, BOOLEAN Enabled)
{
    RECT b = MakeRect(x, y, 14, 14);
    GdiFillRect(s, b, Enabled ? RGB(255, 255, 255) : RGB(240, 240, 240));
    GdiRoundFrame(s, b, 1, Hot && Enabled ? RGB(51, 153, 255) : RGB(140, 146, 154));
    if (On) {
        ULONG ink = Enabled ? RGB(30, 60, 110) : RGB(150, 150, 150);
        for (int d = 0; d < 2; d++) {
            GdiLine(s, x + 3, y + 6 + d, x + 6, y + 9 + d, ink);
            GdiLine(s, x + 6, y + 9 + d, x + 11, y + 3 + d, ink);
        }
    }
}

static VOID Link(PSURFACE s, RECT r, PCSTR Text, BOOLEAN Hot)
{
    LONG w = FontDraw(s, Apxw.FontUi, r.left, r.top + 17, Text, Hot ? RGB(51, 153, 255) : LINK);
    if (Hot) GdiFillRect(s, MakeRect(r.left, r.top + 19, w, 1), RGB(51, 153, 255));
}

static VOID Title(PSURFACE s, RECT r, PCSTR Text)
{
    FontDraw(s, Apxw.FontUiBold, r.left, r.top + 14, Text, INK);
}

static VOID ProgressBar(PSURFACE s, RECT r, ULONG Value, ULONG Max)
{
    GdiRoundRect(s, r, 3, RGB(230, 230, 230), RGB(248, 248, 248));
    GdiRoundFrame(s, r, 3, RGB(170, 175, 182));
    LONG w = (LONG)((ULONGLONG)(r.right - r.left - 2) * Value / MAX(Max, 1u));
    if (w > 0) {
        RECT f = MakeRect(r.left + 1, r.top + 1, w, r.bottom - r.top - 2);
        GdiRoundRect(s, f, 2, RGB(110, 200, 120), RGB(40, 160, 60));
        GdiRoundRect(s, MakeRect(f.left, f.top, w, (f.bottom - f.top) / 2), 2, ARGB(120, 255, 255, 255), ARGB(30, 255, 255, 255));
        LONG sx = f.left + (LONG)((Frame * 9) % (ULONG)(w + 120)) - 60;
        RECT clip = s->Clip, sc;
        if (IntersectRect(&sc, &clip, &f)) {
            GdiSetClip(s, &sc);
            GdiSoftGlow(s, sx, (f.top + f.bottom) / 2, 40, ARGB(90, 255, 255, 255));
            GdiSetClip(s, &clip);
        }
    }
}

static VOID Spinner(PSURFACE s, LONG x, LONG y, ULONG Color)
{
    LONG a = (LONG)Frame * 40;
    for (LONG k = 0; k < 6; k++) {
        LONG px = x + 6 * GdiCos(a + k * 170) / 4096, py = y + 6 * GdiSin(a + k * 170) / 4096;
        GdiFillRect(s, MakeRect(px - 1, py - 1, 2, 2), (Color & 0xFFFFFF) | ((ULONG)(80 + k * 30) << 24));
    }
}

static VOID Tick16(PSURFACE s, LONG x, LONG y, ULONG Ink)
{
    for (int d = 0; d < 2; d++) {
        GdiLine(s, x + 2, y - 5 + d, x + 6, y - 1 + d, Ink);
        GdiLine(s, x + 6, y - 1 + d, x + 13, y - 9 + d, Ink);
    }
}

static VOID WarnIcon(PSURFACE s, LONG x, LONG y, BOOLEAN Bad)
{
    if (Bad) {
        GdiRoundRect(s, MakeRect(x, y, 16, 16), 8, RGB(240, 180, 40), RGB(220, 150, 20));
        FontDraw(s, Apxw.FontUiBold, x + 6, y + 13, "!", RGB(255, 255, 255));
    } else {
        GdiRoundRect(s, MakeRect(x, y, 16, 16), 8, RGB(90, 160, 230), RGB(40, 110, 200));
        FontDraw(s, Apxw.FontUiBold, x + 6, y + 13, "i", RGB(255, 255, 255));
    }
}

static PAPXIMAGE Thumb(ULONG i)
{
    if (i >= SH_THEME_COUNT) return NULL;
    if (!Thumbs[i] && ShThemes[i].Thumbnail) Thumbs[i] = ShLoadImageFile(ShThemes[i].Thumbnail);
    return Thumbs[i];
}

static VOID PaintDisk(PSHWINDOW w, PSURFACE s, RECT c, RECT r)
{
    Title(s, r, DiskUtilityOnly ? "Disk Utility: partitions on this computer's disks" : "Where do you want to install ApexOS?");
    RECT t = TableRect(c);
    GdiFillRect(s, t, RGB(255, 255, 255));
    GdiRoundFrame(s, t, 2, RGB(171, 173, 179));
    LONG cName = t.left + 40, cTotal = t.right - 330, cFree = t.right - 220, cType = t.right - 110;
    GdiGradientRect(s, MakeRect(t.left + 1, t.top + 1, t.right - t.left - 2, 24), RGB(252, 252, 252), RGB(240, 242, 245));
    GdiFillRect(s, MakeRect(t.left + 1, t.top + 25, t.right - t.left - 2, 1), RGB(213, 216, 222));
    FontDraw(s, Apxw.FontUi, cName, t.top + 18, "Name", TEXT);
    FontDraw(s, Apxw.FontUi, cTotal + 92 - FontMeasure(Apxw.FontUi, "Total size"), t.top + 18, "Total size", TEXT);
    FontDraw(s, Apxw.FontUi, cFree + 80 - FontMeasure(Apxw.FontUi, "Free space"), t.top + 18, "Free space", TEXT);
    FontDraw(s, Apxw.FontUi, cType, t.top + 18, "Type", TEXT);
    RECT clip = s->Clip, tc;
    IntersectRect(&tc, &clip, &(RECT){ t.left + 1, t.top + 26, t.right - 1, t.bottom - 1 });
    GdiSetClip(s, &tc);
    if (!RowCount)
        FontDraw(s, Apxw.FontUi, cName, t.top + 50, DiskCount ? "No partitions or free space" : "No hard disks were found", DIM);
    for (int i = RowTop; i < RowCount && i < RowTop + TABLE_ROWS; i++) {
        DROW *d = &Rows[i];
        RECT rr = RowRect(c, i);
        Select(s, InflateRectR(rr, -1), i == RowSel, w->Hot == E_ROW + i && !Busy);
        if (ShIcons.Hdd16) GdiDrawImage(s, ShIcons.Hdd16, t.left + 14, rr.top + 7, d->Free ? 120 : 255);
        CHAR name[96], tot[24], fr[24], type[24];
        if (d->Free) _snprintf(name, sizeof(name), "Disk %u Unallocated Space", d->Disk);
        else {
            int n = _snprintf(name, sizeof(name), "Disk %u Partition %u", d->Disk, d->Part);
            if (d->Label[0]) n += _snprintf(name + n, sizeof(name) - n, ": %s", d->Label);
            if (d->Letter) _snprintf(name + n, sizeof(name) - n, " (%c:)", (CHAR)d->Letter);
        }
        SizeText(tot, sizeof(tot), d->Sectors * 512);
        if (d->Free) SizeText(fr, sizeof(fr), d->Sectors * 512);
        else if (d->Formatted) SizeText(fr, sizeof(fr), d->FreeBytes);
        else strcpy(fr, "");
        if (d->Free) type[0] = 0;
        else if (!d->Formatted) _snprintf(type, sizeof(type), d->Type == 0x0C || d->Type == 0x0B ? "Raw" : "Type %02X", d->Type);
        else if (d->Type == 0xEF) strcpy(type, "Reserved");
        else _snprintf(type, sizeof(type), "%s", d->Fs[0] ? d->Fs : d->Active ? "System" : "Primary");
        LONG base = rr.top + 20;
        FontDrawFit(s, Apxw.FontUi, cName, base, name, d->Free ? DIM : INK, cTotal - cName - 8);
        FontDraw(s, Apxw.FontUi, cTotal + 92 - FontMeasure(Apxw.FontUi, tot), base, tot, TEXT);
        FontDraw(s, Apxw.FontUi, cFree + 80 - FontMeasure(Apxw.FontUi, fr), base, fr, TEXT);
        FontDraw(s, Apxw.FontUi, cType, base, type, TEXT);
        if (d->HasApex) GdiDrawImageScaled(s, SETUP_LOGO_SMALL, MakeRect(cType + 60, rr.top + 7, 16, 16), 255);
    }
    GdiSetClip(s, &clip);
    if (RowCount > TABLE_ROWS) {                       /* a thin scroll position */
        LONG th = t.bottom - t.top - 28, bh = MAX(20, th * TABLE_ROWS / RowCount);
        LONG by = t.top + 26 + (th - bh) * RowTop / MAX(1, RowCount - TABLE_ROWS);
        GdiRoundRect(s, MakeRect(t.right - 7, by, 4, bh), 2, RGB(180, 186, 194), RGB(160, 166, 174));
    }

    /* drive options */
    BOOLEAN sel = RowSel >= 0 && RowSel < RowCount && !Busy;
    DROW *d = sel ? &Rows[RowSel] : NULL;
    static PCSTR const names[] = { "Refresh", "Delete", "Format", "New" };
    BOOLEAN en[4] = { !Busy, d && !d->Free, d && !d->Free, d && d->Free };
    for (int i = 0; i < 4; i++) {
        if (NewOpen && i == 3) continue;
        RECT b = DiskBtnRect(c, i);
        if (en[i]) ShDrawButton(s, b, names[i], w->Hot == E_REFRESH + i, w->Pressed == E_REFRESH + i);
        else ShDrawFlatButton(s, b, names[i], FALSE, FALSE, FALSE);
    }
    if (NewOpen) {
        RECT sr = SizeRect(c);
        FontDraw(s, Apxw.FontUi, sr.left - 40, sr.top + 19, "Size:", TEXT);
        ShEditPaint(s, sr, &SizeEdit, ShIsActive(w) && Focus == E_SIZE, CaretOn);
        FontDraw(s, Apxw.FontUi, sr.right + 6, sr.top + 19, "MB", TEXT);
        ShDrawButton(s, ApplyRect(c), "Apply", w->Hot == E_APPLY, w->Pressed == E_APPLY);
        ShDrawButton(s, CancelNewRect(c), "Cancel", w->Hot == E_CANCELNEW, w->Pressed == E_CANCELNEW);
    }
    /* the file system to format with (Milestone 38) */
    LONG fy = DiskBtnRect(c, 0).bottom + 12;
    FontDraw(s, Apxw.FontUi, r.left, fy + 14, "File system:", TEXT);
    for (int i = 0; i < 3; i++) {
        RECT o = FsRect(c, i);
        BOOLEAN on = FsChoice == (ULONG)i, hot = w->Hot == E_FS_FAT32 + i && !Busy;
        GdiRoundRect(s, MakeRect(o.left, o.top + 3, 14, 14), 7, hot ? RGB(229, 243, 251) : RGB(255, 255, 255), RGB(255, 255, 255));
        GdiRoundFrame(s, MakeRect(o.left, o.top + 3, 14, 14), 7, hot ? RGB(60, 127, 177) : RGB(112, 112, 112));
        if (on) GdiRoundRect(s, MakeRect(o.left + 4, o.top + 7, 6, 6), 3, RGB(30, 90, 170), RGB(30, 90, 170));
        FontDraw(s, Apxw.FontUi, o.left + 20, o.top + 14, FsNames[i], Busy ? DIM : TEXT);
    }
    FontDrawFit(s, Apxw.FontSmall, FsRect(c, 2).right + 10, fy + 14, FsChoice == IO_FS_FAT32 ? "Works with every PC and most other systems"
                : FsChoice == IO_FS_EXFAT ? "Large files; read by Windows, macOS and Linux" : "Windows' own: large files and big drives",
                DIM, r.right - FsRect(c, 2).right - 10);
    LONG y = fy + 34;
    if (Busy) {
        Spinner(s, r.left + 8, y + 8, RGB(30, 90, 170));
        FontDraw(s, Apxw.FontUi, r.left + 24, y + 13, Op == OP_FORMAT ? "Formatting..." : Op == OP_DELETE ? "Deleting the partition..."
                 : "Creating the partition...", TEXT);
    } else if (DiskMsg[0]) {
        WarnIcon(s, r.left, y, DiskMsgBad);
        Wrapped(s, Apxw.FontUi, r.left + 24, y + 13, r.right - r.left - 24, DiskMsg, DiskMsgBad ? RGB(150, 70, 10) : TEXT);
    }
}

static VOID PaintPreview(PSURFACE s, RECT p)
{
    const APX_THEME *t = &ShThemes[ThemeSel];
    /* a little monitor */
    GdiRoundRect(s, InflateRectR(p, 6), 6, RGB(60, 64, 72), RGB(30, 32, 38));
    GdiFillRect(s, MakeRect((p.left + p.right) / 2 - 22, p.bottom + 6, 44, 10), RGB(80, 84, 92));
    GdiFillRect(s, MakeRect((p.left + p.right) / 2 - 40, p.bottom + 16, 80, 4), RGB(100, 104, 112));
    PAPXIMAGE img = WallSel >= 100 ? NULL : Thumb(WallSel < 0 ? ThemeSel : (ULONG)WallSel);
    if (WallSel >= 100) GdiFillRect(s, p, WallColors[WallSel - 100]);
    else if (img) GdiDrawImageScaled(s, img, p, 255);
    else GdiGradientRect(s, p, RGB(t->Tint[0], t->Tint[1], t->Tint[2]), RGB(t->Accent[0], t->Accent[1], t->Accent[2]));
    if (WallSel >= 0 && img) {
        /* the theme's own thumbnail shows its windows; a picture shows a sample window in the theme's colours */
        RECT win = MakeRect(p.left + 40, p.top + 26, 120, 76);
        ULONG tint = RGB(t->Tint[0], t->Tint[1], t->Tint[2]);
        GdiRoundRect(s, win, t->Style == STYLE_METRO || t->Style == STYLE_CLASSIC ? 0 : 4, ShMix(tint, RGB(255, 255, 255), 60), tint);
        GdiFillRect(s, MakeRect(win.left + 4, win.top + 16, 112, 56), t->Dark ? RGB(40, 42, 48) : RGB(250, 250, 250));
        RECT tb = MakeRect(p.left, p.bottom - 12, p.right - p.left, 12);
        GdiFillRect(s, tb, RGB(t->Taskbar[0], t->Taskbar[1], t->Taskbar[2]));
        LONG ox = t->Style == STYLE_FLUENT ? (p.left + p.right) / 2 - 5 : p.left + 3;
        GdiRoundRect(s, MakeRect(ox, tb.top + 1, 10, 10), 5, RGB(t->Accent[0], t->Accent[1], t->Accent[2]), RGB(t->Accent[0], t->Accent[1], t->Accent[2]));
    }
    GdiRoundFrame(s, p, 1, RGB(20, 20, 24));
}

static VOID SummaryLine(PSURFACE s, LONG x, LONG *y, LONG w, PCSTR Label, PCSTR Value)
{
    FontDraw(s, Apxw.FontUi, x, *y, Label, DIM);
    LONG ny = Wrapped(s, Apxw.FontUi, x + 150, *y, w - 150, Value, INK);
    *y = MAX(ny, *y + 22) + 2;
}

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    Frame++;
    /* header band */
    RECT head = { c.left, c.top, c.right, c.top + 62 };
    GdiGradientRect(s, head, RGB(232, 241, 251), RGB(211, 227, 245));
    GdiFillRect(s, MakeRect(c.left, head.bottom, c.right - c.left, 1), RGB(180, 200, 225));
    GdiFillRect(s, MakeRect(c.left, head.bottom + 1, c.right - c.left, c.bottom - head.bottom - 1), RGB(255, 255, 255));
    if (SETUP_LOGO) GdiDrawImageScaled(s, SETUP_LOGO, MakeRect(c.left + 18, c.top + 8, 46, 46), 255);
    PCSTR heading = FirstBoot ? "Set Up ApexOS" : Page == PG_REPAIR || Page == PG_REPAIRING ? "System Recovery Options"
                  : DiskUtilityOnly ? "Disk Utility" : Upgrade && Page > PG_TYPE ? "Upgrade ApexOS" : "Install ApexOS";
    FontDraw(s, Apxw.FontDisplay, c.left + 76, c.top + 43, heading, RGB(20, 40, 80));

    RECT r = ContentRect(c);
    LONG mw = r.right - r.left;
    CHAR b[300];
    switch (Page) {
    case PG_WELCOME: {
        CHAR hb[64] = "Welcome to ApexOS";
        if (ShDiscEdition != ED_NONE) _snprintf(hb, sizeof(hb), "Welcome to ApexOS %s", ShEditionNames[ShDiscEdition]);
        PCSTR hello = hb;
        LONG tw = FontMeasure(Apxw.FontDisplay, hello);
        FontDraw(s, Apxw.FontDisplay, (r.left + r.right) / 2 - tw / 2, r.top + 40, hello, RGB(30, 60, 110));
        PCSTR sub = "Install it on this computer, repair an installed ApexOS, or try it from the disc.";
        tw = FontMeasure(Apxw.FontUi, sub);
        FontDraw(s, Apxw.FontUi, (r.left + r.right) / 2 - tw / 2, r.top + 76, sub, TEXT);
        RECT in = InstallNowRect(c);
        BOOLEAN hot = w->Hot == E_INSTALLNOW, pr = w->Pressed == E_INSTALLNOW;
        GdiRoundRect(s, in, 6, pr ? RGB(170, 210, 245) : hot ? RGB(232, 245, 255) : RGB(250, 252, 255),
                     pr ? RGB(120, 180, 235) : hot ? RGB(180, 220, 250) : RGB(215, 232, 250));
        GdiRoundFrame(s, in, 6, hot ? RGB(60, 140, 220) : RGB(130, 170, 215));
        if (SETUP_LOGO_SMALL) GdiDrawImageScaled(s, SETUP_LOGO_SMALL, MakeRect(in.left + 18, in.top + 12, 28, 28), 255);
        FontDraw(s, Apxw.FontDisplay, in.left + 60, in.top + 35, "Install now", RGB(20, 50, 100));
        Wrapped(s, Apxw.FontSmall, r.left, r.top + 210, mw,
                "Setup asks for your product key, where to put ApexOS and what to install, then copies ApexOS and restarts into it. "
                "The first start asks for your name, picture, theme and network. Press Shift+F10 at any time for a Command Prompt.", DIM);
        Link(s, RepairRect(c), "Repair your computer", w->Hot == E_REPAIR);
        Link(s, TryRect(c), "Try ApexOS without installing", w->Hot == E_TRY);
        break;
    }
    case PG_KEY: {
        Title(s, r, "Type your product key for activation");
        Wrapped(s, Apxw.FontUi, r.left, r.top + 44, mw,
                "You can find the product key on the label inside the box, or in docs\\ProductKeys.txt on the ApexOS source. "
                "It looks like this: XXXXX-XXXXX-XXXXX-XXXXX-XXXXX. The dashes are added for you.", TEXT);
        RECT k = KeyRect(c);
        GdiFillRect(s, k, RGB(255, 255, 255));
        GdiRoundFrame(s, k, 2, Focus == E_KEY ? RGB(51, 153, 255) : RGB(171, 173, 179));
        CHAR f[32];
        ShFormatProductKey(KeyRaw, f);
        LONG x = k.left + 10 + FontDraw(s, Apxw.FontMono, k.left + 10, k.top + 23, f, INK);
        if (CaretOn && ShIsActive(w)) GdiFillRect(s, MakeRect(x + 1, k.top + 8, 1, 18), RGB(0, 0, 0));
        ULONG n = (ULONG)strlen(KeyRaw);
        if (n == 25 && KeyEdition != ED_NONE) {
            Tick16(s, k.right + 12, k.top + 22, RGB(30, 150, 60));
            _snprintf(b, sizeof(b), "ApexOS %s", ShEditionNames[KeyEdition]);
            FontDraw(s, Apxw.FontUiBold, k.right + 34, k.top + 22, b, RGB(30, 120, 50));
            Wrapped(s, Apxw.FontUi, r.left, k.bottom + 30, mw,
                    KeyEdition == ED_HOME ? "Home: everything for home and play, with Apex Thundershock and Apex Security." :
                    KeyEdition == ED_PROFESSIONAL ? "Professional: everything in Home, plus Administrative Tools (Disk Management, Event Viewer, Network Utilities)." :
                    KeyEdition == ED_WORKSTATION ? "Workstation: everything in Professional, plus the SysAdmin Console and Apex Server Connect, to work with Apex Servers." :
                    KeyEdition == ED_MEDIACENTER ? "Media Center: everything in Professional, plus Apex Media Center for your pictures, music and videos on the big screen." :
                    KeyEdition == ED_ULTIMATE ? "Ultimate: everything in Home and Professional, plus Apex Media Center, and Apex Office and Apex Games built in." :
                    KeyEdition == ED_STARTER ? "Starter: the essentials - Apex Thundershock, Paint, Media Player, Solitaire and Minesweeper, Notepad and Apex Security - in Fluent Light or Dark." :
                    KeyEdition == ED_ENTERPRISE ? "Enterprise: everything in Professional and Workstation, plus Remote Desktop and the IT tools, managed for your organization: Fluent and Classic, and the ApexOS background." :
                    KeyEdition == ED_BUSINESS ? "Business: everything in Professional and Workstation, plus Apex Office built in." :
                    KeyEdition == ED_EMBEDDED ? "Embedded: a lean ApexOS for tills, kiosks and signs - the core, Notepad, Command Prompt and the Theater POS sample, in Classic." :
                    KeyEdition == ED_STUDENT ? "Student: for school computers and labs - Notepad, Apex Thundershock and the essentials, in Fluent Dark or Light; its teacher can see it." :
                    KeyEdition == ED_EDUCATOR ? "Educator: for teachers and school staff - Student's essentials plus Classroom, to see and guide every computer in the lab." :
                    "Server: Server Manager (file sharing, a web server and remote administration), Administrative Tools and the SysAdmin tools. "
                    "No games, Paint, Photos, Media Player or browser.", TEXT);
        } else if (n == 25 && KeyWrongDisc) {
            WarnIcon(s, k.right + 12, k.top + 9, TRUE);
            KeyWrongText(b, sizeof(b));
            Wrapped(s, Apxw.FontUi, r.left, k.bottom + 30, mw, b, RGB(170, 60, 20));
        } else if (n == 25) {
            WarnIcon(s, k.right + 12, k.top + 9, TRUE);
            Wrapped(s, Apxw.FontUi, r.left, k.bottom + 30, mw, "This product key didn't work. Check it and try again.", RGB(170, 60, 20));
        } else {
            _snprintf(b, sizeof(b), "%u of 25 characters", n);
            FontDraw(s, Apxw.FontSmall, r.left, k.bottom + 24, b, DIM);
        }
        break;
    }
    case PG_LICENSE: {
        Title(s, r, "Please read the license terms");
        RECT lr = LicRect(c);
        GdiFillRect(s, lr, RGB(255, 255, 255));
        GdiRoundFrame(s, lr, 2, RGB(171, 173, 179));
        static const CHAR lic[] =
            "APEXOS LICENSE TERMS\n"
            "These terms are an agreement between you and the authors of ApexOS. Please read them. They apply to "
            "ApexOS, the software on this disc, and to its updates.\n"
            "1. WHAT YOU MAY DO. You may install and use any number of copies of ApexOS on your own computers and "
            "virtual machines, look at how it works, change it, and share it with others.\n"
            "2. THE PRODUCT KEY. Setup asks for a product key to pick your edition (Home, Professional or Workstation). "
            "It's a checksum, not copy protection; any of the keys that come with ApexOS will do.\n"
            "3. OTHER PEOPLE'S WORK. ApexOS includes and works with software by others: BearSSL, the Space Cadet "
            "pinball decompilation, LLVM's C++ runtime, musl, ClassiCube, RetroArch and its cores, and UZDoom. Each "
            "keeps its own license; see the README and the folders under ext.\n"
            "4. NO WARRANTY. ApexOS is a hobby operating system. It is provided \"as is\", without warranty of any "
            "kind. It is not meant to keep important data safe: keep copies of your files elsewhere. The authors are "
            "not liable for any damage, data loss or bad hair days arising from its use.\n"
            "5. INSTALLING. Setup can change the partitions on your disks. Deleting or formatting a partition erases "
            "what's on it. Install to a virtual machine, or to a disk you don't need for anything else.\n"
            "6. ENTIRE AGREEMENT. These terms are the whole agreement for ApexOS. If you don't accept them, don't "
            "install ApexOS; you can still try it from the disc.\n"
            "By checking the box below, you accept these terms.";
        RECT clip = s->Clip, tc, inner = InflateRectR(lr, -2);
        IntersectRect(&tc, &clip, &inner);
        GdiSetClip(s, &tc);
        LONG end = Wrapped(s, Apxw.FontUi, lr.left + 12, lr.top + 22 - LicScroll, lr.right - lr.left - 34, lic, TEXT);
        LicHeight = end - (lr.top + 22 - LicScroll);
        GdiSetClip(s, &clip);
        LONG view = lr.bottom - lr.top - 8;
        if (LicHeight > view) {
            LONG th = lr.bottom - lr.top - 8, bh = MAX(24, th * view / LicHeight);
            LONG by = lr.top + 4 + (th - bh) * LicScroll / MAX(1, LicHeight - view);
            GdiRoundRect(s, MakeRect(lr.right - 10, by, 6, bh), 3, RGB(190, 196, 204), RGB(170, 176, 184));
        }
        RECT a = AcceptRect(c);
        Check(s, a.left, a.top + 5, Accepted, w->Hot == E_ACCEPT, TRUE);
        FontDraw(s, Apxw.FontUi, a.left + 22, a.top + 17, "I accept the license terms", INK);
        break;
    }
    case PG_TYPE: {
        Title(s, r, "Which type of installation do you want?");
        int inst = FindInstalled();
        for (int i = 0; i < 2; i++) {
            RECT t = TypeRect(c, i);
            BOOLEAN en = i == 1 || inst >= 0;
            Select(s, t, FALSE, en && w->Hot == E_UPGRADE + i);
            if (i == 0) {
                FontDraw(s, Apxw.FontDisplay, t.left + 16, t.top + 32, "Upgrade", en ? RGB(0, 90, 180) : RGB(160, 168, 178));
                if (inst >= 0)
                    _snprintf(b, sizeof(b), "Keep your files, settings, accounts and programs, and upgrade the ApexOS on "
                              "disk 0 partition %u to this version (%u).", Rows[inst].Part, NtBuildNumber);
                else
                    _snprintf(b, sizeof(b), "Keep your files, settings and programs and upgrade ApexOS. No installed ApexOS was "
                              "found on disk 0, so this isn't available.");
            } else {
                FontDraw(s, Apxw.FontDisplay, t.left + 16, t.top + 32, "Custom (advanced)", RGB(0, 90, 180));
                strcpy(b, "Install a new copy of ApexOS. Pick the partition, make or delete partitions, choose the features, "
                          "and set up your account. An ApexOS already on that partition is kept in ApexOS.old.");
            }
            Wrapped(s, Apxw.FontUi, t.left + 16, t.top + 58, t.right - t.left - 32, b, en ? TEXT : RGB(160, 168, 178));
        }
        break;
    }
    case PG_DISK:
        PaintDisk(w, s, c, r);
        break;
    case PG_FEATURES: {
        Title(s, r, "Choose what to install");
        for (int i = 0; i < FEATURE_COUNT; i++) {
            RECT f = FeatRect(c, i);
            if (!ExtraAllowed(i)) continue;                 /* only Ultimate (and Business, Apex Office) shows them */
            BOOLEAN on = FeatWanted(i), fixed = Features[i].Required || NotInEdition(i);
            Select(s, f, FALSE, w->Hot == E_FEAT + i && !fixed);
            Check(s, f.left + 8, f.top + 9, on, w->Hot == E_FEAT + i, !fixed);
            FontDraw(s, Apxw.FontUiBold, f.left + 32, f.top + 21, Features[i].Name, fixed ? DIM : INK);
            FontDrawFit(s, Apxw.FontUi, f.left + 230, f.top + 21, !NotInEdition(i) ? Features[i].Description : Features[i].Ultimate ? "Not on this disc" :
                        KeyEdition >= 0 && KeyEdition != ED_SERVER ? (KeyEdition == ED_EMBEDDED ? "Not in ApexOS Embedded" : KeyEdition == ED_STUDENT ? "Not in ApexOS Student" : "Not in ApexOS Educator") : "Not in ApexOS Server",
                        NotInEdition(i) ? DIM : TEXT, f.right - f.left - 330);
            if (FeatBytes[i]) SizeText(b, sizeof(b), FeatBytes[i]);
            else strcpy(b, "built in");
            FontDraw(s, Apxw.FontUi, f.right - 10 - FontMeasure(Apxw.FontUi, b), f.top + 21, b, DIM);
        }
        CHAR sz[24];
        SizeText(sz, sizeof(sz), NeededBytes());
        _snprintf(b, sizeof(b), "Space needed: %s. The programs you leave out don't show up on the Start menu.", sz);
        FontDraw(s, Apxw.FontSmall, r.left, FeatRect(c, LastShownFeature()).bottom + 20, b, DIM);
        break;
    }
    case PG_ICONS: {
        Title(s, r, "Desktop icons");
        _snprintf(b, sizeof(b), "ApexOS %s sets up the extras you picked while it finishes installing, so "
                  "they're ready the first time you sign in. Should their icons be on the desktop too? They're always on the Start menu.",
                  KeyEdition >= 0 ? ShEditionNames[KeyEdition] : "Ultimate");
        Wrapped(s, Apxw.FontUi, r.left, r.top + 48, mw, b, TEXT);
        for (int i = 0, row = 0; i < FEATURE_COUNT; i++) {
            if (!Features[i].Ultimate || !FeatWanted(i)) continue;
            RECT f = MakeRect(r.left, r.top + 110 + row++ * 40, r.right - r.left, 34);
            int id = Features[i].Product[0] == 'A' ? E_ICON_OFFICE : E_ICON_GAMES;
            Select(s, f, FALSE, w->Hot == id);
            Check(s, f.left + 8, f.top + 10, DeskIcon[i], w->Hot == id, TRUE);
            SIZE_T nl = strlen(Features[i].Name);
            _snprintf(b, sizeof(b), "Put %s%s icons on the desktop", Features[i].Name, nl && Features[i].Name[nl - 1] == 's' ? "'" : "'s");
            FontDraw(s, Apxw.FontUiBold, f.left + 32, f.top + 22, b, INK);
        }
        break;
    }
    case PG_ACCOUNT: {
        Title(s, r, "Choose a user name, a password and a picture");
        FontDraw(s, Apxw.FontUi, r.left, r.top + 44, "Type a user name (for example, John):", TEXT);
        ShEditPaint(s, UserRect(c), &UserEdit, ShIsActive(w) && Focus == E_USER, CaretOn);
        FontDraw(s, Apxw.FontUi, r.left, r.top + 112, "Type a password (or leave it blank):", TEXT);
        ShEditPaint(s, PwRect(c), &PwEdit, ShIsActive(w) && Focus == E_PW, CaretOn);
        FontDraw(s, Apxw.FontUi, r.left, r.top + 172, "Retype your password:", TEXT);
        ShEditPaint(s, Pw2Rect(c), &Pw2Edit, ShIsActive(w) && Focus == E_PW2, CaretOn);
        FontDraw(s, Apxw.FontUi, r.left, r.top + 240, "Type a computer name:", TEXT);
        ShEditPaint(s, PcRect(c), &PcEdit, ShIsActive(w) && Focus == E_PC, CaretOn);
        FontDraw(s, Apxw.FontUi, r.left + 330, r.top + 44, "Your picture:", TEXT);
        for (int i = 0; i < SH_USER_PICTURES; i++) {
            RECT p = PicRect(c, i);
            BOOLEAN sel = Picture == (ULONG)i + 1;
            Select(s, InflateRectR(p, 3), sel, w->Hot == E_PIC + i);
            PAPXIMAGE img = ShUserPicture(i + 1);
            if (img) GdiDrawImageScaled(s, img, InflateRectR(p, -3), 255);
        }
        if (AccountMsg[0]) {
            WarnIcon(s, r.left, r.top + 296, TRUE);
            Wrapped(s, Apxw.FontUi, r.left + 24, r.top + 309, mw - 24, AccountMsg, RGB(150, 70, 10));
        } else {
            Wrapped(s, Apxw.FontSmall, r.left, r.top + 306, mw,
                    "This account is an administrator. With a password, ApexOS asks for it on the Welcome screen; without one, "
                    "it signs you in by itself.", DIM);
        }
        break;
    }
    case PG_PERSONALIZE: {
        Title(s, r, "Pick a theme and a desktop background");
        FixThemeSel();
        for (int slot = 0; SlotTheme(slot) >= 0; slot++) {
            ULONG i = (ULONG)SlotTheme(slot);
            RECT t = ThemeRect(c, slot);
            Select(s, InflateRectR(t, 2), ThemeSel == i, w->Hot == E_THEME + (int)i);
            RECT im = MakeRect(t.left + 2, t.top + 2, TH_W - 4, TH_H - 4);
            PAPXIMAGE th = Thumb(i);
            if (th) GdiDrawImageScaled(s, th, im, 255);
            else GdiFillRect(s, im, RGB(ShThemes[i].Tint[0], ShThemes[i].Tint[1], ShThemes[i].Tint[2]));
            GdiRoundFrame(s, im, 1, RGB(150, 156, 164));
            FontDrawFit(s, Apxw.FontSmall, t.left + 3, t.bottom - 6, ShThemes[i].Name, INK, TH_W - 4);
        }
        PaintPreview(s, PreviewRect(c));
        _snprintf(b, sizeof(b), "%s: %s", ShThemes[ThemeSel].Name, ShThemes[ThemeSel].Description);
        Wrapped(s, Apxw.FontSmall, PreviewRect(c).left - 6, PreviewRect(c).bottom + 40, 230, b, TEXT);
        FontDraw(s, Apxw.FontUi, r.left, r.top + 292, "Desktop background:", TEXT);
        for (int i = 0; i < 1 + SH_WALL_PICTURES + 4; i++) {
            RECT wr = WallRect(c, i);
            wr.top += 8; wr.bottom += 8;
            int val = i == 0 ? -1 : i <= SH_WALL_PICTURES ? (int)ShWallPictureTheme((ULONG)i - 1) : 100 + i - 1 - SH_WALL_PICTURES;
            Select(s, InflateRectR(wr, 3), WallSel == val, w->Hot == E_WALL + i);
            if (i == 0) {
                GdiFillRect(s, wr, RGB(240, 242, 246));
                FontDraw(s, Apxw.FontSmall, wr.left + 3, wr.top + 19, "Auto", INK);
            } else if (i <= SH_WALL_PICTURES) {
                PAPXIMAGE th = Thumb(ShWallPictureTheme((ULONG)i - 1));
                if (th) GdiDrawImageScaled(s, th, wr, 255);
            } else GdiFillRect(s, wr, WallColors[i - 1 - SH_WALL_PICTURES]);
            GdiRoundFrame(s, wr, 1, RGB(150, 156, 164));
        }
        Wrapped(s, Apxw.FontSmall, r.left, r.top + 360, mw,
                WallSel < 0 ? "Auto uses the theme's own picture." : WallSel < 100 ? "A picture from another theme, with this theme's windows."
                : "A solid colour.", DIM);
        break;
    }
    case PG_SUMMARY: {
        Title(s, r, Upgrade ? "Ready to upgrade ApexOS" : "Ready to install ApexOS");
        LONG y = r.top + 50;
        CHAR v[200], key[32];
        _snprintf(v, sizeof(v), "ApexOS %s", ShEditionNames[KeyEdition]);
        SummaryLine(s, r.left, &y, mw, "Edition", v);
        ShFormatProductKey(KeyRaw, key);
        _snprintf(v, sizeof(v), "XXXXX-XXXXX-XXXXX-XXXXX-%s", key + 24);
        SummaryLine(s, r.left, &y, mw, "Product key", v);
        if (TargetRow.Free) _snprintf(v, sizeof(v), "A new %u MB partition in the unallocated space on disk 0 (formatted %s)",
                                      Mb(TargetRow.Sectors) - (FsChoice != IO_FS_FAT32 ? 100 : 0), FsNames[FsChoice]);
        else _snprintf(v, sizeof(v), "Disk 0 partition %u%s%s (%c:)%s", TargetRow.Part, TargetRow.Label[0] ? ": " : "", TargetRow.Label,
                       TargetRow.Letter ? (CHAR)TargetRow.Letter : '?', Upgrade ? ", upgrading the ApexOS on it" : "");
        SummaryLine(s, r.left, &y, mw, Upgrade ? "Upgrade" : "Install to", v);
        if (!Upgrade) {
            ULONG n = 0;
            v[0] = 0;
            for (int i = 1; i < FEATURE_COUNT; i++)
                if (FeatWanted(i)) n += _snprintf(v + n, sizeof(v) - n, "%s%s", n ? ", " : "", Features[i].Name);
            SummaryLine(s, r.left, &y, mw, "Features", n ? v : "Only ApexOS itself");
            if (IconsPage()) {
                n = 0;
                v[0] = 0;
                for (int i = 0; i < FEATURE_COUNT; i++)
                    if (Features[i].Ultimate && FeatWanted(i) && DeskIcon[i]) n += _snprintf(v + n, sizeof(v) - n, "%s%s", n ? ", " : "", Features[i].Name);
                SummaryLine(s, r.left, &y, mw, "Desktop icons", n ? v : "None (they're on the Start menu)");
            }
            SummaryLine(s, r.left, &y, mw, "Then", "Your account, theme and network are chosen when ApexOS first starts");
        } else {
            SummaryLine(s, r.left, &y, mw, "Kept", "Your accounts, files, settings, installed programs and features");
        }
        Wrapped(s, Apxw.FontSmall, r.left, y + 16, mw, "Click Install to start. Setup restarts the computer when it's done; it can't "
                "be stopped halfway.", DIM);
        break;
    }
    case PG_INSTALL: {
        Title(s, r, Upgrade ? "Upgrading ApexOS..." : "Installing ApexOS...");
        FontDraw(s, Apxw.FontUi, r.left, r.top + 40, "That's all the information Setup needs. Your computer restarts when Setup is done.", TEXT);
        static PCSTR const steps[] = { "Preparing the disk", "Copying ApexOS files", "Installing features",
                                       "Installing the boot manager", "Saving your settings", "Completing installation" };
        for (int i = 0; i < 6; i++) {
            LONG y = r.top + 80 + i * 28;
            BOOLEAN done = i < Step, cur = i == Step;
            if (done) Tick16(s, r.left, y, RGB(30, 150, 60));
            else if (cur) Spinner(s, r.left + 7, y - 5, RGB(30, 90, 170));
            CHAR line[120];
            if (cur && (i == 1 || i == 2)) _snprintf(line, sizeof(line), "%s (%u%%)", steps[i], Permille / 10);
            else strcpy(line, steps[i]);
            FontDraw(s, cur ? Apxw.FontUiBold : Apxw.FontUi, r.left + 24, y, line,
                     done ? RGB(70, 84, 100) : cur ? INK : RGB(160, 168, 178));
        }
        ProgressBar(s, MakeRect(r.left, r.top + 262, mw, 18), Permille, 1000);
        FontDrawFit(s, Apxw.FontSmall, r.left, r.top + 298, Current, DIM, mw);
        break;
    }
    case PG_DONE: {
        Title(s, r, "ApexOS needs to restart to continue");
        ULONGLONG left = DoneAt ? (DoneAt + 10000 > ShTicks() ? (DoneAt + 10000 - ShTicks() + 999) / 1000 : 0) : 10;
        _snprintf(b, sizeof(b), "ApexOS %s is installed on %c:. Your computer restarts in %u seconds, and ApexOS starts from the hard "
                  "disk%s.\nIf the disc is still in the drive, ApexOS asks you to press a key to start from it. Don't press "
                  "anything, and the installed ApexOS starts after a few seconds.", ShEditionNames[KeyEdition],
                  (CHAR)(TargetLetter ? TargetLetter : 'C'), (ULONG)left, Upgrade ? "" : " (it's drive C: there)");
        Wrapped(s, Apxw.FontUi, r.left, r.top + 44, mw, b, TEXT);
        ProgressBar(s, MakeRect(r.left, r.top + 160, mw, 14), (ULONG)(10 - MIN(left, 10ull)), 10);
        break;
    }
    case PG_FAILED:
        FontDraw(s, Apxw.FontUiBold, r.left, r.top + 14, "ApexOS couldn't be installed", RGB(170, 40, 30));
        Wrapped(s, Apxw.FontUi, r.left, r.top + 44, mw, FailText, TEXT);
        Wrapped(s, Apxw.FontUi, r.left, r.top + 120, mw,
                "Click Close to go back to the start of Setup. You can repartition the disk on the Where page and try again.", TEXT);
        break;
    case PG_REPAIR: {
        Title(s, r, "Choose a recovery tool");
        static PCSTR const names[] = { "Startup Repair", "Disk Utility", "Command Prompt", "Restart" };
        static PCSTR const desc[] = {
            "Fix problems that keep ApexOS from starting: rewrites the boot manager on disk 0.",
            "See, make, delete and format partitions on this computer's disks.",
            "Type commands to look at and copy files (dir, cd, copy, type...).",
            "Leave Setup and start the computer again." };
        static const int ids[] = { E_REP_STARTUP, E_REP_DISK, E_REP_CMD, E_REP_RESTART };
        for (int i = 0; i < 4; i++) {
            RECT o = RepOptRect(c, i);
            Select(s, o, FALSE, w->Hot == ids[i]);
            FontDraw(s, Apxw.FontUiBold, o.left + 14, o.top + 22, names[i], LINK);
            FontDraw(s, Apxw.FontUi, o.left + 14, o.top + 42, desc[i], TEXT);
        }
        if (RepairText[0]) {
            WarnIcon(s, r.left, r.top + 306, !NT_SUCCESS(OpStatus));
            Wrapped(s, Apxw.FontUi, r.left + 24, r.top + 319, mw - 24, RepairText, TEXT);
        }
        break;
    }
    case PG_REPAIRING:
        Title(s, r, "Startup Repair is checking your computer...");
        Spinner(s, r.left + 8, r.top + 60, RGB(30, 90, 170));
        FontDraw(s, Apxw.FontUi, r.left + 26, r.top + 65, "Looking for ApexOS and rewriting the boot manager", TEXT);
        break;
    case PG_FB_WELCOME: {
        LONG cx = (c.left + c.right) / 2;
        if (SETUP_LOGO) {
            GdiSoftGlow(s, cx, r.top + 70, 70, ARGB(50, 60, 160, 255));
            GdiDrawImageScaled(s, SETUP_LOGO, MakeRect(cx - 48, r.top + 22, 96, 96), 255);
        }
        PCSTR t1 = "Welcome to your new computer";
        FontDraw(s, Apxw.FontDisplay, cx - FontMeasure(Apxw.FontDisplay, t1) / 2, r.top + 172, t1, RGB(20, 40, 80));
        _snprintf(b, sizeof(b), "%s is installed. A few quick choices and it's ready:", ShEditionName());
        FontDraw(s, Apxw.FontUi, cx - FontMeasure(Apxw.FontUi, b) / 2, r.top + 206, b, TEXT);
        static PCSTR const steps[3][2] = {
            { "Your account", "A user name, a password and a picture" },
            { "Your theme", "How windows, the taskbar and the desktop look" },
            { "Your network", "Connect to the Internet and pick where you are" },
        };
        for (int i = 0; i < 3; i++) {
            LONG y = r.top + 246 + i * 50;
            RECT d = MakeRect(cx - 190, y, 30, 30);
            GdiRoundRect(s, d, 15, RGB(90, 170, 255), RGB(30, 110, 210));
            CHAR num[4] = { (CHAR)('1' + i), 0 };
            FontDraw(s, Apxw.FontUiBold, d.left + 11, d.top + 20, num, RGB(255, 255, 255));
            FontDraw(s, Apxw.FontUiBold, cx - 148, y + 12, steps[i][0], INK);
            FontDraw(s, Apxw.FontUi, cx - 148, y + 29, steps[i][1], DIM);
        }
        break;
    }
    case PG_FB_NETWORK: {
        Title(s, r, "Connect to the Internet, and pick your computer's location");
        NET_CONFIG nc;
        NetQueryConfig(&nc);
        RECT st = MakeRect(r.left, r.top + 34, mw, 64);
        GdiRoundRect(s, st, 6, RGB(248, 251, 255), RGB(236, 244, 252));
        GdiRoundFrame(s, st, 6, RGB(196, 214, 236));
        if (ShIcons.Network) GdiDrawImageScaled(s, ShIcons.Network, MakeRect(st.left + 12, st.top + 8, 48, 48), 255);
        ULONG dot = !nc.Present || !nc.LinkUp ? RGB(210, 60, 50) : nc.Configured ? RGB(40, 170, 80) : RGB(230, 170, 30);
        ShDrawStatusDot(s, st.left + 72, st.top + 14, dot);
        PCSTR state = NetChecking ? "Looking for a network..." : !nc.Present ? "No network adapter was found"
                    : !nc.LinkUp ? "The network cable is unplugged" : !nc.Configured ? "Connected, but no address yet"
                    : "Connected to the Internet";
        FontDraw(s, Apxw.FontUiBold, st.left + 90, st.top + 25, state, INK);
        if (nc.Configured) {
            CHAR ip[16];
            NetFormatAddress(nc.Address, ip);
            _snprintf(b, sizeof(b), "%s, address %s (from DHCP)", nc.AdapterName, ip);
        } else if (nc.Present) _snprintf(b, sizeof(b), "%s. In VirtualBox, attach the adapter to NAT.", nc.AdapterName);
        else strcpy(b, "You can set up the network later, in Control Panel > Network.");
        FontDrawFit(s, Apxw.FontUi, st.left + 90, st.top + 45, b, DIM, mw - 240);
        if (nc.Present && !NetChecking) ShDrawButton(s, MakeRect(st.right - 130, st.top + 18, 116, 28), "Check again", w->Hot == E_NETRETRY, w->Pressed == E_NETRETRY);
        else if (NetChecking) Spinner(s, st.right - 70, st.top + 32, RGB(30, 90, 170));
        FontDraw(s, Apxw.FontUiBold, r.left, r.top + 134, "Where is this computer?", INK);
        static PCSTR const loc[3][2] = {
            { "Home network", "Other computers and devices at home can see this one" },
            { "Work network", "Like home, for an office: file shares and ApexOS Servers" },
            { "Public network", "A cafe or an airport: this computer keeps to itself" },
        };
        static const ULONG locColor[3][2] = { { RGB(120, 210, 110), RGB(40, 150, 50) }, { RGB(110, 180, 250), RGB(30, 100, 200) },
                                              { RGB(250, 200, 90), RGB(210, 130, 20) } };
        for (int i = 0; i < 3; i++) {
            RECT t = MakeRect(r.left, r.top + 146 + i * 58, mw, 52);
            Select(s, t, NetLocation == i, w->Hot == E_NETLOC + i);
            RECT ic = MakeRect(t.left + 10, t.top + 8, 36, 36);
            GdiRoundRect(s, ic, 8, locColor[i][0], locColor[i][1]);
            /* a little house, office block or bench */
            ULONG wh = RGB(255, 255, 255);
            if (i == 0) { GdiFillRect(s, MakeRect(ic.left + 10, ic.top + 17, 16, 11), wh); for (int k = 0; k < 9; k++) GdiFillRect(s, MakeRect(ic.left + 9 + k, ic.top + 17 - k, 18 - 2 * k, 1), wh); }
            else if (i == 1) { GdiFillRect(s, MakeRect(ic.left + 11, ic.top + 8, 14, 21), wh); for (int k = 0; k < 3; k++) GdiFillRect(s, MakeRect(ic.left + 14, ic.top + 11 + k * 6, 8, 2), locColor[i][1]); }
            else { GdiFillRect(s, MakeRect(ic.left + 7, ic.top + 16, 22, 4), wh); GdiFillRect(s, MakeRect(ic.left + 7, ic.top + 10, 22, 3), wh);
                   GdiFillRect(s, MakeRect(ic.left + 9, ic.top + 20, 3, 8), wh); GdiFillRect(s, MakeRect(ic.left + 24, ic.top + 20, 3, 8), wh); }
            FontDraw(s, Apxw.FontUiBold, t.left + 58, t.top + 22, loc[i][0], INK);
            FontDraw(s, Apxw.FontUi, t.left + 58, t.top + 40, loc[i][1], DIM);
        }
        break;
    }
    case PG_FB_EXTRAS: {
        Title(s, r, "Finishing installation");
        _snprintf(b, sizeof(b), "Setup is installing the extras that come with %s. This takes a few minutes; your computer may seem to pause.",
                  ShEditionName());
        Wrapped(s, Apxw.FontUi, r.left, r.top + 48, mw, b, TEXT);
        for (int i = 0, row = 0; i < FEATURE_COUNT; i++) {
            if (!ExtraPending[i]) continue;
            LONG y = r.top + 120 + row++ * 34;
            BOOLEAN done = ShProductInstalled(Features[i].Product) || (ExtraNow >= 0 && i < ExtraNow), now = i == ExtraNow && !done;
            if (now) Spinner(s, r.left + 4, y - 5, RGB(30, 90, 170));
            else if (done) FontDraw(s, Apxw.FontUiBold, r.left, y, "\xE2\x9C\x93", RGB(30, 140, 60));
            _snprintf(b, sizeof(b), now ? "Installing %s..." : "%s", Features[i].Name);
            FontDraw(s, now ? Apxw.FontUiBold : Apxw.FontUi, r.left + 28, y, b, done ? DIM : INK);
        }
        break;
    }
    case PG_FB_THANKS: {
        LONG cx = (c.left + c.right) / 2;
        PCSTR t1 = "Thank you";
        FontDraw(s, Apxw.FontDisplay, cx - FontMeasure(Apxw.FontDisplay, t1) / 2, r.top + 60, t1, RGB(20, 40, 80));
        PCSTR t2 = "Your computer is ready to use.";
        FontDraw(s, Apxw.FontUiBold, cx - FontMeasure(Apxw.FontUiBold, t2) / 2, r.top + 100, t2, INK);
        _snprintf(b, sizeof(b), "Thank you for choosing %s, %s. We hope you enjoy it.", ShEditionName(), UserEdit.Text);
        FontDraw(s, Apxw.FontUi, cx - FontMeasure(Apxw.FontUi, b) / 2, r.top + 128, b, TEXT);
        if (SETUP_LOGO) {
            ULONG ph = Frame % 60, pulse = ph < 30 ? ph : 60 - ph;
            GdiSoftGlow(s, cx, r.top + 236, 80 + (LONG)pulse, ARGB(40 + pulse * 2, 60, 170, 255));
            GdiDrawImageScaled(s, SETUP_LOGO, MakeRect(cx - 56, r.top + 180, 112, 112), 255);
        }
        PCSTR t3 = FinishAt ? "Preparing your desktop..." : "Click Start to begin.";
        FontDraw(s, Apxw.FontUi, cx - FontMeasure(Apxw.FontUi, t3) / 2, r.top + 330, t3, DIM);
        if (FinishAt) Spinner(s, cx - FontMeasure(Apxw.FontUi, t3) / 2 - 16, r.top + 325, RGB(30, 90, 170));
        break;
    }
    }

    /* footer */
    RECT foot = { c.left, c.bottom - 56, c.right, c.bottom };
    GdiFillRect(s, foot, RGB(240, 240, 240));
    GdiFillRect(s, MakeRect(foot.left, foot.top, foot.right - foot.left, 1), RGB(223, 223, 223));
    if (FirstBoot) {
        static PCSTR const names[] = { "Welcome", "Account", "Theme", "Network", "Thank you" };
        static const int pages[] = { PG_FB_WELCOME, PG_ACCOUNT, PG_PERSONALIZE, PG_FB_NETWORK, PG_FB_THANKS };
        int cur = 0;
        for (int i = 0; i < 5; i++) if (pages[i] == Page) cur = i;
        if (Page == PG_FB_EXTRAS) cur = 4;
        LONG x = c.left + 20, y = c.bottom - 24;
        for (int i = 0; i < 5; i++) {
            ULONG color = i == cur ? RGB(20, 60, 120) : i < cur ? RGB(90, 110, 130) : RGB(170, 178, 188);
            x += FontDraw(s, i == cur ? Apxw.FontUiBold : Apxw.FontSmall, x, y, names[i], color) + 6;
            if (i < 4) { FontDraw(s, Apxw.FontSmall, x, y, "\xE2\x80\xBA", RGB(170, 178, 188)); x += 12; }
        }
    } else if (Page >= PG_KEY && Page <= PG_SUMMARY) {
        static PCSTR const names[] = { "Key", "License", "Type", "Where", "Features", "Icons", "Account", "Theme", "Summary" };
        LONG x = c.left + 20, y = c.bottom - 24;
        for (int i = 0; i < 9; i++) {
            int pg = PG_KEY + i;
            if (Upgrade && pg >= PG_DISK && pg <= PG_PERSONALIZE) continue;
            if (pg == PG_ICONS && !IconsPage()) continue;
            if (pg == PG_ACCOUNT || pg == PG_PERSONALIZE) continue;          /* First Boot asks those */
            BOOLEAN cur = Page == pg, past = pg < Page;
            ULONG color = cur ? RGB(20, 60, 120) : past ? RGB(90, 110, 130) : RGB(170, 178, 188);
            LONG tw = FontDraw(s, cur ? Apxw.FontUiBold : Apxw.FontSmall, x, y, names[i], color);
            x += tw + 6;
            if (i < 8) { FontDraw(s, Apxw.FontSmall, x, y, "\xE2\x80\xBA", RGB(170, 178, 188)); x += 12; }
        }
    }
    BOOLEAN backOk = FirstBoot ? Page != PG_FB_WELCOME && Page != PG_FB_EXTRAS && !FinishAt
                   : (Page >= PG_KEY && Page <= PG_SUMMARY) || (Page == PG_DISK && DiskUtilityOnly) || Page == PG_REPAIR;
    if (backOk && !Busy) ShDrawButton(s, BackRect(c), "Back", w->Hot == E_BACK, w->Pressed == E_BACK);
    PCSTR next = NULL;
    BOOLEAN ok = TRUE;
    switch (Page) {
    case PG_KEY: next = "Next"; ok = KeyEdition != ED_NONE || KeyWrongDisc; break;
    case PG_LICENSE: next = "Next"; ok = Accepted; break;
    case PG_DISK: if (!DiskUtilityOnly) { next = "Next"; ok = !Busy && !NewOpen && !DiskMsgBad && RowSel >= 0; } break;
    case PG_FEATURES: case PG_ICONS: case PG_ACCOUNT: case PG_PERSONALIZE: case PG_FB_NETWORK: next = "Next"; break;
    case PG_FB_WELCOME: next = "Next"; break;
    case PG_FB_THANKS: next = "Start"; ok = !FinishAt; break;
    case PG_SUMMARY: next = Upgrade ? "Upgrade" : "Install"; break;
    case PG_DONE: next = "Restart now"; break;
    case PG_FAILED: next = "Close"; break;
    default: break;
    }
    if (next) {
        if (ok) ShDrawButton(s, NextRect(c), next, w->Hot == E_NEXT, w->Pressed == E_NEXT);
        else ShDrawFlatButton(s, NextRect(c), next, FALSE, FALSE, FALSE);
    }
}

/* ================================================================ input */
static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    RECT r;
#define HIT(rect, id) do { r = (rect); if (PtInRect(&r, x, y)) return (id); } while (0)
    if (FirstBoot) {
        if (Page == PG_FB_EXTRAS) return 0;                   /* nothing to press while the extras go in */
        if (Page != PG_FB_WELCOME && !FinishAt) HIT(BackRect(c), E_BACK);
        if (!FinishAt) HIT(NextRect(c), E_NEXT);
        if (Page == PG_FB_NETWORK) {
            RECT r0 = ContentRect(c);
            HIT(MakeRect(r0.right - 130, r0.top + 52, 116, 28), E_NETRETRY);
            for (int i = 0; i < 3; i++) HIT(MakeRect(r0.left, r0.top + 146 + i * 58, r0.right - r0.left, 52), E_NETLOC + i);
            return 0;
        }
        if (Page != PG_ACCOUNT && Page != PG_PERSONALIZE) return 0;
    }
    if ((Page >= PG_KEY && Page <= PG_SUMMARY) || Page == PG_REPAIR) HIT(BackRect(c), E_BACK);
    if (Page == PG_DISK && DiskUtilityOnly) HIT(BackRect(c), E_BACK);
    if (Page != PG_INSTALL && Page != PG_WELCOME && Page != PG_REPAIR && Page != PG_REPAIRING && !(Page == PG_DISK && DiskUtilityOnly))
        HIT(NextRect(c), E_NEXT);
    switch (Page) {
    case PG_WELCOME:
        HIT(InstallNowRect(c), E_INSTALLNOW);
        HIT(RepairRect(c), E_REPAIR);
        HIT(TryRect(c), E_TRY);
        break;
    case PG_KEY: HIT(KeyRect(c), E_KEY); break;
    case PG_LICENSE: HIT(AcceptRect(c), E_ACCEPT); HIT(LicRect(c), E_LICTEXT); break;
    case PG_TYPE: HIT(TypeRect(c, 0), E_UPGRADE); HIT(TypeRect(c, 1), E_CUSTOM); break;
    case PG_DISK:
        if (Busy) return 0;
        for (int i = RowTop; i < RowCount && i < RowTop + TABLE_ROWS; i++) HIT(RowRect(c, i), E_ROW + i);
        HIT(TableRect(c), E_TABLE);
        for (int i = 0; i < 4; i++) if (!(NewOpen && i == 3)) HIT(DiskBtnRect(c, i), E_REFRESH + i);
        if (NewOpen) { HIT(SizeRect(c), E_SIZE); HIT(ApplyRect(c), E_APPLY); HIT(CancelNewRect(c), E_CANCELNEW); }
        for (int i = 0; i < 3; i++) HIT(FsRect(c, i), E_FS_FAT32 + i);
        break;
    case PG_FEATURES: for (int i = 0; i < FEATURE_COUNT; i++) if (ExtraAllowed(i)) HIT(FeatRect(c, i), E_FEAT + i); break;
    case PG_ICONS: {
        RECT r = ContentRect(c);
        for (int i = 0, row = 0; i < FEATURE_COUNT; i++) {
            if (!Features[i].Ultimate || !FeatWanted(i)) continue;
            HIT(MakeRect(r.left, r.top + 110 + row++ * 40, r.right - r.left, 34), Features[i].Product[0] == 'A' ? E_ICON_OFFICE : E_ICON_GAMES);
        }
        break;
    }
    case PG_ACCOUNT:
        HIT(UserRect(c), E_USER); HIT(PwRect(c), E_PW); HIT(Pw2Rect(c), E_PW2); HIT(PcRect(c), E_PC);
        for (int i = 0; i < SH_USER_PICTURES; i++) HIT(PicRect(c, i), E_PIC + i);
        break;
    case PG_PERSONALIZE:
        for (int slot = 0; SlotTheme(slot) >= 0; slot++) HIT(ThemeRect(c, slot), E_THEME + SlotTheme(slot));
        for (int i = 0; i < 1 + SH_WALL_PICTURES + 4; i++) { RECT wr = WallRect(c, i); wr.top += 8; wr.bottom += 8; HIT(wr, E_WALL + i); }
        break;
    case PG_REPAIR:
        HIT(RepOptRect(c, 0), E_REP_STARTUP); HIT(RepOptRect(c, 1), E_REP_DISK);
        HIT(RepOptRect(c, 2), E_REP_CMD); HIT(RepOptRect(c, 3), E_REP_RESTART);
        break;
    }
#undef HIT
    return 0;
}

static VOID GoTo(int P)
{
    Page = P;
    NewOpen = FALSE;
    switch (P) {
    case PG_KEY: Focus = E_KEY; break;
    case PG_TYPE: ScanDisks(); break;
    case PG_DISK: MeasureFeatures(); ScanDisks(); CheckTarget(); break;
    case PG_FEATURES: MeasureFeatures(); break;
    case PG_ACCOUNT: Focus = UserEdit.Len ? E_PW : E_USER; AccountMsg[0] = 0; break;
    case PG_INSTALL:
        DoneAt = 0;
        StartOp(OP_INSTALL, 0);
        break;
    }
    CaretOn = TRUE;
    LastBlink = ShTicks();
    ShInvalidateWindow(&SetupWindow);
}

static BOOLEAN AccountValid(VOID)
{
    CHAR why[160];
    AccountMsg[0] = 0;
    if (!ShValidAccountName(UserEdit.Text, why, sizeof(why))) { strcpy(AccountMsg, why); Focus = E_USER; return FALSE; }
    if (strcmp(PwEdit.Text, Pw2Edit.Text)) { strcpy(AccountMsg, "The passwords don't match. Type the same password in both boxes."); Focus = E_PW2; return FALSE; }
    if (!PcEdit.Len) { strcpy(AccountMsg, "Type a name for the computer."); Focus = E_PC; return FALSE; }
    return TRUE;
}

/* the components an older install had (setup.ini), for an upgrade */
static VOID LoadOldComponents(WCHAR L)
{
    for (int i = 0; i < FEATURE_COUNT; i++) FeatOn[i] = TRUE;
    WCHAR path[64];
    LetterPath(path, L, L"ApexOS\\setup.ini");
    PVOID data;
    ULONG size;
    if (!NT_SUCCESS(IoReadWholeFile(path, &data, &size))) return;
    PCHAR p = data, end = p + size;
    while (p < end) {
        PCHAR line = p;
        while (p < end && *p != '\n') p++;
        if (p - line > 11 && !_strnicmp(line, "Components=", 11)) {
            CHAR v[200];
            ULONG n = MIN((ULONG)(p - line - 11), 199u);
            memcpy(v, line + 11, n);
            v[n] = 0;
            if (n && v[n - 1] == '\r') v[n - 1] = 0;
            for (int i = 1; i < FEATURE_COUNT; i++) {
                FeatOn[i] = FALSE;
                for (PCSTR q = v; *q;) {
                    PCSTR e = strchr(q, ',');
                    SIZE_T l = e ? (SIZE_T)(e - q) : strlen(q);
                    if (l == strlen(Features[i].Key) && !_strnicmp(q, Features[i].Key, l)) FeatOn[i] = TRUE;
                    if (!e) break;
                    q = e + 1;
                }
            }
        }
        if (p < end) p++;
    }
    ExFreePool(data);
}

static VOID Restart(VOID)
{
    if (Restarting) return;
    Restarting = TRUE;
    DoneAt = 0;
    ShExitWindows(TRUE);
}

static VOID FinishFirstBoot(VOID);
static VOID NetCheckThread(PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    NetRenew();
    NetChecking = FALSE;
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID Next(VOID)
{
    if (FirstBoot) {
        switch (Page) {
        case PG_FB_WELCOME: GoTo(PG_ACCOUNT); break;
        case PG_ACCOUNT: if (AccountValid()) GoTo(PG_PERSONALIZE); else { ShDing(); ShInvalidateWindow(&SetupWindow); } break;
        case PG_PERSONALIZE: GoTo(PG_FB_NETWORK); break;
        case PG_FB_NETWORK: GoTo(PG_FB_THANKS); break;
        case PG_FB_THANKS: if (!FinishAt) { FinishAt = ShTicks(); ShInvalidateWindow(&SetupWindow); } break;
        }
        return;
    }
    switch (Page) {
    case PG_KEY:
        if (KeyEdition != ED_NONE) GoTo(PG_LICENSE);
        else if (KeyWrongDisc) {
            CHAR m[300];
            KeyWrongText(m, sizeof(m));
            ShErrorBox(&SetupWindow, "Product Key Incorrect", m);
        } else ShDing();
        break;
    case PG_LICENSE: if (Accepted) GoTo(PG_TYPE); else ShDing(); break;
    case PG_DISK:
        if (Busy || NewOpen || !CheckTarget()) { ShDing(); ShInvalidateWindow(&SetupWindow); break; }
        Target = RowSel;
        TargetRow = Rows[RowSel];
        GoTo(PG_FEATURES);
        break;
    case PG_FEATURES: GoTo(IconsPage() ? PG_ICONS : PG_SUMMARY); break;   /* the account and theme: at First Boot */
    case PG_ICONS: GoTo(PG_SUMMARY); break;
    case PG_PERSONALIZE: GoTo(PG_SUMMARY); break;
    case PG_SUMMARY:
        if (!Upgrade && !TargetRow.Free) {
            /* the disk may have changed meanwhile; check the free space once more */
            ScanDisks();
        }
        GoTo(PG_INSTALL);
        break;
    case PG_DONE: Restart(); break;
    case PG_FAILED: GoTo(PG_WELCOME); break;
    default: break;
    }
}

static VOID Back(VOID)
{
    if (FirstBoot) {
        switch (Page) {
        case PG_ACCOUNT: GoTo(PG_FB_WELCOME); break;
        case PG_PERSONALIZE: GoTo(PG_ACCOUNT); break;
        case PG_FB_NETWORK: GoTo(PG_PERSONALIZE); break;
        case PG_FB_THANKS: if (!FinishAt) GoTo(PG_FB_NETWORK); break;
        }
        return;
    }
    switch (Page) {
    case PG_KEY: GoTo(PG_WELCOME); break;
    case PG_REPAIR: RepairText[0] = 0; GoTo(PG_WELCOME); break;
    case PG_DISK: if (DiskUtilityOnly) { DiskUtilityOnly = FALSE; GoTo(PG_REPAIR); } else GoTo(PG_TYPE); break;
    case PG_SUMMARY: GoTo(Upgrade ? PG_TYPE : IconsPage() ? PG_ICONS : PG_FEATURES); break;
    default: if (Page > PG_KEY && Page <= PG_SUMMARY) GoTo(Page - 1); break;
    }
}

/* message box answers */
static VOID DeleteAnswer(PVOID Ctx, int Button) { if (Button == 0) StartOp(OP_DELETE, (int)(ULONG_PTR)Ctx); }
static VOID FormatAnswer(PVOID Ctx, int Button) { if (Button == 0) StartOp(OP_FORMAT, (int)(ULONG_PTR)Ctx); }
static VOID LeaveAnswer(PVOID Ctx, int Button)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (Button == 0) Restart();
    else if (Button == 1) { ShCloseWindow(&SetupWindow); ShLeaveSetupMode(); }
}

static VOID CancelAnswer(PVOID Ctx, int Button)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (Button == 0) { Upgrade = FALSE; DiskUtilityOnly = FALSE; GoTo(PG_WELCOME); }
}

static VOID ApplyNew(VOID)
{
    if (RowSel < 0 || !Rows[RowSel].Free) return;
    ULONG mb = 0;
    for (PCSTR p = SizeEdit.Text; *p >= '0' && *p <= '9'; p++) mb = mb * 10 + (*p - '0');
    ULONGLONG sectors = (ULONGLONG)mb * 2048, max = Rows[RowSel].Sectors;
    if (sectors > max) sectors = max;
    if (sectors < MIN_PART_SECTORS) { MsgBox("A partition needs to be at least 35 MB, the smallest size Setup makes.", MB_ICON_WARNING); return; }
    OpSectors = sectors;
    NewOpen = FALSE;
    StartOp(OP_CREATE, RowSel);
}

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(y);
    RECT c = ShClientRect(w);
    static PCSTR const okCancel[] = { "OK", "Cancel" };
    if (id >= E_NETLOC && id <= E_NETLOC3) NetLocation = id - E_NETLOC;
    else if (id == E_NETRETRY && !NetChecking) {
        NetChecking = TRUE;
        if (!NT_SUCCESS(PsCreateSystemThread(NULL, NetCheckThread, NULL, 9, "NetCheck"))) NetChecking = FALSE;
    }
    else if (id == E_NEXT) Next();
    else if (id == E_BACK) Back();
    else if (id == E_INSTALLNOW) { Upgrade = FALSE; GoTo(PG_KEY); }
    else if (id == E_REPAIR) { RepairText[0] = 0; GoTo(PG_REPAIR); }
    else if (id == E_TRY) { ShCloseWindow(w); ShLeaveSetupMode(); }
    else if (id == E_KEY) Focus = E_KEY;
    else if (id == E_ACCEPT) Accepted = !Accepted;
    else if (id == E_UPGRADE) {
        int i = FindInstalled();
        if (i < 0) { ShDing(); return; }
        Upgrade = TRUE;
        Target = i;
        TargetRow = Rows[i];
        LoadOldComponents(Rows[i].Letter);
        GoTo(PG_SUMMARY);
    } else if (id == E_CUSTOM) { Upgrade = FALSE; DiskUtilityOnly = FALSE; GoTo(PG_DISK); }
    else if (id >= E_ROW && id < E_ROW + MAX_ROWS) {
        RowSel = id - E_ROW;
        NewOpen = FALSE;
        CheckTarget();
        if (Dbl && !DiskUtilityOnly && !DiskMsgBad) Next();
    } else if (id == E_REFRESH) { ScanDisks(); CheckTarget(); }
    else if (id == E_DELETE && RowSel >= 0 && !Rows[RowSel].Free) {
        CHAR t[300];
        _snprintf(t, sizeof(t), "Delete disk %u partition %u?\n\nIf you delete this partition, all the data stored on it will be lost.%s",
                  Rows[RowSel].Disk, Rows[RowSel].Part, Rows[RowSel].HasApex ? " It has ApexOS installed on it." : "");
        ShMessageBox(w, "Install ApexOS", t, MB_ICON_WARNING, okCancel, 2, 1, 1, DeleteAnswer, (PVOID)(ULONG_PTR)RowSel);
    } else if (id >= E_FS_FAT32 && id <= E_FS_NTFS) {
        FsChoice = (ULONG)(id - E_FS_FAT32);
        CheckTarget();
    } else if (id == E_FORMAT && RowSel >= 0 && !Rows[RowSel].Free) {
        CHAR t[300];
        _snprintf(t, sizeof(t), "Format disk %u partition %u as %s?\n\nIf you format this partition, all the data stored on it will be lost.",
                  Rows[RowSel].Disk, Rows[RowSel].Part, Rows[RowSel].Type == 0xEF ? "FAT32 (System Reserved)" : FsNames[FsChoice]);
        ShMessageBox(w, "Install ApexOS", t, MB_ICON_WARNING, okCancel, 2, 1, 1, FormatAnswer, (PVOID)(ULONG_PTR)RowSel);
    } else if (id == E_NEW && RowSel >= 0 && Rows[RowSel].Free) {
        NewOpen = TRUE;
        CHAR v[16];
        _snprintf(v, sizeof(v), "%u", Mb(Rows[RowSel].Sectors));
        ShEditSet(&SizeEdit, v, TRUE);
        Focus = E_SIZE;
    } else if (id == E_SIZE) { Focus = E_SIZE; ShEditClick(&SizeEdit, SizeRect(c), x); }
    else if (id == E_APPLY) ApplyNew();
    else if (id == E_CANCELNEW) NewOpen = FALSE;
    else if (id >= E_FEAT && id < E_FEAT + FEATURE_COUNT) {
        int i = id - E_FEAT;
        if (!Features[i].Required && !NotInEdition(i)) FeatOn[i] = !FeatOn[i];
    } else if (id == E_ICON_OFFICE || id == E_ICON_GAMES) {
        int i = FeatureIndex(id == E_ICON_OFFICE ? "Office" : "ApexGames");
        if (i >= 0) DeskIcon[i] = !DeskIcon[i];
    } else if (id == E_USER) { Focus = id; ShEditClick(&UserEdit, UserRect(c), x); }
    else if (id == E_PW) { Focus = id; ShEditClick(&PwEdit, PwRect(c), x); }
    else if (id == E_PW2) { Focus = id; ShEditClick(&Pw2Edit, Pw2Rect(c), x); }
    else if (id == E_PC) { Focus = id; ShEditClick(&PcEdit, PcRect(c), x); }
    else if (id >= E_PIC && id < E_PIC + SH_USER_PICTURES) Picture = (ULONG)(id - E_PIC) + 1;
    else if (id >= E_THEME && id < E_THEME + SH_THEME_COUNT) ThemeSel = (ULONG)(id - E_THEME);
    else if (id >= E_WALL && id < E_WALL + 1 + SH_WALL_PICTURES + 4) {
        int i = id - E_WALL;
        WallSel = i == 0 ? -1 : i <= SH_WALL_PICTURES ? (int)ShWallPictureTheme((ULONG)i - 1) : 100 + i - 1 - SH_WALL_PICTURES;
    }
    else if (id == E_REP_STARTUP) { RepairText[0] = 0; Page = PG_REPAIRING; StartOp(OP_REPAIR, 0); }
    else if (id == E_REP_DISK) { DiskUtilityOnly = TRUE; GoTo(PG_DISK); }
    else if (id == E_REP_CMD) ShOpenWindow(&CmdWindow);
    else if (id == E_REP_RESTART) Restart();
    CaretOn = TRUE;
    LastBlink = ShTicks();
    ShInvalidate(ShClientRect(w));
}

static VOID Wheel(PSHWINDOW w, LONG Delta)
{
    if (Page == PG_LICENSE) {
        RECT lr = LicRect(ShClientRect(w));
        LONG view = lr.bottom - lr.top - 8;
        LicScroll -= Delta > 0 ? 40 : -40;
        LicScroll = MAX(0, MIN(LicScroll, MAX(0, LicHeight - view)));
    } else if (Page == PG_DISK) {
        RowTop += Delta > 0 ? -1 : 1;
        RowTop = MAX(0, MIN(RowTop, MAX(0, RowCount - TABLE_ROWS)));
    }
    ShInvalidate(ShClientRect(w));
}

static VOID SuggestPcName(VOID)
{
    if (PcTouched) return;
    CHAR n[32];
    ULONG k = 0;
    for (PCSTR p = UserEdit.Text; *p && k < 12; p++) {
        CHAR ch = *p;
        if (ch >= 'a' && ch <= 'z') ch -= 32;
        if ((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')) n[k++] = ch;
    }
    n[k] = 0;
    strcat(n, k ? "-PC" : "APEXOS-PC");
    ShEditSet(&PcEdit, n, FALSE);
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    if (Page == PG_INSTALL || Page == PG_REPAIRING || Page == PG_FB_EXTRAS || Busy) return;
    if (k->Code == 0x1C && !(Page == PG_DISK && NewOpen)) {
        if (Page == PG_WELCOME && !FirstBoot) { Upgrade = FALSE; GoTo(PG_KEY); }
        else if (Page == PG_TYPE) Click(w, FindInstalled() >= 0 ? E_UPGRADE : E_CUSTOM, 0, 0, FALSE);
        else Next();
        return;
    }
    /* the keyboard way round the choices, like Windows Setup's underlined letters */
    if (Page == PG_TYPE && (k->Ch == 'u' || k->Ch == 'U')) { Click(w, E_UPGRADE, 0, 0, FALSE); return; }
    if (Page == PG_TYPE && (k->Ch == 'c' || k->Ch == 'C')) { Click(w, E_CUSTOM, 0, 0, FALSE); return; }
    if (Page == PG_WELCOME && !FirstBoot && (k->Ch == 't' || k->Ch == 'T')) { Click(w, E_TRY, 0, 0, FALSE); return; }
    if (Page == PG_WELCOME && !FirstBoot && (k->Ch == 'r' || k->Ch == 'R')) { Click(w, E_REPAIR, 0, 0, FALSE); return; }
    if (k->Code == 0x01 && !k->E0 && Page == PG_DISK && NewOpen) { NewOpen = FALSE; ShInvalidate(ShClientRect(w)); return; }
    switch (Page) {
    case PG_KEY: {
        ULONG n = (ULONG)strlen(KeyRaw);
        if (k->Ch == '\b') { if (n) KeyRaw[n - 1] = 0; }
        else if (k->Ctrl && k->Code == 0x2F) {               /* Ctrl+V */
            ULONG len;
            PCSTR t = ShGetClipboardText(&len);
            for (ULONG i = 0; t && i < len && strlen(KeyRaw) < 25; i++) {
                CHAR ch = t[i];
                if (ch >= 'a' && ch <= 'z') ch -= 32;
                if ((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')) { SIZE_T m = strlen(KeyRaw); KeyRaw[m] = ch; KeyRaw[m + 1] = 0; }
            }
        } else if (k->Ch && n < 25) {
            CHAR ch = k->Ch;
            if (ch >= 'a' && ch <= 'z') ch -= 32;
            if ((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')) { KeyRaw[n] = ch; KeyRaw[n + 1] = 0; }
            else if (ch != '-' && ch != ' ') ShDing();
        } else if (k->Ch && k->Ch != '-' && k->Ch != ' ') ShDing();
        KeyFoundArch = ARCH_X86;
        KeyEdition = strlen(KeyRaw) == 25 ? ShCheckProductKeyEx(KeyRaw, &KeyFoundArch) : ED_NONE;
        KeyFoundEdition = KeyEdition;
        /* each edition's disc takes only its own keys, for its own architecture */
        if (ShDiscEdition != ED_NONE)
            KeyWrongDisc = KeyEdition != ED_NONE && (KeyEdition != ShDiscEdition || KeyFoundArch != ShDiscArch);
        else
            KeyWrongDisc = KeyEdition != ED_NONE && (KeyFoundArch == ARCH_LEGACY ? ShDiscArch != ARCH_X86 || (KeyEdition == ED_SERVER) != ShServerDisc : KeyFoundArch != ShDiscArch);
        if (KeyWrongDisc) KeyEdition = ED_NONE;
        if (KeyEdition == ED_SERVER) for (int i = 1; i <= 4; i++) FeatOn[i] = FALSE;
        if (KeyEdition == ED_EMBEDDED) for (int i = 1; i <= 7; i++) FeatOn[i] = FALSE;
        if (KeyEdition == ED_STUDENT || KeyEdition == ED_EDUCATOR) for (int i = 1; i <= 7; i++) if (i != 2) FeatOn[i] = FALSE;
        break;
    }
    case PG_LICENSE:
        if (k->Ch == ' ') Accepted = !Accepted;
        else if (k->E0 && (k->Code == 0x50 || k->Code == 0x51)) Wheel(w, -120);
        else if (k->E0 && (k->Code == 0x48 || k->Code == 0x49)) Wheel(w, 120);
        break;
    case PG_DISK:
        if (NewOpen) {
            if (k->Code == 0x1C) { ApplyNew(); break; }
            if (k->Ch && k->Ch != '\b' && (k->Ch < '0' || k->Ch > '9')) { ShDing(); return; }
            if (SizeEdit.Len >= 7 && k->Ch >= '0' && !SizeEdit.AllSelected) { ShDing(); return; }
            ShEditKey(&SizeEdit, k);
        } else if (k->E0 && (k->Code == 0x48 || k->Code == 0x50) && RowCount) {
            RowSel = RowSel < 0 ? 0 : MAX(0, MIN(RowCount - 1, RowSel + (k->Code == 0x50 ? 1 : -1)));
            if (RowSel < RowTop) RowTop = RowSel;
            if (RowSel >= RowTop + TABLE_ROWS) RowTop = RowSel - TABLE_ROWS + 1;
            CheckTarget();
        }
        break;
    case PG_FEATURES:
        break;
    case PG_ACCOUNT: {
        static const int order[] = { E_USER, E_PW, E_PW2, E_PC };
        if (k->Code == 0x0F && !k->E0) {
            int i = 0;
            while (i < 4 && order[i] != Focus) i++;
            Focus = order[(i + (k->Shift ? 3 : 1)) % 4];
            break;
        }
        PSH_EDIT e = Focus == E_USER ? &UserEdit : Focus == E_PW ? &PwEdit : Focus == E_PW2 ? &Pw2Edit : &PcEdit;
        if (Focus == E_PC && k->Ch && !((k->Ch >= 'a' && k->Ch <= 'z') || (k->Ch >= 'A' && k->Ch <= 'Z') ||
                                         (k->Ch >= '0' && k->Ch <= '9') || k->Ch == '-' || k->Ch == '\b')) { ShDing(); return; }
        if (e->Len >= (Focus == E_USER ? 20u : Focus == E_PC ? 15u : 31u) && k->Ch >= 32 && !e->AllSelected) { ShDing(); return; }
        if (Focus == E_PC && k->Ch >= 'a' && k->Ch <= 'z') { KEY_EVENT up = *k; up.Ch -= 32; ShEditKey(e, &up); }
        else ShEditKey(e, k);
        if (Focus == E_PC && k->Ch) PcTouched = TRUE;
        if (Focus == E_USER) SuggestPcName();
        AccountMsg[0] = 0;
        break;
    }
    case PG_PERSONALIZE:
        if (k->E0 && (k->Code == 0x4B || k->Code == 0x4D)) {
            ULONG t = ThemeSel;
            do t = (t + (k->Code == 0x4D ? 1 : SH_THEME_COUNT - 1)) % SH_THEME_COUNT; while (!ShThemeAllowedFor(SetupEdition(), t) && t != ThemeSel);
            ThemeSel = t;
        }
        break;
    }
    CaretOn = TRUE;
    LastBlink = ShTicks();
    ShInvalidate(ShClientRect(w));
}

static VOID Tick(PSHWINDOW w)
{
    ULONGLONG now = ShTicks();
    if (FirstBoot && Page == PG_FB_EXTRAS) {
        if (now - LastPoll >= 60) { LastPoll = now; Frame++; ShInvalidate(ShClientRect(w)); }
        /* the extra's Setup has put it in Programs and Features (or given up after 10 minutes) */
        if (ExtraNow >= 0 && now - ExtraSince > 1500 && (ShProductInstalled(Features[ExtraNow].Product) || now - ExtraSince > 600000)) {
            ShBringToFront(&SetupWindow);
            NextExtra();
        }
        return;
    }
    if (FirstBoot && (Page == PG_FB_THANKS || (Page == PG_FB_NETWORK && (NetChecking || now - LastPoll > 1000)))) {
        if (now - LastPoll >= 60) { LastPoll = now; Frame++; ShInvalidate(ShClientRect(w)); }
        if (FinishAt && now >= FinishAt + 1500) { FinishAt = 0; FinishFirstBoot(); }
        return;
    }
    if (OpDone) {
        OpDone = FALSE;
        int op = Op;
        Op = OP_NONE;
        if (op == OP_INSTALL) {
            if (NT_SUCCESS(OpStatus)) { Page = PG_DONE; DoneAt = now; }
            else Page = PG_FAILED;
        } else if (op == OP_REPAIR) {
            Page = PG_REPAIR;
        } else {
            if (!NT_SUCCESS(OpStatus)) {
                CHAR t[200];
                _snprintf(t, sizeof(t), op == OP_FORMAT ? "The partition could not be formatted (status %08X)."
                          : op == OP_DELETE ? "The partition could not be deleted (status %08X)."
                          : "The partition could not be created (status %08X).", OpStatus);
                MsgBox(t, MB_ICON_ERROR);
            }
            ScanDisks();
            CheckTarget();
        }
        ShInvalidateWindow(w);
    }
    if (Busy || Page == PG_DONE) {
        if (now - LastPoll >= 120) {                 /* animate the progress */
            LastPoll = now;
            if (!w->Minimized) ShInvalidate(ShClientRect(w));
        }
        if (Page == PG_DONE && DoneAt && now >= DoneAt + 10000) Restart();
        return;
    }
    if ((Page == PG_KEY || Page == PG_ACCOUNT || (Page == PG_DISK && NewOpen)) && now - LastBlink >= 530) {
        LastBlink = now;
        CaretOn = !CaretOn;
        if (!w->Minimized && ShIsActive(w)) ShInvalidate(ShClientRect(w));
    }
}

static BOOLEAN QueryClose(PSHWINDOW w)
{
    if (FirstBoot) { ShDing(); return FALSE; }            /* there's nothing to go back to yet */
    if (Busy || Page == PG_INSTALL) { ShDing(); return FALSE; }        /* can't stop halfway */
    if (Restarting) return TRUE;
    if (Page == PG_DONE) { Restart(); return FALSE; }
    if (ShSetupMode) {
        /* in the Setup environment there's nothing behind Setup: back to the start, like Windows */
        if (Page == PG_WELCOME) {
            static PCSTR const yn[] = { "Restart", "Try ApexOS", "Cancel" };
            ShMessageBox(w, "Install ApexOS", "Leave Setup?\n\nRestart the computer, or go on to the ApexOS desktop and try it "
                         "without installing.", MB_ICON_QUESTION, yn, 3, 2, 2, LeaveAnswer, NULL);
            return FALSE;
        }
        static PCSTR const yn[] = { "Yes", "No" };
        ShMessageBox(w, "Install ApexOS", "Are you sure you want to cancel the ApexOS installation?", MB_ICON_QUESTION, yn, 2, 1, 1,
                     CancelAnswer, NULL);
        return FALSE;
    }
    return TRUE;
}

static VOID WindowOpened(PSHWINDOW w)
{
    w->Dialog = ShSetupMode;                   /* no minimize button: there's no taskbar to come back from */
    if (FirstBoot) return;
    if (!Busy && Page != PG_DONE && Page != PG_INSTALL) { Page = PG_WELCOME; DiskUtilityOnly = FALSE; Upgrade = FALSE; }
}

/* ---------------------------------------------------------------- First Boot */
VOID SetupBeginFirstBoot(VOID)
{
    FirstBoot = TRUE;
    KeyEdition = ShEffectiveEdition();
    SetupWindow.Title = "Set Up ApexOS";
    LONG ww = SetupWindow.Rect.right - SetupWindow.Rect.left, wh = SetupWindow.Rect.bottom - SetupWindow.Rect.top;
    SetupWindow.Rect = MakeRect((Apxw.Width - ww) / 2, (Apxw.Height - wh) / 2 - 10, ww, wh);     /* centred on the whole screen */
    ShEditSet(&PcEdit, ShComputerName[0] ? ShComputerName : "APEXOS-PC", FALSE);
    ThemeSel = SH_DEFAULT_THEME;
    WallSel = -1;
    GoTo(PG_FB_WELCOME);
    ShOpenWindow(&SetupWindow);
    ShBringToFront(&SetupWindow);
}

/* setup.ini without FirstBoot=, with the names and the network location */
static NTSTATUS RewriteSetupIni(VOID)
{
    PVOID old = NULL;
    ULONG size = 0, n = 0;
    CHAR text[1400];
    static PCSTR const where[3] = { "Home", "Work", "Public" };
    if (NT_SUCCESS(IoReadWholeFile(L"C:\\ApexOS\\setup.ini", &old, &size))) {
        PCHAR p = old, end = p + size;
        while (p < end && n < sizeof(text) - 300) {
            PCHAR line = p;
            while (p < end && *p != '\n') p++;
            ULONG ln = (ULONG)(p - line);
            if (p < end) p++;
            if (!_strnicmp(line, "FirstBoot=", 10) || !_strnicmp(line, "UserName=", 9) || !_strnicmp(line, "ComputerName=", 13) ||
                !_strnicmp(line, "NetworkLocation=", 16)) continue;
            ln = MIN(ln, (ULONG)sizeof(text) - 300 - n);
            memcpy(text + n, line, ln);
            n += ln;
            if (!ln || text[n - 1] != '\r') text[n++] = '\r';
            text[n++] = '\n';
        }
        ExFreePool(old);
    } else n = (ULONG)_snprintf(text, sizeof(text), "; ApexOS Setup\r\n[Setup]\r\n");
    n += (ULONG)_snprintf(text + n, sizeof(text) - n, "UserName=%s\r\nComputerName=%s\r\nNetworkLocation=%s\r\n",
                          UserEdit.Text, PcEdit.Text, where[NetLocation]);
    return IoWriteWholeFile(L"C:\\ApexOS\\setup.ini", text, n);
}

/* ---------------------------------------------------------------- Ultimate's extras at First Boot (Milestone 38)
 * ApexOS Ultimate's Apex Office and Apex Games are set up by Setup itself, as the last part of
 * First Boot, before the desktop: each one's Setup runs by itself ("/auto", or "/auto-desktop"
 * when the icons were wanted), and First Boot waits for it. Setup wrote which ones were picked
 * (Components=) and which get desktop icons (ExtrasDesktop=) in setup.ini. */

static BOOLEAN IniHas(PCSTR Text, PCSTR Key, PCSTR Item)
{
    PCSTR l = strstr(Text, Key);
    if (!l) return FALSE;
    l += strlen(Key);
    SIZE_T n = strlen(Item);
    while (*l && *l != '\r' && *l != '\n') {
        PCSTR e = l;
        while (*e && *e != ',' && *e != '\r' && *e != '\n') e++;
        if ((SIZE_T)(e - l) == n && !_strnicmp(l, Item, n)) return TRUE;
        l = *e == ',' ? e + 1 : e;
    }
    return FALSE;
}

static BOOLEAN FindExtras(VOID)
{
    BOOLEAN any = FALSE;
    if (!ShEditionHas(FEAT_OFFICE_BUILTIN)) return FALSE;      /* Ultimate and Business */
    PCHAR d = NULL;
    ULONG n = 0;
    if (!NT_SUCCESS(IoReadWholeFile(L"C:\\ApexOS\\setup.ini", (PVOID *)&d, &n))) return FALSE;
    CHAR t[1400];
    n = MIN(n, (ULONG)sizeof(t) - 1);
    memcpy(t, d, n);
    t[n] = 0;
    ExFreePool(d);
    BOOLEAN listed = strstr(t, "ExtrasDesktop=") != NULL;     /* an older Setup: both, no icons */
    for (int i = 0; i < FEATURE_COUNT; i++) {
        ExtraPending[i] = ExtraDesk[i] = FALSE;
        if (!Features[i].Ultimate || ShProductInstalled(Features[i].Product)) continue;
        if (!ShEditionHas(FEAT_ULTIMATE) && _stricmp(Features[i].Key, "Office")) continue;   /* Business: Apex Office only */
        WCHAR p[260];
        HANDLE h;
        Join(p, L"\\SystemRoot", Features[i].Setup);
        if (!NT_SUCCESS(ZwOpenFile(&h, p, 0))) continue;
        ZwClose(h);
        if (listed && !IniHas(t, "Components=", Features[i].Key)) continue;
        ExtraPending[i] = TRUE;
        ExtraDesk[i] = listed && IniHas(t, "ExtrasDesktop=", Features[i].Key);
        any = TRUE;
    }
    return any;
}

static VOID CompleteFirstBoot(VOID);
static VOID NextExtra(VOID)
{
    for (int i = ExtraNow + 1; i < FEATURE_COUNT; i++) {
        if (!ExtraPending[i]) continue;
        WCHAR p[260];
        Join(p, L"\\SystemRoot", Features[i].Setup);
        ExtraNow = i;
        ExtraSince = ShTicks();
        DbgPrint("Setup: First Boot: setting up %s%s\n", Features[i].Name, ExtraDesk[i] ? " (desktop icons)" : "");
        ShRunProgramFile(p, ExtraDesk[i] ? L"/auto-desktop" : L"/auto", FALSE);
        ShInvalidateWindow(&SetupWindow);
        return;
    }
    ExtraNow = -1;
    CompleteFirstBoot();
}

static VOID FinishFirstBoot(VOID)
{
    NTSTATUS st = SaveAccountFiles(L'C');
    if (NT_SUCCESS(st)) st = RewriteSetupIni();
    if (!NT_SUCCESS(st)) {
        CHAR t[200];
        _snprintf(t, sizeof(t), "Your choices could not be saved on drive C: (status %08X).", st);
        MsgBox(t, MB_ICON_ERROR);
        ShInvalidateWindow(&SetupWindow);
        return;
    }
    DbgPrint("Setup: First Boot finished for \"%s\" (%s network)\n", UserEdit.Text, NetLocation == 0 ? "home" : NetLocation == 1 ? "work" : "public");
    if (FindExtras()) {                        /* Ultimate: the extras, as the new account, before the desktop */
        ShFirstBootSelectUser(UserEdit.Text);
        Page = PG_FB_EXTRAS;
        ExtraNow = -1;
        NextExtra();
        return;
    }
    CompleteFirstBoot();
}

static VOID CompleteFirstBoot(VOID)
{
    FirstBoot = FALSE;
    Restarting = TRUE;                          /* let the window close */
    ShCloseWindow(&SetupWindow);
    Restarting = FALSE;
    ShFirstBootDone(PwEdit.Len > 0);
}

VOID SetupInitialize(VOID)
{
    ShEditSet(&UserEdit, "", FALSE);
    ShEditSet(&PwEdit, "", FALSE);
    ShEditSet(&Pw2Edit, "", FALSE);
    ShEditSet(&PcEdit, "APEXOS-PC", FALSE);
    PwEdit.Password = Pw2Edit.Password = TRUE;
    for (int i = 0; i < FEATURE_COUNT; i++) FeatOn[i] = TRUE;
    SHWINDOW *w = &SetupWindow;
    w->Title = "Install ApexOS";
    w->Icon = ShIcons.Setup;
    LONG ww = 800, wh = 590;
    RECT wa = ShWorkArea();
    if (KeHasBootOption("/BOOTMEDIA=CD")) wa = MakeRect(0, 0, Apxw.Width, Apxw.Height);
    w->Rect = MakeRect(wa.left + (wa.right - wa.left - ww) / 2, wa.top + (wa.bottom - wa.top - wh) / 2 - 10, ww, wh);
    w->FixedSize = TRUE;
    w->Paint = Paint;
    w->HitTest = HitTest;
    w->Click = Click;
    w->Key = Key;
    w->Wheel = Wheel;
    w->Tick = Tick;
    w->QueryClose = QueryClose;
    w->Opened = WindowOpened;
}
