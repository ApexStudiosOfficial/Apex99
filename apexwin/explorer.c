/*
 * explorer.c - "Computer" (Apex Explorer): the user's folders, drives, folders and files.
 *
 * Built entirely on the kernel file API (ZwCreateFile, ZwQueryDirectoryFile,
 * ZwSetInformationFile ...), the way explorer.exe sits on top of NT's native API.
 *
 *  - The navigation pane: Desktop, Downloads, Documents, Music, Pictures and Videos (the
 *    folders every account has, in C:\Users\<you>), then Computer and its drives.
 *  - Computer: the user's folders and the drives as tiles; disks that need setting up.
 *  - A folder: large icons on a grid (the default) or details (name, date, type, size),
 *    sorted by name, date, type or size.
 *  - Selecting: click, Ctrl+click, Shift+click, a rectangle dragged from empty space, Ctrl+A.
 *  - Dragging: selected items onto a folder (in this window, its navigation pane, the
 *    desktop or a folder there) move or copy, like Windows: a move on the same drive, a copy
 *    to another, Ctrl copies, Shift moves. Onto the Garbage Bin, they're deleted. The shell
 *    (shell.c) carries the drag; this window says where a drop would go (DropTarget).
 *  - New folder / new file, rename (F2), Cut / Copy / Paste with a progress window, delete,
 *    drive Properties, a details pane with a text preview, setting up a blank hard disk.
 */
#include "shell.h"

#define MAX_ENTRIES     512
#define CMD_H           36
#define NAV_W           180
#define DETAILS_H       58
#define STATUS_H        22
#define ROW_H           22
#define HDR_H           22
#define CELL_W          96
#define CELL_H          90
#define ICON_SZ         48

enum {
    EL_BACK = EL_FIRST, EL_UP, EL_NEWFOLDER, EL_NEWFILE, EL_RENAME, EL_DELETE, EL_VIEW, EL_EXTRACTALL,
    EL_CONTENT = 40,
    EL_NAV = 50,                /* + nav item */
    EL_UFOLDER = 80,            /* + user folder tile on Computer */
    EL_TILE = 90,               /* + drive index */
    EL_INIT = 120,              /* + uninitialized disk index */
    EL_ITEM = 200,              /* + entry index */
};
enum { VIEW_ICONS, VIEW_DETAILS };
enum { SORT_NAME, SORT_DATE, SORT_TYPE, SORT_SIZE };

typedef struct _ENTRY {
    WCHAR Name[128];
    CHAR Utf8[192];             /* shown: shortcuts without .lnk */
    ULONG Attr;
    ULONGLONG Size;
    LARGE_INTEGER Mtime;
    BOOLEAN Sel;
    BOOLEAN Shortcut;
    CHAR UserFolder;            /* UF_*, or -1 */
} ENTRY;

typedef struct _DRIVE {
    WCHAR Letter;
    BOOLEAN Cd;
    BOOLEAN Empty;                  /* a floppy, CD or USB drive with nothing in it */
    ULONG Kind;                     /* DRIVE_KIND_* */
    CHAR Label[40];
    CHAR Fs[12];
    ULONGLONG Free, Total;
} DRIVE;

SHWINDOW ExplorerWindow;                    /* the first Computer window (programs.c, the desktop and Run know it) */

/* Every Computer window is one of these, like each explorer.exe window on Windows: its own folder,
   history, selection and view. ExplorerWindow is the first; opening a folder or "Computer" while
   it's open opens another (up to MAX_EXPLORERS). The window's callbacks point Ex at the right one
   first; everything below works on Ex. */
#define MAX_EXPLORERS   12
typedef struct _EXPLORER {
    PSHWINDOW W;
    ENTRY *Entries;
    ULONG Count;
    WCHAR CurPath[260];                     /* L"" = Computer */
    WCHAR History[16][260];
    ULONG HistoryCount;
    LONG Selected, Anchor, Scroll;          /* Selected: the focused item; Scroll: first visible row */
    ULONG View, SortBy;
    int CompSel;                            /* Computer: 0..5 a user folder, 100 + i a drive */
    BOOLEAN Renaming;
    CHAR RenameBuf[128];
    ULONG RenameLen;
    ULONG RenameSel, RenameCaret;           /* Windows selects the name (not the extension) at first: this many characters */
    CHAR Status[192];
    ULONGLONG StatusUntil;
    CHAR Preview[3][100];
    CHAR CurVolumeInfo[96];
    CHAR TitleBuf[128];
    int DropHot;                            /* the element files are being dragged over */
    /* pressing, dragging and the selection rectangle */
    int PressId;
    LONG PressX, PressY;
    BOOLEAN PressMoved, Banding, PressWasSel;
    LONG BandRow;                           /* the band started on this item's empty part: a plain click selects it */
    RECT Band;                              /* in content coordinates (scrolled) */
    BOOLEAN BandBase[MAX_ENTRIES];
    WCHAR GatePath[260];                    /* waiting for an administrator to open it */
    BOOLEAN GateRemember;
    WCHAR PropsDrive;                       /* the drive whose context menu is up */
    int MenuUf;
    ULONG SeenGen;                          /* IoDriveGeneration last seen (USB drives coming and going) */
    /* a compressed folder (Milestone 33): CurPath is "...\Name.zip[\sub]" */
    BOOLEAN InZip;
    WCHAR ZipFile[260];
    CHAR ZipInner[260];                     /* "sub/" ("" at the top) */
} EXPLORER;
static EXPLORER Explorers[MAX_EXPLORERS];
static SHWINDOW MoreWindows[MAX_EXPLORERS - 1];
static EXPLORER *Ex = &Explorers[0];

static EXPLORER *Of(PSHWINDOW w)
{
    for (int i = 0; i < MAX_EXPLORERS; i++) if (Explorers[i].W == w) return &Explorers[i];
    return &Explorers[0];
}

static DRIVE Drives[16];
static ULONG DriveCount;
static STORAGE_DEVICE_SUMMARY Blank[4];
static ULONG BlankCount;
static volatile BOOLEAN InitRunning, InitFinished;
static volatile NTSTATUS InitResult;
static ULONG InitDisk;
static WCHAR UserPaths[UF_COUNT][260];      /* C:\\Users\\<you>\\Desktop ...; "" when there's no C: */
static BOOLEAN UserOk;
static const PCSTR UserFolderTitles[UF_COUNT] = { "Desktop", "Downloads", "Documents", "Music", "Pictures", "Videos" };

/* ------------------------------------------------------------ helpers */
static VOID SetStatus(PCSTR Text)
{
    strncpy(Ex->Status, Text, sizeof(Ex->Status) - 1);
    Ex->StatusUntil = ShTicks() + 6000;
}

static BOOLEAN IsDir(ENTRY *e) { return (e->Attr & FILE_ATTRIBUTE_DIRECTORY) != 0; }

static PCWSTR Ext(PCWSTR Name)
{
    PCWSTR dot = NULL;
    for (PCWSTR p = Name; *p; p++) if (*p == '.') dot = p;
    return dot ? dot + 1 : L"";
}

static BOOLEAN IsTextFile(PCWSTR Name)
{
    static const PCWSTR exts[] = { L"txt", L"log", L"ini", L"md", L"cfg", L"bat", L"csv", L"xml", L"htm", L"html", L"c", L"h" };
    PCWSTR e = Ext(Name);
    for (ULONG i = 0; i < ARRAYSIZE(exts); i++) if (!_wcsicmp(e, exts[i])) return TRUE;
    return FALSE;
}

static BOOLEAN IsVideoFile(PCWSTR Name)
{
    static const PCWSTR exts[] = { L"mp4", L"avi", L"mkv", L"wmv", L"mov", L"mpg", L"mpeg", L"webm" };
    PCWSTR e = Ext(Name);
    for (ULONG i = 0; i < ARRAYSIZE(exts); i++) if (!_wcsicmp(e, exts[i])) return TRUE;
    return FALSE;
}

static VOID TypeName(ENTRY *e, PCHAR Out, ULONG Size)
{
    if (IsDir(e)) { strncpy(Out, "File folder", Size); return; }
    if (e->Shortcut) { strncpy(Out, "Shortcut", Size); return; }
    PCWSTR x = Ext(e->Name);
    if (!_wcsicmp(x, L"txt")) { strncpy(Out, "Text Document", Size); return; }
    if (!_wcsicmp(x, L"exe")) { strncpy(Out, "Application", Size); return; }
    if (!_wcsicmp(x, L"zip")) { strncpy(Out, "Compressed (zipped) Folder", Size); return; }
    if (!*x) { strncpy(Out, "File", Size); return; }
    CHAR a[16];
    RtlUnicodeToAnsi(a, sizeof(a), x, (ULONG)wcslen(x));
    for (char *p = a; *p; p++) if (*p >= 'a' && *p <= 'z') *p -= 32;
    _snprintf(Out, Size, "%s File", a);
}

static VOID JoinPath(PWCHAR Out, ULONG Chars, PCWSTR Dir, PCWSTR Name) { ShJoinPath(Out, Chars, Dir, Name); }

static VOID EntryPath(ULONG i, PWCHAR Out, ULONG Chars) { JoinPath(Out, Chars, Ex->CurPath, Ex->Entries[i].Name); }

static PAPXIMAGE IconFor(ENTRY *e, BOOLEAN Big)
{
    if (e->UserFolder >= 0) return ShUserFolderIcon((ULONG)e->UserFolder, Big);
    if (IsDir(e)) return Big ? ShIcons.Folder : ShIcons.Folder16;
    if (e->Shortcut) {
        WCHAR p[260];
        JoinPath(p, ARRAYSIZE(p), Ex->CurPath, e->Name);
        return ShShortcutIcon(p, Big);
    }
    if (IsTextFile(e->Name)) return Big ? ShIcons.Txt : ShIcons.Txt16;
    if (ShIsPictureFileName(e->Name)) return Big ? ShIcons.Picture : ShIcons.Picture16;
    if (ShIsAudioFileName(e->Name)) return Big ? ShIcons.Media : ShIcons.Media16;
    if (IsVideoFile(e->Name)) return Big ? ShIcons.FVideos : ShIcons.FVideos16;
    if (!_wcsicmp(Ext(e->Name), L"exe")) return Big ? ShIcons.Setup : ShIcons.Setup16;
    if (!_wcsicmp(Ext(e->Name), L"zip") && ShIcons.Zip) return Big ? ShIcons.Zip : ShIcons.Zip16;
    return Big ? ShIcons.Doc : ShIcons.Doc16;
}

static int UserFolderOf(PCWSTR Path)
{
    for (int i = 0; i < UF_COUNT; i++) if (UserPaths[i][0] && !_wcsicmp(UserPaths[i], Path)) return i;
    return -1;
}

/* ------------------------------------------------------------ drives */
static VOID DriveName(DRIVE *d, PCHAR Out, ULONG Size)
{
    PCSTR kind = d->Kind == DRIVE_KIND_FLOPPY ? "Floppy Disk Drive" : d->Kind == DRIVE_KIND_CDROM ? "CD Drive"
               : d->Kind == DRIVE_KIND_REMOVABLE ? "Removable Disk" : d->Kind == DRIVE_KIND_SHARED ? "Shared Folder" : "Local Disk";
    if (d->Kind == DRIVE_KIND_SHARED && d->Label[0]) _snprintf(Out, Size, "%s (\\\\vboxsvr) (%c:)", d->Label, (CHAR)d->Letter);
    else _snprintf(Out, Size, "%s (%c:)", d->Label[0] && !d->Empty ? d->Label : kind, (CHAR)d->Letter);
}

static PAPXIMAGE DriveIcon(DRIVE *d, BOOLEAN Big)
{
    switch (d->Kind) {
    case DRIVE_KIND_CDROM: return Big ? ShIcons.Cd : ShIcons.Cd16;
    case DRIVE_KIND_FLOPPY: return Big ? ShIcons.Floppy : ShIcons.Floppy16;
    case DRIVE_KIND_REMOVABLE: return Big ? ShIcons.Usb : ShIcons.Usb16;
    case DRIVE_KIND_SHARED: return Big ? ShIcons.Network : ShIcons.Network16;
    }
    return Big ? ShIcons.Hdd : ShIcons.Hdd16;
}

static DRIVE *FindDrive(WCHAR Letter)
{
    for (ULONG i = 0; i < DriveCount; i++) if (Drives[i].Letter == RtlUpcaseUnicodeChar(Letter)) return &Drives[i];
    return NULL;
}

/* ------------------------------------------------------------ loading */
static VOID LoadUserFolders(VOID)
{
    UserOk = FALSE;
    for (int i = 0; i < UF_COUNT; i++) {
        UserPaths[i][0] = 0;
        if (IoQueryDriveKind('C') == DRIVE_KIND_FIXED && ShGetUserFolder(ShUserFolderNames[i], UserPaths[i], 260, TRUE)) UserOk = TRUE;
        else UserPaths[i][0] = 0;
    }
}

static VOID LoadDrives(VOID)
{
    DriveCount = 0;
    for (WCHAR l = 'A'; l <= 'Z' && DriveCount < ARRAYSIZE(Drives); l++) {
        ULONG kind = IoQueryDriveKind(l);
        if (kind == DRIVE_KIND_NONE) continue;
        if (kind == DRIVE_KIND_FLOPPY) {
            /* Milestone 29: a floppy drive isn't read until it's opened, like Windows - an empty
               drive takes seconds to answer, and Computer used to wait for it every time */
            DRIVE *d = &Drives[DriveCount++];
            memset(d, 0, sizeof(*d));
            d->Letter = l;
            d->Kind = kind;
            continue;
        }
        WCHAR root[] = L"X:\\";
        root[0] = l;
        HANDLE h;
        BOOLEAN open = NT_SUCCESS(ZwOpenFile(&h, root, FILE_DIRECTORY_FILE));
        if (!open && kind == DRIVE_KIND_FIXED) continue;
        DRIVE *d = &Drives[DriveCount++];
        memset(d, 0, sizeof(*d));
        d->Letter = l;
        d->Kind = kind;
        d->Cd = kind == DRIVE_KIND_CDROM;
        if (!open) { d->Empty = TRUE; continue; }
        FILE_FS_SIZE_INFORMATION si;
        FILE_FS_VOLUME_INFORMATION vi;
        FILE_FS_ATTRIBUTE_INFORMATION ai;
        if (NT_SUCCESS(ZwQueryVolumeInformationFile(h, &si, sizeof(si), FileFsSizeInformation))) {
            ULONGLONG cl = (ULONGLONG)si.SectorsPerAllocationUnit * si.BytesPerSector;
            d->Total = si.TotalAllocationUnits.QuadPart * cl;
            d->Free = si.AvailableAllocationUnits.QuadPart * cl;
        }
        if (NT_SUCCESS(ZwQueryVolumeInformationFile(h, &vi, sizeof(vi), FileFsVolumeInformation)))
            ShUtf16ToUtf8(d->Label, sizeof(d->Label), vi.VolumeLabel, vi.VolumeLabelLength / 2);
        if (NT_SUCCESS(ZwQueryVolumeInformationFile(h, &ai, sizeof(ai), FileFsAttributeInformation))) {
            ShUtf16ToUtf8(d->Fs, sizeof(d->Fs), ai.FileSystemName, ai.FileSystemNameLength / 2);
            d->Cd = (ai.FileSystemAttributes & FILE_READ_ONLY_VOLUME) != 0;
        }
        ZwClose(h);
    }
    BlankCount = 0;
    if (!KeHasBootOption("/NODISK")) {
        STORAGE_DEVICE_SUMMARY all[8];
        ULONG n = IoQueryStorageDevices(all, 8);
        for (ULONG i = 0; i < n && BlankCount < ARRAYSIZE(Blank); i++)
            if (all[i].Type == FILE_DEVICE_DISK && !all[i].Initialized) Blank[BlankCount++] = all[i];
    }
}

static int CompareEntries(ENTRY *a, ENTRY *b)
{
    if (IsDir(a) != IsDir(b)) return IsDir(a) ? -1 : 1;
    switch (Ex->SortBy) {
    case SORT_DATE: if (a->Mtime.QuadPart != b->Mtime.QuadPart) return a->Mtime.QuadPart > b->Mtime.QuadPart ? -1 : 1; break;
    case SORT_SIZE: if (a->Size != b->Size) return a->Size > b->Size ? -1 : 1; break;
    case SORT_TYPE: { int c = _wcsicmp(Ext(a->Name), Ext(b->Name)); if (c) return c; break; }
    default: break;
    }
    return _wcsicmp(a->Name, b->Name);
}

static VOID SortEntries(VOID)
{
    for (ULONG i = 1; i < Ex->Count; i++) {             /* insertion sort: lists are small */
        ENTRY tmp = Ex->Entries[i];
        LONG j = (LONG)i - 1;
        while (j >= 0 && CompareEntries(&Ex->Entries[j], &tmp) > 0) { Ex->Entries[j + 1] = Ex->Entries[j]; j--; }
        Ex->Entries[j + 1] = tmp;
    }
}

static VOID LoadVolumeInfo(VOID)
{
    Ex->CurVolumeInfo[0] = 0;
    if (!Ex->CurPath[0]) return;
    DRIVE *d = FindDrive(Ex->CurPath[0]);
    if (!d) return;
    CHAR f[32];
    ShFormatSize(f, sizeof(f), d->Free);
    if (d->Cd) _snprintf(Ex->CurVolumeInfo, sizeof(Ex->CurVolumeInfo), "%s  \xC2\xB7  read-only", d->Fs);
    else _snprintf(Ex->CurVolumeInfo, sizeof(Ex->CurVolumeInfo), "%s  \xC2\xB7  %s free", d->Fs, f);
}

static VOID LoadPreview(VOID)
{
    memset(Ex->Preview, 0, sizeof(Ex->Preview));
    if (Ex->Selected < 0 || (ULONG)Ex->Selected >= Ex->Count || !Ex->CurPath[0]) return;
    ENTRY *e = &Ex->Entries[Ex->Selected];
    if (IsDir(e) || !IsTextFile(e->Name)) return;
    WCHAR p[260];
    EntryPath((ULONG)Ex->Selected, p, ARRAYSIZE(p));
    HANDLE h;
    if (!NT_SUCCESS(ZwOpenFile(&h, p, FILE_NON_DIRECTORY_FILE))) return;
    CHAR buf[400];
    ULONG got = 0;
    LARGE_INTEGER zero = { .QuadPart = 0 };
    ZwReadFile(h, buf, sizeof(buf) - 1, &zero, &got);
    ZwClose(h);
    buf[got] = 0;
    ULONG line = 0, col = 0;
    for (ULONG i = 0; i < got && line < 3; i++) {
        CHAR c = buf[i];
        if (c == '\r') continue;
        if (c == '\n') { line++; col = 0; continue; }
        if ((UCHAR)c < 32 || (UCHAR)c > 126) c = c == '\t' ? ' ' : '?';
        if (col < sizeof(Ex->Preview[0]) - 1) Ex->Preview[line][col++] = c;
    }
}

/* the window's title: the folder's name, like Windows */
static VOID UpdateTitle(VOID)
{
    if (!Ex->CurPath[0]) strcpy(Ex->TitleBuf, "Computer");
    else {
        int uf = UserFolderOf(Ex->CurPath);
        DRIVE *d = FindDrive(Ex->CurPath[0]);
        if (uf >= 0) strcpy(Ex->TitleBuf, UserFolderTitles[uf]);
        else if (!Ex->CurPath[3] && d) DriveName(d, Ex->TitleBuf, sizeof(Ex->TitleBuf));
        else { PCWSTR leaf = ShLeafName(Ex->CurPath); ShUtf16ToUtf8(Ex->TitleBuf, sizeof(Ex->TitleBuf), leaf, (ULONG)wcslen(leaf)); }
    }
    Ex->W->Title = Ex->TitleBuf;
}

static BOOLEAN IsZipEntry(ENTRY *e) { return !IsDir(e) && !_wcsicmp(Ext(e->Name), L"zip"); }

/* a compressed folder's items: what's directly inside ZipInner (folders the archive only implies too) */
static VOID LoadZipItems(VOID)
{
    PAPX_ZIP z;
    NTSTATUS st = ZipOpen(Ex->ZipFile, &z);
    if (!NT_SUCCESS(st)) {
        CHAR m[400], why[96], p[260];
        if (st == STATUS_FILE_CORRUPT_ERROR) strcpy(why, "The compressed (zipped) folder is invalid or damaged.");
        else ShStatusText(st, why, sizeof(why));
        ShUtf16ToUtf8(p, sizeof(p), Ex->ZipFile, (ULONG)wcslen(Ex->ZipFile));
        _snprintf(m, sizeof(m), "Windows-style compressed folders can be opened, but this one couldn't:\n\n%s\n\n%s", p, why);
        Ex->InZip = FALSE;
        Ex->CurPath[0] = 0;
        ShErrorBox(Ex->W, "Compressed (zipped) Folders", m);
        return;
    }
    SIZE_T pl = strlen(Ex->ZipInner);
    for (ULONG i = 0; i < z->Count && Ex->Count < MAX_ENTRIES; i++) {
        APX_ZIP_ENTRY *ze = &z->Entries[i];
        if (pl && _strnicmp(ze->Name, Ex->ZipInner, pl)) continue;
        PCSTR rest = ze->Name + pl;
        if (!*rest) continue;
        PCSTR slash = strchr(rest, '/');
        BOOLEAN dir = slash != NULL;
        SIZE_T nl = dir ? (SIZE_T)(slash - rest) : strlen(rest);
        if (!nl) continue;
        WCHAR name[128];
        CHAR n8[192];
        nl = MIN(nl, sizeof(n8) - 1);
        memcpy(n8, rest, nl);
        n8[nl] = 0;
        ShUtf8ToUtf16(name, ARRAYSIZE(name), n8, (ULONG)nl);
        ENTRY *e = NULL;
        for (ULONG k = 0; k < Ex->Count; k++) if (!_wcsicmp(Ex->Entries[k].Name, name) && IsDir(&Ex->Entries[k]) == dir) { e = &Ex->Entries[k]; break; }
        if (!e) {
            e = &Ex->Entries[Ex->Count++];
            memset(e, 0, sizeof(*e));
            wcscpy(e->Name, name);
            strncpy(e->Utf8, n8, sizeof(e->Utf8) - 1);
            e->Attr = dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_ARCHIVE;
            e->UserFolder = -1;
            e->Mtime = ze->Mtime;
        }
        if (dir) { if (slash[1] == 0) e->Mtime = ze->Mtime; }
        else e->Size = ze->Size;
    }
    ZipClose(z);
    SortEntries();
}

static VOID Reload(VOID)
{
    /* keep what was selected */
    static WCHAR keepNames[64][128];
    ULONG keep = 0;
    WCHAR focus[128] = L"";
    for (ULONG i = 0; i < Ex->Count && keep < 64; i++) if (Ex->Entries[i].Sel) wcscpy(keepNames[keep++], Ex->Entries[i].Name);
    if (Ex->Selected >= 0 && (ULONG)Ex->Selected < Ex->Count) wcscpy(focus, Ex->Entries[Ex->Selected].Name);
    Ex->Count = 0;
    Ex->Renaming = FALSE;
    ULONGLONG t0 = KeQueryTickCount();
    LoadDrives();
    ULONGLONG t1 = KeQueryTickCount();
    LoadUserFolders();
    ULONGLONG t2 = KeQueryTickCount();
    if (t2 - t0 > 50) DbgPrint("Explorer: drives %u ms, user folders %u ms\n", (ULONG)(t1 - t0), (ULONG)(t2 - t1));
    Ex->InZip = Ex->CurPath[0] && ShSplitZipPath(Ex->CurPath, Ex->ZipFile, ARRAYSIZE(Ex->ZipFile), Ex->ZipInner, sizeof(Ex->ZipInner));
    if (Ex->InZip) LoadZipItems();
    else if (Ex->CurPath[0]) {
        HANDLE h;
        NTSTATUS st = ZwOpenFile(&h, Ex->CurPath, FILE_DIRECTORY_FILE);
        if (!NT_SUCCESS(st)) {
            CHAR m[400], why[96], p[260];
            ShStatusText(st, why, sizeof(why));
            ShUtf16ToUtf8(p, sizeof(p), Ex->CurPath, (ULONG)wcslen(Ex->CurPath));
            _snprintf(m, sizeof(m), "%s is not accessible.\n\n%s", p, why);
            Ex->CurPath[0] = 0;
            ShErrorBox(Ex->W, "Location is not available", m);
        } else {
            PUCHAR buf = ExAllocatePoolWithTag(NonPagedPool, 8192, 'rpxE');
            BOOLEAN restart = TRUE;
            ULONG got;
            while (buf && Ex->Count < MAX_ENTRIES &&
                   NT_SUCCESS(ZwQueryDirectoryFile(h, buf, 8192, FALSE, restart, &got))) {
                restart = FALSE;
                PFILE_DIRECTORY_INFORMATION d = (PFILE_DIRECTORY_INFORMATION)buf;
                for (;;) {
                    if (Ex->Count >= MAX_ENTRIES) break;
                    ENTRY *e = &Ex->Entries[Ex->Count++];
                    memset(e, 0, sizeof(*e));
                    ULONG n = MIN(d->FileNameLength / 2, (ULONG)ARRAYSIZE(e->Name) - 1);
                    memcpy(e->Name, d->FileName, n * 2);
                    e->Name[n] = 0;
                    e->Attr = d->FileAttributes;
                    e->Shortcut = !IsDir(e) && ShIsShortcutName(e->Name);
                    ShUtf16ToUtf8(e->Utf8, sizeof(e->Utf8), e->Name, e->Shortcut ? n - 4 : n);
                    e->Size = d->EndOfFile.QuadPart;
                    e->Mtime = d->LastWriteTime;
                    e->UserFolder = -1;
                    if (IsDir(e)) { WCHAR full[260]; JoinPath(full, ARRAYSIZE(full), Ex->CurPath, e->Name); e->UserFolder = (CHAR)UserFolderOf(full); }
                    if (!d->NextEntryOffset) break;
                    d = (PFILE_DIRECTORY_INFORMATION)((PUCHAR)d + d->NextEntryOffset);
                }
            }
            if (buf) ExFreePool(buf);
            ZwClose(h);
            SortEntries();
        }
    }
    Ex->Selected = -1;
    for (ULONG i = 0; i < Ex->Count; i++) {
        if (!wcscmp(Ex->Entries[i].Name, focus)) Ex->Selected = (LONG)i;
        for (ULONG k = 0; k < keep; k++) if (!wcscmp(Ex->Entries[i].Name, keepNames[k])) { Ex->Entries[i].Sel = TRUE; break; }
    }
    if (Ex->Anchor >= (LONG)Ex->Count) Ex->Anchor = -1;
    LoadVolumeInfo();
    LoadPreview();
    UpdateTitle();
    ShInvalidateWindow(Ex->W);
}

static ULONG SelCount(VOID) { ULONG n = 0; for (ULONG i = 0; i < Ex->Count; i++) if (Ex->Entries[i].Sel) n++; return n; }
static VOID SelectNone(VOID) { for (ULONG i = 0; i < Ex->Count; i++) Ex->Entries[i].Sel = FALSE; }
static VOID SelectOnly(LONG i)
{
    SelectNone();
    if (i >= 0 && (ULONG)i < Ex->Count) Ex->Entries[i].Sel = TRUE;
    Ex->Selected = Ex->Anchor = i;
    LoadPreview();
}
static ULONG SelPaths(WCHAR (*Buf)[260], PCWSTR *Ptrs, ULONG Max)
{
    ULONG n = 0;
    for (ULONG i = 0; i < Ex->Count && n < Max; i++)
        if (Ex->Entries[i].Sel) { EntryPath(i, Buf[n], 260); Ptrs[n] = Buf[n]; n++; }
    return n;
}

/* the selection, as names inside the archive ("sub/file.txt", "sub/folder/") */
static ULONG ZipSelNames(CHAR (*Buf)[260], PCSTR *Ptrs, ULONG Max)
{
    ULONG n = 0;
    for (ULONG i = 0; i < Ex->Count && n < Max; i++) {
        if (!Ex->Entries[i].Sel) continue;
        _snprintf(Buf[n], 260, "%s%s%s", Ex->ZipInner, Ex->Entries[i].Utf8, IsDir(&Ex->Entries[i]) ? "/" : "");
        Ptrs[n] = Buf[n];
        n++;
    }
    return n;
}

static VOID Navigate(PCWSTR Path, BOOLEAN Remember);
static EXPLORER *NewExplorer(VOID);
static VOID OpenExplorer(EXPLORER *e, PCWSTR Path);

static VOID GateElevated(PVOID Ctx, BOOLEAN Allowed)
{
    Ex = Ctx;                               /* the window that asked */
    if (!Allowed) return;
    ShProfilesUnlocked = TRUE;
    Navigate(Ex->GatePath, Ex->GateRemember);
}

static VOID GateAnswer(PVOID Ctx, int Button)
{
    if (Button == 0) ShElevate("Computer", ShIcons.Pc, GateElevated, Ctx);
}

static VOID Navigate(PCWSTR Path, BOOLEAN Remember)
{
    /* C:\Garbage is shown by the Garbage Bin window, like Windows' $Recycle.Bin */
    if (ShIsInGarbage(Path)) { ShOpenWindow(&GarbageWindow); return; }
    if (Path[0] && Path[1] == ':' && (!Path[2] || (Path[2] == '\\' && !Path[3]))) {
        DRIVE *dr = FindDrive(Path[0]);
        HANDLE h;
        if (dr && dr->Kind != DRIVE_KIND_FIXED && !NT_SUCCESS(ZwOpenFile(&h, Path, FILE_DIRECTORY_FILE))) {
            CHAR m[160];
            _snprintf(m, sizeof(m), dr->Kind == DRIVE_KIND_CDROM ? "Please insert a disc into drive %c:." : "Please insert a disk into drive %c:.", (CHAR)dr->Letter);
            ShErrorBox(Ex->W, "Insert Disk", m);
            LoadDrives();
            ShInvalidateWindow(Ex->W);
            return;
        } else if (dr && dr->Kind != DRIVE_KIND_FIXED) ZwClose(h);
    }
    /* someone else's folder: "You don't currently have permission", like Windows */
    if (ShPathPrivate(Path) && !ShProfilesUnlocked && !ShElevated(Ex->W)) {
        wcsncpy(Ex->GatePath, Path, 259);
        Ex->GateRemember = Remember;
        static PCSTR const b[] = { "Continue", "Cancel" };
        static CHAR title[96];
        PCWSTR leaf = ShLeafName(Path);
        ShUtf16ToUtf8(title, sizeof(title), leaf, (ULONG)wcslen(leaf));
        ShMessageBox(Ex->W, title, "You don't currently have permission to access this folder.\n\n"
                     "Click Continue to get access with an administrator's permission.", MB_ICON_WARNING, b, 2, 0, 1, GateAnswer, Ex);
        return;
    }
    if (Remember) {
        if (Ex->HistoryCount == ARRAYSIZE(Ex->History)) {
            memmove(Ex->History[0], Ex->History[1], sizeof(Ex->History[0]) * (ARRAYSIZE(Ex->History) - 1));
            Ex->HistoryCount--;
        }
        memcpy(Ex->History[Ex->HistoryCount++], Ex->CurPath, sizeof(Ex->CurPath));
    }
    SIZE_T n = MIN(wcslen(Path), (SIZE_T)ARRAYSIZE(Ex->CurPath) - 1);
    memmove(Ex->CurPath, Path, n * 2);
    Ex->CurPath[n] = 0;
    if (Remember) ShPlaySound(SND_NAVIGATE);
    Ex->Count = 0;                              /* nothing carries over from the last folder */
    Ex->Selected = Ex->Anchor = -1;
    Ex->CompSel = -1;
    Ex->Scroll = 0;
    Ex->Status[0] = 0;
    Reload();
}

static VOID GoUp(VOID)
{
    if (!Ex->CurPath[0]) return;
    WCHAR p[260];
    memcpy(p, Ex->CurPath, sizeof(p));
    SIZE_T n = wcslen(p);
    if (n <= 3) { Navigate(L"", TRUE); return; }        /* "C:\" -> Computer */
    while (n && p[n - 1] != '\\') n--;
    if (n == 3) p[3] = 0;                             /* keep "C:\" */
    else p[n - 1] = 0;
    Navigate(p, TRUE);
}

static VOID GoBack(VOID)
{
    if (!Ex->HistoryCount) return;
    WCHAR p[260];
    memcpy(p, Ex->History[--Ex->HistoryCount], sizeof(p));
    Navigate(p, FALSE);
}

/* ------------------------------------------------------------ actions */
static VOID SelectByName(PCWSTR Name)
{
    for (ULONG i = 0; i < Ex->Count; i++)
        if (!_wcsicmp(Ex->Entries[i].Name, Name)) { SelectOnly((LONG)i); break; }
}

static VOID BeginRename(VOID)
{
    if (Ex->Selected < 0 || !Ex->CurPath[0] || Ex->InZip) return;
    ENTRY *e = &Ex->Entries[Ex->Selected];
    SelectOnly(Ex->Selected);
    RtlUnicodeToAnsi(Ex->RenameBuf, sizeof(Ex->RenameBuf), e->Name, (ULONG)wcslen(e->Name));
    Ex->RenameLen = (ULONG)strlen(Ex->RenameBuf);
    /* "Report.txt": "Report" is selected, so typing replaces it and keeps ".txt" */
    Ex->RenameSel = Ex->RenameLen;
    if (!IsDir(e)) { PCHAR dot = strrchr(Ex->RenameBuf, '.'); if (dot && dot != Ex->RenameBuf) Ex->RenameSel = (ULONG)(dot - Ex->RenameBuf); }
    Ex->RenameCaret = Ex->RenameLen;
    Ex->Renaming = TRUE;
    ShInvalidateWindow(Ex->W);
}

static VOID CommitRename(VOID)
{
    Ex->Renaming = FALSE;
    if (Ex->Selected < 0 || !Ex->RenameLen) { ShInvalidateWindow(Ex->W); return; }
    WCHAR newName[128], old[260];
    RtlAnsiToUnicode(newName, ARRAYSIZE(newName), Ex->RenameBuf);
    if (!wcscmp(newName, Ex->Entries[Ex->Selected].Name)) { ShInvalidateWindow(Ex->W); return; }
    EntryPath((ULONG)Ex->Selected, old, ARRAYSIZE(old));
    NTSTATUS st = ShRenameItem(old, newName);
    if (st == STATUS_PENDING) { ShInvalidateWindow(Ex->W); return; }
    if (!NT_SUCCESS(st)) {
        CHAR m[300], why[96];
        ShStatusText(st, why, sizeof(why));
        _snprintf(m, sizeof(m), "Couldn't rename \"%s\" to \"%s\".\n\n%s", Ex->Entries[Ex->Selected].Utf8, Ex->RenameBuf, why);
        ShInvalidateWindow(Ex->W);
        ShErrorBox(Ex->W, "Rename", m);
        return;
    }
    Reload();
    SelectByName(newName);
    ShFilesChanged();
}

static VOID CreateItem(BOOLEAN Folder)
{
    if (!Ex->CurPath[0] || Ex->InZip) return;
    WCHAR name[64];
    if (!ShCreateNewItem(Ex->CurPath, Folder, name, ARRAYSIZE(name))) return;
    Reload();
    SelectByName(name);
    BeginRename();
}

static BOOLEAN ShiftHeld;                    /* Shift+Delete: skip the Garbage Bin */
static CHAR ZipDelNames[FO_MAX_ITEMS][260];
static PCSTR ZipDelPtrs[FO_MAX_ITEMS];
static ULONG ZipDelCount;
static WCHAR ZipDelFile[260];
static VOID ZipDeleteAnswer(PVOID Ctx, int Button)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (Button == 0) ZipJobDelete(ZipDelFile, ZipDelPtrs, ZipDelCount, NULL, NULL);
}

static VOID DeleteSelected(VOID)
{
    if (Ex->InZip) {
        ZipDelCount = ZipSelNames(ZipDelNames, ZipDelPtrs, FO_MAX_ITEMS);
        if (!ZipDelCount) return;
        wcscpy(ZipDelFile, Ex->ZipFile);
        static CHAR m[300];
        if (ZipDelCount == 1) _snprintf(m, sizeof(m), "Are you sure you want to permanently delete \"%s\" from this compressed folder?", Ex->Entries[Ex->Selected >= 0 ? Ex->Selected : 0].Utf8);
        else _snprintf(m, sizeof(m), "Are you sure you want to permanently delete these %u items from this compressed folder?", ZipDelCount);
        static PCSTR const yn[] = { "Yes", "No" };
        ShMessageBox(Ex->W, "Delete Multiple Items", m, MB_ICON_WARNING, yn, 2, 0, 1, ZipDeleteAnswer, NULL);
        return;
    }
    static WCHAR buf[FO_MAX_ITEMS][260];
    PCWSTR p[FO_MAX_ITEMS];
    ULONG n = SelPaths(buf, p, FO_MAX_ITEMS);
    if (n) ShConfirmDeleteEx(Ex->W, p, n, ShiftHeld);
}

static BOOLEAN OnCd(VOID)
{
    DRIVE *d = Ex->CurPath[0] ? FindDrive(Ex->CurPath[0]) : NULL;
    return d && d->Cd;
}

/* Copy in a compressed folder: the items are unpacked to a temporary folder, and those go on the clipboard */
static WCHAR ZipCopyDir[260];
static CHAR ZipCopyTop[FO_MAX_ITEMS][192];
static ULONG ZipCopyCount;
static VOID ZipCopyDone(PVOID Ctx, NTSTATUS St)
{
    EXPLORER *e = Ctx;
    if (!NT_SUCCESS(St)) return;
    static WCHAR paths[FO_MAX_ITEMS][260];
    PCWSTR p[FO_MAX_ITEMS];
    for (ULONG i = 0; i < ZipCopyCount; i++) {
        WCHAR leaf[192];
        ShUtf8ToUtf16(leaf, ARRAYSIZE(leaf), ZipCopyTop[i], (ULONG)strlen(ZipCopyTop[i]));
        ShJoinPath(paths[i], 260, ZipCopyDir, leaf);
        p[i] = paths[i];
    }
    ShFileClipboardSet(p, ZipCopyCount, FALSE);
    EXPLORER *keep = Ex;
    Ex = e;
    CHAR m[120];
    _snprintf(m, sizeof(m), "%u item%s ready to paste. Open a folder and choose Paste.", ZipCopyCount, ZipCopyCount == 1 ? " is" : "s are");
    SetStatus(m);
    ShInvalidateWindow(e->W);
    Ex = keep;
}

static VOID ClipSelected(BOOLEAN Cut)
{
    if (Ex->InZip) {
        if (Cut) { ShErrorBox(Ex->W, "ApexOS", "Items in a compressed folder can't be cut. Use Copy, or Extract All."); return; }
        static CHAR names[FO_MAX_ITEMS][260];
        PCSTR p[FO_MAX_ITEMS];
        ULONG n = ZipSelNames(names, p, FO_MAX_ITEMS);
        if (!n) return;
        static ULONG serial;
        WCHAR sub[32];
        _snwprintf(sub, ARRAYSIZE(sub), L"Copy%u", ++serial % 64);
        if (!ShZipTempFolder(sub, ZipCopyDir, ARRAYSIZE(ZipCopyDir))) return;
        ZipCopyCount = 0;
        for (ULONG i = 0; i < Ex->Count && ZipCopyCount < FO_MAX_ITEMS; i++)
            if (Ex->Entries[i].Sel) strncpy(ZipCopyTop[ZipCopyCount++], Ex->Entries[i].Utf8, 191);
        ZipJobExtract(Ex->ZipFile, p, n, ZipCopyDir, Ex->ZipInner, TRUE, ZipCopyDone, Ex);
        return;
    }
    static WCHAR buf[FO_MAX_ITEMS][260];
    PCWSTR p[FO_MAX_ITEMS];
    ULONG n = SelPaths(buf, p, FO_MAX_ITEMS);
    if (!n) return;
    if (Cut && OnCd()) {
        ShErrorBox(Ex->W, "ApexOS", "Items on a CD can't be moved, because the disc is read-only. Use Copy instead.");
        return;
    }
    ShFileClipboardSet(p, n, Cut);
    CHAR m[200];
    if (n == 1) _snprintf(m, sizeof(m), "\"%s\" is ready to %s. Open a folder and choose Paste.", Ex->Entries[Ex->Selected >= 0 ? Ex->Selected : 0].Utf8, Cut ? "move" : "copy");
    else _snprintf(m, sizeof(m), "%u items are ready to %s. Open a folder and choose Paste.", n, Cut ? "move" : "copy");
    SetStatus(m);
}

static VOID Paste(VOID)
{
    if (!Ex->CurPath[0] || !ShFileClipboardHas()) return;
    ShPasteFiles(Ex->CurPath);
}

/* "Extract..." on items in a compressed folder: to a folder the user picks */
static CHAR ZipXNames[FO_MAX_ITEMS][260];
static PCSTR ZipXPtrs[FO_MAX_ITEMS];
static ULONG ZipXCount;
static WCHAR ZipXFile[260], ZipXDest[260];
static CHAR ZipXStrip[260];
static VOID ZipXShow(PVOID Ctx, NTSTATUS St) { UNREFERENCED_PARAMETER(Ctx); if (NT_SUCCESS(St)) ExplorerOpenFolder(ZipXDest); }
static VOID ZipXAnswer(PVOID Ctx, PCWSTR Path)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (!Path) return;
    wcsncpy(ZipXDest, Path, 259);
    ZipJobExtract(ZipXFile, ZipXPtrs, ZipXCount, ZipXDest, ZipXStrip, TRUE, ZipXShow, NULL);
}
static VOID ZipExtractSelected(PSHWINDOW w)
{
    ZipXCount = ZipSelNames(ZipXNames, ZipXPtrs, FO_MAX_ITEMS);
    if (!ZipXCount) return;
    wcscpy(ZipXFile, Ex->ZipFile);
    strcpy(ZipXStrip, Ex->ZipInner);
    WCHAR d[260];
    wcsncpy(d, Ex->ZipFile, 259);
    d[259] = 0;
    SIZE_T n = wcslen(d);
    while (n && d[n - 1] != '\\') n--;
    if (n > 3) d[n - 1] = 0; else d[n] = 0;
    ShFolderDialog(w, "Extract to", d, "The items go into this folder", ZipXAnswer, NULL);
}

static VOID OpenEntry(LONG i)
{
    if (i < 0 || (ULONG)i >= Ex->Count) return;
    WCHAR p[260];
    EntryPath((ULONG)i, p, ARRAYSIZE(p));
    if (IsDir(&Ex->Entries[i]) || IsZipEntry(&Ex->Entries[i])) Navigate(p, TRUE);     /* a .zip opens as a folder */
    else ShOpenPath(Ex->W, p);
}

static VOID OpenSelected(VOID) { OpenEntry(Ex->Selected); }

static VOID OpenUserFolder(int i)
{
    if (i < 0 || i >= UF_COUNT) return;
    if (!UserPaths[i][0]) { ShErrorBox(Ex->W, "Computer", "Your folders are on drive C:, and this computer doesn't have one yet."); return; }
    Navigate(UserPaths[i], TRUE);
}

static VOID InitDiskThread(PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    InitResult = IoInitializeDisk(InitDisk, NULL);
    InitRunning = FALSE;
    InitFinished = TRUE;
}

/* ------------------------------------------------------------ layout */
static RECT CmdRect(RECT c) { return MakeRect(c.left, c.top, c.right - c.left, CMD_H); }
static RECT NavRect(RECT c) { return (RECT){ c.left, c.top + CMD_H, c.left + NAV_W, c.bottom - DETAILS_H - STATUS_H }; }
static RECT ContentRect(RECT c) { return (RECT){ c.left + NAV_W + 1, c.top + CMD_H, c.right, c.bottom - DETAILS_H - STATUS_H }; }
static RECT DetailsRect(RECT c) { return (RECT){ c.left, c.bottom - DETAILS_H - STATUS_H, c.right, c.bottom - STATUS_H }; }
static RECT StatusRect(RECT c) { return (RECT){ c.left, c.bottom - STATUS_H, c.right, c.bottom }; }

static RECT CmdButton(RECT c, int Id)
{
    switch (Id) {
    case EL_EXTRACTALL: return MakeRect(c.right - 350, c.top + 5, 158, 26);
    case EL_BACK: return MakeRect(c.left + 8, c.top + 5, 28, 26);
    case EL_UP: return MakeRect(c.left + 38, c.top + 5, 28, 26);
    case EL_NEWFOLDER: return MakeRect(c.right - 350, c.top + 5, 86, 26);
    case EL_NEWFILE: return MakeRect(c.right - 262, c.top + 5, 70, 26);
    case EL_RENAME: return MakeRect(c.right - 190, c.top + 5, 62, 26);
    case EL_DELETE: return MakeRect(c.right - 126, c.top + 5, 58, 26);
    default: return MakeRect(c.right - 66, c.top + 5, 58, 26);      /* EL_VIEW */
    }
}

static RECT AddressRect(RECT c) { return (RECT){ c.left + 72, c.top + 6, c.right - 358, c.top + 30 }; }

/* the navigation pane: the user's folders under "Quick access", then Computer and its drives */
static ULONG NavCount(VOID) { return (UserOk ? UF_COUNT : 0) + 1 + DriveCount; }
static int NavUserFolder(ULONG i) { return UserOk && i < UF_COUNT ? (int)i : -1; }
static BOOLEAN NavIsComputer(ULONG i) { return i == (UserOk ? UF_COUNT : 0u); }
static LONG NavDrive(ULONG i) { ULONG base = (UserOk ? UF_COUNT : 0) + 1; return i >= base ? (LONG)(i - base) : -1; }
static RECT NavItemRect(RECT c, ULONG i)
{
    RECT n = NavRect(c);
    LONG y = n.top + 6;
    if (UserOk) {
        y += 22;                                    /* "Quick access" */
        if (i >= UF_COUNT) y += 8;
    }
    return MakeRect(n.left + 6, y + (LONG)i * 25, NAV_W - 12, 24);
}

/* Computer: the user's folders, then the drives */
static RECT UFolderTileRect(RECT c, ULONG i)
{
    RECT ct = ContentRect(c);
    LONG w = (ct.right - ct.left - 24) / 3;
    return MakeRect(ct.left + 12 + (LONG)(i % 3) * w, ct.top + 34 + (LONG)(i / 3) * 58, w - 8, 54);
}
static LONG DrivesTop(RECT c) { RECT ct = ContentRect(c); return UserOk ? ct.top + 34 + 2 * 58 + 34 : ct.top + 34; }
static RECT TileRect(RECT c, ULONG i)
{
    RECT ct = ContentRect(c);
    LONG w = (ct.right - ct.left - 36) / 2;
    return MakeRect(ct.left + 12 + (LONG)(i % 2) * (w + 12), DrivesTop(c) + (LONG)(i / 2) * 72, w, 64);
}
static RECT BlankTileRect(RECT c, ULONG i)
{
    RECT ct = ContentRect(c);
    ULONG rows = (DriveCount + 1) / 2;
    return MakeRect(ct.left + 12, DrivesTop(c) + (LONG)rows * 72 + 30 + (LONG)i * 80, ct.right - ct.left - 24, 70);
}
static RECT InitButtonRect(RECT c, ULONG i)
{
    RECT t = BlankTileRect(c, i);
    return MakeRect(t.right - 172, t.top + 21, 160, 28);
}

/* a folder's items: a grid of icons, or rows of details */
static LONG GridCols(RECT c) { RECT ct = ContentRect(c); return MAX(1, (ct.right - ct.left - 16) / CELL_W); }
static LONG ListTop(RECT c) { RECT ct = ContentRect(c); return ct.top + (Ex->View == VIEW_DETAILS ? HDR_H : 6); }
static LONG RowPitch(VOID) { return Ex->View == VIEW_DETAILS ? ROW_H : CELL_H; }
static LONG VisibleRows(RECT c) { RECT ct = ContentRect(c); return MAX(1, (ct.bottom - ListTop(c)) / RowPitch()); }
static LONG TotalRows(RECT c) { return Ex->View == VIEW_DETAILS ? (LONG)Ex->Count : ((LONG)Ex->Count + GridCols(c) - 1) / GridCols(c); }
static RECT ItemRect(RECT c, LONG i)
{
    RECT ct = ContentRect(c);
    if (Ex->View == VIEW_DETAILS) return MakeRect(ct.left, ListTop(c) + (i - Ex->Scroll) * ROW_H, ct.right - ct.left - 8, ROW_H);
    LONG cols = GridCols(c);
    return MakeRect(ct.left + 8 + (i % cols) * CELL_W, ListTop(c) + (i / cols - Ex->Scroll) * CELL_H, CELL_W - 4, CELL_H - 4);
}

/* ------------------------------------------------------------ painting */
/* the name being typed: the selected part highlighted, the caret, scrolled so the caret shows */
static VOID DrawRenameText(PSURFACE s, LONG x, LONG y, LONG Width)
{
    LONG tw = FontMeasure(Apxw.FontUi, Ex->RenameBuf);
    LONG cx = FontMeasureN(Apxw.FontUi, Ex->RenameBuf, Ex->RenameSel ? Ex->RenameSel : Ex->RenameCaret);
    LONG off = tw <= Width || Ex->RenameSel ? 0 : MAX(0, MIN(cx - Width + 4, tw - Width));
    RECT clip = s->Clip, cl;
    IntersectRect(&cl, &clip, &(RECT){ x - 2, y - 15, x + Width + 2, y + 5 });
    GdiSetClip(s, &cl);
    if (Ex->RenameSel) {
        GdiFillRect(s, MakeRect(x - off, y - 13, cx, 17), ShColors.Accent);
        FontDrawN(s, Apxw.FontUi, x - off, y, Ex->RenameBuf, Ex->RenameSel, RGB(255, 255, 255));
        FontDraw(s, Apxw.FontUi, x - off + cx, y, Ex->RenameBuf + Ex->RenameSel, RGB(0, 0, 0));
    } else {
        FontDraw(s, Apxw.FontUi, x - off, y, Ex->RenameBuf, RGB(0, 0, 0));
        GdiFillRect(s, MakeRect(x - off + cx, y - 12, 1, 15), RGB(0, 0, 0));
    }
    GdiSetClip(s, &clip);
}

static VOID PaintCmdBar(PSHWINDOW w, PSURFACE s, RECT c)
{
    RECT cb = CmdRect(c);
    GdiGradientRect(s, cb, RGB(247, 251, 255), RGB(220, 232, 246));
    GdiFillRect(s, MakeRect(cb.left, cb.bottom - 1, cb.right - cb.left, 1), RGB(176, 198, 222));
    for (int id = EL_BACK; id <= EL_UP; id++) {
        RECT r = CmdButton(c, id);
        BOOLEAN enabled = id == EL_BACK ? Ex->HistoryCount > 0 : Ex->CurPath[0] != 0;
        ULONG acc = ShColors.Accent;
        ULONG top = enabled ? ShMix(acc, RGB(255, 255, 255), w->Hot == id ? 120 : 60) : RGB(190, 200, 212);
        ULONG bot = enabled ? ShMix(acc, RGB(0, 0, 0), w->Hot == id ? 20 : 50) : RGB(160, 170, 182);
        GdiRoundRect(s, r, 13, top, bot);
        GdiRoundRect(s, MakeRect(r.left + 3, r.top + 2, r.right - r.left - 6, 10), 5, ARGB(140, 255, 255, 255), ARGB(20, 255, 255, 255));
        GdiRoundFrame(s, r, 13, ARGB(160, 10, 40, 90));
        PCSTR g = id == EL_BACK ? "\xE2\x86\x90" : "\xE2\x86\x91";
        LONG gw = FontMeasure(Apxw.FontUiBold, g);
        FontDraw(s, Apxw.FontUiBold, r.left + (r.right - r.left - gw) / 2, r.top + 18, g, RGB(255, 255, 255));
    }
    /* the address bar: Computer > C: > Users > ...; the user's folders by their names */
    RECT a = AddressRect(c);
    GdiRoundRect(s, a, 3, RGB(255, 255, 255), RGB(255, 255, 255));
    GdiRoundFrame(s, a, 3, RGB(150, 172, 200));
    int uf = Ex->CurPath[0] ? UserFolderOf(Ex->CurPath) : -1;
    PAPXIMAGE ic = uf >= 0 ? ShUserFolderIcon((ULONG)uf, FALSE) : Ex->CurPath[0] ? (FindDrive(Ex->CurPath[0]) ? DriveIcon(FindDrive(Ex->CurPath[0]), FALSE) : ShIcons.Hdd16) : ShIcons.Pc16;
    GdiDrawImage(s, ic, a.left + 5, a.top + 4, 255);
    CHAR b[300], seg[200];
    strcpy(b, uf >= 0 ? "" : "Computer");
    if (uf >= 0) strcpy(b, UserFolderTitles[uf]);
    else if (Ex->CurPath[0]) {
        ShUtf16ToUtf8(seg, sizeof(seg), Ex->CurPath, (ULONG)wcslen(Ex->CurPath));
        CHAR *p = seg;
        while (*p) {
            CHAR *q = p;
            while (*q && *q != '\\') q++;
            CHAR save = *q;
            *q = 0;
            if (*p && strlen(b) + strlen(p) + 8 < sizeof(b)) { strcat(b, "  \xE2\x80\xBA  "); strcat(b, p); }
            if (!save) break;
            p = q + 1;
        }
    }
    RECT clip = s->Clip, ac;
    IntersectRect(&ac, &clip, &(RECT){ a.left + 24, a.top, a.right - 4, a.bottom });
    GdiSetClip(s, &ac);
    LONG tw = FontMeasure(Apxw.FontUi, b);
    LONG avail = a.right - a.left - 30;
    FontDraw(s, Apxw.FontUi, tw > avail ? a.right - 6 - tw : a.left + 26, a.top + 17, b, RGB(20, 30, 44));
    GdiSetClip(s, &clip);

    BOOLEAN inFolder = Ex->CurPath[0] != 0, sel = inFolder && SelCount() > 0;
    if (Ex->InZip) ShDrawFlatButton(s, CmdButton(c, EL_EXTRACTALL), "Extract all files", w->Hot == EL_EXTRACTALL, w->Pressed == EL_EXTRACTALL, TRUE);
    else {
        ShDrawFlatButton(s, CmdButton(c, EL_NEWFOLDER), "New folder", w->Hot == EL_NEWFOLDER, w->Pressed == EL_NEWFOLDER, inFolder);
        ShDrawFlatButton(s, CmdButton(c, EL_NEWFILE), "New file", w->Hot == EL_NEWFILE, w->Pressed == EL_NEWFILE, inFolder);
    }
    ShDrawFlatButton(s, CmdButton(c, EL_RENAME), "Rename", w->Hot == EL_RENAME, w->Pressed == EL_RENAME, sel && SelCount() == 1 && !Ex->InZip);
    ShDrawFlatButton(s, CmdButton(c, EL_DELETE), "Delete", w->Hot == EL_DELETE, w->Pressed == EL_DELETE, sel);
    ShDrawFlatButton(s, CmdButton(c, EL_VIEW), Ex->View == VIEW_ICONS ? "Details" : "Icons", w->Hot == EL_VIEW, w->Pressed == EL_VIEW, inFolder);
}

static VOID PaintNav(PSHWINDOW w, PSURFACE s, RECT c)
{
    RECT n = NavRect(c);
    GdiGradientRect(s, n, RGB(241, 246, 251), RGB(232, 239, 247));
    GdiFillRect(s, MakeRect(n.right, n.top, 1, n.bottom - n.top), RGB(214, 224, 236));
    RECT clip = s->Clip, nc;
    IntersectRect(&nc, &clip, &n);
    GdiSetClip(s, &nc);
    if (UserOk) FontDraw(s, Apxw.FontSmall, n.left + 12, n.top + 20, "Quick access", RGB(90, 110, 140));
    int curUf = Ex->CurPath[0] ? UserFolderOf(Ex->CurPath) : -1;
    for (ULONG i = 0; i < NavCount(); i++) {
        RECT r = NavItemRect(c, i);
        if (r.top > n.bottom) break;
        int uf = NavUserFolder(i);
        LONG dv = NavDrive(i);
        BOOLEAN current = uf >= 0 ? curUf == uf : NavIsComputer(i) ? Ex->CurPath[0] == 0
                        : (curUf < 0 && Ex->CurPath[0] && dv >= 0 && RtlUpcaseUnicodeChar(Ex->CurPath[0]) == Drives[dv].Letter);
        BOOLEAN drop = Ex->DropHot == (int)(EL_NAV + i);
        ShDrawSelection(s, r, current || drop, w->Hot == (int)(EL_NAV + i));
        if (drop) GdiRoundFrame(s, r, 2, ShColors.Accent);
        CHAR t[64];
        PAPXIMAGE icon;
        LONG indent = 0;
        if (uf >= 0) { strcpy(t, UserFolderTitles[uf]); icon = ShUserFolderIcon((ULONG)uf, FALSE); indent = 6; }
        else if (NavIsComputer(i)) { strcpy(t, "Computer"); icon = ShIcons.Pc16; }
        else { DriveName(&Drives[dv], t, sizeof(t)); icon = DriveIcon(&Drives[dv], FALSE); indent = 10; }
        GdiDrawImage(s, icon, r.left + 6 + indent, r.top + 4, 255);
        FontDrawFit(s, NavIsComputer(i) ? Apxw.FontUiBold : Apxw.FontUi, r.left + 28 + indent, r.top + 17, t, RGB(24, 40, 64), r.right - r.left - 32 - indent);
    }
    GdiSetClip(s, &clip);
}

static VOID PaintCapacityBar(PSURFACE s, RECT r, ULONGLONG Used, ULONGLONG Total)
{
    GdiGradientRect(s, r, RGB(230, 230, 230), RGB(245, 245, 245));
    GdiFillRect(s, MakeRect(r.left, r.top, r.right - r.left, 1), RGB(188, 188, 188));
    LONG fill = Total ? (LONG)(Used * (ULONGLONG)(r.right - r.left - 2) / Total) : 0;
    BOOLEAN low = Total && Used * 10 > Total * 9;
    if (fill > 0)
        GdiGradientRect(s, MakeRect(r.left + 1, r.top + 1, fill, r.bottom - r.top - 2),
                        low ? RGB(255, 120, 110) : ShMix(ShColors.Accent, RGB(255, 255, 255), 90),
                        low ? RGB(200, 30, 20) : ShMix(ShColors.Accent, RGB(0, 0, 0), 30));
    GdiRoundFrame(s, r, 1, RGB(160, 170, 180));
}

static VOID SectionTitle(PSURFACE s, RECT ct, LONG y, PCSTR Text)
{
    FontDraw(s, Apxw.FontUiBold, ct.left + 14, y, Text, ShColors.Heading);
    LONG tw = FontMeasure(Apxw.FontUiBold, Text);
    GdiFillRect(s, MakeRect(ct.left + 24 + tw, y - 6, ct.right - ct.left - 40 - tw, 1), RGB(214, 224, 236));
}

static VOID PaintComputer(PSHWINDOW w, PSURFACE s, RECT c)
{
    RECT ct = ContentRect(c);
    CHAR b[160], t1[32], t2[32];
    if (UserOk) {
        SectionTitle(s, ct, ct.top + 22, "Folders (6)");
        for (ULONG i = 0; i < UF_COUNT; i++) {
            RECT r = UFolderTileRect(c, i);
            BOOLEAN drop = Ex->DropHot == (int)(EL_UFOLDER + i);
            ShDrawSelection(s, r, Ex->CompSel == (int)i || drop, w->Hot == (int)(EL_UFOLDER + i));
            if (drop) GdiRoundFrame(s, r, 2, ShColors.Accent);
            GdiDrawImage(s, ShUserFolderIcon(i, TRUE), r.left + 4, r.top + 3, 255);
            FontDrawFit(s, Apxw.FontUi, r.left + 58, r.top + 31, UserFolderTitles[i], RGB(20, 30, 44), r.right - r.left - 62);
        }
    }
    SectionTitle(s, ct, DrivesTop(c) - 12, "Devices and drives");
    if (!DriveCount && !BlankCount)
        FontDraw(s, Apxw.FontUi, ct.left + 14, DrivesTop(c) + 16,
                 KeHasBootOption("/NODISK") ? "Disk drivers are turned off by the boot menu option."
                                            : "No drives found.", RGB(110, 120, 132));
    for (ULONG i = 0; i < DriveCount; i++) {
        DRIVE *d = &Drives[i];
        RECT r = TileRect(c, i);
        BOOLEAN hot = w->Hot == (int)(EL_TILE + i), drop = Ex->DropHot == (int)(EL_TILE + i);
        ShDrawSelection(s, r, Ex->CompSel == (int)(100 + i) || drop, hot);
        if (drop) GdiRoundFrame(s, r, 2, ShColors.Accent);
        GdiDrawImage(s, DriveIcon(d, TRUE), r.left + 6, r.top + 8, 255);
        DriveName(d, b, sizeof(b));
        FontDrawFit(s, Apxw.FontUi, r.left + 62, r.top + 18, b, RGB(20, 30, 44), r.right - r.left - 68);
        if (d->Kind == DRIVE_KIND_FLOPPY && !d->Total) {
            FontDraw(s, Apxw.FontSmall, r.left + 62, r.top + 40, "Double-click to open", RGB(110, 120, 132));
        } else if (d->Empty) {
            FontDraw(s, Apxw.FontSmall, r.left + 62, r.top + 40, d->Kind == DRIVE_KIND_CDROM ? "No disc" : "No disk", RGB(110, 120, 132));
        } else if (d->Cd) {
            ShFormatSize(t1, sizeof(t1), d->Total);
            _snprintf(b, sizeof(b), "%s  \xC2\xB7  %s  \xC2\xB7  read-only", d->Fs, t1);
            FontDraw(s, Apxw.FontSmall, r.left + 62, r.top + 40, b, RGB(110, 120, 132));
        } else {
            PaintCapacityBar(s, MakeRect(r.left + 62, r.top + 26, r.right - r.left - 74, 12), d->Total - d->Free, d->Total);
            ShFormatSize(t1, sizeof(t1), d->Free);
            ShFormatSize(t2, sizeof(t2), d->Total);
            _snprintf(b, sizeof(b), "%s free of %s  \xC2\xB7  %s", t1, t2, d->Fs);
            FontDraw(s, Apxw.FontSmall, r.left + 62, r.top + 54, b, RGB(110, 120, 132));
        }
    }
    if (BlankCount) {
        RECT first = BlankTileRect(c, 0);
        FontDraw(s, Apxw.FontUiBold, ct.left + 14, first.top - 10, "Disks that need setting up", ShColors.Heading);
    }
    for (ULONG i = 0; i < BlankCount; i++) {
        RECT r = BlankTileRect(c, i);
        GdiRoundRect(s, r, 3, RGB(255, 251, 238), RGB(253, 244, 220));
        GdiRoundFrame(s, r, 3, RGB(230, 200, 130));
        GdiDrawImage(s, ShIcons.Hdd, r.left + 8, r.top + 10, 255);
        ShFormatSize(t1, sizeof(t1), Blank[i].SizeBytes);
        _snprintf(b, sizeof(b), "Disk %u  \xC2\xB7  %s  \xC2\xB7  %s", Blank[i].Number, Blank[i].Model, t1);
        FontDrawFit(s, Apxw.FontUiBold, r.left + 64, r.top + 24, b, RGB(70, 50, 10), r.right - r.left - 250);
        FontDrawFit(s, Apxw.FontSmall, r.left + 64, r.top + 44,
                    InitRunning && InitDisk == Blank[i].Number ? "Setting up... this takes a few seconds."
                    : "Empty. Set it up as drive C: (FAT32) to store folders and files.",
                    RGB(120, 96, 40), r.right - r.left - 250);
        if (!InitRunning)
            ShDrawButton(s, InitButtonRect(c, i), "Set up as C: (FAT32)", w->Hot == (int)(EL_INIT + i),
                         w->Pressed == (int)(EL_INIT + i));
    }
}

/* a label under an icon: two lines at most, the second cut with "..." */
static VOID IconLabel(PSURFACE s, RECT r, LONG y, PCSTR Text, ULONG Color)
{
    LONG maxw = r.right - r.left - 6;
    PCSTR p = Text;
    for (int line = 0; line < 2 && *p; line++) {
        CHAR l[96];
        ULONG n = 0, cut = 0;
        while (p[n] && n < sizeof(l) - 4) {
            l[n] = p[n];
            l[n + 1] = 0;
            if (FontMeasure(Apxw.FontUi, l) > maxw) break;
            if (p[n] == ' ' || p[n] == '-' || p[n] == '_' || p[n] == '.') cut = n + 1;
            n++;
        }
        if (p[n] && line == 0 && cut) n = cut;           /* break at a space when it can */
        l[n] = 0;
        if (p[n] && line == 1) {                          /* the rest doesn't fit: ... */
            while (n && FontMeasure(Apxw.FontUi, l) + FontMeasure(Apxw.FontUi, "...") > maxw) l[--n] = 0;
            strcat(l, "...");
        }
        LONG tw = FontMeasure(Apxw.FontUi, l);
        FontDraw(s, Apxw.FontUi, r.left + (r.right - r.left - tw) / 2, y + line * 15, l, Color);
        p += n;
        while (*p == ' ') p++;
    }
}

static VOID PaintItems(PSHWINDOW w, PSURFACE s, RECT c)
{
    RECT ct = ContentRect(c);
    LONG width = ct.right - ct.left - 8;
    LONG colSize = 76, colType = width >= 400 ? 118 : 0, colDate = width >= 540 ? 142 : 0;
    LONG xName = ct.left + 8, xDate = ct.left + width - colSize - colType - colDate;
    LONG xType = xDate + colDate, xSize = xType + colType;
    if (Ex->View == VIEW_DETAILS) {
        GdiGradientRect(s, MakeRect(ct.left, ct.top, ct.right - ct.left, HDR_H), RGB(255, 255, 255), RGB(242, 245, 249));
        GdiFillRect(s, MakeRect(ct.left, ct.top + HDR_H - 1, ct.right - ct.left, 1), RGB(222, 228, 236));
        FontDraw(s, Ex->SortBy == SORT_NAME ? Apxw.FontUiBold : Apxw.FontUi, xName + 22, ct.top + 15, "Name", RGB(76, 96, 122));
        if (colDate) FontDraw(s, Ex->SortBy == SORT_DATE ? Apxw.FontUiBold : Apxw.FontUi, xDate, ct.top + 15, "Date modified", RGB(76, 96, 122));
        if (colType) FontDraw(s, Ex->SortBy == SORT_TYPE ? Apxw.FontUiBold : Apxw.FontUi, xType, ct.top + 15, "Type", RGB(76, 96, 122));
        FontDraw(s, Ex->SortBy == SORT_SIZE ? Apxw.FontUiBold : Apxw.FontUi, xSize, ct.top + 15, "Size", RGB(76, 96, 122));
        if (colDate) GdiFillRect(s, MakeRect(xDate - 6, ct.top + 4, 1, HDR_H - 8), RGB(222, 228, 236));
        if (colType) GdiFillRect(s, MakeRect(xType - 6, ct.top + 4, 1, HDR_H - 8), RGB(222, 228, 236));
        GdiFillRect(s, MakeRect(xSize - 6, ct.top + 4, 1, HDR_H - 8), RGB(222, 228, 236));
    }
    RECT clip = s->Clip, lc;
    IntersectRect(&lc, &clip, &(RECT){ ct.left, ListTop(c), ct.right, ct.bottom });
    GdiSetClip(s, &lc);
    if (!Ex->Count)
        FontDraw(s, Apxw.FontUi, xName + 22, ListTop(c) + 24, "This folder is empty.", RGB(130, 140, 152));
    LONG rows = VisibleRows(c), cols = Ex->View == VIEW_DETAILS ? 1 : GridCols(c);
    CHAR b[64];
    for (LONG i = Ex->Scroll * cols; i < (LONG)Ex->Count && i < (Ex->Scroll + rows + 1) * cols; i++) {
        ENTRY *e = &Ex->Entries[i];
        RECT r = ItemRect(c, i);
        BOOLEAN sel = e->Sel, hot = w->Hot == EL_ITEM + i && !ShFileDragging(), drop = Ex->DropHot == EL_ITEM + i;
        ShDrawSelection(s, r, sel || drop, hot);
        if (drop) GdiRoundFrame(s, r, 2, ShColors.Accent);
        else if (i == Ex->Selected && !sel) GdiRoundFrame(s, r, 2, ShMix(ShColors.Accent, RGB(255, 255, 255), 120));
        WCHAR full[260];
        EntryPath((ULONG)i, full, ARRAYSIZE(full));
        ULONG alpha = ShFileClipboardIsCut(full) ? 110 : 255;   /* cut items look faded */
        if (Ex->View == VIEW_DETAILS) {
            RECT ir = MakeRect(xName, r.top + 3, 16, 16);
            GdiDrawImage(s, IconFor(e, FALSE), xName, r.top + 3, alpha);
            if (e->Shortcut) ShDrawShortcutArrow(s, ir);
            if (i == Ex->Selected && Ex->Renaming) {
                RECT ed = MakeRect(xName + 20, r.top + 1, xDate - xName - 30, ROW_H - 2);
                GdiFillRect(s, ed, RGB(255, 255, 255));
                GdiRoundFrame(s, ed, 1, ShColors.SelBorder);
                DrawRenameText(s, ed.left + 4, r.top + 16, ed.right - ed.left - 8);
            } else FontDrawFit(s, Apxw.FontUi, xName + 22, r.top + 16, e->Utf8, RGB(16, 24, 34), xDate - xName - 32);
            if (colDate) { ShFormatTime(b, sizeof(b), e->Mtime); FontDraw(s, Apxw.FontUi, xDate, r.top + 16, b, RGB(110, 120, 132)); }
            if (colType) { TypeName(e, b, sizeof(b)); FontDrawFit(s, Apxw.FontUi, xType, r.top + 16, b, RGB(110, 120, 132), colType - 8); }
            if (!IsDir(e)) {
                ShFormatSize(b, sizeof(b), e->Size);
                LONG sw = FontMeasure(Apxw.FontUi, b);
                FontDraw(s, Apxw.FontUi, xSize + colSize - 8 - sw, r.top + 16, b, RGB(110, 120, 132));
            }
        } else {
            RECT ir = MakeRect(r.left + (r.right - r.left - ICON_SZ) / 2, r.top + 4, ICON_SZ, ICON_SZ);
            PAPXIMAGE icon = IconFor(e, TRUE);
            if (icon) GdiDrawImageScaled(s, icon, ir, alpha);
            if (e->Shortcut) ShDrawShortcutArrow(s, ir);
            if (i == Ex->Selected && Ex->Renaming) {
                RECT ed = MakeRect(r.left - 4, r.top + ICON_SZ + 8, r.right - r.left + 8, 20);
                GdiFillRect(s, ed, RGB(255, 255, 255));
                GdiRoundFrame(s, ed, 1, ShColors.SelBorder);
                DrawRenameText(s, ed.left + 4, ed.top + 15, ed.right - ed.left - 8);
            } else IconLabel(s, r, r.top + ICON_SZ + 20, e->Utf8, RGB(16, 24, 34));
        }
    }
    /* the selection rectangle */
    if (Ex->Banding && Ex->PressMoved && (Ex->Band.right != Ex->Band.left || Ex->Band.bottom != Ex->Band.top)) {
        LONG oy = Ex->Scroll * RowPitch();
        RECT br = { MIN(Ex->Band.left, Ex->Band.right), MIN(Ex->Band.top, Ex->Band.bottom) - oy, MAX(Ex->Band.left, Ex->Band.right), MAX(Ex->Band.top, Ex->Band.bottom) - oy };
        GdiFillRect(s, br, ARGB(50, 40, 120, 220));
        GdiRoundFrame(s, br, 0, ARGB(200, 60, 130, 220));
    }
    /* scroll bar */
    LONG total = TotalRows(c);
    if (total > rows && rows > 0) {
        LONG trackH = ct.bottom - ListTop(c) - 4;
        LONG thumbH = MAX(24, trackH * rows / total);
        LONG thumbY = ListTop(c) + 2 + (trackH - thumbH) * Ex->Scroll / MAX(1, total - rows);
        GdiRoundRect(s, MakeRect(ct.right - 7, thumbY, 5, thumbH), 2, RGB(190, 200, 214), RGB(170, 182, 198));
    }
    GdiSetClip(s, &clip);
}

static VOID PaintDetails(PSHWINDOW w, PSURFACE s, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    RECT d = DetailsRect(c);
    GdiGradientRect(s, d, RGB(240, 246, 252), RGB(222, 233, 246));
    GdiFillRect(s, MakeRect(d.left, d.top, d.right - d.left, 1), RGB(196, 212, 230));
    CHAR b[160], t[48];
    ULONG nsel = SelCount();
    if (Ex->CurPath[0] && nsel > 1) {
        GdiDrawImage(s, ShIcons.Copy ? ShIcons.Copy : ShIcons.Doc, d.left + 12, d.top + 5, 255);
        _snprintf(b, sizeof(b), "%u items selected", nsel);
        FontDraw(s, Apxw.FontUiBold, d.left + 70, d.top + 24, b, RGB(20, 30, 44));
        ULONGLONG total = 0;
        for (ULONG i = 0; i < Ex->Count; i++) if (Ex->Entries[i].Sel && !IsDir(&Ex->Entries[i])) total += Ex->Entries[i].Size;
        ShFormatSize(t, sizeof(t), total);
        _snprintf(b, sizeof(b), "Files: %s  \xC2\xB7  drag them onto a folder to move them", t);
        FontDraw(s, Apxw.FontSmall, d.left + 70, d.top + 42, b, RGB(100, 112, 126));
    } else if (Ex->CurPath[0] && Ex->Selected >= 0 && (ULONG)Ex->Selected < Ex->Count && Ex->Entries[Ex->Selected].Sel) {
        ENTRY *e = &Ex->Entries[Ex->Selected];
        GdiDrawImage(s, IconFor(e, TRUE), d.left + 12, d.top + 5, 255);
        FontDrawFit(s, Apxw.FontUiBold, d.left + 70, d.top + 20, e->Utf8, RGB(20, 30, 44), 230);
        TypeName(e, b, sizeof(b));
        FontDraw(s, Apxw.FontSmall, d.left + 70, d.top + 36, b, RGB(100, 112, 126));
        ShFormatTime(t, sizeof(t), e->Mtime);
        if (IsDir(e)) _snprintf(b, sizeof(b), "Modified %s", t);
        else { CHAR sz[32]; ShFormatSize(sz, sizeof(sz), e->Size); _snprintf(b, sizeof(b), "%s  \xC2\xB7  modified %s", sz, t); }
        FontDraw(s, Apxw.FontSmall, d.left + 70, d.top + 50, b, RGB(100, 112, 126));
        if (Ex->Preview[0][0] && d.right - d.left > 430) {
            RECT p = MakeRect(d.left + 320, d.top + 6, d.right - d.left - 330, d.bottom - d.top - 12);
            GdiFillRect(s, p, RGB(255, 255, 255));
            GdiRoundFrame(s, p, 1, RGB(200, 212, 226));
            RECT clip = s->Clip, pc;
            IntersectRect(&pc, &clip, &p);
            GdiSetClip(s, &pc);
            for (int i = 0; i < 3; i++)
                FontDraw(s, Apxw.FontMono ? Apxw.FontMono : Apxw.FontSmall, p.left + 6, p.top + 14 + i * 15, Ex->Preview[i], RGB(40, 48, 60));
            GdiSetClip(s, &clip);
        }
    } else if (!Ex->CurPath[0]) {
        GdiDrawImage(s, ShIcons.Pc, d.left + 12, d.top + 5, 255);
        FontDraw(s, Apxw.FontUiBold, d.left + 70, d.top + 24, "Computer", RGB(20, 30, 44));
        _snprintf(b, sizeof(b), "%u drive%s  \xC2\xB7  %s", DriveCount, DriveCount == 1 ? "" : "s", KeProcessorInfo.BrandString);
        FontDrawFit(s, Apxw.FontSmall, d.left + 70, d.top + 42, b, RGB(100, 112, 126), d.right - d.left - 90);
    } else {
        int uf = UserFolderOf(Ex->CurPath);
        BOOLEAN top = Ex->InZip && !Ex->ZipInner[0];
        GdiDrawImage(s, uf >= 0 ? ShUserFolderIcon((ULONG)uf, TRUE) : top && ShIcons.Zip ? ShIcons.Zip : ShIcons.Folder, d.left + 12, d.top + 5, 255);
        FontDrawFit(s, Apxw.FontUiBold, d.left + 70, d.top + 24, Ex->TitleBuf, RGB(20, 30, 44), 400);
        if (top) {
            ULONGLONG packed = 0;
            HANDLE h;
            FILE_STANDARD_INFORMATION si;
            if (NT_SUCCESS(ZwOpenFile(&h, Ex->ZipFile, 0))) { if (NT_SUCCESS(ZwQueryInformationFile(h, &si, sizeof(si), FileStandardInformation))) packed = si.EndOfFile.QuadPart; ZwClose(h); }
            CHAR sz[32];
            ShFormatSize(sz, sizeof(sz), packed);
            _snprintf(b, sizeof(b), "Compressed (zipped) Folder  \xC2\xB7  %u item%s  \xC2\xB7  %s", Ex->Count, Ex->Count == 1 ? "" : "s", sz);
        } else _snprintf(b, sizeof(b), "%u item%s", Ex->Count, Ex->Count == 1 ? "" : "s");
        FontDraw(s, Apxw.FontSmall, d.left + 70, d.top + 42, b, RGB(100, 112, 126));
    }
}

static VOID PaintStatus(PSHWINDOW w, PSURFACE s, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    RECT st = StatusRect(c);
    GdiGradientRect(s, st, RGB(233, 240, 248), RGB(220, 229, 240));
    GdiFillRect(s, MakeRect(st.left, st.top, st.right - st.left, 1), RGB(196, 212, 230));
    CHAR b[96];
    PCSTR left = b;
    ULONG nsel = SelCount();
    if (Ex->Status[0] && ShTicks() < Ex->StatusUntil) left = Ex->Status;
    else if (!Ex->CurPath[0]) _snprintf(b, sizeof(b), "%u drive%s", DriveCount, DriveCount == 1 ? "" : "s");
    else if (nsel) _snprintf(b, sizeof(b), "%u item%s  \xC2\xB7  %u selected", Ex->Count, Ex->Count == 1 ? "" : "s", nsel);
    else _snprintf(b, sizeof(b), "%u item%s", Ex->Count, Ex->Count == 1 ? "" : "s");
    LONG rw = Ex->CurVolumeInfo[0] ? FontMeasure(Apxw.FontSmall, Ex->CurVolumeInfo) : 0;
    FontDrawFit(s, Apxw.FontSmall, st.left + 10, st.top + 15, left, RGB(60, 74, 92), st.right - st.left - rw - 30);
    if (rw) FontDraw(s, Apxw.FontSmall, st.right - rw - 10, st.top + 15, Ex->CurVolumeInfo, RGB(90, 104, 122));
}

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    Ex = Of(w);
    PaintCmdBar(w, s, c);
    PaintNav(w, s, c);
    RECT clip = s->Clip, cc, ct = ContentRect(c);
    IntersectRect(&cc, &clip, &ct);
    GdiSetClip(s, &cc);
    GdiFillRect(s, ct, RGB(255, 255, 255));
    if (Ex->CurPath[0]) PaintItems(w, s, c);
    else PaintComputer(w, s, c);
    GdiSetClip(s, &clip);
    PaintDetails(w, s, c);
    PaintStatus(w, s, c);
}

/* ------------------------------------------------------------ input */
static int ItemAt(RECT c, LONG x, LONG y)
{
    RECT ct = ContentRect(c);
    if (!PtInRect(&ct, x, y) || y < ListTop(c)) return -1;
    if (Ex->View == VIEW_DETAILS) {
        LONG i = Ex->Scroll + (y - ListTop(c)) / ROW_H;
        return i >= 0 && i < (LONG)Ex->Count ? (int)i : -1;
    }
    LONG cols = GridCols(c), col = (x - ct.left - 8) / CELL_W, row = Ex->Scroll + (y - ListTop(c)) / CELL_H;
    if (x < ct.left + 8 || col >= cols) return -1;
    LONG i = row * cols + col;
    if (i < 0 || i >= (LONG)Ex->Count) return -1;
    RECT r = ItemRect(c, i);
    return PtInRect(&r, x, y) ? (int)i : -1;
}

static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    Ex = Of(w);
    if (Ex->InZip) { RECT r = CmdButton(c, EL_EXTRACTALL); if (PtInRect(&r, x, y)) return EL_EXTRACTALL; }
    for (int id = EL_BACK; id <= EL_VIEW; id++) {
        if (Ex->InZip && (id == EL_NEWFOLDER || id == EL_NEWFILE)) continue;
        RECT r = CmdButton(c, id);
        if (PtInRect(&r, x, y)) return id;
    }
    RECT nv = NavRect(c);
    if (PtInRect(&nv, x, y)) {
        for (ULONG i = 0; i < NavCount(); i++) { RECT r = NavItemRect(c, i); if (PtInRect(&r, x, y)) return EL_NAV + (int)i; }
        return 0;
    }
    RECT ct = ContentRect(c);
    if (!PtInRect(&ct, x, y)) return 0;
    if (!Ex->CurPath[0]) {
        for (ULONG i = 0; i < BlankCount; i++) { RECT r = InitButtonRect(c, i); if (PtInRect(&r, x, y)) return EL_INIT + (int)i; }
        for (ULONG i = 0; UserOk && i < UF_COUNT; i++) { RECT r = UFolderTileRect(c, i); if (PtInRect(&r, x, y)) return EL_UFOLDER + (int)i; }
        for (ULONG i = 0; i < DriveCount; i++) { RECT r = TileRect(c, i); if (PtInRect(&r, x, y)) return EL_TILE + (int)i; }
        return EL_CONTENT;
    }
    int i = ItemAt(c, x, y);
    return i >= 0 ? EL_ITEM + i : EL_CONTENT;
}

static VOID EnsureVisible(VOID)
{
    RECT c = ShClientRect(Ex->W);
    LONG rows = VisibleRows(c);
    if (Ex->Selected < 0) return;
    LONG row = Ex->View == VIEW_DETAILS ? Ex->Selected : Ex->Selected / GridCols(c);
    if (row < Ex->Scroll) Ex->Scroll = row;
    if (row >= Ex->Scroll + rows) Ex->Scroll = row - rows + 1;
}

static VOID OpenNav(ULONG i)
{
    int uf = NavUserFolder(i);
    LONG dv = NavDrive(i);
    if (uf >= 0) OpenUserFolder(uf);
    else if (NavIsComputer(i)) Navigate(L"", TRUE);
    else if (dv >= 0 && (ULONG)dv < DriveCount) { WCHAR root[] = L"X:\\"; root[0] = Drives[dv].Letter; Navigate(root, TRUE); }
}

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    Ex = Of(w);
    UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y);
    if (Ex->Renaming && id != EL_ITEM + Ex->Selected) CommitRename();
    if (id == EL_BACK) GoBack();
    else if (id == EL_UP) GoUp();
    else if (id == EL_EXTRACTALL && Ex->InZip) ShExtractAllPrompt(w, Ex->ZipFile);
    else if (id == EL_NEWFOLDER) CreateItem(TRUE);
    else if (id == EL_NEWFILE) CreateItem(FALSE);
    else if (id == EL_RENAME) BeginRename();
    else if (id == EL_DELETE) DeleteSelected();
    else if (id == EL_VIEW) { if (Ex->CurPath[0]) { Ex->View = Ex->View == VIEW_ICONS ? VIEW_DETAILS : VIEW_ICONS; Ex->Scroll = 0; EnsureVisible(); } }
    else if (id >= EL_NAV && id < EL_NAV + (int)NavCount()) OpenNav((ULONG)(id - EL_NAV));
    else if (id >= EL_UFOLDER && id < EL_UFOLDER + UF_COUNT) {
        Ex->CompSel = id - EL_UFOLDER;
        if (Dbl) OpenUserFolder(Ex->CompSel);
    } else if (id >= EL_TILE && id < EL_TILE + (int)DriveCount) {
        Ex->CompSel = 100 + (id - EL_TILE);
        if (Dbl) { WCHAR root[] = L"X:\\"; root[0] = Drives[id - EL_TILE].Letter; Navigate(root, TRUE); }
    } else if (id >= EL_INIT && id < EL_INIT + (int)BlankCount) {
        if (!InitRunning) {
            InitDisk = Blank[id - EL_INIT].Number;
            InitRunning = TRUE;
            InitFinished = FALSE;
            SetStatus("Setting up the disk: writing the partition table and formatting FAT32...");
            PsCreateSystemThread(NULL, InitDiskThread, NULL, 10, "DiskSetup");
        }
    } else if (id >= EL_ITEM && id < EL_ITEM + (int)Ex->Count) {
        LONG i = id - EL_ITEM;
        ULONG mods = ShModifiers();
        /* a plain click on one of several selected items selects just it (the press kept them for a drag) */
        if (!(mods & (SH_MOD_CTRL | SH_MOD_SHIFT)) && Ex->PressWasSel && SelCount() > 1) SelectOnly(i);
        if (Dbl) OpenEntry(i);
    } else if (id == EL_CONTENT) {
        if (!Ex->CurPath[0]) Ex->CompSel = -1;
    }
    ShInvalidateWindow(w);
}

/* where a press picks the item up rather than starting a selection rectangle, like Windows:
   the icon and its name in Icons, the name in Details (the rest of the row selects on a click) */
static BOOLEAN ItemGrab(RECT c, LONG i, LONG x, LONG y)
{
    RECT r = ItemRect(c, i);
    if (Ex->View == VIEW_DETAILS) {
        RECT ct = ContentRect(c);
        LONG xName = ct.left + 8;
        LONG tw = FontMeasure(Apxw.FontUi, Ex->Entries[i].Utf8);
        return x < xName + 22 + MIN(tw, 360) + 10;
    }
    LONG lw = MIN(FontMeasure(Apxw.FontUi, Ex->Entries[i].Utf8), r.right - r.left) / 2 + 4;
    LONG cx = (r.left + r.right) / 2;
    RECT ic = { cx - ICON_SZ / 2 - 4, r.top, cx + ICON_SZ / 2 + 4, r.top + ICON_SZ + 8 };
    RECT lb = { cx - MAX(lw, 20), r.top + ICON_SZ + 4, cx + MAX(lw, 20), r.bottom };
    return PtInRect(&ic, x, y) || PtInRect(&lb, x, y);
}

/* the button went down: select, and get ready for a drag or a selection rectangle */
static VOID Drag(PSHWINDOW w, int id, LONG x, LONG y, DRAG_PHASE Phase)
{
    Ex = Of(w);
    RECT c = ShClientRect(w);
    if (Phase == DRAG_BEGIN) {
        Ex->PressId = id;
        Ex->PressX = x; Ex->PressY = y;
        Ex->PressMoved = FALSE;
        Ex->Banding = FALSE;
        Ex->PressWasSel = FALSE;
        Ex->BandRow = -1;
        if (Ex->Renaming && id != EL_ITEM + Ex->Selected) CommitRename();
        ULONG mods = ShModifiers();
        if (id >= EL_ITEM && id < EL_ITEM + (int)Ex->Count && !(mods & (SH_MOD_CTRL | SH_MOD_SHIFT)) && !ItemGrab(c, id - EL_ITEM, x, y)) {
            Ex->BandRow = id - EL_ITEM;                          /* the empty part of an item: a selection rectangle */
            id = EL_CONTENT;
            Ex->PressId = id;
        }
        if (id >= EL_ITEM && id < EL_ITEM + (int)Ex->Count) {
            LONG i = id - EL_ITEM;
            Ex->PressWasSel = Ex->Entries[i].Sel;
            if (mods & SH_MOD_CTRL) { Ex->Entries[i].Sel = !Ex->Entries[i].Sel; Ex->Selected = Ex->Anchor = i; }
            else if ((mods & SH_MOD_SHIFT) && Ex->Anchor >= 0 && Ex->Anchor < (LONG)Ex->Count) {
                SelectNone();
                for (LONG k = MIN(Ex->Anchor, i); k <= MAX(Ex->Anchor, i); k++) Ex->Entries[k].Sel = TRUE;
                Ex->Selected = i;
            } else if (!Ex->Entries[i].Sel) SelectOnly(i);
            else Ex->Selected = i;
            LoadPreview();
        } else if (id == EL_CONTENT && Ex->CurPath[0]) {
            if (!(mods & SH_MOD_CTRL)) { SelectNone(); Ex->Selected = -1; }
            if (Ex->BandRow >= 0) { Ex->Entries[Ex->BandRow].Sel = TRUE; Ex->Selected = Ex->Anchor = Ex->BandRow; }   /* shown at once, as Windows does */
            LoadPreview();
            for (ULONG k = 0; k < Ex->Count; k++) Ex->BandBase[k] = Ex->Entries[k].Sel;
            Ex->Banding = TRUE;
            LONG oy = Ex->Scroll * RowPitch();
            Ex->Band = (RECT){ x, y + oy, x, y + oy };
        }
        ShInvalidateWindow(w);
        return;
    }
    if (Phase == DRAG_END) {
        if (Ex->Banding) { Ex->Banding = FALSE; ShInvalidateWindow(w); }
        if (Ex->BandRow >= 0 && !Ex->PressMoved && (ULONG)Ex->BandRow < Ex->Count) { SelectOnly(Ex->BandRow); LoadPreview(); }
        Ex->BandRow = -1;
        Ex->PressId = 0;
        return;
    }
    LONG dx = x - Ex->PressX, dy = y - Ex->PressY;
    if (!Ex->PressMoved && (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy) < 6) return;
    Ex->PressMoved = TRUE;
    if (Ex->PressId >= EL_ITEM && Ex->PressId < EL_ITEM + (int)Ex->Count && Ex->Entries[Ex->PressId - EL_ITEM].Sel) {
        /* drag the selection: the shell carries it from here */
        static WCHAR buf[FO_MAX_ITEMS][260];
        PCWSTR p[FO_MAX_ITEMS];
        ULONG n = SelPaths(buf, p, FO_MAX_ITEMS);
        PAPXIMAGE icon = IconFor(&Ex->Entries[Ex->PressId - EL_ITEM], TRUE);
        if (n && !Ex->InZip) ShBeginFileDrag(w, p, n, icon);
        return;
    }
    if (Ex->PressId >= EL_UFOLDER && Ex->PressId < EL_UFOLDER + UF_COUNT && UserPaths[Ex->PressId - EL_UFOLDER][0]) {
        PCWSTR p[1] = { UserPaths[Ex->PressId - EL_UFOLDER] };
        int uf = Ex->PressId - EL_UFOLDER;
        ShBeginFileDrag(w, p, 1, ShUserFolderIcon((ULONG)uf, TRUE));
        return;
    }
    if (Ex->Banding) {
        /* the rectangle, in scrolled coordinates so it keeps up with the wheel */
        RECT ct = ContentRect(c);
        LONG oy = Ex->Scroll * RowPitch();
        LONG cx = CLAMP(x, ct.left, ct.right), cy = CLAMP(y, ListTop(c), ct.bottom);
        Ex->Band.right = cx; Ex->Band.bottom = cy + oy;
        RECT b = { MIN(Ex->Band.left, Ex->Band.right), MIN(Ex->Band.top, Ex->Band.bottom), MAX(Ex->Band.left, Ex->Band.right), MAX(Ex->Band.top, Ex->Band.bottom) };
        for (ULONG i = 0; i < Ex->Count; i++) {
            RECT r = ItemRect(c, (LONG)i), x2;
            r.top += oy; r.bottom += oy;
            if (Ex->View == VIEW_ICONS) { r.left += 18; r.right -= 18; }             /* the icon and label, not the whole cell */
            BOOLEAN in = IntersectRect(&x2, &r, &b) || Ex->BandBase[i];
            if (in != Ex->Entries[i].Sel) { Ex->Entries[i].Sel = in; if (in) Ex->Selected = (LONG)i; }
        }
        RECT nb = b;
        Ex->Band = (RECT){ Ex->Band.left, Ex->Band.top, Ex->Band.right, Ex->Band.bottom };
        UNREFERENCED_PARAMETER(nb);
        ShInvalidateWindow(w);
    }
}

/* files dragged over the window: where they'd go */
static SH_DROP_KIND DropTarget(PSHWINDOW w, LONG x, LONG y, PWCHAR Dir, ULONG Chars, BOOLEAN Hover)
{
    Ex = Of(w);
    int hot = 0;
    SH_DROP_KIND kind = SH_DROP_NONE;
    WCHAR d[260] = L"";
    if (x >= 0) {
        RECT c = ShClientRect(w);
        int id = HitTest(w, x, y, c);
        if (id >= EL_NAV && id < EL_NAV + (int)NavCount()) {
            ULONG i = (ULONG)(id - EL_NAV);
            int uf = NavUserFolder(i);
            LONG dv = NavDrive(i);
            if (uf >= 0 && UserPaths[uf][0]) wcscpy(d, UserPaths[uf]);
            else if (dv >= 0 && !Drives[dv].Cd && !Drives[dv].Empty) { wcscpy(d, L"X:\\"); d[0] = Drives[dv].Letter; }
            if (d[0]) hot = id;
        } else if (id >= EL_UFOLDER && id < EL_UFOLDER + UF_COUNT && UserPaths[id - EL_UFOLDER][0]) {
            wcscpy(d, UserPaths[id - EL_UFOLDER]); hot = id;
        } else if (id >= EL_TILE && id < EL_TILE + (int)DriveCount) {
            DRIVE *dr = &Drives[id - EL_TILE];
            if (!dr->Cd && !dr->Empty) { wcscpy(d, L"X:\\"); d[0] = dr->Letter; hot = id; }
        } else if (id >= EL_ITEM && id < EL_ITEM + (int)Ex->Count && (IsDir(&Ex->Entries[id - EL_ITEM]) || IsZipEntry(&Ex->Entries[id - EL_ITEM])) && !Ex->Entries[id - EL_ITEM].Sel) {
            EntryPath((ULONG)(id - EL_ITEM), d, ARRAYSIZE(d)); hot = id;
        } else if ((id == EL_CONTENT || id >= EL_ITEM) && Ex->CurPath[0] && !OnCd()) wcscpy(d, Ex->CurPath);
        if (d[0]) kind = SH_DROP_FOLDER;
    }
    if (Dir && Chars) { wcsncpy(Dir, d, Chars - 1); Dir[Chars - 1] = 0; }
    if (!Hover || x < 0) hot = 0;
    if (hot != Ex->DropHot) { Ex->DropHot = hot; ShInvalidateWindow(w); }
    return kind;
}

static VOID SelectAll(VOID) { for (ULONG i = 0; i < Ex->Count; i++) Ex->Entries[i].Sel = TRUE; }

static VOID MoveFocus(LONG To, BOOLEAN Extend)
{
    if (!Ex->Count) return;
    To = CLAMP(To, 0, (LONG)Ex->Count - 1);
    if (Extend && Ex->Anchor >= 0) {
        SelectNone();
        for (LONG k = MIN(Ex->Anchor, To); k <= MAX(Ex->Anchor, To); k++) Ex->Entries[k].Sel = TRUE;
        Ex->Selected = To;
        LoadPreview();
    } else SelectOnly(To);
    EnsureVisible();
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    Ex = Of(w);
    if (Ex->Renaming) {
        BOOLEAN typed = (k->Ch >= 32 && k->Ch < 127) || k->Ch == '\b';
        if (Ex->RenameSel && typed && k->Code != 0x1C) {
            /* the selected part goes: what's typed replaces it */
            memmove(Ex->RenameBuf, Ex->RenameBuf + Ex->RenameSel, Ex->RenameLen - Ex->RenameSel + 1);
            Ex->RenameLen -= Ex->RenameSel;
            ULONG keep = Ex->RenameLen;                     /* the extension, typed in front of */
            Ex->RenameSel = 0;
            if (k->Ch != '\b' && !strchr("\\/:*?\"<>|", k->Ch) && Ex->RenameLen < sizeof(Ex->RenameBuf) - 1) {
                memmove(Ex->RenameBuf + 1, Ex->RenameBuf, keep + 1);
                Ex->RenameBuf[0] = k->Ch;
                Ex->RenameLen++;
                Ex->RenameCaret = 1;
            } else Ex->RenameCaret = 0;
            ShInvalidateWindow(w);
            return;
        }
        if (k->Code == 0x1C) CommitRename();
        else if (k->Code == 0x01 && !k->E0) Ex->Renaming = FALSE;
        else if (k->E0 && (k->Code == 0x4B || k->Code == 0x4D || k->Code == 0x47 || k->Code == 0x4F)) {
            if (Ex->RenameSel) Ex->RenameCaret = k->Code == 0x4B || k->Code == 0x47 ? 0 : Ex->RenameSel;
            Ex->RenameSel = 0;
            if (k->Code == 0x4B && Ex->RenameCaret) Ex->RenameCaret--;
            else if (k->Code == 0x4D && Ex->RenameCaret < Ex->RenameLen) Ex->RenameCaret++;
            else if (k->Code == 0x47) Ex->RenameCaret = 0;
            else if (k->Code == 0x4F) Ex->RenameCaret = Ex->RenameLen;
        }
        else if (k->Ch == '\b') {
            if (Ex->RenameCaret) { memmove(Ex->RenameBuf + Ex->RenameCaret - 1, Ex->RenameBuf + Ex->RenameCaret, Ex->RenameLen - Ex->RenameCaret + 1); Ex->RenameLen--; Ex->RenameCaret--; }
        }
        else if (k->Ch >= 32 && k->Ch < 127 && Ex->RenameLen < sizeof(Ex->RenameBuf) - 1 && !strchr("\\/:*?\"<>|", k->Ch)) {
            memmove(Ex->RenameBuf + Ex->RenameCaret + 1, Ex->RenameBuf + Ex->RenameCaret, Ex->RenameLen - Ex->RenameCaret + 1);
            Ex->RenameBuf[Ex->RenameCaret++] = k->Ch;
            Ex->RenameLen++;
        }
        ShInvalidateWindow(w);
        return;
    }
    if (k->Ctrl && !k->E0) {
        if (k->Code == 0x2E) ClipSelected(FALSE);                       /* Ctrl+C */
        else if (k->Code == 0x2D) ClipSelected(TRUE);                   /* Ctrl+X */
        else if (k->Code == 0x2F) Paste();                              /* Ctrl+V */
        else if (k->Code == 0x1E) SelectAll();                          /* Ctrl+A */
        else if (k->Code == 0x31 && k->Shift) CreateItem(TRUE);         /* Ctrl+Shift+N */
        else if (k->Code == 0x31) {                                     /* Ctrl+N: this folder in a new window */
            WCHAR here[260];
            wcscpy(here, Ex->CurPath);
            EXPLORER *e = NewExplorer();
            if (e != Ex) { OpenExplorer(e, here[0] ? here : NULL); return; }
        }
        ShInvalidateWindow(w);
        return;
    }
    if (k->Alt && k->Code == 0x1C) {                                   /* Alt+Enter: Properties */
        if (!Ex->CurPath[0] && Ex->CompSel >= 100) ShShowDriveProperties(Drives[Ex->CompSel - 100].Letter);
        else if (Ex->CurPath[0] && Ex->Selected >= 0 && (ULONG)Ex->Selected < Ex->Count && SelCount() == 1) { WCHAR p[260]; EntryPath((ULONG)Ex->Selected, p, ARRAYSIZE(p)); ShShowFileProperties(p); }
        else if (Ex->CurPath[0]) ShShowDriveProperties(Ex->CurPath[0]);
        return;
    }
    if (k->Alt && k->E0 && k->Code == 0x4B) { GoBack(); ShInvalidateWindow(w); return; }   /* Alt+Left */
    RECT c = ShClientRect(w);
    LONG cols = Ex->View == VIEW_DETAILS ? 1 : GridCols(c);
    LONG cur = Ex->Selected < 0 ? -1 : Ex->Selected;
    if (k->E0 && Ex->CurPath[0] && (k->Code == 0x48 || k->Code == 0x50 || k->Code == 0x4B || k->Code == 0x4D || k->Code == 0x47 || k->Code == 0x4F)) {
        LONG to = cur < 0 ? 0 : k->Code == 0x48 ? cur - cols : k->Code == 0x50 ? cur + cols : k->Code == 0x4B ? cur - 1
                : k->Code == 0x4D ? cur + 1 : k->Code == 0x47 ? 0 : (LONG)Ex->Count - 1;
        if (Ex->View == VIEW_DETAILS && (k->Code == 0x4B || k->Code == 0x4D)) to = cur < 0 ? 0 : cur;
        if (cur >= 0 && (to < 0 || to >= (LONG)Ex->Count) && (k->Code == 0x48 || k->Code == 0x50)) to = cur;
        MoveFocus(to, k->Shift);
        if (ShQuickLookOpen() && Ex->Selected >= 0 && (ULONG)Ex->Selected < Ex->Count) {   /* Quick Look follows */
            WCHAR p[260];
            EntryPath((ULONG)Ex->Selected, p, ARRAYSIZE(p));
            ShQuickLookFollow(p);
        }
    }
    else if (k->Code == 0x1C) { if (Ex->CurPath[0]) OpenSelected(); else if (Ex->CompSel >= 0) Click(w, Ex->CompSel >= 100 ? EL_TILE + Ex->CompSel - 100 : EL_UFOLDER + Ex->CompSel, 0, 0, TRUE); }
    else if (k->Code == 0x0E && !k->E0) GoUp();
    else if (k->E0 && k->Code == 0x53) { ShiftHeld = k->Shift; DeleteSelected(); ShiftHeld = FALSE; }
    else if (k->Code == 0x3C && !k->E0) BeginRename();                 /* F2 */
    else if (k->Code == 0x39 && !k->E0 && Ex->CurPath[0] && Ex->Selected >= 0 && (ULONG)Ex->Selected < Ex->Count && SelCount() == 1) {
        WCHAR p[260];                                                   /* Space: Quick Look (Milestone 36) */
        EntryPath((ULONG)Ex->Selected, p, ARRAYSIZE(p));
        ShQuickLook(w, p);
        return;
    }
    else if (k->Code == 0x3F && !k->E0) Reload();                      /* F5 */
    ShInvalidateWindow(w);
}

static VOID Wheel(PSHWINDOW w, LONG Delta)
{
    Ex = Of(w);
    RECT c = ShClientRect(w);
    LONG rows = VisibleRows(c);
    Ex->Scroll -= Ex->View == VIEW_DETAILS ? Delta / 40 : Delta / 120;
    Ex->Scroll = CLAMP(Ex->Scroll, 0, MAX(0, TotalRows(c) - rows));
    ShInvalidateWindow(w);
}

static VOID Tick(PSHWINDOW w)
{
    Ex = Of(w);
    if (!w->Open) return;
    if (InitFinished) {
        InitFinished = FALSE;
        Reload();
        if (NT_SUCCESS(InitResult)) {
            SetStatus("The disk is ready as drive C:. Double-click it to add folders and files.");
            ShPlaySound(SND_NOTIFY);
        } else {
            CHAR m[200], why[96];
            ShStatusText(InitResult, why, sizeof(why));
            _snprintf(m, sizeof(m), "ApexOS couldn't set up the disk.\n\n%s", why);
            ShErrorBox(Ex->W, "Disk Setup", m);
        }
    }
    /* a USB drive came or went */
    if (Ex->SeenGen != IoDriveGeneration) {
        BOOLEAN first = Ex->SeenGen == (ULONG)-1;
        Ex->SeenGen = IoDriveGeneration;
        ULONG before = 0;
        for (ULONG i = 0; i < DriveCount; i++) before |= 1u << (Drives[i].Letter - 'A');
        if (Ex->CurPath[0] && IoQueryDriveKind(Ex->CurPath[0]) == DRIVE_KIND_NONE) Ex->CurPath[0] = 0;
        Reload();
        for (ULONG i = 0; i < DriveCount; i++) {
            if (!first && !(before & (1u << (Drives[i].Letter - 'A'))) && Drives[i].Kind == DRIVE_KIND_REMOVABLE) {
                CHAR m[160], n[96];
                DriveName(&Drives[i], n, sizeof(n));
                _snprintf(m, sizeof(m), "%s is ready to use.", n);
                SetStatus(m);
                ShPlaySound(SND_NOTIFY);
            }
        }
    }
    static ULONGLONG lastStatusCheck;
    if (Ex->Status[0] && ShTicks() >= Ex->StatusUntil && ShTicks() - lastStatusCheck > 500) {
        lastStatusCheck = ShTicks();
        Ex->Status[0] = 0;
        if (!w->Minimized) ShInvalidate(StatusRect(ShClientRect(w)));
    }
}

enum { CM_OPEN = 1, CM_RENAME, CM_DELETE, CM_NEWFOLDER, CM_NEWFILE, CM_REFRESH, CM_UP, CM_NOTEPAD, CM_CUT, CM_COPY,
       CM_PASTE, CM_PROPERTIES, CM_DRIVEPROPS, CM_FILEPROPS, CM_VIEW_ICONS, CM_VIEW_DETAILS, CM_SORT_NAME, CM_SORT_DATE, CM_SORT_TYPE,
       CM_SORT_SIZE, CM_SELECTALL, CM_SHORTCUT, CM_OPENUF, CM_NEWWINDOW, CM_EXTRACTALL, CM_EXTRACTHERE, CM_SENDZIP, CM_APEXZIP,
       CM_ZIPEXTRACTSEL };

/* a Computer window to open: the first one if it's closed, else another closed one (a new window,
   like Windows opening a folder from the desktop or the Start menu); all in use: the first */
static EXPLORER *NewExplorer(VOID)
{
    EXPLORER *e = NULL;
    for (int i = 0; i < MAX_EXPLORERS && !e; i++) if (!Explorers[i].W->Open) e = &Explorers[i];
    if (!e) return &Explorers[0];
    if (!e->Entries) e->Entries = ExAllocatePoolZero(NonPagedPool, sizeof(ENTRY) * MAX_ENTRIES, 'rpxE');
    /* a fresh window: Computer, nothing selected, no history; the view of the window it came from */
    e->Count = 0;
    e->CurPath[0] = 0;
    e->HistoryCount = 0;
    e->Selected = e->Anchor = -1;
    e->Scroll = 0;
    e->CompSel = -1;
    e->Renaming = FALSE;
    e->Status[0] = 0;
    e->Preview[0][0] = e->Preview[1][0] = e->Preview[2][0] = 0;
    e->View = Ex->View;
    e->SortBy = Ex->SortBy;
    strcpy(e->TitleBuf, "Computer");
    e->W->Title = e->TitleBuf;
    if (e != &Explorers[0]) {
        /* cascade it from the window it came from, like Windows */
        PSHWINDOW from = Ex->W->Open ? Ex->W : &ExplorerWindow;
        RECT wa = ShWorkArea(), r = from->Rect;
        LONG w = r.right - r.left, h = r.bottom - r.top;
        LONG x = r.left + 26, y = r.top + 26;
        if (x + w > wa.right || y + h > wa.bottom) { x = wa.left + 40 + (LONG)(e - Explorers) * 8; y = wa.top + 30 + (LONG)(e - Explorers) * 8; }
        e->W->Rect = MakeRect(x, y, w, h);
        e->W->Maximized = e->W->Minimized = e->W->Snapped = FALSE;
        e->W->Elevated = FALSE;
    }
    return e;
}

static VOID OpenExplorer(EXPLORER *e, PCWSTR Path)
{
    Ex = e;
    if (!e->W->Open) {
        ShOpenWindow(e->W);
        Ex = e;
        if (Path && Path[0]) Navigate(Path, FALSE);   /* the checks (disc in the drive, someone else's folder) */
    } else {
        ShOpenWindow(e->W);
        Ex = e;
        if (Path) Navigate(Path, TRUE);
    }
    ShBringToFront(e->W);
}

VOID ExplorerOpenFolder(PCWSTR Path) { OpenExplorer(NewExplorer(), Path); }

/* "Computer" from the desktop, the Start menu or Run: a new window when one is open already */
VOID ExplorerOpenNew(VOID) { OpenExplorer(NewExplorer(), NULL); }

/* the Computer window used last (file operations ask whether it runs as administrator) */
PSHWINDOW ExplorerActiveWindow(VOID) { return Ex->W ? Ex->W : &ExplorerWindow; }

/* Apex Guest Additions: the folder a drop at (X, Y) goes into, when that's a Computer window */
BOOLEAN ExplorerFolderAt(LONG X, LONG Y, PWCHAR Out, ULONG Chars)
{
    BOOLEAN inClient = FALSE;
    PSHWINDOW at = ShWindowAtPoint(X, Y, &inClient);
    for (int i = 0; i < MAX_EXPLORERS; i++) {
        EXPLORER *e = &Explorers[i];
        if (!e->W || at != e->W || !e->W->Open || e->W->Minimized || !inClient) continue;
        WCHAR d[260];
        if (DropTarget(e->W, X, Y, d, ARRAYSIZE(d), FALSE) != SH_DROP_FOLDER || wcslen(d) >= Chars) return FALSE;
        wcscpy(Out, d);
        return TRUE;
    }
    return FALSE;
}

/* files changed (a copy finished, something was deleted): every open Computer window looks again */
VOID ExplorerRefresh(VOID)
{
    EXPLORER *keep = Ex;
    for (int i = 0; i < MAX_EXPLORERS; i++) {
        Ex = &Explorers[i];
        if (Ex->W && Ex->W->Open && !Ex->Renaming) Reload();
    }
    Ex = keep;
}

static VOID ContextMenu(PSHWINDOW w, int id, LONG x, LONG y)
{
    Ex = Of(w);
    if (Ex->Renaming) CommitRename();
    Ex->PropsDrive = 0;
    Ex->MenuUf = -1;
    static SH_MENU_ITEM newm[3], viewm[2], sortm[4];
    newm[0] = (SH_MENU_ITEM){ "Folder", CM_NEWFOLDER };
    newm[1] = (SH_MENU_ITEM){ NULL, 0 };
    newm[2] = (SH_MENU_ITEM){ "Text Document", CM_NEWFILE };
    viewm[0] = (SH_MENU_ITEM){ "Large icons", CM_VIEW_ICONS, FALSE, Ex->View == VIEW_ICONS, .Radio = TRUE };
    viewm[1] = (SH_MENU_ITEM){ "Details", CM_VIEW_DETAILS, FALSE, Ex->View == VIEW_DETAILS, .Radio = TRUE };
    static const PCSTR sorts[] = { "Name", "Date modified", "Type", "Size" };
    for (int i = 0; i < 4; i++) sortm[i] = (SH_MENU_ITEM){ sorts[i], CM_SORT_NAME + i, FALSE, Ex->SortBy == (ULONG)i, .Radio = TRUE };
    LONG dv = id >= EL_NAV && id < EL_NAV + (int)NavCount() ? NavDrive((ULONG)(id - EL_NAV)) : -1;
    int nuf = id >= EL_NAV && id < EL_NAV + (int)NavCount() ? NavUserFolder((ULONG)(id - EL_NAV)) : -1;
    if ((id >= EL_TILE && id < EL_TILE + (int)DriveCount) || dv >= 0) {
        Ex->PropsDrive = id >= EL_TILE ? Drives[id - EL_TILE].Letter : Drives[dv].Letter;
        if (id >= EL_TILE) Ex->CompSel = 100 + (id - EL_TILE);
        static const SH_MENU_ITEM drive[] = { { "Open", CM_OPEN, .Bold = TRUE }, { NULL, 0 }, { "Refresh", CM_REFRESH },
                                              { NULL, 0 }, { "Properties", CM_DRIVEPROPS } };
        ShShowPopupMenu(w, drive, ARRAYSIZE(drive), x, y);
    } else if ((id >= EL_UFOLDER && id < EL_UFOLDER + UF_COUNT) || nuf >= 0) {
        Ex->MenuUf = nuf >= 0 ? nuf : id - EL_UFOLDER;
        if (id >= EL_UFOLDER) Ex->CompSel = Ex->MenuUf;
        static const SH_MENU_ITEM uf[] = { { "Open", CM_OPENUF, .Bold = TRUE } };
        ShShowPopupMenu(w, uf, ARRAYSIZE(uf), x, y);
    } else if (Ex->CurPath[0] && (id >= EL_ITEM || id == EL_CONTENT)) {
        if (id >= EL_ITEM && !Ex->Entries[id - EL_ITEM].Sel) SelectOnly(id - EL_ITEM);
        else if (id >= EL_ITEM) Ex->Selected = id - EL_ITEM;
        if (id == EL_CONTENT) { SelectNone(); Ex->Selected = -1; LoadPreview(); }
        ULONG n = SelCount();
        SH_MENU_ITEM m[20];
        ULONG k = 0;
        static SH_MENU_ITEM sendm[1];
        sendm[0] = (SH_MENU_ITEM){ "Compressed (zipped) folder", CM_SENDZIP };
        if (n && Ex->InZip) {
            ENTRY *e = &Ex->Entries[Ex->Selected];
            BOOLEAN one = n == 1;
            m[k++] = (SH_MENU_ITEM){ "Open", CM_OPEN, !one, .Bold = TRUE };
            m[k++] = (SH_MENU_ITEM){ IsDir(e) || !one ? "Extract..." : "Extract to...", CM_ZIPEXTRACTSEL };
            m[k++] = (SH_MENU_ITEM){ NULL, 0 };
            m[k++] = (SH_MENU_ITEM){ "Copy\tCtrl+C", CM_COPY };
            m[k++] = (SH_MENU_ITEM){ NULL, 0 };
            m[k++] = (SH_MENU_ITEM){ "Delete\tDel", CM_DELETE };
        } else if (n) {
            ENTRY *e = &Ex->Entries[Ex->Selected];
            BOOLEAN one = n == 1, file = one && !IsDir(e) && !e->Shortcut;
            BOOLEAN exe = one && !IsDir(e) && !_wcsicmp(Ext(e->Name), L"exe");
            BOOLEAN folder = one && IsDir(e), zip = one && IsZipEntry(e);
            m[k++] = (SH_MENU_ITEM){ "Open", CM_OPEN, !one, .Bold = TRUE };
            if (folder) m[k++] = (SH_MENU_ITEM){ "Open in new window", CM_NEWWINDOW };
            else if (zip) {
                m[k++] = (SH_MENU_ITEM){ "Open with ApexZIP", CM_APEXZIP };
                m[k++] = (SH_MENU_ITEM){ "Extract All...", CM_EXTRACTALL };
            } else m[k++] = (SH_MENU_ITEM){ "Open with Notepad", CM_NOTEPAD, !file };
            m[k++] = (SH_MENU_ITEM){ NULL, 0 };
            m[k++] = (SH_MENU_ITEM){ "Send to", 0, .Sub = sendm, .SubCount = 1, .Disabled = OnCd() };
            m[k++] = (SH_MENU_ITEM){ NULL, 0 };
            m[k++] = (SH_MENU_ITEM){ "Cut\tCtrl+X", CM_CUT };
            m[k++] = (SH_MENU_ITEM){ "Copy\tCtrl+C", CM_COPY };
            m[k++] = (SH_MENU_ITEM){ NULL, 0 };
            m[k++] = (SH_MENU_ITEM){ "Create shortcut on desktop", CM_SHORTCUT, !exe };
            m[k++] = (SH_MENU_ITEM){ NULL, 0 };
            m[k++] = (SH_MENU_ITEM){ "Delete\tDel", CM_DELETE };
            m[k++] = (SH_MENU_ITEM){ "Rename\tF2", CM_RENAME, !one };
            m[k++] = (SH_MENU_ITEM){ NULL, 0 };
            m[k++] = (SH_MENU_ITEM){ "Properties\tAlt+Enter", CM_FILEPROPS, !one };
        } else {
            m[k++] = (SH_MENU_ITEM){ "View", 0, .Sub = viewm, .SubCount = 2 };
            m[k++] = (SH_MENU_ITEM){ "Sort by", 0, .Sub = sortm, .SubCount = 4 };
            m[k++] = (SH_MENU_ITEM){ "Refresh\tF5", CM_REFRESH };
            m[k++] = (SH_MENU_ITEM){ NULL, 0 };
            m[k++] = (SH_MENU_ITEM){ "Paste\tCtrl+V", CM_PASTE, !ShFileClipboardHas() };
            m[k++] = (SH_MENU_ITEM){ NULL, 0 };
            if (Ex->InZip) m[k++] = (SH_MENU_ITEM){ "Extract All...", CM_EXTRACTALL };
            else m[k++] = (SH_MENU_ITEM){ "New", 0, .Sub = newm, .SubCount = 3 };
            m[k++] = (SH_MENU_ITEM){ "Select all\tCtrl+A", CM_SELECTALL, !Ex->Count };
            m[k++] = (SH_MENU_ITEM){ NULL, 0 };
            m[k++] = (SH_MENU_ITEM){ "Up one level", CM_UP };
            if (!Ex->InZip) m[k++] = (SH_MENU_ITEM){ "Properties", CM_PROPERTIES };
        }
        ShShowPopupMenu(w, m, k, x, y);
    } else if (!Ex->CurPath[0] && id == EL_CONTENT) {
        static const SH_MENU_ITEM comp[] = { { "Refresh", CM_REFRESH, FALSE } };
        ShShowPopupMenu(w, comp, ARRAYSIZE(comp), x, y);
    }
    ShInvalidateWindow(w);
}

static VOID MenuCommand(PSHWINDOW w, int Cmd)
{
    Ex = Of(w);
    switch (Cmd) {
    case CM_CUT: ClipSelected(TRUE); break;
    case CM_COPY: ClipSelected(FALSE); break;
    case CM_PASTE: Paste(); break;
    case CM_SELECTALL: SelectAll(); break;
    case CM_DRIVEPROPS: ShShowDriveProperties(Ex->PropsDrive); return;
    case CM_PROPERTIES: if (Ex->CurPath[0]) ShShowDriveProperties(Ex->CurPath[0]); return;
    case CM_FILEPROPS:
        if (Ex->CurPath[0] && !Ex->InZip && Ex->Selected >= 0 && (ULONG)Ex->Selected < Ex->Count) { WCHAR p[260]; EntryPath((ULONG)Ex->Selected, p, ARRAYSIZE(p)); ShShowFileProperties(p); }
        return;
    case CM_OPENUF: OpenUserFolder(Ex->MenuUf); break;
    case CM_NEWWINDOW:
        if (Ex->Selected >= 0 && (ULONG)Ex->Selected < Ex->Count && IsDir(&Ex->Entries[Ex->Selected])) {
            WCHAR p[260];
            EntryPath((ULONG)Ex->Selected, p, ARRAYSIZE(p));
            EXPLORER *e = NewExplorer();
            if (e != Ex) { OpenExplorer(e, p); return; }
            Navigate(p, TRUE);
        }
        break;
    case CM_OPEN:
        if (Ex->PropsDrive) {                                          /* a drive's menu */
            WCHAR root[] = L"X:\\";
            root[0] = Ex->PropsDrive;
            Ex->PropsDrive = 0;
            Navigate(root, TRUE);
        } else OpenSelected();
        break;
    case CM_RENAME: BeginRename(); break;
    case CM_EXTRACTALL:
        if (Ex->InZip) ShExtractAllPrompt(w, Ex->ZipFile);
        else if (Ex->Selected >= 0 && (ULONG)Ex->Selected < Ex->Count) { WCHAR p[260]; EntryPath((ULONG)Ex->Selected, p, ARRAYSIZE(p)); ShExtractAllPrompt(w, p); }
        return;
    case CM_APEXZIP:
        if (Ex->Selected >= 0 && (ULONG)Ex->Selected < Ex->Count) { WCHAR p[260]; EntryPath((ULONG)Ex->Selected, p, ARRAYSIZE(p)); ApexZipOpenFile(p); }
        return;
    case CM_SENDZIP: {
        static WCHAR buf[FO_MAX_ITEMS][260];
        PCWSTR p[FO_MAX_ITEMS];
        ULONG n = SelPaths(buf, p, FO_MAX_ITEMS);
        if (n) ShCompressItems(w, p, n);
        return;
    }
    case CM_ZIPEXTRACTSEL:
        if (Ex->InZip) ZipExtractSelected(w);
        return;
    case CM_NOTEPAD:
        if (Ex->Selected >= 0 && (ULONG)Ex->Selected < Ex->Count) {
            WCHAR p[260];
            EntryPath((ULONG)Ex->Selected, p, ARRAYSIZE(p));
            NotepadOpenFile(p);
            return;
        }
        break;
    case CM_SHORTCUT:
        if (Ex->Selected >= 0 && (ULONG)Ex->Selected < Ex->Count) {
            WCHAR p[260];
            CHAR target[300], name[128];
            EntryPath((ULONG)Ex->Selected, p, ARRAYSIZE(p));
            ShUtf16ToUtf8(target, sizeof(target), p, (ULONG)wcslen(p));
            strncpy(name, Ex->Entries[Ex->Selected].Utf8, sizeof(name) - 1);
            name[sizeof(name) - 1] = 0;
            PCHAR dot = strrchr(name, '.');
            if (dot) *dot = 0;
            if (NT_SUCCESS(ShCreateDesktopShortcut(name, target))) SetStatus("A shortcut is on the desktop.");
            else ShErrorBox(w, "Create Shortcut", "The shortcut couldn't be made: the desktop folder isn't available.");
        }
        break;
    case CM_DELETE: DeleteSelected(); break;
    case CM_NEWFOLDER: CreateItem(TRUE); break;
    case CM_NEWFILE: CreateItem(FALSE); break;
    case CM_UP: GoUp(); break;
    case CM_REFRESH: Reload(); break;
    case CM_VIEW_ICONS: case CM_VIEW_DETAILS: Ex->View = Cmd == CM_VIEW_ICONS ? VIEW_ICONS : VIEW_DETAILS; Ex->Scroll = 0; EnsureVisible(); break;
    case CM_SORT_NAME: case CM_SORT_DATE: case CM_SORT_TYPE: case CM_SORT_SIZE: Ex->SortBy = (ULONG)(Cmd - CM_SORT_NAME); Reload(); break;
    default: break;
    }
    ShInvalidateWindow(w);
}

static VOID Opened(PSHWINDOW w)
{
    Ex = Of(w);
    ULONGLONG t0 = KeQueryTickCount();
    if (IoQueryDriveKind('C') == DRIVE_KIND_FIXED) ShEnsureUserFolders();
    ULONGLONG t1 = KeQueryTickCount();
    Ex->SeenGen = IoDriveGeneration;                     /* loaded now: the first tick needn't load it again */
    Reload();
    DbgPrint("Explorer: opened in %u ms (user folders checked in %u ms)\n", (ULONG)(KeQueryTickCount() - t0), (ULONG)(t1 - t0));
}

VOID ExplorerInitialize(VOID)
{
    for (int i = 0; i < MAX_EXPLORERS; i++) {
        EXPLORER *e = &Explorers[i];
        SHWINDOW *w = i ? &MoreWindows[i - 1] : &ExplorerWindow;
        e->W = w;
        e->Selected = e->Anchor = -1;
        e->View = VIEW_ICONS;
        e->SortBy = SORT_NAME;
        e->CompSel = -1;
        e->BandRow = -1;
        e->MenuUf = -1;
        e->SeenGen = (ULONG)-1;
        strcpy(e->TitleBuf, "Computer");
        w->Title = e->TitleBuf;
        w->Icon = ShIcons.Pc;
        w->Rect = MakeRect(250, 52, 760, 540);
        w->MinW = 680;
        w->MinH = 420;
        w->ContextMenu = ContextMenu;
        w->MenuCommand = MenuCommand;
        w->Paint = Paint;
        w->HitTest = HitTest;
        w->Click = Click;
        w->Drag = Drag;
        w->Key = Key;
        w->Wheel = Wheel;
        w->Tick = Tick;
        w->Opened = Opened;
        ShSetDropTarget(w, DropTarget);
        if (i) ShRegisterWindow(w);            /* the shell registers the first one itself */
    }
    Explorers[0].Entries = ExAllocatePoolZero(NonPagedPool, sizeof(ENTRY) * MAX_ENTRIES, 'rpxE');
}
