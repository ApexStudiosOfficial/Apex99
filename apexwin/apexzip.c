/*
 * apexzip.c - ApexZIP (Milestone 33): .zip archives, the way the classic archivers did it - a
 * toolbar of big buttons (New, Open, Add, Extract, View, Delete, Test), every file in the archive
 * in one list with its size, packed size, ratio and folder, files dragged in to add them.
 *
 * The work itself (adding, extracting, deleting, testing) runs as a job on a thread of its own with
 * a progress window, shared with File Explorer's compressed folders (explorer.c) and Send to >
 * Compressed (zipped) folder. Adding to or deleting from an archive writes a new one beside it
 * (entries kept are copied as they are, not unpacked) and swaps it in at the end, so a cancelled
 * or failed job leaves the archive as it was.
 */
#include "shell.h"

/* ================================================================ helpers */
BOOLEAN ShIsZipFileName(PCWSTR Name)
{
    SIZE_T n = wcslen(Name);
    return n > 4 && !_wcsicmp(Name + n - 4, L".zip");
}

static BOOLEAN IsFile(PCWSTR Path)
{
    HANDLE h;
    if (!NT_SUCCESS(ZwOpenFile(&h, Path, FILE_NON_DIRECTORY_FILE))) return FALSE;
    ZwClose(h);
    return TRUE;
}

static BOOLEAN IsFolder(PCWSTR Path)
{
    HANDLE h;
    if (!NT_SUCCESS(ZwOpenFile(&h, Path, FILE_DIRECTORY_FILE))) return FALSE;
    ZwClose(h);
    return TRUE;
}

/* "C:\Docs\Photos.zip\2024\May" -> "C:\Docs\Photos.zip" and "2024/May/" ("" at the archive's top) */
BOOLEAN ShSplitZipPath(PCWSTR Path, PWCHAR Zip, ULONG Chars, PCHAR Inner, ULONG InnerSize)
{
    SIZE_T n = wcslen(Path);
    if (n < 7 || n >= 260) return FALSE;
    WCHAR p[260];
    wcscpy(p, Path);
    for (SIZE_T i = 7; i <= n; i++) {
        if (p[i] != '\\' && p[i]) continue;
        if (_wcsnicmp(p + i - 4, L".zip", 4)) continue;
        WCHAR keep = p[i];
        p[i] = 0;
        BOOLEAN zip = IsFile(p);
        if (zip) {
            if (Zip) { wcsncpy(Zip, p, Chars - 1); Zip[Chars - 1] = 0; }
            if (Inner) {
                Inner[0] = 0;
                if (keep && Path[i + 1]) {
                    ULONG m = ShUtf16ToUtf8(Inner, InnerSize - 1, Path + i + 1, (ULONG)wcslen(Path + i + 1));
                    for (ULONG k = 0; k < m; k++) if (Inner[k] == '\\') Inner[k] = '/';
                    while (m && Inner[m - 1] == '/') m--;
                    if (m + 1 < InnerSize) { Inner[m++] = '/'; Inner[m] = 0; }
                }
            }
            return TRUE;
        }
        p[i] = keep;
    }
    return FALSE;
}

static VOID LeafUtf8(PCSTR Name, PCHAR Out, ULONG Size)
{
    SIZE_T n = strlen(Name);
    while (n && Name[n - 1] == '/') n--;
    SIZE_T s = n;
    while (s && Name[s - 1] != '/') s--;
    SIZE_T len = MIN(n - s, (SIZE_T)Size - 1);
    memcpy(Out, Name + s, len);
    Out[len] = 0;
}

static BOOLEAN NameMatches(PCSTR Name, PCSTR Sel)
{
    SIZE_T n = strlen(Sel);
    if (!n) return TRUE;
    if (Sel[n - 1] == '/') return !_strnicmp(Name, Sel, n);
    return !_stricmp(Name, Sel);
}

/* the job's temporary file beside the archive becomes the archive */
static NTSTATUS SwapIn(PCWSTR Tmp, PCWSTR Zip)
{
    NTSTATUS st = ZwDeleteFile(Zip);
    if (!NT_SUCCESS(st)) return st;
    HANDLE h;
    st = ZwOpenFile(&h, Tmp, 0);
    if (!NT_SUCCESS(st)) return st;
    UCHAR buf[sizeof(FILE_RENAME_INFORMATION) + 520];
    FILE_RENAME_INFORMATION *r = (FILE_RENAME_INFORMATION *)buf;
    r->ReplaceIfExists = TRUE;
    r->RootDirectory = NULL;
    PCWSTR rel = Zip + 2;
    r->FileNameLength = (ULONG)wcslen(rel) * 2;
    memcpy(r->FileName, rel, r->FileNameLength + 2);
    st = ZwSetInformationFile(h, r, sizeof(buf), FileRenameInformation);
    ZwClose(h);
    return st;
}

BOOLEAN ShZipTempFolder(PCWSTR Sub, PWCHAR Out, ULONG Chars)
{
    _snwprintf(Out, Chars, L"C:\\ApexOS\\Temp\\ApexZIP\\%s", Sub);
    return NT_SUCCESS(ZipMakeFolders(Out, TRUE));
}

/* ================================================================ the job */
enum { ZJ_ADD, ZJ_EXTRACT, ZJ_DELETE, ZJ_TEST };
enum { JP_IDLE, JP_RUN, JP_DONE };

typedef struct { WCHAR Path[260]; CHAR Name[260]; BOOLEAN Dir; ULONGLONG Size; } ZITEM;
#define MAX_ITEMS 20000

static struct {
    int Kind;
    WCHAR Zip[260], Dest[260];
    WCHAR (*Paths)[260];
    ULONG PathCount;
    CHAR (*Names)[260];
    ULONG NameCount;
    CHAR Prefix[260], Strip[260];
    int Level;
    BOOLEAN KeepPaths;
    ZIPJOB_DONE Done;
    PVOID Ctx;
    volatile int Phase;
    volatile BOOLEAN Cancel;
    volatile ULONGLONG Total, Bytes;
    volatile ULONG Files, FilesDone;
    FAST_MUTEX Lock;
    CHAR Cur[200];
    NTSTATUS Status;
    CHAR Message[480];
    BOOLEAN MessageIsInfo;
    ULONG Errors;
    ULONGLONG Start, LastPaint;
    CHAR Title[64];
    ZITEM *Items;
    ULONG ItemCount;
} Zj;

SHWINDOW ZipJobWindow;

static VOID SetCur(PCSTR Name)
{
    CHAR leaf[200];
    LeafUtf8(Name, leaf, sizeof(leaf));
    ExAcquireFastMutex(&Zj.Lock);
    strcpy(Zj.Cur, leaf);
    ExReleaseFastMutex(&Zj.Lock);
}

static BOOLEAN Progress(PVOID Ctx, ULONGLONG Bytes)
{
    UNREFERENCED_PARAMETER(Ctx);
    Zj.Bytes += Bytes;
    return !Zj.Cancel;
}

static VOID Problem(PCSTR Name, NTSTATUS St)
{
    Zj.Errors++;
    if (Zj.Message[0]) return;
    CHAR why[120], leaf[160];
    if (St == STATUS_ACCESS_DENIED && Zj.Kind != ZJ_ADD) strcpy(why, "It's protected with a password, which ApexZIP can't open yet.");
    else if (St == STATUS_NOT_SUPPORTED) strcpy(why, "It's packed with a method ApexZIP doesn't know (only Stored and Deflated are supported).");
    else if (St == STATUS_CRC_ERROR) strcpy(why, "Its contents don't match its checksum: the archive is damaged.");
    else ShStatusText(St, why, sizeof(why));
    LeafUtf8(Name, leaf, sizeof(leaf));
    _snprintf(Zj.Message, sizeof(Zj.Message), "\"%s\" couldn't be %s.\n\n%s", leaf,
              Zj.Kind == ZJ_ADD ? "added" : Zj.Kind == ZJ_TEST ? "read" : "extracted", why);
}

/* what's being added: each file and folder under each path, named from the path's own folder */
static VOID Gather(PCWSTR Path, PCSTR Name, ULONG Depth)
{
    if (Depth > 24 || Zj.ItemCount >= MAX_ITEMS || Zj.Cancel) return;
    if (!_wcsicmp(Path, Zj.Zip)) return;                              /* never the archive itself */
    BOOLEAN dir = IsFolder(Path);
    ZITEM *it = &Zj.Items[Zj.ItemCount++];
    memset(it, 0, sizeof(*it));
    wcsncpy(it->Path, Path, 259);
    _snprintf(it->Name, sizeof(it->Name), "%s%s", Name, dir ? "/" : "");
    it->Dir = dir;
    if (!dir) {
        HANDLE h;
        FILE_STANDARD_INFORMATION si;
        if (NT_SUCCESS(ZwOpenFile(&h, Path, 0))) {
            if (NT_SUCCESS(ZwQueryInformationFile(h, &si, sizeof(si), FileStandardInformation))) it->Size = si.EndOfFile.QuadPart;
            ZwClose(h);
        }
        Zj.Total += it->Size;
        Zj.Files++;
        return;
    }
    HANDLE h;
    if (!NT_SUCCESS(ZwOpenFile(&h, Path, FILE_DIRECTORY_FILE))) return;
    PUCHAR buf = ExAllocatePoolWithTag(NonPagedPool, 4096, 'jZpA');
    PWCHAR child = ExAllocatePoolWithTag(NonPagedPool, 520, 'jZpA');
    PCHAR cname = ExAllocatePoolWithTag(NonPagedPool, 520, 'jZpA');
    BOOLEAN restart = TRUE;
    ULONG got;
    while (buf && child && cname && !Zj.Cancel && NT_SUCCESS(ZwQueryDirectoryFile(h, buf, 4096, FALSE, restart, &got))) {
        restart = FALSE;
        PFILE_DIRECTORY_INFORMATION d = (PFILE_DIRECTORY_INFORMATION)buf;
        for (;;) {
            WCHAR leaf[128];
            ULONG n = MIN(d->FileNameLength / 2, 127u);
            memcpy(leaf, d->FileName, n * 2);
            leaf[n] = 0;
            if (!(leaf[0] == '.' && (!leaf[1] || (leaf[1] == '.' && !leaf[2])))) {
                ShJoinPath(child, 260, Path, leaf);
                CHAR l8[260];
                ShUtf16ToUtf8(l8, sizeof(l8), leaf, n);
                _snprintf(cname, 260, "%s/%s", Name, l8);
                Gather(child, cname, Depth + 1);
            }
            if (!d->NextEntryOffset) break;
            d = (PFILE_DIRECTORY_INFORMATION)((PUCHAR)d + d->NextEntryOffset);
        }
    }
    if (buf) ExFreePool(buf);
    if (child) ExFreePool(child);
    if (cname) ExFreePool(cname);
    ZwClose(h);
}

static VOID JobAdd(VOID)
{
    Zj.Items = ExAllocatePoolWithTag(NonPagedPool, sizeof(ZITEM) * MAX_ITEMS, 'jZpA');
    if (!Zj.Items) { Zj.Status = STATUS_NO_MEMORY; return; }
    for (ULONG i = 0; i < Zj.PathCount && !Zj.Cancel; i++) {
        CHAR leaf[260], name[260];
        PCWSTR l = ShLeafName(Zj.Paths[i]);
        ShUtf16ToUtf8(leaf, sizeof(leaf), l, (ULONG)wcslen(l));
        _snprintf(name, sizeof(name), "%s%s", Zj.Prefix, leaf);
        Gather(Zj.Paths[i], name, 0);
    }
    if (Zj.Cancel) { Zj.Status = STATUS_CANCELLED; return; }
    PAPX_ZIP old = NULL;
    BOOLEAN existing = IsFile(Zj.Zip);
    if (existing) {
        Zj.Status = ZipOpen(Zj.Zip, &old);
        if (!NT_SUCCESS(Zj.Status)) { Problem("the archive", Zj.Status); Zj.Errors = 0; return; }
    }
    WCHAR tmp[270];
    _snwprintf(tmp, ARRAYSIZE(tmp), L"%s.tmp~", Zj.Zip);
    PAPX_ZIP_WRITER w;
    Zj.Status = ZipCreate(existing ? tmp : Zj.Zip, &w);
    if (!NT_SUCCESS(Zj.Status)) { ZipClose(old); return; }
    /* what's there already, unless it's being replaced */
    for (ULONG i = 0; old && i < old->Count && !Zj.Cancel; i++) {
        BOOLEAN replaced = FALSE;
        for (ULONG k = 0; k < Zj.ItemCount && !replaced; k++) replaced = !_stricmp(old->Entries[i].Name, Zj.Items[k].Name);
        if (replaced) continue;
        NTSTATUS st = ZipCopyEntry(w, old, i, NULL);
        if (!NT_SUCCESS(st)) { Zj.Status = st; break; }
    }
    /* then the new ones */
    for (ULONG k = 0; k < Zj.ItemCount && !Zj.Cancel && NT_SUCCESS(Zj.Status); k++) {
        ZITEM *it = &Zj.Items[k];
        SetCur(it->Name);
        if (it->Dir) { ZipAddFolder(w, it->Name, NULL); continue; }
        ULONGLONG before = Zj.Bytes;
        NTSTATUS st = ZipAddFile(w, it->Name, it->Path, Zj.Level, Progress, NULL);
        if (st == STATUS_CANCELLED) break;
        if (!NT_SUCCESS(st)) {
            Problem(it->Name, st);
            Zj.Bytes = before + it->Size;
        }
        Zj.FilesDone++;
    }
    NTSTATUS fin = ZipFinish(w, !Zj.Cancel && NT_SUCCESS(Zj.Status));
    if (NT_SUCCESS(Zj.Status)) Zj.Status = Zj.Cancel ? STATUS_CANCELLED : fin;
    ZipClose(old);
    if (existing && NT_SUCCESS(Zj.Status)) Zj.Status = SwapIn(tmp, Zj.Zip);
    if (!NT_SUCCESS(Zj.Status) && Zj.Status != STATUS_CANCELLED && !Zj.Message[0]) {
        CHAR why[120];
        ShStatusText(Zj.Status, why, sizeof(why));
        _snprintf(Zj.Message, sizeof(Zj.Message), "The archive couldn't be written.\n\n%s", why);
    }
}

static VOID JobDelete(VOID)
{
    PAPX_ZIP old;
    Zj.Status = ZipOpen(Zj.Zip, &old);
    if (!NT_SUCCESS(Zj.Status)) return;
    WCHAR tmp[270];
    _snwprintf(tmp, ARRAYSIZE(tmp), L"%s.tmp~", Zj.Zip);
    PAPX_ZIP_WRITER w;
    Zj.Status = ZipCreate(tmp, &w);
    if (!NT_SUCCESS(Zj.Status)) { ZipClose(old); return; }
    for (ULONG i = 0; i < old->Count && !Zj.Cancel && NT_SUCCESS(Zj.Status); i++) {
        BOOLEAN gone = FALSE;
        for (ULONG k = 0; k < Zj.NameCount && !gone; k++) gone = NameMatches(old->Entries[i].Name, Zj.Names[k]);
        if (gone) { Zj.FilesDone++; continue; }
        Zj.Status = ZipCopyEntry(w, old, i, NULL);
    }
    NTSTATUS fin = ZipFinish(w, !Zj.Cancel && NT_SUCCESS(Zj.Status));
    if (NT_SUCCESS(Zj.Status)) Zj.Status = Zj.Cancel ? STATUS_CANCELLED : fin;
    ZipClose(old);
    if (NT_SUCCESS(Zj.Status)) Zj.Status = SwapIn(tmp, Zj.Zip);
}

static VOID JobExtract(VOID)
{
    PAPX_ZIP z;
    Zj.Status = ZipOpen(Zj.Zip, &z);
    if (!NT_SUCCESS(Zj.Status)) return;
    for (ULONG i = 0; i < z->Count; i++) {
        BOOLEAN want = !Zj.NameCount;
        for (ULONG k = 0; k < Zj.NameCount && !want; k++) want = NameMatches(z->Entries[i].Name, Zj.Names[k]);
        if (want && !z->Entries[i].Dir) { Zj.Total += z->Entries[i].Size; Zj.Files++; }
    }
    ZipMakeFolders(Zj.Dest, TRUE);
    for (ULONG i = 0; i < z->Count && !Zj.Cancel; i++) {
        APX_ZIP_ENTRY *e = &z->Entries[i];
        BOOLEAN want = !Zj.NameCount;
        for (ULONG k = 0; k < Zj.NameCount && !want; k++) want = NameMatches(e->Name, Zj.Names[k]);
        if (!want || (e->Dir && !Zj.KeepPaths)) continue;
        WCHAR target[260];
        CHAR leaf[200];
        LeafUtf8(e->Name, leaf, sizeof(leaf));
        if (!ZipTargetPath(Zj.Dest, Zj.KeepPaths ? e->Name : leaf, Zj.KeepPaths ? Zj.Strip : NULL, target, ARRAYSIZE(target))) continue;
        SetCur(e->Name);
        ULONGLONG before = Zj.Bytes;
        NTSTATUS st = ZipExtractTo(z, i, target, Progress, NULL);
        if (st == STATUS_CANCELLED) break;
        if (!NT_SUCCESS(st)) { Problem(e->Name, st); Zj.Bytes = before + e->Size; }
        if (!e->Dir) Zj.FilesDone++;
    }
    ZipClose(z);
    Zj.Status = Zj.Cancel ? STATUS_CANCELLED : Zj.Errors ? STATUS_UNSUCCESSFUL : STATUS_SUCCESS;
}

static VOID JobTest(VOID)
{
    PAPX_ZIP z;
    Zj.Status = ZipOpen(Zj.Zip, &z);
    if (!NT_SUCCESS(Zj.Status)) return;
    for (ULONG i = 0; i < z->Count; i++) if (!z->Entries[i].Dir) { Zj.Total += z->Entries[i].Packed; Zj.Files++; }
    CHAR bad[3][120];
    ULONG nbad = 0;
    for (ULONG i = 0; i < z->Count && !Zj.Cancel; i++) {
        APX_ZIP_ENTRY *e = &z->Entries[i];
        if (e->Dir) continue;
        SetCur(e->Name);
        PUCHAR data;
        ULONG size;
        NTSTATUS st = ZipReadEntry(z, i, &data, &size);
        if (data) ExFreePool(data);
        if (!NT_SUCCESS(st)) { if (nbad < 3) LeafUtf8(e->Name, bad[nbad], sizeof(bad[0])); nbad++; Zj.Errors++; }
        Zj.Bytes += e->Packed;
        Zj.FilesDone++;
    }
    ZipClose(z);
    if (Zj.Cancel) { Zj.Status = STATUS_CANCELLED; return; }
    CHAR n[160];
    PCWSTR l = ShLeafName(Zj.Zip);
    ShUtf16ToUtf8(n, sizeof(n), l, (ULONG)wcslen(l));
    if (!nbad) {
        _snprintf(Zj.Message, sizeof(Zj.Message), "No errors were found in %s.\n\nAll %u file%s were read and checked.", n, Zj.FilesDone, Zj.FilesDone == 1 ? "" : "s");
        Zj.MessageIsInfo = TRUE;
    } else
        _snprintf(Zj.Message, sizeof(Zj.Message), "%u of %u files in %s have problems:\n\n%s%s%s%s%s%s", nbad, Zj.FilesDone, n,
                  bad[0], nbad > 1 ? "\n" : "", nbad > 1 ? bad[1] : "", nbad > 2 ? "\n" : "", nbad > 2 ? bad[2] : "", nbad > 3 ? "\n..." : "");
    Zj.Status = STATUS_SUCCESS;
}

static VOID JobThread(PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    switch (Zj.Kind) {
    case ZJ_ADD: JobAdd(); break;
    case ZJ_EXTRACT: JobExtract(); break;
    case ZJ_DELETE: JobDelete(); break;
    default: JobTest(); break;
    }
    if (Zj.Items) { ExFreePool(Zj.Items); Zj.Items = NULL; }
    Zj.Phase = JP_DONE;
}

static BOOLEAN JobBegin(int Kind, PCWSTR Zip, ZIPJOB_DONE Done, PVOID Ctx)
{
    if (Zj.Phase != JP_IDLE) {
        ShErrorBox(NULL, "ApexZIP", "ApexZIP is still busy with another archive. Wait for it to finish, then try again.");
        return FALSE;
    }
    if (Zj.Paths) { ExFreePool(Zj.Paths); Zj.Paths = NULL; }
    if (Zj.Names) { ExFreePool(Zj.Names); Zj.Names = NULL; }
    Zj.PathCount = Zj.NameCount = 0;
    Zj.Kind = Kind;
    wcsncpy(Zj.Zip, Zip, 259);
    Zj.Zip[259] = 0;
    Zj.Dest[0] = 0;
    Zj.Prefix[0] = Zj.Strip[0] = 0;
    Zj.Done = Done;
    Zj.Ctx = Ctx;
    Zj.Cancel = FALSE;
    Zj.Total = Zj.Bytes = 0;
    Zj.Files = Zj.FilesDone = Zj.Errors = 0;
    Zj.Cur[0] = Zj.Message[0] = 0;
    Zj.MessageIsInfo = FALSE;
    Zj.Status = STATUS_SUCCESS;
    Zj.Start = ShTicks();
    Zj.Level = 6;
    Zj.KeepPaths = TRUE;
    return TRUE;
}

static BOOLEAN SetNames(PCSTR const *Names, ULONG Count)
{
    if (!Count) return TRUE;
    Zj.Names = ExAllocatePoolWithTag(NonPagedPool, (SIZE_T)Count * 260, 'jZpA');
    if (!Zj.Names) return FALSE;
    for (ULONG i = 0; i < Count; i++) { strncpy(Zj.Names[i], Names[i], 259); Zj.Names[i][259] = 0; }
    Zj.NameCount = Count;
    return TRUE;
}

static VOID JobGo(PCSTR Title)
{
    strncpy(Zj.Title, Title, sizeof(Zj.Title) - 1);
    ZipJobWindow.Title = Zj.Title;
    Zj.Phase = JP_RUN;
    if (!NT_SUCCESS(PsCreateSystemThread(NULL, JobThread, NULL, 8, "ApexZIP"))) { Zj.Status = STATUS_NO_MEMORY; Zj.Phase = JP_DONE; }
}

BOOLEAN ZipJobAdd(PCWSTR Zip, PCWSTR const *Paths, ULONG Count, PCSTR Prefix, int Level, ZIPJOB_DONE Done, PVOID Ctx)
{
    if (!Count || !JobBegin(ZJ_ADD, Zip, Done, Ctx)) return FALSE;
    Zj.Paths = ExAllocatePoolWithTag(NonPagedPool, (SIZE_T)Count * 520, 'jZpA');
    if (!Zj.Paths) return FALSE;
    for (ULONG i = 0; i < Count; i++) { wcsncpy(Zj.Paths[i], Paths[i], 259); Zj.Paths[i][259] = 0; }
    Zj.PathCount = Count;
    if (Prefix) strncpy(Zj.Prefix, Prefix, sizeof(Zj.Prefix) - 1);
    Zj.Level = Level;
    JobGo("Compressing...");
    return TRUE;
}

BOOLEAN ZipJobExtract(PCWSTR Zip, PCSTR const *Names, ULONG Count, PCWSTR Dest, PCSTR Strip, BOOLEAN KeepPaths, ZIPJOB_DONE Done, PVOID Ctx)
{
    if (!JobBegin(ZJ_EXTRACT, Zip, Done, Ctx) || !SetNames(Names, Count)) return FALSE;
    wcsncpy(Zj.Dest, Dest, 259);
    if (Strip) strncpy(Zj.Strip, Strip, sizeof(Zj.Strip) - 1);
    Zj.KeepPaths = KeepPaths;
    JobGo("Extracting...");
    return TRUE;
}

BOOLEAN ZipJobDelete(PCWSTR Zip, PCSTR const *Names, ULONG Count, ZIPJOB_DONE Done, PVOID Ctx)
{
    if (!Count || !JobBegin(ZJ_DELETE, Zip, Done, Ctx) || !SetNames(Names, Count)) return FALSE;
    JobGo("Deleting...");
    return TRUE;
}

BOOLEAN ZipJobTest(PCWSTR Zip, ZIPJOB_DONE Done, PVOID Ctx)
{
    if (!JobBegin(ZJ_TEST, Zip, Done, Ctx)) return FALSE;
    JobGo("Testing...");
    return TRUE;
}

/* ------------------------------------------------------------ its window */
enum { ZJ_EL_CANCEL = EL_FIRST };
#define ZJ_W 440
#define ZJ_H 150

static ULONG JobPercent(VOID) { return Zj.Total ? (ULONG)MIN(Zj.Bytes * 100 / Zj.Total, 100ull) : (Zj.Files ? Zj.FilesDone * 100 / Zj.Files : 0); }
static RECT ZjCancelRect(RECT c) { return MakeRect(c.right - 100, c.bottom - 38, 88, 26); }

static VOID DrawBar(PSURFACE s, RECT r, ULONG Pct)
{
    GdiGradientRect(s, r, RGB(230, 230, 230), RGB(246, 246, 246));
    GdiRoundFrame(s, r, 1, RGB(160, 166, 172));
    LONG fill = (r.right - r.left - 2) * (LONG)Pct / 100;
    if (fill > 0) {
        RECT f = MakeRect(r.left + 1, r.top + 1, fill, r.bottom - r.top - 2);
        GdiGradientRect(s, f, RGB(140, 230, 120), RGB(30, 160, 40));
        GdiFillRect(s, MakeRect(f.left, f.top, f.right - f.left, (f.bottom - f.top) / 2), ARGB(70, 255, 255, 255));
    }
}

static VOID ZjPaint(PSHWINDOW w, PSURFACE s, RECT c)
{
    LONG x = c.left + 16;
    if (ShIcons.Zip) GdiDrawImage(s, ShIcons.Zip, x - 4, c.top + 10, 255);
    CHAR b[300], n[160];
    PCWSTR l = ShLeafName(Zj.Zip);
    ShUtf16ToUtf8(n, sizeof(n), l, (ULONG)wcslen(l));
    PCSTR verb = Zj.Kind == ZJ_ADD ? "Adding to" : Zj.Kind == ZJ_EXTRACT ? "Extracting from" : Zj.Kind == ZJ_DELETE ? "Deleting from" : "Testing";
    _snprintf(b, sizeof(b), "%s %s", verb, n);
    FontDrawFit(s, Apxw.FontUiBold, x + 54, c.top + 28, b, ShColors.Heading, c.right - x - 70);
    ExAcquireFastMutex(&Zj.Lock);
    _snprintf(b, sizeof(b), "%s", Zj.Cur[0] ? Zj.Cur : Zj.Files || Zj.Kind == ZJ_DELETE ? "" : "Looking at what's there...");
    ExReleaseFastMutex(&Zj.Lock);
    FontDrawFit(s, Apxw.FontUi, x + 54, c.top + 48, b, RGB(50, 60, 72), c.right - x - 70);
    DrawBar(s, MakeRect(x, c.top + 68, c.right - c.left - 32, 16), JobPercent());
    if (Zj.Files) {
        _snprintf(b, sizeof(b), "%u of %u file%s", Zj.FilesDone, Zj.Files, Zj.Files == 1 ? "" : "s");
        FontDraw(s, Apxw.FontUi, x, c.bottom - 20, b, RGB(90, 100, 112));
    }
    ShDrawButton(s, ZjCancelRect(c), "Cancel", w->Hot == ZJ_EL_CANCEL, w->Pressed == ZJ_EL_CANCEL);
}

static int ZjHit(PSHWINDOW w, LONG x, LONG y, RECT c) { UNREFERENCED_PARAMETER(w); RECT r = ZjCancelRect(c); return PtInRect(&r, x, y) ? ZJ_EL_CANCEL : 0; }
static VOID ZjCancel(VOID) { Zj.Cancel = TRUE; strcpy(Zj.Title, "Cancelling..."); ShInvalidateWindow(&ZipJobWindow); }
static VOID ZjClick(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl) { UNREFERENCED_PARAMETER(w); UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl); if (id == ZJ_EL_CANCEL) ZjCancel(); }
static VOID ZjKey(PSHWINDOW w, PKEY_EVENT k) { UNREFERENCED_PARAMETER(w); if (k->Code == 0x01 && !k->E0) ZjCancel(); }
static BOOLEAN ZjQueryClose(PSHWINDOW w) { UNREFERENCED_PARAMETER(w); if (Zj.Phase == JP_RUN) ZjCancel(); return FALSE; }

static VOID ApexZipJobFinished(PCWSTR Zip);

/* from the shell's loop, like copying files: the window shows when the job takes a moment */
VOID ShZipJobTick(VOID)
{
    PSHWINDOW w = &ZipJobWindow;
    if (Zj.Phase == JP_IDLE) return;
    ULONGLONG now = ShTicks();
    if (Zj.Phase == JP_DONE) {
        Zj.Phase = JP_IDLE;
        if (w->Open) ShCloseWindow(w);
        NTSTATUS st = Zj.Status;
        if (Zj.Kind == ZJ_ADD || Zj.Kind == ZJ_DELETE) ShFilesChanged();
        ApexZipJobFinished(Zj.Zip);
        if (Zj.Done) Zj.Done(Zj.Ctx, st);
        if (st != STATUS_CANCELLED && Zj.Message[0]) {
            if (Zj.MessageIsInfo) {
                static PCSTR const ok[] = { "OK" };
                ShMessageBox(NULL, "ApexZIP", Zj.Message, MB_ICON_INFO, ok, 1, 0, 0, NULL, NULL);
            } else {
                if (Zj.Errors > 1) {
                    SIZE_T n = strlen(Zj.Message);
                    _snprintf(Zj.Message + n, sizeof(Zj.Message) - n, "\n\n%u files had problems in all.", Zj.Errors);
                }
                ShErrorBox(NULL, "ApexZIP", Zj.Message);
            }
        } else if (!NT_SUCCESS(st) && st != STATUS_CANCELLED) {
            CHAR m[200], why[96];
            ShStatusText(st, why, sizeof(why));
            _snprintf(m, sizeof(m), "ApexZIP couldn't finish.\n\n%s", why);
            ShErrorBox(NULL, "ApexZIP", m);
        } else if (NT_SUCCESS(st) && now - Zj.Start > 4000) ShPlaySound(SND_NOTIFY);
        return;
    }
    if (!w->Open && now - Zj.Start > 600) {
        RECT wa = ShWorkArea();
        LONG ww = ZJ_W + 2 * FRAME, hh = ZJ_H + TITLE_H + FRAME;
        w->Rect = MakeRect((wa.right - ww) / 2, (wa.bottom - hh) / 2 - 60, ww, hh);
        ShOpenWindow(w);
    }
    if (w->Open && now - Zj.LastPaint >= 150 && !w->Minimized) {
        Zj.LastPaint = now;
        if (!Zj.Cancel) _snprintf(Zj.Title, sizeof(Zj.Title), "%u%% %s", JobPercent(),
                                  Zj.Kind == ZJ_ADD ? "compressed" : Zj.Kind == ZJ_EXTRACT ? "extracted" : Zj.Kind == ZJ_TEST ? "tested" : "done");
        ShInvalidateWindow(w);
        ShInvalidateTaskbar();
    }
}

BOOLEAN ShZipJobBusy(VOID) { return Zj.Phase != JP_IDLE; }

/* ================================================================ the shell's verbs */
static VOID ShowFolderDone(PVOID Ctx, NTSTATUS St)
{
    PWCHAR dir = Ctx;
    if (NT_SUCCESS(St) && dir[0]) ExplorerOpenFolder(dir);
}

static WCHAR ExtractDir[260];
static BOOLEAN ExtractShow = TRUE;
static WCHAR ExtractZip[260];

static VOID ExtractAllAnswer(PVOID Ctx, PCSTR Text, BOOLEAN Checked)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (!Text || !Text[0]) return;
    ExtractShow = Checked;
    ShUtf8ToUtf16(ExtractDir, ARRAYSIZE(ExtractDir), Text, (ULONG)strlen(Text));
    if (!(ExtractDir[0] && ExtractDir[1] == ':' && ExtractDir[2] == '\\')) {
        ShErrorBox(NULL, "Extract Compressed (Zipped) Folders", "Type the whole path of a folder, like C:\\Users\\You\\Documents\\Photos.");
        return;
    }
    ZipJobExtract(ExtractZip, NULL, 0, ExtractDir, NULL, TRUE, Checked ? ShowFolderDone : NULL, ExtractDir);
}

/* Explorer's "Extract All...": into a folder named after the archive, beside it */
VOID ShExtractAllPrompt(PSHWINDOW Owner, PCWSTR Zip)
{
    wcsncpy(ExtractZip, Zip, 259);
    WCHAR d[260];
    wcsncpy(d, Zip, 259);
    d[259] = 0;
    SIZE_T n = wcslen(d);
    if (n > 4) d[n - 4] = 0;
    CHAR t[300];
    ShUtf16ToUtf8(t, sizeof(t), d, (ULONG)wcslen(d));
    ShInputBox(Owner, "Extract Compressed (Zipped) Folders", "Files will be extracted to this folder:", t, "Extract",
               "Show extracted files when complete", ExtractShow, ExtractAllAnswer, NULL);
}

/* Send to > Compressed (zipped) folder: "<first item>.zip" beside the items */
static WCHAR MadeZip[260];
static VOID CompressDone(PVOID Ctx, NTSTATUS St)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (NT_SUCCESS(St)) { ShFilesChanged(); ShDesktopSelect(ShLeafName(MadeZip)); }
}

VOID ShCompressItems(PSHWINDOW Owner, PCWSTR const *Paths, ULONG Count)
{
    UNREFERENCED_PARAMETER(Owner);
    if (!Count) return;
    WCHAR dir[260], base[200];
    wcsncpy(dir, Paths[0], 259);
    dir[259] = 0;
    SIZE_T n = wcslen(dir);
    while (n && dir[n - 1] != '\\') n--;
    if (n > 3) dir[n - 1] = 0; else dir[n] = 0;
    wcsncpy(base, ShLeafName(Paths[0]), 190);
    base[190] = 0;
    if (!IsFolder(Paths[0])) { PWCHAR dot = wcsrchr(base, '.'); if (dot && dot != base) *dot = 0; }
    for (int k = 1; k < 100; k++) {
        WCHAR leaf[220];
        if (k == 1) _snwprintf(leaf, ARRAYSIZE(leaf), L"%s.zip", base);
        else _snwprintf(leaf, ARRAYSIZE(leaf), L"%s (%d).zip", base, k);
        ShJoinPath(MadeZip, ARRAYSIZE(MadeZip), dir, leaf);
        if (!IsFile(MadeZip) && !IsFolder(MadeZip)) break;
    }
    ZipJobAdd(MadeZip, Paths, Count, NULL, 6, CompressDone, NULL);
}

/* a file inside an archive, opened: unpacked to a temporary folder, then opened from there */
static WCHAR ViewPath[260];
static VOID ViewDone(PVOID Ctx, NTSTATUS St)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (NT_SUCCESS(St) && IsFile(ViewPath)) ShOpenPath(NULL, ViewPath);
}

VOID ShOpenZipItem(PCWSTR Zip, PCSTR Name)
{
    static ULONG serial;
    WCHAR sub[32], dir[260];
    _snwprintf(sub, ARRAYSIZE(sub), L"View%u", ++serial % 64);
    if (!ShZipTempFolder(sub, dir, ARRAYSIZE(dir))) return;
    CHAR leaf[200];
    LeafUtf8(Name, leaf, sizeof(leaf));
    ZipTargetPath(dir, leaf, NULL, ViewPath, ARRAYSIZE(ViewPath));
    PCSTR one[1] = { Name };
    ZipJobExtract(Zip, one, 1, dir, NULL, FALSE, ViewDone, NULL);
}

/* ================================================================ ApexZIP */
SHWINDOW ApexZipWindow;

enum {
    AZ_NEW = EL_FIRST, AZ_OPEN, AZ_ADD, AZ_EXTRACT, AZ_VIEW, AZ_DELETE, AZ_TEST,
    AZ_EMPTY_NEW, AZ_EMPTY_OPEN, AZ_LIST, AZ_HEADER = 40, AZ_ROW = 100
};
enum { COL_NAME, COL_DATE, COL_SIZE, COL_RATIO, COL_PACKED, COL_PATH, COL_COUNT };
enum { AC_ADDFILE = 1, AC_ADDFOLDER, AC_LEVEL0, AC_LEVEL1, AC_LEVEL6, AC_LEVEL9, AC_VIEW, AC_EXTRACT, AC_DELETE, AC_SELECTALL };

#define TB_H     70
#define HDR_H    22
#define ROW_H    20
#define STAT_H   22

static struct {
    WCHAR Path[260];
    CHAR Title[300];
    APX_ZIP_ENTRY *E;
    ULONG Count;
    ULONG *Order;
    BOOLEAN *Sel;
    LONG Focus, Anchor, Scroll;
    int SortCol;
    BOOLEAN SortDesc;
    int Level;
    ULONGLONG ArchiveSize;
    CHAR Note[200];
} Az = { .Level = 6, .Focus = -1, .Anchor = -1 };

static VOID AzTitle(VOID)
{
    if (Az.Path[0]) {
        CHAR n[200];
        PCWSTR l = ShLeafName(Az.Path);
        ShUtf16ToUtf8(n, sizeof(n), l, (ULONG)wcslen(l));
        _snprintf(Az.Title, sizeof(Az.Title), "ApexZIP - %s", n);
    } else strcpy(Az.Title, "ApexZIP");
    ApexZipWindow.Title = Az.Title;
}

static PCSTR EntryLeaf(const APX_ZIP_ENTRY *e) { PCSTR s = strrchr(e->Name, '/'); return s ? s + 1 : e->Name; }

static int AzCompare(ULONG a, ULONG b)
{
    const APX_ZIP_ENTRY *x = &Az.E[a], *y = &Az.E[b];
    int c = 0;
    switch (Az.SortCol) {
    case COL_DATE: c = x->Mtime.QuadPart < y->Mtime.QuadPart ? -1 : x->Mtime.QuadPart > y->Mtime.QuadPart; break;
    case COL_SIZE: c = x->Size < y->Size ? -1 : x->Size > y->Size; break;
    case COL_PACKED: c = x->Packed < y->Packed ? -1 : x->Packed > y->Packed; break;
    case COL_RATIO: {
        ULONGLONG rx = x->Size ? (x->Size - MIN(x->Packed, x->Size)) * 1000 / x->Size : 0;
        ULONGLONG ry = y->Size ? (y->Size - MIN(y->Packed, y->Size)) * 1000 / y->Size : 0;
        c = rx < ry ? -1 : rx > ry;
        break;
    }
    case COL_PATH: c = _stricmp(x->Name, y->Name); break;
    default: c = _stricmp(EntryLeaf(x), EntryLeaf(y)); if (!c) c = _stricmp(x->Name, y->Name); break;
    }
    return Az.SortDesc ? -c : c;
}

static VOID AzSort(VOID)
{
    /* shell sort over the order */
    for (ULONG gap = Az.Count / 2; gap; gap /= 2)
        for (ULONG i = gap; i < Az.Count; i++) {
            ULONG t = Az.Order[i], j = i;
            while (j >= gap && AzCompare(Az.Order[j - gap], t) > 0) { Az.Order[j] = Az.Order[j - gap]; j -= gap; }
            Az.Order[j] = t;
        }
}

static VOID AzFree(VOID)
{
    if (Az.E) ExFreePool(Az.E);
    if (Az.Order) ExFreePool(Az.Order);
    if (Az.Sel) ExFreePool(Az.Sel);
    Az.E = NULL; Az.Order = NULL; Az.Sel = NULL;
    Az.Count = 0;
    Az.Focus = Az.Anchor = -1;
    Az.Scroll = 0;
}

/* the archive's files (folders are shown by the Path column), read and closed again so jobs can rewrite it */
static BOOLEAN AzLoad(PCWSTR Path, BOOLEAN Quiet)
{
    PAPX_ZIP z;
    NTSTATUS st = ZipOpen(Path, &z);
    if (!NT_SUCCESS(st)) {
        if (!Quiet) {
            CHAR m[400], n[200], why[96];
            ShUtf16ToUtf8(n, sizeof(n), ShLeafName(Path), (ULONG)wcslen(ShLeafName(Path)));
            if (st == STATUS_FILE_CORRUPT_ERROR) strcpy(why, "It isn't a .zip archive, or it's damaged.");
            else ShStatusText(st, why, sizeof(why));
            _snprintf(m, sizeof(m), "ApexZIP couldn't open \"%s\".\n\n%s", n, why);
            ShErrorBox(&ApexZipWindow, "ApexZIP", m);
        }
        return FALSE;
    }
    AzFree();
    wcsncpy(Az.Path, Path, 259);
    Az.ArchiveSize = z->FileSize;
    ULONG files = 0;
    for (ULONG i = 0; i < z->Count; i++) if (!z->Entries[i].Dir) files++;
    Az.E = ExAllocatePoolWithTag(NonPagedPool, sizeof(APX_ZIP_ENTRY) * MAX(files, 1u), 'pZpA');
    Az.Order = ExAllocatePoolWithTag(NonPagedPool, sizeof(ULONG) * MAX(files, 1u), 'pZpA');
    Az.Sel = ExAllocatePoolZero(NonPagedPool, MAX(files, 1u), 'pZpA');
    if (Az.E && Az.Order && Az.Sel) {
        for (ULONG i = 0; i < z->Count; i++) if (!z->Entries[i].Dir) { Az.Order[Az.Count] = Az.Count; Az.E[Az.Count++] = z->Entries[i]; }
    }
    ZipClose(z);
    AzSort();
    AzTitle();
    Az.Note[0] = 0;
    ShInvalidateWindow(&ApexZipWindow);
    return TRUE;
}

static VOID ApexZipJobFinished(PCWSTR Zip)
{
    if (ApexZipWindow.Open && Az.Path[0] && !_wcsicmp(Zip, Az.Path)) {
        /* keep the selection by name */
        AzLoad(Az.Path, TRUE);
    }
}

VOID ApexZipOpenFile(PCWSTR Path)
{
    if (!ApexZipWindow.Open) ShOpenWindow(&ApexZipWindow);
    else ShBringToFront(&ApexZipWindow);
    AzLoad(Path, FALSE);
}

static ULONG AzSelCount(PULONGLONG Bytes)
{
    ULONG n = 0;
    ULONGLONG b = 0;
    for (ULONG i = 0; i < Az.Count; i++) if (Az.Sel[i]) { n++; b += Az.E[i].Size; }
    if (Bytes) *Bytes = b;
    return n;
}

/* the names chosen (all of them when none are), for a job */
static ULONG AzSelNames(PCSTR **Out, BOOLEAN AllIfNone)
{
    ULONG n = AzSelCount(NULL);
    if (!n && !AllIfNone) return 0;
    static PCSTR *names;
    if (names) ExFreePool(names);
    names = ExAllocatePoolWithTag(NonPagedPool, sizeof(PCSTR) * MAX(Az.Count, 1u), 'pZpA');
    if (!names) return 0;
    ULONG k = 0;
    for (ULONG i = 0; i < Az.Count; i++) if (Az.Sel[i] || !n) names[k++] = Az.E[i].Name;
    *Out = names;
    return k;
}

/* ------------------------------------------------------------ layout */
static RECT TbButton(RECT c, int Id) { return MakeRect(c.left + 8 + (Id - AZ_NEW) * 70, c.top + 6, 66, TB_H - 12); }
static RECT ListRect(RECT c) { return (RECT){ c.left, c.top + TB_H, c.right, c.bottom - STAT_H }; }
static LONG VisibleRows(RECT c) { RECT l = ListRect(c); return MAX(1, (l.bottom - l.top - HDR_H) / ROW_H); }
static RECT EmptyButton(RECT c, int Id)
{
    RECT l = ListRect(c);
    LONG cx = (l.left + l.right) / 2, y = (l.top + l.bottom) / 2 + 24;
    return Id == AZ_EMPTY_NEW ? MakeRect(cx - 170, y, 160, 30) : MakeRect(cx + 10, y, 160, 30);
}

/* the columns: x of each, from the list's width */
static VOID Columns(RECT l, LONG *X)
{
    LONG w = l.right - l.left;
    X[COL_NAME] = l.left + 8;
    X[COL_PATH] = l.right - MAX(140, w / 5);
    X[COL_PACKED] = X[COL_PATH] - 84;
    X[COL_RATIO] = X[COL_PACKED] - 56;
    X[COL_SIZE] = X[COL_RATIO] - 84;
    X[COL_DATE] = X[COL_SIZE] - 136;
    X[COL_COUNT] = l.right;
}

/* ------------------------------------------------------------ painting */
static VOID Badge(PSURFACE s, LONG x, LONG y, ULONG Color, PCSTR Glyph)
{
    GdiRoundRect(s, MakeRect(x, y, 16, 16), 8, ShMix(Color, RGB(255, 255, 255), 70), Color);
    GdiRoundFrame(s, MakeRect(x, y, 16, 16), 8, RGB(255, 255, 255));
    LONG gw = FontMeasure(Apxw.FontUiBold, Glyph);
    FontDraw(s, Apxw.FontUiBold, x + (16 - gw) / 2, y + 13, Glyph, RGB(255, 255, 255));
}

static VOID PaintToolbar(PSHWINDOW w, PSURFACE s, RECT c)
{
    RECT t = MakeRect(c.left, c.top, c.right - c.left, TB_H);
    GdiGradientRect(s, t, RGB(250, 251, 253), RGB(226, 232, 241));
    GdiFillRect(s, MakeRect(t.left, t.bottom - 1, t.right - t.left, 1), RGB(176, 188, 206));
    static const PCSTR labels[] = { "New", "Open", "Add", "Extract", "View", "Delete", "Test" };
    BOOLEAN open = Az.Path[0] != 0, any = open && Az.Count > 0, sel = any && AzSelCount(NULL) > 0;
    for (int id = AZ_NEW; id <= AZ_TEST; id++) {
        RECT r = TbButton(c, id);
        BOOLEAN enabled = id <= AZ_OPEN || (id == AZ_ADD && open) || (id == AZ_EXTRACT && any) || (id == AZ_TEST && any) ||
                          ((id == AZ_VIEW || id == AZ_DELETE) && sel);
        if (enabled && (w->Hot == id || w->Pressed == id)) ShDrawSelection(s, r, w->Pressed == id, TRUE);
        PAPXIMAGE ic = id == AZ_NEW ? ShIcons.Zip : id == AZ_OPEN ? ShIcons.Folder : id == AZ_ADD ? ShIcons.Doc : id == AZ_EXTRACT ? ShIcons.Folder
                     : id == AZ_VIEW ? ShIcons.Txt : id == AZ_DELETE ? ShIcons.Garbage : ShIcons.Shield;
        LONG ix = (r.left + r.right) / 2 - 16, iy = r.top + 4;
        if (ic) GdiDrawImageScaled(s, ic, MakeRect(ix, iy, 32, 32), enabled ? 255 : 90);
        if (enabled) {
            if (id == AZ_NEW) Badge(s, ix + 20, iy + 18, RGB(240, 170, 20), "*");
            else if (id == AZ_ADD) Badge(s, ix + 20, iy + 18, RGB(40, 160, 60), "+");
            else if (id == AZ_EXTRACT) Badge(s, ix + 20, iy + 18, RGB(30, 110, 210), "\xE2\x86\x93");
        }
        LONG lw = FontMeasure(Apxw.FontUi, labels[id - AZ_NEW]);
        FontDraw(s, Apxw.FontUi, (r.left + r.right - lw) / 2, r.bottom - 6, labels[id - AZ_NEW], enabled ? RGB(20, 30, 44) : RGB(150, 156, 166));
    }
    /* the archive's size on the right */
    if (open) {
        CHAR b[120], sz[32];
        ShFormatSize(sz, sizeof(sz), Az.ArchiveSize);
        static const PCSTR lv[10] = { "None", "Fast", "Fast", "Fast", "Normal", "Normal", "Normal", "Maximum", "Maximum", "Maximum" };
        _snprintf(b, sizeof(b), "Archive: %s", sz);
        LONG x = TbButton(c, AZ_TEST).right + 20;
        if (c.right - x > 160) {
            FontDraw(s, Apxw.FontUi, x, c.top + 28, b, RGB(60, 70, 84));
            _snprintf(b, sizeof(b), "Compression: %s", lv[CLAMP(Az.Level, 0, 9)]);
            FontDraw(s, Apxw.FontUi, x, c.top + 48, b, RGB(60, 70, 84));
        }
    }
}

static VOID PaintEmpty(PSHWINDOW w, PSURFACE s, RECT c)
{
    RECT l = ListRect(c);
    GdiFillRect(s, l, RGB(255, 255, 255));
    LONG cx = (l.left + l.right) / 2, cy = (l.top + l.bottom) / 2;
    if (ShIcons.Zip) GdiDrawImage(s, ShIcons.Zip, cx - 24, cy - 110, 255);
    PCSTR h = "Open an archive, or make a new one";
    FontDraw(s, Apxw.FontUiBold, cx - FontMeasure(Apxw.FontUiBold, h) / 2, cy - 36, h, ShColors.Heading);
    PCSTR t = "Then drag files here, or click Add, to put them in it.";
    FontDraw(s, Apxw.FontUi, cx - FontMeasure(Apxw.FontUi, t) / 2, cy - 12, t, RGB(90, 100, 112));
    ShDrawButton(s, EmptyButton(c, AZ_EMPTY_NEW), "New archive...", w->Hot == AZ_EMPTY_NEW, w->Pressed == AZ_EMPTY_NEW);
    ShDrawButton(s, EmptyButton(c, AZ_EMPTY_OPEN), "Open archive...", w->Hot == AZ_EMPTY_OPEN, w->Pressed == AZ_EMPTY_OPEN);
}

static VOID FileIcon(PCSTR Name, PAPXIMAGE *Out)
{
    WCHAR w[200];
    ShUtf8ToUtf16(w, ARRAYSIZE(w), Name, (ULONG)strlen(Name));
    *Out = ShIsZipFileName(w) ? ShIcons.Zip16 : ShIsTextFileName(w) ? ShIcons.Txt16 : ShIsPictureFileName(w) ? ShIcons.Picture16
         : ShIsAudioFileName(w) ? ShIcons.Media16 : ShIcons.Doc16;
}

static VOID PaintList(PSHWINDOW w, PSURFACE s, RECT c)
{
    RECT l = ListRect(c);
    GdiFillRect(s, l, RGB(255, 255, 255));
    LONG X[COL_COUNT + 1];
    Columns(l, X);
    /* the header */
    RECT hd = MakeRect(l.left, l.top, l.right - l.left, HDR_H);
    GdiGradientRect(s, hd, RGB(255, 255, 255), RGB(240, 243, 248));
    GdiFillRect(s, MakeRect(hd.left, hd.bottom - 1, hd.right - hd.left, 1), RGB(214, 222, 232));
    static const PCSTR heads[] = { "Name", "Modified", "Size", "Ratio", "Packed", "Path" };
    for (int k = 0; k < COL_COUNT; k++) {
        if (w->Hot == AZ_HEADER + k) GdiFillRect(s, MakeRect(X[k] - 6, hd.top, X[k + 1] - X[k], HDR_H - 1), RGB(226, 236, 248));
        GdiFillRect(s, MakeRect(X[k + 1] - 7, hd.top + 4, 1, HDR_H - 8), RGB(218, 224, 232));
        FontDraw(s, Apxw.FontUi, X[k], hd.top + 15, heads[k], RGB(76, 96, 122));
        if (Az.SortCol == k) {
            LONG ax = X[k] + FontMeasure(Apxw.FontUi, heads[k]) + 6;
            for (int i = 0; i < 4; i++) GdiFillRect(s, MakeRect(ax + i, Az.SortDesc ? hd.top + 9 + i : hd.top + 12 - i, 7 - 2 * i, 1), RGB(120, 140, 168));
        }
    }
    RECT clip = s->Clip, lc;
    if (!IntersectRect(&lc, &clip, &(RECT){ l.left, l.top + HDR_H, l.right, l.bottom })) return;
    GdiSetClip(s, &lc);
    if (!Az.Count) {
        PCSTR t = "This archive is empty. Drag files here, or click Add.";
        FontDraw(s, Apxw.FontUi, l.left + 30, l.top + HDR_H + 30, t, RGB(130, 140, 152));
    }
    LONG rows = VisibleRows(c);
    for (LONG r = 0; r <= rows && Az.Scroll + r < (LONG)Az.Count; r++) {
        LONG i = Az.Scroll + r;
        ULONG e = Az.Order[i];
        APX_ZIP_ENTRY *en = &Az.E[e];
        RECT rr = MakeRect(l.left + 2, l.top + HDR_H + r * ROW_H, l.right - l.left - 14, ROW_H);
        ShDrawSelection(s, rr, Az.Sel[e], w->Hot == AZ_ROW + i);
        if (i == Az.Focus && ShIsActive(w)) GdiRoundFrame(s, rr, 2, ARGB(90, 60, 100, 160));
        PAPXIMAGE ic;
        FileIcon(EntryLeaf(en), &ic);
        GdiDrawImage(s, ic, X[COL_NAME], rr.top + 2, 255);
        ULONG ink = ZipCanRead(en) ? RGB(16, 24, 34) : RGB(170, 60, 50);
        FontDrawFit(s, Apxw.FontUi, X[COL_NAME] + 22, rr.top + 15, EntryLeaf(en), ink, X[COL_DATE] - X[COL_NAME] - 30);
        CHAR b[64];
        ShFormatTime(b, sizeof(b), en->Mtime);
        FontDrawFit(s, Apxw.FontUi, X[COL_DATE], rr.top + 15, b, RGB(90, 100, 112), X[COL_SIZE] - X[COL_DATE] - 8);
        ShFormatSize(b, sizeof(b), en->Size);
        FontDraw(s, Apxw.FontUi, X[COL_SIZE], rr.top + 15, b, RGB(90, 100, 112));
        ULONG ratio = en->Size ? (ULONG)((en->Size - MIN(en->Packed, en->Size)) * 100 / en->Size) : 0;
        _snprintf(b, sizeof(b), "%u%%", ratio);
        FontDraw(s, Apxw.FontUi, X[COL_RATIO], rr.top + 15, b, RGB(90, 100, 112));
        ShFormatSize(b, sizeof(b), en->Packed);
        FontDraw(s, Apxw.FontUi, X[COL_PACKED], rr.top + 15, b, RGB(90, 100, 112));
        CHAR path[260];
        SIZE_T pl = (SIZE_T)(EntryLeaf(en) - en->Name);
        memcpy(path, en->Name, pl);
        path[pl] = 0;
        for (PCHAR p = path; *p; p++) if (*p == '/') *p = '\\';
        FontDrawFit(s, Apxw.FontUi, X[COL_PATH], rr.top + 15, path, RGB(90, 100, 112), l.right - X[COL_PATH] - 16);
    }
    if ((LONG)Az.Count > rows) {
        LONG trackH = l.bottom - l.top - HDR_H - 4;
        LONG thumbH = MAX(24, trackH * rows / (LONG)Az.Count);
        LONG thumbY = l.top + HDR_H + 2 + (trackH - thumbH) * Az.Scroll / MAX(1, (LONG)Az.Count - rows);
        GdiRoundRect(s, MakeRect(l.right - 8, thumbY, 6, thumbH), 3, RGB(190, 200, 214), RGB(170, 182, 198));
    }
    GdiSetClip(s, &clip);
}

static VOID PaintStatus(PSURFACE s, RECT c)
{
    RECT st = MakeRect(c.left, c.bottom - STAT_H, c.right - c.left, STAT_H);
    GdiGradientRect(s, st, RGB(244, 246, 250), RGB(230, 234, 240));
    GdiFillRect(s, MakeRect(st.left, st.top, st.right - st.left, 1), RGB(206, 214, 226));
    CHAR b[160], sz[32];
    if (Az.Note[0]) strcpy(b, Az.Note);
    else if (!Az.Path[0]) strcpy(b, "Ready");
    else {
        ULONGLONG bytes;
        ULONG n = AzSelCount(&bytes);
        ShFormatSize(sz, sizeof(sz), bytes);
        _snprintf(b, sizeof(b), "Selected %u file%s, %s", n, n == 1 ? "" : "s", sz);
    }
    FontDraw(s, Apxw.FontUi, st.left + 10, st.top + 16, b, RGB(50, 60, 72));
    if (Az.Path[0]) {
        ULONGLONG total = 0;
        for (ULONG i = 0; i < Az.Count; i++) total += Az.E[i].Size;
        ShFormatSize(sz, sizeof(sz), total);
        _snprintf(b, sizeof(b), "Total %u file%s, %s", Az.Count, Az.Count == 1 ? "" : "s", sz);
        FontDraw(s, Apxw.FontUi, st.right - 14 - FontMeasure(Apxw.FontUi, b), st.top + 16, b, RGB(50, 60, 72));
    }
}

static VOID AzPaint(PSHWINDOW w, PSURFACE s, RECT c)
{
    PaintToolbar(w, s, c);
    if (Az.Path[0]) PaintList(w, s, c);
    else PaintEmpty(w, s, c);
    PaintStatus(s, c);
}

static int AzHitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    for (int id = AZ_NEW; id <= AZ_TEST; id++) { RECT r = TbButton(c, id); if (PtInRect(&r, x, y)) return id; }
    if (!Az.Path[0]) {
        for (int id = AZ_EMPTY_NEW; id <= AZ_EMPTY_OPEN; id++) { RECT r = EmptyButton(c, id); if (PtInRect(&r, x, y)) return id; }
        return 0;
    }
    RECT l = ListRect(c);
    if (!PtInRect(&l, x, y)) return 0;
    if (y < l.top + HDR_H) {
        LONG X[COL_COUNT + 1];
        Columns(l, X);
        for (int k = COL_COUNT - 1; k >= 0; k--) if (x >= X[k] - 6) return AZ_HEADER + k;
        return AZ_HEADER;
    }
    LONG i = Az.Scroll + (y - l.top - HDR_H) / ROW_H;
    if (i >= 0 && i < (LONG)Az.Count && x < l.right - 12) return AZ_ROW + (int)i;
    return AZ_LIST;
}

/* ------------------------------------------------------------ commands */
static VOID EnsureVisible(VOID)
{
    LONG rows = VisibleRows(ShClientRect(&ApexZipWindow));
    if (Az.Focus >= 0 && Az.Focus < Az.Scroll) Az.Scroll = Az.Focus;
    if (Az.Focus >= Az.Scroll + rows) Az.Scroll = Az.Focus - rows + 1;
    Az.Scroll = CLAMP(Az.Scroll, 0, MAX(0, (LONG)Az.Count - rows));
}

static VOID SelectOnly(LONG i)
{
    for (ULONG k = 0; k < Az.Count; k++) Az.Sel[k] = FALSE;
    if (i >= 0 && i < (LONG)Az.Count) Az.Sel[Az.Order[i]] = TRUE;
    Az.Focus = Az.Anchor = i;
}

static VOID NewAnswer(PVOID Ctx, PCWSTR Path)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (!Path) return;
    PAPX_ZIP_WRITER w;
    NTSTATUS st = ZipCreate(Path, &w);
    if (NT_SUCCESS(st)) st = ZipFinish(w, TRUE);
    if (!NT_SUCCESS(st)) {
        CHAR m[200], why[96];
        ShStatusText(st, why, sizeof(why));
        _snprintf(m, sizeof(m), "The archive couldn't be made.\n\n%s", why);
        ShErrorBox(&ApexZipWindow, "ApexZIP", m);
        return;
    }
    ShFilesChanged();
    if (AzLoad(Path, FALSE)) strcpy(Az.Note, "Now add files: drag them here, or click Add.");
}

static VOID OpenAnswer(PVOID Ctx, PCWSTR Path) { UNREFERENCED_PARAMETER(Ctx); if (Path) AzLoad(Path, FALSE); }

static VOID DocsFolder(PWCHAR Out, ULONG Chars)
{
    if (!ShGetUserFolder(L"Documents", Out, Chars, FALSE)) wcscpy(Out, L"C:\\");
}

static VOID CmdNew(VOID)
{
    WCHAR d[260];
    DocsFolder(d, ARRAYSIZE(d));
    ShFileDialogEx(&ApexZipWindow, TRUE, "New Archive", d, L"New Archive.zip", L".zip", "A new .zip archive (.zip is added when there's no extension)", NewAnswer, NULL);
}

static VOID CmdOpen(VOID)
{
    WCHAR d[260];
    DocsFolder(d, ARRAYSIZE(d));
    ShFileDialogEx(&ApexZipWindow, FALSE, "Open Archive", d, NULL, NULL, "Archives (.zip)", OpenAnswer, NULL);
}

static VOID AddAnswer(PVOID Ctx, PCWSTR Path)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (!Path || !Az.Path[0]) return;
    PCWSTR one[1] = { Path };
    ZipJobAdd(Az.Path, one, 1, NULL, Az.Level, NULL, NULL);
}

static VOID CmdAddMenu(RECT c)
{
    RECT r = TbButton(c, AZ_ADD);
    static SH_MENU_ITEM lv[4];
    lv[0] = (SH_MENU_ITEM){ "Maximum (slowest)", AC_LEVEL9, FALSE, Az.Level == 9, .Radio = TRUE };
    lv[1] = (SH_MENU_ITEM){ "Normal", AC_LEVEL6, FALSE, Az.Level == 6, .Radio = TRUE };
    lv[2] = (SH_MENU_ITEM){ "Fast", AC_LEVEL1, FALSE, Az.Level == 1, .Radio = TRUE };
    lv[3] = (SH_MENU_ITEM){ "None (just store)", AC_LEVEL0, FALSE, Az.Level == 0, .Radio = TRUE };
    SH_MENU_ITEM m[] = { { "Add a file...", AC_ADDFILE, .Bold = TRUE }, { "Add a folder...", AC_ADDFOLDER }, { NULL, 0 },
                         { "Compression", 0, .Sub = lv, .SubCount = 4 } };
    ShShowPopupMenu(&ApexZipWindow, m, ARRAYSIZE(m), r.left, r.bottom);
}

static WCHAR ExtractTo[260];
static VOID ExtractDoneShow(PVOID Ctx, NTSTATUS St) { UNREFERENCED_PARAMETER(Ctx); if (NT_SUCCESS(St)) ExplorerOpenFolder(ExtractTo); }
static VOID ExtractAnswer(PVOID Ctx, PCWSTR Path)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (!Path || !Az.Path[0]) return;
    wcsncpy(ExtractTo, Path, 259);
    PCSTR *names;
    ULONG n = AzSelNames(&names, TRUE);
    if (n == Az.Count) n = 0;                                    /* everything: folders too */
    ZipJobExtract(Az.Path, names, n, ExtractTo, NULL, TRUE, ExtractDoneShow, NULL);
}

static VOID CmdExtract(VOID)
{
    if (!Az.Count) return;
    WCHAR d[260];
    wcsncpy(d, Az.Path, 259);
    d[259] = 0;
    SIZE_T n = wcslen(d);
    while (n && d[n - 1] != '\\') n--;
    if (n > 3) d[n - 1] = 0; else d[n] = 0;
    ULONG sel = AzSelCount(NULL);
    CHAR hint[96];
    if (sel) _snprintf(hint, sizeof(hint), "The %u selected file%s go into this folder, in their own folders", sel, sel == 1 ? "" : "s");
    else strcpy(hint, "Every file goes into this folder, in its own folders");
    ShFolderDialog(&ApexZipWindow, "Extract to", d, hint, ExtractAnswer, NULL);
}

static VOID CmdView(VOID)
{
    if (Az.Focus < 0 || Az.Focus >= (LONG)Az.Count) return;
    APX_ZIP_ENTRY *e = &Az.E[Az.Order[Az.Focus]];
    if (!Az.Sel[Az.Order[Az.Focus]]) return;
    ShOpenZipItem(Az.Path, e->Name);
}

static VOID DeleteAnswer(PVOID Ctx, int Button)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (Button != 0) return;
    PCSTR *names;
    ULONG n = AzSelNames(&names, FALSE);
    if (n) ZipJobDelete(Az.Path, names, n, NULL, NULL);
}

static VOID CmdDelete(VOID)
{
    ULONG n = AzSelCount(NULL);
    if (!n) return;
    static CHAR m[200];
    if (n == 1) for (ULONG i = 0; i < Az.Count; i++) if (Az.Sel[i]) _snprintf(m, sizeof(m), "Delete \"%s\" from the archive?", EntryLeaf(&Az.E[i]));
    if (n > 1) _snprintf(m, sizeof(m), "Delete these %u files from the archive?", n);
    static PCSTR const yn[] = { "Delete", "Cancel" };
    ShMessageBox(&ApexZipWindow, "ApexZIP", m, MB_ICON_QUESTION, yn, 2, 0, 1, DeleteAnswer, NULL);
}

static VOID FolderAnswer(PVOID Ctx, PCWSTR Path) { AddAnswer(Ctx, Path); }

static VOID AzMenuCommand(PSHWINDOW w, int Cmd)
{
    switch (Cmd) {
    case AC_ADDFILE: ShFileDialogEx(w, FALSE, "Add to Archive", NULL, NULL, NULL, "Pick a file to put in the archive", AddAnswer, NULL); break;
    case AC_ADDFOLDER: ShFolderDialog(w, "Add a Folder", NULL, "The folder and everything in it go into the archive", FolderAnswer, NULL); break;
    case AC_LEVEL0: Az.Level = 0; break;
    case AC_LEVEL1: Az.Level = 1; break;
    case AC_LEVEL6: Az.Level = 6; break;
    case AC_LEVEL9: Az.Level = 9; break;
    case AC_VIEW: CmdView(); break;
    case AC_EXTRACT: CmdExtract(); break;
    case AC_DELETE: CmdDelete(); break;
    case AC_SELECTALL: for (ULONG i = 0; i < Az.Count; i++) Az.Sel[i] = TRUE; break;
    default: break;
    }
    ShInvalidateWindow(w);
}

static VOID AzClick(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y);
    RECT c = ShClientRect(w);
    Az.Note[0] = 0;
    switch (id) {
    case AZ_NEW: case AZ_EMPTY_NEW: CmdNew(); break;
    case AZ_OPEN: case AZ_EMPTY_OPEN: CmdOpen(); break;
    case AZ_ADD: if (Az.Path[0]) CmdAddMenu(c); break;
    case AZ_EXTRACT: CmdExtract(); break;
    case AZ_VIEW: CmdView(); break;
    case AZ_DELETE: CmdDelete(); break;
    case AZ_TEST: if (Az.Count) ZipJobTest(Az.Path, NULL, NULL); break;
    case AZ_LIST: for (ULONG i = 0; i < Az.Count; i++) Az.Sel[i] = FALSE; Az.Focus = -1; break;
    default:
        if (id >= AZ_HEADER && id < AZ_HEADER + COL_COUNT) {
            int col = id - AZ_HEADER;
            if (Az.SortCol == col) Az.SortDesc = !Az.SortDesc;
            else { Az.SortCol = col; Az.SortDesc = col == COL_DATE || col == COL_SIZE || col == COL_PACKED || col == COL_RATIO; }
            AzSort();
        } else if (id >= AZ_ROW && id < AZ_ROW + (int)Az.Count) {
            LONG i = id - AZ_ROW;
            ULONG mods = ShModifiers();
            if (mods & SH_MOD_CTRL) { Az.Sel[Az.Order[i]] = !Az.Sel[Az.Order[i]]; Az.Focus = Az.Anchor = i; }
            else if ((mods & SH_MOD_SHIFT) && Az.Anchor >= 0) {
                for (ULONG k = 0; k < Az.Count; k++) Az.Sel[k] = FALSE;
                for (LONG k = MIN(Az.Anchor, i); k <= MAX(Az.Anchor, i); k++) Az.Sel[Az.Order[k]] = TRUE;
                Az.Focus = i;
            } else SelectOnly(i);
            if (Dbl) CmdView();
        }
        break;
    }
    ShInvalidateWindow(w);
}

static VOID AzContextMenu(PSHWINDOW w, int id, LONG x, LONG y)
{
    if (!Az.Path[0]) return;
    if (id >= AZ_ROW && id < AZ_ROW + (int)Az.Count) {
        LONG i = id - AZ_ROW;
        if (!Az.Sel[Az.Order[i]]) SelectOnly(i);
        else Az.Focus = i;
    }
    ULONG n = AzSelCount(NULL);
    SH_MENU_ITEM m[] = { { "View", AC_VIEW, n != 1, .Bold = TRUE }, { "Extract to...", AC_EXTRACT, !Az.Count }, { NULL, 0 },
                         { "Delete\tDel", AC_DELETE, !n }, { NULL, 0 }, { "Select all\tCtrl+A", AC_SELECTALL, !Az.Count } };
    ShShowPopupMenu(w, m, ARRAYSIZE(m), x, y);
    ShInvalidateWindow(w);
}

static VOID AzKey(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Ctrl && !k->E0) {
        if (k->Code == 0x1E) for (ULONG i = 0; i < Az.Count; i++) Az.Sel[i] = TRUE;     /* Ctrl+A */
        else if (k->Code == 0x18) CmdOpen();                                         /* Ctrl+O */
        else if (k->Code == 0x31) CmdNew();                                          /* Ctrl+N */
        ShInvalidateWindow(w);
        return;
    }
    if (!Az.Count) return;
    LONG rows = VisibleRows(ShClientRect(w)), to = Az.Focus;
    if (k->E0 && k->Code == 0x48) to = Az.Focus - 1;
    else if (k->E0 && k->Code == 0x50) to = Az.Focus + 1;
    else if (k->E0 && k->Code == 0x49) to = Az.Focus - rows;
    else if (k->E0 && k->Code == 0x51) to = Az.Focus + rows;
    else if (k->E0 && k->Code == 0x47) to = 0;
    else if (k->E0 && k->Code == 0x4F) to = (LONG)Az.Count - 1;
    else if (k->Code == 0x1C) { CmdView(); return; }
    else if (k->E0 && k->Code == 0x53) { CmdDelete(); return; }
    else return;
    to = CLAMP(to, 0, (LONG)Az.Count - 1);
    if (k->Shift && Az.Anchor >= 0) {
        for (ULONG i = 0; i < Az.Count; i++) Az.Sel[i] = FALSE;
        for (LONG i = MIN(Az.Anchor, to); i <= MAX(Az.Anchor, to); i++) Az.Sel[Az.Order[i]] = TRUE;
        Az.Focus = to;
    } else SelectOnly(to);
    EnsureVisible();
    ShInvalidateWindow(w);
}

static VOID AzWheel(PSHWINDOW w, LONG Delta)
{
    LONG rows = VisibleRows(ShClientRect(w));
    Az.Scroll -= Delta / 40;
    Az.Scroll = CLAMP(Az.Scroll, 0, MAX(0, (LONG)Az.Count - rows));
    ShInvalidateWindow(w);
}

/* files dragged onto the window go into the archive (the shell hands them to ShFileOperation,
   which sends anything bound for an archive here) */
static SH_DROP_KIND AzDropTarget(PSHWINDOW w, LONG x, LONG y, PWCHAR Dir, ULONG Chars, BOOLEAN Hover)
{
    UNREFERENCED_PARAMETER(w); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Hover);
    if (x < 0 || !Az.Path[0]) return SH_DROP_NONE;
    if (Dir && Chars) { wcsncpy(Dir, Az.Path, Chars - 1); Dir[Chars - 1] = 0; }
    return SH_DROP_FOLDER;
}

static VOID AzOpened(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    AzTitle();
    if (Az.Path[0] && !IsFile(Az.Path)) { AzFree(); Az.Path[0] = 0; AzTitle(); }
}

VOID ApexZipInitialize(VOID)
{
    ExInitializeFastMutex(&Zj.Lock);
    SHWINDOW *w = &ZipJobWindow;
    w->Title = "Compressing...";
    w->Icon = ShIcons.Zip16;
    w->Rect = MakeRect(270, 200, ZJ_W + 2 * FRAME, ZJ_H + TITLE_H + FRAME);
    w->FixedSize = TRUE;
    w->Paint = ZjPaint;
    w->HitTest = ZjHit;
    w->Click = ZjClick;
    w->Key = ZjKey;
    w->QueryClose = ZjQueryClose;
    ShRegisterWindow(w);

    w = &ApexZipWindow;
    AzTitle();
    w->Icon = ShIcons.Zip16;
    w->Rect = MakeRect(200, 90, 780, 500);
    w->MinW = 620;
    w->MinH = 320;
    w->Paint = AzPaint;
    w->HitTest = AzHitTest;
    w->Click = AzClick;
    w->Key = AzKey;
    w->Wheel = AzWheel;
    w->ContextMenu = AzContextMenu;
    w->MenuCommand = AzMenuCommand;
    w->Opened = AzOpened;
    ShSetDropTarget(w, AzDropTarget);
    ShRegisterWindow(w);
}
