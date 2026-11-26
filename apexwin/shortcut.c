/*
 * shortcut.c - shortcuts: small files (Name.lnk) that start a program, like Windows' .lnk.
 *
 * An ApexOS shortcut is text:
 *
 *     [Shortcut]
 *     Target=write.exe                (what Run would take: a program's name or a path)
 *     Name=Apex Write
 *
 * Installing a program puts one on the desktop; the Start menu's right-click menu and
 * "Send to desktop" make more. Double-clicking one starts its target. Its picture is the
 * target's icon with the little arrow in the corner.
 */
#include "shell.h"

BOOLEAN ShIsShortcutName(PCWSTR Name)
{
    SIZE_T n = wcslen(Name);
    return n > 4 && !_wcsicmp(Name + n - 4, L".lnk");
}

/* the file's Target= line */
BOOLEAN ShReadShortcut(PCWSTR Path, PCHAR Target, ULONG Size)
{
    PCHAR data;
    ULONG len;
    if (!Size || !NT_SUCCESS(IoReadWholeFile(Path, (PVOID *)&data, &len))) return FALSE;
    BOOLEAN ok = FALSE;
    for (ULONG i = 0; i + 7 < len && !ok; i++) {
        if ((i == 0 || data[i - 1] == '\n') && !_strnicmp(data + i, "Target=", 7)) {
            ULONG j = i + 7, n = 0;
            while (j < len && data[j] != '\r' && data[j] != '\n' && n + 1 < Size) Target[n++] = data[j++];
            Target[n] = 0;
            ok = n > 0;
        }
    }
    ExFreePool(data);
    return ok;
}

/* a free "Name.lnk" in Dir (Name (2).lnk when that's taken) */
NTSTATUS ShCreateShortcut(PCWSTR Dir, PCSTR Name, PCSTR Target)
{
    WCHAR base[96], file[128], path[300];
    RtlAnsiToUnicode(base, ARRAYSIZE(base), Name);
    for (PWCHAR p = base; *p; p++) if (wcschr(L"\\/:*?\"<>|", *p)) *p = '_';
    for (ULONG k = 1; k < 50; k++) {
        if (k == 1) _snwprintf(file, ARRAYSIZE(file), L"%s.lnk", base);
        else _snwprintf(file, ARRAYSIZE(file), L"%s (%u).lnk", base, k);
        ShJoinPath(path, ARRAYSIZE(path), Dir, file);
        HANDLE h;
        if (NT_SUCCESS(ZwOpenFile(&h, path, 0))) {
            /* the same shortcut already there: nothing to do */
            CHAR t[260];
            ZwClose(h);
            if (ShReadShortcut(path, t, sizeof(t)) && !_stricmp(t, Target)) return STATUS_SUCCESS;
            continue;
        }
        CHAR text[600];
        int len = _snprintf(text, sizeof(text), "[Shortcut]\r\nTarget=%s\r\nName=%s\r\n", Target, Name);
        return IoWriteWholeFile(path, text, (ULONG)len);
    }
    return STATUS_OBJECT_NAME_COLLISION;
}

NTSTATUS ShCreateDesktopShortcut(PCSTR Name, PCSTR Target)
{
    WCHAR desk[260];
    if (!ShGetDesktopPath(desk, ARRAYSIZE(desk), TRUE)) return STATUS_OBJECT_PATH_NOT_FOUND;
    NTSTATUS st = ShCreateShortcut(desk, Name, Target);
    if (NT_SUCCESS(st)) ShFilesChanged();
    return st;
}

/* every shortcut in Dir whose target is Target goes (a program was uninstalled) */
VOID ShDeleteShortcutsTo(PCWSTR Dir, PCSTR Target)
{
    HANDLE h;
    if (!NT_SUCCESS(ZwOpenFile(&h, Dir, FILE_DIRECTORY_FILE))) return;
    PUCHAR buf = ExAllocatePoolWithTag(NonPagedPool, 4096, 'knlS');
    WCHAR gone[16][128];
    ULONG n = 0, got;
    BOOLEAN restart = TRUE;
    while (buf && n < 16 && NT_SUCCESS(ZwQueryDirectoryFile(h, buf, 4096, FALSE, restart, &got))) {
        restart = FALSE;
        PFILE_DIRECTORY_INFORMATION d = (PFILE_DIRECTORY_INFORMATION)buf;
        for (;;) {
            WCHAR name[128];
            ULONG l = MIN(d->FileNameLength / 2, 127u);
            memcpy(name, d->FileName, l * 2);
            name[l] = 0;
            if (ShIsShortcutName(name) && n < 16) wcscpy(gone[n++], name);
            if (!d->NextEntryOffset) break;
            d = (PFILE_DIRECTORY_INFORMATION)((PUCHAR)d + d->NextEntryOffset);
        }
    }
    if (buf) ExFreePool(buf);
    ZwClose(h);
    for (ULONG i = 0; i < n; i++) {
        WCHAR p[300];
        CHAR t[260];
        ShJoinPath(p, ARRAYSIZE(p), Dir, gone[i]);
        if (ShReadShortcut(p, t, sizeof(t)) && !_stricmp(t, Target)) ZwDeleteFile(p);
    }
}

VOID ShOpenShortcut(PSHWINDOW Owner, PCWSTR Path)
{
    CHAR t[260];
    if (!ShReadShortcut(Path, t, sizeof(t))) { ShErrorBox(Owner, "Shortcut", "This shortcut is damaged: it doesn't say what to start."); return; }
    if (!ShLaunch(t)) {
        CHAR m[400];
        _snprintf(m, sizeof(m), "The item \"%s\" that this shortcut refers to has been changed or moved, so this shortcut "
                  "no longer works.\n\nIf the program was uninstalled, you can delete the shortcut.", t);
        ShErrorBox(Owner, "Problem with Shortcut", m);
    }
}

/* the target's picture, remembered per file (the desktop paints often) */
static struct { WCHAR Path[260]; PAPXIMAGE Big, Small; ULONG Gen; } Cache[48];
static ULONG CacheNext, CacheGen = 1;

VOID ShShortcutsChanged(VOID) { CacheGen++; }

PAPXIMAGE ShShortcutIcon(PCWSTR Path, BOOLEAN Big)
{
    for (ULONG i = 0; i < ARRAYSIZE(Cache); i++)
        if (Cache[i].Gen == CacheGen && !_wcsicmp(Cache[i].Path, Path)) return Big ? Cache[i].Big : Cache[i].Small;
    PAPXIMAGE big = ShIcons.Setup, small = ShIcons.Setup16;
    CHAR t[260], icon[40] = "";
    {   /* Icon=: a picture chosen in Properties */
        PCHAR data;
        ULONG len;
        if (NT_SUCCESS(IoReadWholeFile(Path, (PVOID *)&data, &len))) {
            for (ULONG i = 0; i + 5 < len; i++)
                if ((i == 0 || data[i - 1] == '\n') && !_strnicmp(data + i, "Icon=", 5)) {
                    ULONG j = i + 5, n = 0;
                    while (j < len && data[j] != '\r' && data[j] != '\n' && n + 1 < sizeof(icon)) icon[n++] = data[j++];
                    icon[n] = 0;
                    break;
                }
            ExFreePool(data);
        }
    }
    if (icon[0] && ShNamedIcon(icon, TRUE)) { big = ShNamedIcon(icon, TRUE); small = ShNamedIcon(icon, FALSE); }
    else if (ShReadShortcut(Path, t, sizeof(t))) {
        const SH_PROGRAM *p = ShFindProgram(t);
        if (p && p->Icon && *p->Icon) { big = *p->Icon; small = *p->Icon; }
        else {
            /* a path: the kind of thing it points at */
            SIZE_T n = strlen(t);
            if (n > 4 && !_stricmp(t + n - 4, ".exe")) { big = ShIcons.Setup; small = ShIcons.Setup16; }
            else if (n && t[n - 1] == '\\') { big = ShIcons.Folder; small = ShIcons.Folder16; }
        }
    }
    ULONG i = CacheNext++ % ARRAYSIZE(Cache);
    wcsncpy(Cache[i].Path, Path, 259);
    Cache[i].Big = big;
    Cache[i].Small = small;
    Cache[i].Gen = CacheGen;
    return Big ? big : small;
}

/* the shortcut arrow: a white square with a blue curved arrow, in the bottom-left corner */
VOID ShDrawShortcutArrow(PSURFACE s, RECT Icon)
{
    LONG sz = MAX(9, (Icon.right - Icon.left) * 3 / 8);
    RECT b = MakeRect(Icon.left, Icon.bottom - sz, sz, sz);
    GdiFillRect(s, b, RGB(255, 255, 255));
    GdiRoundFrame(s, b, 0, RGB(120, 130, 145));
    /* the arrow: a stem going up and right, and its head */
    LONG x0 = b.left + sz / 4, y0 = b.bottom - sz / 4, x1 = b.right - sz / 4, y1 = b.top + sz / 4;
    LONG th = MAX(1, sz / 8);
    for (LONG k = 0; k <= x1 - x0; k++) {
        LONG x = x0 + k, y = y0 - k * (y0 - y1) / MAX(1, x1 - x0);
        GdiFillRect(s, MakeRect(x - th / 2, y - th / 2, th + 1, th + 1), RGB(30, 90, 200));
    }
    GdiFillRect(s, MakeRect(x1 - sz / 3, y1 - th / 2, sz / 3 + 1, th + 1), RGB(30, 90, 200));
    GdiFillRect(s, MakeRect(x1 - th / 2, y1, th + 1, sz / 3), RGB(30, 90, 200));
}

/* ---------------------------------------------------------------- the Startup folders (Milestone 38)
 * Like Windows' Startup folders: every shortcut in the account's Startup folder
 * (C:\Users\<name>\Startup) and in everyone's (\SystemRoot\STARTUP) starts when the desktop
 * appears after signing in. ApexOS Embedded's Theater POS starts this way. */
static const WCHAR AllUsersStartup[] = L"\\SystemRoot\\STARTUP";

static BOOLEAN StartupDir(BOOLEAN AllUsers, PWCHAR Out, ULONG Chars, BOOLEAN Create)
{
    if (!AllUsers) return ShGetUserFolder(L"Startup", Out, Chars, Create);
    if (Chars <= wcslen(AllUsersStartup)) return FALSE;
    wcscpy(Out, AllUsersStartup);
    if (Create) {
        HANDLE h;
        if (!NT_SUCCESS(ZwCreateFile(&h, Out, FILE_OPEN_IF, FILE_DIRECTORY_FILE, 0, NULL))) return FALSE;
        ZwClose(h);
    }
    return TRUE;
}

/* the shortcuts in Dir, up to Max names */
static ULONG ListShortcuts(PCWSTR Dir, WCHAR (*Names)[128], ULONG Max)
{
    HANDLE h;
    if (!NT_SUCCESS(ZwOpenFile(&h, Dir, FILE_DIRECTORY_FILE))) return 0;
    PUCHAR buf = ExAllocatePoolWithTag(NonPagedPool, 4096, 'knlS');
    ULONG n = 0, got;
    BOOLEAN restart = TRUE;
    while (buf && n < Max && NT_SUCCESS(ZwQueryDirectoryFile(h, buf, 4096, FALSE, restart, &got))) {
        restart = FALSE;
        PFILE_DIRECTORY_INFORMATION d = (PFILE_DIRECTORY_INFORMATION)buf;
        for (;;) {
            ULONG l = MIN(d->FileNameLength / 2, 127u);
            memcpy(Names[n], d->FileName, l * 2);
            Names[n][l] = 0;
            if (ShIsShortcutName(Names[n]) && n < Max - 1) n++;
            if (!d->NextEntryOffset || n >= Max) break;
            d = (PFILE_DIRECTORY_INFORMATION)((PUCHAR)d + d->NextEntryOffset);
        }
    }
    if (buf) ExFreePool(buf);
    ZwClose(h);
    return n;
}

VOID ShRunStartupFolders(VOID)
{
    static WCHAR names[16][128];
    for (int all = 1; all >= 0; all--) {
        WCHAR dir[260];
        if (!StartupDir(all != 0, dir, ARRAYSIZE(dir), FALSE)) continue;
        ULONG n = ListShortcuts(dir, names, ARRAYSIZE(names));
        for (ULONG i = 0; i < n; i++) {
            WCHAR p[300];
            CHAR t[260];
            ShJoinPath(p, ARRAYSIZE(p), dir, names[i]);
            if (!ShReadShortcut(p, t, sizeof(t))) continue;
            DbgPrint("Shell: Startup: %s (%s)\n", t, all ? "everyone" : "this account");
            ShLaunch(t);
        }
    }
}

/* is Target in a Startup folder? */
BOOLEAN ShStartupHas(BOOLEAN AllUsers, PCSTR Target)
{
    static WCHAR names[16][128];
    WCHAR dir[260];
    if (!StartupDir(AllUsers, dir, ARRAYSIZE(dir), FALSE)) return FALSE;
    ULONG n = ListShortcuts(dir, names, ARRAYSIZE(names));
    for (ULONG i = 0; i < n; i++) {
        WCHAR p[300];
        CHAR t[260];
        ShJoinPath(p, ARRAYSIZE(p), dir, names[i]);
        if (ShReadShortcut(p, t, sizeof(t)) && !_stricmp(t, Target)) return TRUE;
    }
    return FALSE;
}

/* puts Target in (or takes it out of) a Startup folder */
NTSTATUS ShSetStartup(BOOLEAN AllUsers, PCSTR Name, PCSTR Target, BOOLEAN On)
{
    WCHAR dir[260];
    if (!StartupDir(AllUsers, dir, ARRAYSIZE(dir), On)) return STATUS_OBJECT_PATH_NOT_FOUND;
    if (!On) { ShDeleteShortcutsTo(dir, Target); return STATUS_SUCCESS; }
    return ShCreateShortcut(dir, Name, Target);
}
