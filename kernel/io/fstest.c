/*
 * fstest.c - file system self-test, run when booted with /FSTEST
 * (hidden boot menu key 9). Exercises the whole stack through the Zw API
 * and logs PASS/FAIL lines to the kernel debug log.
 */
#include "../inc/apex.h"

static ULONG Passed, Failed;

static NTSTATUS Rename(PCWSTR Path, PCWSTR NewName)
{
    HANDLE h;
    NTSTATUS st = ZwOpenFile(&h, Path, 0);
    if (!NT_SUCCESS(st)) return st;
    UCHAR buf[sizeof(FILE_RENAME_INFORMATION) + 256];
    FILE_RENAME_INFORMATION *r = (FILE_RENAME_INFORMATION *)buf;
    r->ReplaceIfExists = FALSE;
    r->RootDirectory = NULL;
    r->FileNameLength = (ULONG)wcslen(NewName) * 2;
    memcpy(r->FileName, NewName, r->FileNameLength);
    st = ZwSetInformationFile(h, r, sizeof(buf), FileRenameInformation);
    ZwClose(h);
    return st;
}

static VOID Check(BOOLEAN Ok, PCSTR What, NTSTATUS St)
{
    if (Ok) Passed++; else Failed++;
    DbgPrint("FSTEST %s: %s (status %08x)\n", Ok ? "PASS" : "FAIL", What, St);
}

static NTSTATUS MkDir(PCWSTR Path)
{
    HANDLE h;
    NTSTATUS st = ZwCreateFile(&h, Path, FILE_OPEN_IF, FILE_DIRECTORY_FILE, 0, NULL);
    if (NT_SUCCESS(st)) ZwClose(h);
    return st;
}

static ULONG ListDir(PCWSTR Path, BOOLEAN Print)
{
    HANDLE h;
    ULONG count = 0;
    if (!NT_SUCCESS(ZwOpenFile(&h, Path, FILE_DIRECTORY_FILE))) return 0;
    PUCHAR buf = ExAllocatePoolWithTag(NonPagedPool, 4096, 'tsTF');
    BOOLEAN restart = TRUE;
    ULONG got;
    while (buf && NT_SUCCESS(ZwQueryDirectoryFile(h, buf, 4096, FALSE, restart, &got))) {
        restart = FALSE;
        PFILE_DIRECTORY_INFORMATION e = (PFILE_DIRECTORY_INFORMATION)buf;
        for (;;) {
            count++;
            if (Print) {
                CHAR name[128];
                RtlUnicodeToAnsi(name, sizeof(name), e->FileName, e->FileNameLength / 2);
                DbgPrint("FSTEST   %s %-32s %8u bytes\n", (e->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? "<DIR>" : "     ",
                         name, (ULONG)e->EndOfFile.QuadPart);
            }
            if (!e->NextEntryOffset) break;
            e = (PFILE_DIRECTORY_INFORMATION)((PUCHAR)e + e->NextEntryOffset);
        }
    }
    if (buf) ExFreePool(buf);
    ZwClose(h);
    return count;
}

VOID IoFileSystemSelfTest(VOID)
{
    DbgPrint("FSTEST: starting\n");
    STORAGE_DEVICE_SUMMARY devs[8];
    ULONG n = IoQueryStorageDevices(devs, 8);
    ULONG disk = ~0u, di = 0;
    for (ULONG i = 0; i < n; i++) if (devs[i].Type == FILE_DEVICE_DISK) { disk = devs[i].Number; di = i; break; }
    Check(disk != ~0u, "found a hard disk", 0);
    if (disk == ~0u) return;
    if (!devs[di].Initialized) {
        NTSTATUS st = IoInitializeDisk(disk, "APEXOS");
        Check(NT_SUCCESS(st), "initialize disk 0 with FAT32", st);
    }

    /* CD side: read a file through CDFS */
    PVOID data;
    ULONG size;
    NTSTATUS st = IoReadWholeFile(L"\\SystemRoot\\MEDIA\\CLICK.WAV", &data, &size);
    Check(NT_SUCCESS(st) && size > 44 && !memcmp(data, "RIFF", 4), "read \\SystemRoot\\MEDIA\\CLICK.WAV via CDFS", st);
    if (NT_SUCCESS(st)) ExFreePool(data);

    /* folders, several levels deep */
    st = MkDir(L"C:\\Test Folder");
    Check(NT_SUCCESS(st), "create C:\\Test Folder", st);
    st = MkDir(L"C:\\Test Folder\\Level 2");
    Check(NT_SUCCESS(st), "create Level 2", st);
    st = MkDir(L"C:\\Test Folder\\Level 2\\Level Three Is Deeper");
    Check(NT_SUCCESS(st), "create Level Three Is Deeper", st);

    /* a multi-cluster file */
    ULONG len = 70000;
    PUCHAR pat = ExAllocatePoolWithTag(NonPagedPool, len, 'tsTF');
    for (ULONG i = 0; i < len; i++) pat[i] = (UCHAR)(i * 7 + (i >> 8));
    st = IoWriteWholeFile(L"C:\\Test Folder\\Level 2\\Hello World.bin", pat, len);
    Check(NT_SUCCESS(st), "write 70000-byte file", st);
    st = IoReadWholeFile(L"c:/test folder/LEVEL 2/hello world.BIN", &data, &size);
    Check(NT_SUCCESS(st) && size == len && !memcmp(data, pat, len), "read it back (case-insensitive path)", st);
    if (NT_SUCCESS(st)) ExFreePool(data);

    /* partial overwrite in the middle, then append */
    HANDLE h;
    st = ZwOpenFile(&h, L"C:\\Test Folder\\Level 2\\Hello World.bin", FILE_NON_DIRECTORY_FILE);
    if (NT_SUCCESS(st)) {
        LARGE_INTEGER off = { .QuadPart = 1000 };
        ULONG w;
        UCHAR msg[] = "Apex99 was here";
        ZwWriteFile(h, msg, sizeof(msg), &off, &w);
        memcpy(pat + 1000, msg, sizeof(msg));
        off.QuadPart = len;
        ZwWriteFile(h, msg, sizeof(msg), &off, &w);
        ZwClose(h);
    }
    st = IoReadWholeFile(L"C:\\Test Folder\\Level 2\\Hello World.bin", &data, &size);
    Check(NT_SUCCESS(st) && size == len + 16 && !memcmp(data, pat, len) && !memcmp((PUCHAR)data + len, "Apex99 was here", 16),
          "overwrite middle + append", st);
    if (NT_SUCCESS(st)) ExFreePool(data);
    ExFreePool(pat);

    /* short-name cases */
    static const PCWSTR names[] = { L"C:\\README.TXT", L"C:\\notes.txt", L"C:\\Mixed Case Name.Txt",
                                    L"C:\\a.very.dotted.name.log", L"C:\\Long File Name Number One.txt",
                                    L"C:\\Long File Name Number Two.txt" };
    for (ULONG i = 0; i < ARRAYSIZE(names); i++) {
        CHAR txt[64];
        int tl = _snprintf(txt, sizeof(txt), "File %u says hello.\r\n", i);
        st = IoWriteWholeFile(names[i], txt, (ULONG)tl);
        Check(NT_SUCCESS(st), "create file with tricky name", st);
    }

    /* lots of entries: the folder grows past one cluster */
    MkDir(L"C:\\Many");
    BOOLEAN ok = TRUE;
    for (ULONG i = 0; i < 60; i++) {
        WCHAR p[64];
        CHAR a[64];
        _snprintf(a, sizeof(a), "C:\\Many\\Item number %02u with a long name.dat", i);
        RtlAnsiToUnicode(p, ARRAYSIZE(p), a);
        NTSTATUS ws = IoWriteWholeFile(p, a, (ULONG)strlen(a));
        if (!NT_SUCCESS(ws)) { if (ok) DbgPrint("FSTEST: %s failed (status %08x)\n", a, ws); ok = FALSE; }
    }
    Check(ok, "create 60 long-named files", 0);
    ULONG c = ListDir(L"C:\\Many", FALSE);
    Check(c == 60, "directory lists 60 entries", c);
    for (ULONG i = 0; i < 60; i += 2) {
        WCHAR p[64];
        CHAR a[64];
        _snprintf(a, sizeof(a), "C:\\Many\\Item number %02u with a long name.dat", i);
        RtlAnsiToUnicode(p, ARRAYSIZE(p), a);
        ZwDeleteFile(p);
    }
    c = ListDir(L"C:\\Many", FALSE);
    Check(c == 30, "delete every other file", c);

    /* rename */
    st = ZwOpenFile(&h, L"C:\\notes.txt", 0);
    if (NT_SUCCESS(st)) {
        UCHAR buf[sizeof(FILE_RENAME_INFORMATION) + 64];
        FILE_RENAME_INFORMATION *r = (FILE_RENAME_INFORMATION *)buf;
        PCWSTR nn = L"Renamed Notes.txt";
        r->ReplaceIfExists = FALSE;
        r->RootDirectory = NULL;
        r->FileNameLength = (ULONG)wcslen(nn) * 2;
        memcpy(r->FileName, nn, r->FileNameLength);
        st = ZwSetInformationFile(h, r, sizeof(buf), FileRenameInformation);
        ZwClose(h);
    }
    Check(NT_SUCCESS(st), "rename notes.txt", st);
    st = IoReadWholeFile(L"C:\\Renamed Notes.txt", &data, &size);
    Check(NT_SUCCESS(st) && size > 10, "renamed file readable", st);
    if (NT_SUCCESS(st)) ExFreePool(data);
    HANDLE h2;
    st = ZwOpenFile(&h2, L"C:\\notes.txt", 0);
    Check(st == STATUS_OBJECT_NAME_NOT_FOUND, "old name is gone", st);
    if (NT_SUCCESS(st)) ZwClose(h2);

    /* moves between folders (a rename with a volume-relative path, as Computer uses for Cut + Paste) */
    MkDir(L"C:\\Moved Here");
    st = Rename(L"C:\\Renamed Notes.txt", L"\\Moved Here\\Notes.txt");
    Check(NT_SUCCESS(st), "move a file into another folder", st);
    st = IoReadWholeFile(L"C:\\Moved Here\\Notes.txt", &data, &size);
    Check(NT_SUCCESS(st) && size > 10, "moved file readable", st);
    if (NT_SUCCESS(st)) ExFreePool(data);
    st = Rename(L"C:\\Many", L"\\Moved Here\\Many");
    Check(NT_SUCCESS(st), "move a folder into another folder", st);
    c = ListDir(L"C:\\Moved Here\\Many", FALSE);
    Check(c == 30, "moved folder keeps its 30 files", c);
    st = Rename(L"C:\\Moved Here", L"\\Moved Here\\Many\\Inside");
    Check(st == STATUS_INVALID_PARAMETER, "refuse to move a folder into itself", st);
    st = Rename(L"C:\\Moved Here\\Many", L"\\Many");
    Check(NT_SUCCESS(st) && ListDir(L"C:\\Many", FALSE) == 30, "move it back to the root", st);

    /* deletes */
    st = ZwDeleteFile(L"C:\\Test Folder\\Level 2");
    Check(st == STATUS_DIRECTORY_NOT_EMPTY, "refuse to delete a non-empty folder", st);
    st = ZwDeleteFile(L"C:\\Test Folder\\Level 2\\Level Three Is Deeper");
    Check(NT_SUCCESS(st), "delete an empty folder", st);
    st = ZwOpenFile(&h2, L"C:\\Nope\\file.txt", 0);
    Check(st == STATUS_OBJECT_PATH_NOT_FOUND, "missing path reported", st);

    /* CD is read-only */
    st = IoWriteWholeFile(L"D:\\x.txt", "x", 1);
    Check(!NT_SUCCESS(st), "CD refuses writes", st);

    /* volume information */
    st = ZwOpenFile(&h, L"C:\\", FILE_DIRECTORY_FILE);
    if (NT_SUCCESS(st)) {
        FILE_FS_SIZE_INFORMATION si;
        FILE_FS_VOLUME_INFORMATION vi;
        FILE_FS_ATTRIBUTE_INFORMATION ai;
        ZwQueryVolumeInformationFile(h, &si, sizeof(si), FileFsSizeInformation);
        ZwQueryVolumeInformationFile(h, &vi, sizeof(vi), FileFsVolumeInformation);
        ZwQueryVolumeInformationFile(h, &ai, sizeof(ai), FileFsAttributeInformation);
        ULONG cl = si.SectorsPerAllocationUnit * si.BytesPerSector;
        DbgPrint("FSTEST: C: \"%S\" %S, %u KB free of %u KB\n", vi.VolumeLabel, ai.FileSystemName,
                 (ULONG)(si.AvailableAllocationUnits.QuadPart * cl / 1024),
                 (ULONG)(si.TotalAllocationUnits.QuadPart * cl / 1024));
        ZwClose(h);
    }
    DbgPrint("FSTEST: root of C:\n");
    ListDir(L"C:\\", TRUE);
    DbgPrint("FSTEST: done, %u passed, %u failed\n", Passed, Failed);
}
