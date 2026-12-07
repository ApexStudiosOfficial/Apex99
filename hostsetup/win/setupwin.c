/*
 * setupwin.c - ApexOS Setup for Windows (SETUP-WINDOWS.EXE on the ApexOS discs), Milestone 32.
 *
 * Started from a running Windows, like Windows' own Setup: it takes the ApexOS disc it was started
 * from (or an .iso file), puts it compressed on the EFI system partition with what's needed to
 * start it (hostsetup/core.h), adds an "ApexOS Setup" boot entry, makes it the next thing the PC
 * starts (BootNext, once), and restarts. Windows and the disks aren't touched otherwise; ApexOS
 * Setup itself then asks where to install. It can also take all of that away again.
 *
 * When the EFI system partition is too small for the disc (Windows makes it 100 MB), it can make
 * a FAT32 partition of its own by shrinking drive C: with Windows' diskpart, after asking.
 */
#include "win.h"
#include "../core.h"
#include "assets.h"

/* ------------------------------------------------------------ what the compiler may call */
void *memcpy(void *d, const void *s, SIZE_T n) { BYTE *p = d; const BYTE *q = s; while (n--) *p++ = *q++; return d; }
void *memset(void *d, int c, SIZE_T n) { BYTE *p = d; while (n--) *p++ = (BYTE)c; return d; }
int _fltused;

/* ------------------------------------------------------------ strings */
static int wlen(LPCWSTR s) { int n = 0; while (s[n]) n++; return n; }
static void wcpy(LPWSTR d, LPCWSTR s) { while ((*d++ = *s++)) { } }
static void wcat(LPWSTR d, LPCWSTR s) { wcpy(d + wlen(d), s); }
static void wcata(LPWSTR d, const char *s) { d += wlen(d); while ((*d++ = (BYTE)*s++)) { } }
static void wcatn(LPWSTR d, ULONGLONG v)
{
    WCHAR b[24]; int n = 23; b[n] = 0;
    do { b[--n] = (WCHAR)('0' + v % 10); v /= 10; } while (v);
    wcat(d, b + n);
}
static void wcatmb(LPWSTR d, ULONGLONG bytes) { wcatn(d, (bytes + 1048575) / 1048576); wcat(d, L" MB"); }
static int wieq(LPCWSTR a, LPCWSTR b)
{
    for (;; a++, b++) {
        WCHAR x = *a >= 'a' && *a <= 'z' ? *a - 32 : *a, y = *b >= 'a' && *b <= 'z' ? *b - 32 : *b;
        if (x != y) return 0;
        if (!x) return 1;
    }
}

/* ------------------------------------------------------------ the API that's loaded when needed
   (newer Windows, or only needed by some steps: missing pieces give a message, not a load error) */
static struct {
    BOOL (*GetFwVar)(LPCWSTR, LPCWSTR, void *, DWORD);
    BOOL (*SetFwVar)(LPCWSTR, LPCWSTR, const void *, DWORD);
    HANDLE (*FindFirstVolume)(LPWSTR, DWORD);
    BOOL (*FindNextVolume)(HANDLE, LPWSTR, DWORD);
    BOOL (*FindVolumeClose)(HANDLE);
    BOOL (*GetVolumeInformation)(LPCWSTR, LPWSTR, DWORD, DWORD *, DWORD *, DWORD *, LPWSTR, DWORD);
    BOOL (*SetVolumeMountPoint)(LPCWSTR, LPCWSTR);
    BOOL (*DeleteVolumeMountPoint)(LPCWSTR);
    BOOL (*OpenProcessToken)(HANDLE, DWORD, HANDLE *);
    BOOL (*LookupPrivilegeValue)(LPCWSTR, LPCWSTR, LUID *);
    BOOL (*AdjustTokenPrivileges)(HANDLE, BOOL, TOKEN_PRIVILEGES *, DWORD, void *, DWORD *);
    BOOL (*SetProcessDPIAware)(void);
} Api;

static void LoadApi(void)
{
    HMODULE k = LoadLibraryW(L"kernel32.dll"), a = LoadLibraryW(L"advapi32.dll"), u = LoadLibraryW(L"user32.dll");
    Api.GetFwVar = GetProcAddress(k, "GetFirmwareEnvironmentVariableW");
    Api.SetFwVar = GetProcAddress(k, "SetFirmwareEnvironmentVariableW");
    Api.FindFirstVolume = GetProcAddress(k, "FindFirstVolumeW");
    Api.FindNextVolume = GetProcAddress(k, "FindNextVolumeW");
    Api.FindVolumeClose = GetProcAddress(k, "FindVolumeClose");
    Api.GetVolumeInformation = GetProcAddress(k, "GetVolumeInformationW");
    Api.SetVolumeMountPoint = GetProcAddress(k, "SetVolumeMountPointW");
    Api.DeleteVolumeMountPoint = GetProcAddress(k, "DeleteVolumeMountPointW");
    if (a) {
        Api.OpenProcessToken = GetProcAddress(a, "OpenProcessToken");
        Api.LookupPrivilegeValue = GetProcAddress(a, "LookupPrivilegeValueW");
        Api.AdjustTokenPrivileges = GetProcAddress(a, "AdjustTokenPrivileges");
    }
    if (u) Api.SetProcessDPIAware = GetProcAddress(u, "SetProcessDPIAware");
}

static BOOL EnablePrivilege(LPCWSTR Name)
{
    HANDLE tok;
    TOKEN_PRIVILEGES tp;
    if (!Api.OpenProcessToken || !Api.OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) return FALSE;
    tp.PrivilegeCount = 1;
    tp.Attributes = SE_PRIVILEGE_ENABLED;
    BOOL ok = Api.LookupPrivilegeValue(NULL, Name, &tp.Luid) && Api.AdjustTokenPrivileges(tok, FALSE, &tp, 0, NULL, NULL)
              && GetLastError() == 0;
    CloseHandle(tok);
    return ok;
}

/* ------------------------------------------------------------ the firmware's variables */
static const WCHAR GlobalVar[] = L"{8BE4DF61-93CA-11D2-AA0D-00E098032B8C}";

static BOOL IsUefi(void)
{
    if (!Api.GetFwVar) return FALSE;
    Api.GetFwVar(L"", L"{00000000-0000-0000-0000-000000000000}", NULL, 0);
    return GetLastError() != ERROR_INVALID_FUNCTION;       /* legacy BIOS: "invalid function" */
}

static void BootName(LPWSTR Out, DWORD N)
{
    static const char hex[] = "0123456789ABCDEF";
    wcpy(Out, L"Boot0000");
    for (int i = 0; i < 4; i++) Out[7 - i] = hex[(N >> (4 * i)) & 15];
}

/* our boot entry's number, or -1 */
static int FindOurEntry(void)
{
    static BYTE opt[1024];
    WCHAR name[16];
    for (DWORD n = 0; n < 0x100; n++) {
        BootName(name, n);
        DWORD sz = Api.GetFwVar(name, GlobalVar, opt, sizeof(opt));
        if (sz && hs_is_our_option(opt, sz)) return (int)n;
    }
    return -1;
}

static BOOL WriteBootEntry(const HS_PARTITION *P, LPWSTR Err)
{
    static BYTE opt[512], scratch[1024];
    static WORD order[512];
    WCHAR name[16];
    if (!EnablePrivilege(L"SeSystemEnvironmentPrivilege")) { wcpy(Err, L"Windows didn't allow changing the firmware's boot entries."); return FALSE; }
    int num = FindOurEntry();
    if (num < 0)
        for (DWORD n = 0; n < 0x1000 && num < 0; n++) {
            BootName(name, n);
            if (!Api.GetFwVar(name, GlobalVar, scratch, sizeof(scratch))) num = (int)n;
        }
    if (num < 0) { wcpy(Err, L"The firmware has no free boot entry."); return FALSE; }
    BootName(name, (DWORD)num);
    DWORD len = hs_load_option(opt, P, HS_ENTRY_NAME, HS_LOADER);
    if (!Api.SetFwVar(name, GlobalVar, opt, len)) { wcpy(Err, L"The firmware didn't accept the new boot entry."); return FALSE; }
    /* at the end of the boot order (so it's also in the PC's boot menu), and next, once */
    DWORD osz = Api.GetFwVar(L"BootOrder", GlobalVar, order, sizeof(order) - 2), cnt = osz / 2, found = 0;
    for (DWORD i = 0; i < cnt; i++) if (order[i] == num) found = 1;
    if (!found) { order[cnt++] = (WORD)num; Api.SetFwVar(L"BootOrder", GlobalVar, order, cnt * 2); }
    WORD next = (WORD)num;
    if (!Api.SetFwVar(L"BootNext", GlobalVar, &next, 2)) { wcpy(Err, L"The firmware didn't accept BootNext."); return FALSE; }
    return TRUE;
}

static void RemoveBootEntry(void)
{
    static WORD order[512];
    WCHAR name[16];
    if (!EnablePrivilege(L"SeSystemEnvironmentPrivilege")) return;
    int num = FindOurEntry();
    if (num < 0) return;
    BootName(name, (DWORD)num);
    Api.SetFwVar(name, GlobalVar, NULL, 0);
    DWORD osz = Api.GetFwVar(L"BootOrder", GlobalVar, order, sizeof(order)), cnt = osz / 2, k = 0;
    for (DWORD i = 0; i < cnt; i++) if (order[i] != num) order[k++] = order[i];
    if (k != cnt) Api.SetFwVar(L"BootOrder", GlobalVar, order, k * 2);
    WORD next;
    if (Api.GetFwVar(L"BootNext", GlobalVar, &next, 2) == 2 && next == num) Api.SetFwVar(L"BootNext", GlobalVar, NULL, 0);
}

/* ------------------------------------------------------------ the disc image */
typedef struct { HANDLE H; BOOL Volume; BYTE *Bounce; } SRC;
static SRC Src;
static HS_IMAGE Image;
static WCHAR SourceName[MAX_PATH + 32];
static BOOL HaveImage;

static int SrcRead(void *Ctx, hs_u64 Off, void *Buf, hs_u32 Len)
{
    SRC *s = Ctx;
    BYTE *o = Buf;
    while (Len) {
        /* a volume reads whole sectors only: through a bounce buffer of 1 MB */
        hs_u64 base = Off & ~2047ull;
        DWORD skip = (DWORD)(Off - base), want = (skip + Len + 2047) & ~2047u;
        if (want > 1048576) want = 1048576;
        LARGE_INTEGER at; at.QuadPart = (LONGLONG)base;
        DWORD got = 0;
        if (!SetFilePointerEx(s->H, at, NULL, 0) || !ReadFile(s->H, s->Bounce, want, &got, NULL) || got <= skip) return 0;
        DWORD n = got - skip;
        if (n > Len) n = Len;
        memcpy(o, s->Bounce + skip, n);
        o += n; Off += n; Len -= n;
    }
    return 1;
}

static BOOL OpenSource(LPCWSTR Path, BOOL Volume)
{
    if (Src.H && Src.H != INVALID_HANDLE_VALUE) CloseHandle(Src.H);
    if (!Src.Bounce) Src.Bounce = VirtualAlloc(NULL, 1048576, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    Src.H = CreateFileW(Path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    Src.Volume = Volume;
    HaveImage = FALSE;
    if (Src.H == INVALID_HANDLE_VALUE) return FALSE;
    memset(&Image, 0, sizeof(Image));
    Image.Read = SrcRead;
    Image.Ctx = &Src;
    HaveImage = hs_open(&Image) == HS_OK;
    return HaveImage;
}

/* the disc this program was started from: a DVD, or an .iso file Windows has opened as a drive */
static void FindOwnDisc(void)
{
    WCHAR exe[MAX_PATH], vol[8] = L"\\\\.\\X:";
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    if (exe[1] != ':') return;
    vol[4] = exe[0];
    if (OpenSource(vol, TRUE)) { wcpy(SourceName, L"drive "); SourceName[6] = exe[0]; SourceName[7] = ':'; SourceName[8] = 0; }
}

/* ------------------------------------------------------------ where it goes */
typedef struct {
    WCHAR Root[64];            /* "\\?\Volume{...}\" or "Z:\" */
    HS_PARTITION Part;
    ULONGLONG Free, Size;
    BOOL Found, OwnPartition;  /* our own FAT32 partition rather than the EFI one */
} TARGET;
static TARGET Esp, OwnPart;

#define IOCTL_DISK_GET_PARTITION_INFO_EX 0x70048
#define IOCTL_DISK_GET_DRIVE_LAYOUT_EX 0x70050
#define IOCTL_DISK_GET_DRIVE_GEOMETRY_EX 0x700A0
#define IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS 0x560000

/* a volume's partition (number, where, its GUID or the disk's MBR signature), by its root */
static BOOL PartitionOf(LPCWSTR Root, HS_PARTITION *P, BOOL *IsEsp)
{
    WCHAR dev[72];
    wcpy(dev, Root);
    int n = wlen(dev);
    if (n && dev[n - 1] == '\\') dev[n - 1] = 0;
    if (dev[1] == ':') { wcpy(dev, L"\\\\.\\X:"); dev[4] = Root[0]; }
    HANDLE h = CreateFileW(dev, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    static BYTE pi[144], ext[64], geo[256], lay[4096];
    DWORD got;
    BOOL ok = DeviceIoControl(h, IOCTL_DISK_GET_PARTITION_INFO_EX, NULL, 0, pi, sizeof(pi), &got, NULL)
              && DeviceIoControl(h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, NULL, 0, ext, sizeof(ext), &got, NULL);
    CloseHandle(h);
    if (!ok || *(DWORD *)ext != 1) return FALSE;              /* one partition, on one disk */
    DWORD disk = *(DWORD *)(ext + 8);
    WCHAR phys[40] = L"\\\\.\\PhysicalDrive";
    wcatn(phys, disk);
    h = CreateFileW(phys, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    DWORD bps = 512;
    if (DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, NULL, 0, geo, sizeof(geo), &got, NULL)) bps = *(DWORD *)(geo + 20);
    BOOL lok = DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_LAYOUT_EX, NULL, 0, lay, sizeof(lay), &got, NULL);
    CloseHandle(h);
    if (!bps) bps = 512;
    P->Gpt = *(DWORD *)pi == 1;
    P->Number = *(DWORD *)(pi + 24);
    P->StartLba = (hs_u64)*(LONGLONG *)(pi + 8) / bps;
    P->SizeLba = (hs_u64)*(LONGLONG *)(pi + 16) / bps;
    if (P->Gpt) {
        memcpy(P->Signature, pi + 48, 16);
        *IsEsp = hs_memeq(pi + 32, hs_esp_type, 16);
    } else {
        if (!lok) return FALSE;
        memcpy(P->Signature, lay + 8, 4);                     /* the MBR disk signature */
        *IsEsp = pi[32] == 0xEF;
    }
    return TRUE;
}

static void SpaceOf(TARGET *T)
{
    ULONGLONG avail = 0, total = 0, fr = 0;
    if (GetDiskFreeSpaceExW(T->Root, &avail, &total, &fr)) { T->Free = avail; T->Size = total; }
    /* what we put there before is ours to replace */
    WCHAR p[128];
    wcpy(p, T->Root); wcata(p, HS_DIR "\\" HS_IMAGE_NAME);
    HANDLE h = CreateFileW(p, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    LARGE_INTEGER sz;
    if (h != INVALID_HANDLE_VALUE) { if (GetFileSizeEx(h, &sz)) T->Free += (ULONGLONG)sz.QuadPart; CloseHandle(h); }
}

static void FindTargets(void)
{
    WCHAR vol[64], label[40];
    memset(&Esp, 0, sizeof(Esp));
    memset(&OwnPart, 0, sizeof(OwnPart));
    if (!Api.FindFirstVolume) return;
    HANDLE f = Api.FindFirstVolume(vol, 64);
    if (f == INVALID_HANDLE_VALUE) return;
    do {
        HS_PARTITION p;
        BOOL isEsp = FALSE;
        if (!PartitionOf(vol, &p, &isEsp)) continue;
        label[0] = 0;
        if (Api.GetVolumeInformation) Api.GetVolumeInformation(vol, label, 40, NULL, NULL, NULL, NULL, 0);
        TARGET *t = isEsp && !Esp.Found ? &Esp : wieq(label, L"APEXSETUP") && !OwnPart.Found ? &OwnPart : NULL;
        if (!t) continue;
        wcpy(t->Root, vol);
        t->Part = p;
        t->Found = TRUE;
        t->OwnPartition = t == &OwnPart;
        SpaceOf(t);
    } while (Api.FindNextVolume(f, vol, 64));
    Api.FindVolumeClose(f);
}

static BOOL AlreadyThere(void)
{
    WCHAR p[128];
    if (Esp.Found) { wcpy(p, Esp.Root); wcata(p, HS_DIR); if (GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES) return TRUE; }
    return OwnPart.Found || (Api.GetFwVar && EnablePrivilege(L"SeSystemEnvironmentPrivilege") && FindOurEntry() >= 0);
}

/* ------------------------------------------------------------ diskpart, for a partition of its own */
static BOOL RunDiskpart(const char *Script, LPWSTR Err)
{
    WCHAR tmp[MAX_PATH], script[MAX_PATH], cmd[MAX_PATH * 3], sys[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    wcpy(script, tmp); wcat(script, L"apexos-diskpart.txt");
    HANDLE h = CreateFileW(script, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) { wcpy(Err, L"Couldn't write the diskpart script."); return FALSE; }
    DWORD n = 0, w;
    while (Script[n]) n++;
    WriteFile(h, Script, n, &w, NULL);
    CloseHandle(h);
    GetSystemDirectoryW(sys, MAX_PATH);
    wcpy(cmd, L"\""); wcat(cmd, sys); wcat(cmd, L"\\diskpart.exe\" /s \""); wcat(cmd, script); wcat(cmd, L"\"");
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        wcpy(Err, L"Couldn't start diskpart."); DeleteFileW(script); return FALSE;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    DeleteFileW(script);
    if (code) { wcpy(Err, L"diskpart couldn't make the partition (drive C: may not have room to shrink, or the space after it is taken)."); return FALSE; }
    return TRUE;
}

static WCHAR FreeLetter(void)
{
    DWORD used = GetLogicalDrives();
    for (int l = 'Z'; l >= 'H'; l--) if (!(used & (1u << (l - 'A')))) return (WCHAR)l;
    return 0;
}

/* ------------------------------------------------------------ the work */
static BYTE *Packed;            /* the compressed disc */
static hs_u32 PackedSize;
static volatile int Progress;
static WCHAR Status[256], Result[1024];
static HWND Wnd;
static BOOL MakePartition, RemoveMode;
#define WM_PROGRESS (WM_APP + 1)
#define WM_DONE (WM_APP + 2)

static void Say(int Percent, LPCWSTR Text)
{
    Progress = Percent;
    if (Text) wcpy(Status, Text);
    PostMessageW(Wnd, WM_PROGRESS, 0, 0);
}

/* read the whole disc and compress it (before asking where it goes, so the size is known) */
static DWORD PrepareThread(void *Arg)
{
    (void)Arg;
    hs_u32 size = (hs_u32)Image.Size;
    BYTE *disc = VirtualAlloc(NULL, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (Packed) { VirtualFree(Packed, 0, MEM_RELEASE); Packed = NULL; }
    Packed = VirtualAlloc(NULL, APXLZ_BOUND(size), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    void *work = VirtualAlloc(NULL, APXLZ_WORK_BYTES, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!disc || !Packed || !work) { wcpy(Result, L"There isn't enough memory to prepare Apex99 Setup."); PostMessageW(Wnd, WM_DONE, 0, 0); return 0; }
    for (hs_u32 at = 0; at < size; ) {
        hs_u32 n = size - at > 4194304 ? 4194304 : size - at;
        if (!SrcRead(&Src, at, disc + at, n)) {
            wcpy(Result, L"The Apex99 disc couldn't be read.");
            VirtualFree(disc, 0, MEM_RELEASE); PostMessageW(Wnd, WM_DONE, 0, 0); return 0;
        }
        at += n;
        Say((int)((ULONGLONG)at * 60 / size), L"Reading the Apex99 disc...");
    }
    Say(62, L"Compressing...");
    PackedSize = apxlz_compress(disc, size, Packed, work);
    VirtualFree(disc, 0, MEM_RELEASE);
    VirtualFree(work, 0, MEM_RELEASE);
    Say(100, L"Ready");
    PostMessageW(Wnd, WM_DONE, 1, 0);
    return 0;
}

static BOOL WriteWhole(LPCWSTR Path, const void *Data, DWORD Size, int From, int To)
{
    HANDLE h = CreateFileW(Path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    const BYTE *p = Data;
    for (DWORD at = 0; at < Size; ) {
        DWORD n = Size - at > 4194304 ? 4194304 : Size - at, w = 0;
        if (!WriteFile(h, p + at, n, &w, NULL) || w != n) { CloseHandle(h); return FALSE; }
        at += n;
        if (To > From) Say(From + (int)((ULONGLONG)at * (To - From) / Size), NULL);
    }
    FlushFileBuffers(h);
    CloseHandle(h);
    return TRUE;
}

static ULONGLONG Needed(void) { return (ULONGLONG)PackedSize + 4 * 1048576; }

static DWORD InstallThread(void *Arg)
{
    (void)Arg;
    static BYTE file[4 * 1048576];
    WCHAR err[256] = L"", root[64], path[160];
    TARGET *t = &Esp;
    WCHAR mounted = 0;
    if (MakePartition && !OwnPart.Found) {
        /* shrink C: and make "APEXSETUP" (FAT32) in the space */
        Say(5, L"Making a partition for Apex99 Setup...");
        WCHAR l = FreeLetter();
        ULONGLONG mb = Needed() / 1048576 + 64;
        if (mb < 256) mb = 256;
        static char script[512];
        char num[24]; int n = 23; num[n] = 0;
        ULONGLONG v = mb;
        do { num[--n] = (char)('0' + v % 10); v /= 10; } while (v);
        int o = 0;
        const char *parts[] = { "select volume C\r\nshrink desired=", num + n, " minimum=", num + n,
                                "\r\ncreate partition primary size=", num + n,
                                "\r\nformat fs=fat32 quick label=APEXSETUP\r\nassign letter=", NULL };
        for (int i = 0; parts[i]; i++) for (const char *c = parts[i]; *c; c++) script[o++] = *c;
        script[o++] = (char)l; script[o++] = '\r'; script[o++] = '\n'; script[o] = 0;
        if (!l || !RunDiskpart(script, err)) { if (!l) wcpy(err, L"There's no free drive letter."); goto fail; }
        wcpy(OwnPart.Root, L"X:\\"); OwnPart.Root[0] = l;
        BOOL isEsp;
        if (!PartitionOf(OwnPart.Root, &OwnPart.Part, &isEsp)) { wcpy(err, L"The new partition couldn't be found."); goto fail; }
        OwnPart.Found = TRUE;
        mounted = l;
    }
    if (MakePartition || (OwnPart.Found && !Esp.Found)) t = &OwnPart;
    if (!t->Found) { wcpy(err, L"This PC has no EFI system partition."); goto fail; }
    wcpy(root, t->Root);

    Say(15, L"Copying the files that start Apex99 Setup...");
    wcpy(path, root); wcata(path, "EFI"); CreateDirectoryW(path, NULL);
    wcpy(path, root); wcata(path, HS_DIR);
    if (!CreateDirectoryW(path, NULL) && GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES && root[1] != ':') {
        /* some Windows won't open the EFI partition by its volume name: a drive letter for a moment */
        WCHAR l = FreeLetter();
        WCHAR lr[4] = L"X:\\";
        lr[0] = l;
        if (!l || !Api.SetVolumeMountPoint || !Api.SetVolumeMountPoint(lr, root)) { wcpy(err, L"Windows didn't allow writing to the EFI system partition."); goto fail; }
        mounted = l;
        wcpy(root, lr);
        wcpy(path, root); wcata(path, "EFI"); CreateDirectoryW(path, NULL);
        wcpy(path, root); wcata(path, HS_DIR); CreateDirectoryW(path, NULL);
    }
    for (int i = 0; i < 3; i++) {
        hs_u32 n = hs_read_file(&Image, hs_efi_files[i].Disc, file, sizeof(file));
        wcpy(path, root); wcata(path, HS_DIR "\\"); wcata(path, hs_efi_files[i].Name);
        if (!n || !WriteWhole(path, file, n, 0, 0)) { wcpy(err, L"Couldn't copy "); wcata(err, hs_efi_files[i].Name); wcat(err, L"."); goto fail; }
    }
    {
        char key[40];
        hs_u32 n = hs_find_prefix(&Image, "ENROLL", key, sizeof(key)) ? hs_read_file(&Image, key, file, sizeof(file)) : 0;
        wcpy(path, root); wcata(path, HS_DIR "\\" HS_KEY_NAME);
        if (n) WriteWhole(path, file, n, 0, 0);
    }
    Say(20, L"Copying Apex99 Setup...");
    wcpy(path, root); wcata(path, HS_DIR "\\" HS_IMAGE_NAME);
    if (!WriteWhole(path, Packed, PackedSize, 20, 90)) { wcpy(err, L"Couldn't write Apex99 Setup to the partition (is it full?)."); goto fail; }

    Say(92, L"Adding Apex99 Setup to the PC's boot entries...");
    if (!WriteBootEntry(&t->Part, err)) goto fail;
    if (mounted && Api.DeleteVolumeMountPoint) { WCHAR lr[4] = L"X:\\"; lr[0] = mounted; Api.DeleteVolumeMountPoint(lr); }
    Say(100, L"Done");
    PostMessageW(Wnd, WM_DONE, 1, 0);
    return 0;
fail:
    if (mounted && Api.DeleteVolumeMountPoint && !MakePartition) { WCHAR lr[4] = L"X:\\"; lr[0] = mounted; Api.DeleteVolumeMountPoint(lr); }
    wcpy(Result, err);
    PostMessageW(Wnd, WM_DONE, 0, 0);
    return 0;
}

static DWORD RemoveThread(void *Arg)
{
    (void)Arg;
    WCHAR path[160], err[256] = L"";
    Say(10, L"Removing the boot entry...");
    RemoveBootEntry();
    Say(40, L"Removing the files...");
    if (Esp.Found) {
        static const char *names[] = { "shimx64.efi", "grubx64.efi", "mmx64.efi", HS_KEY_NAME, HS_IMAGE_NAME };
        for (int i = 0; i < 5; i++) { wcpy(path, Esp.Root); wcata(path, HS_DIR "\\"); wcata(path, names[i]); DeleteFileW(path); }
        wcpy(path, Esp.Root); wcata(path, HS_DIR); RemoveDirectoryW(path);
    }
    if (OwnPart.Found) {
        /* the partition goes, and C: gets the space back */
        Say(60, L"Giving drive C: its space back...");
        WCHAR l = FreeLetter(), lr[4] = L"X:\\";
        lr[0] = l;
        if (l && Api.SetVolumeMountPoint && Api.SetVolumeMountPoint(lr, OwnPart.Root)) {
            char script[160] = "select volume ";
            int o = 14;
            script[o++] = (char)l;
            const char *rest = "\r\ndelete volume\r\nselect volume C\r\nextend\r\n";
            while (*rest) script[o++] = *rest++;
            script[o] = 0;
            if (!RunDiskpart(script, err)) { wcpy(Result, L"The Apex99 Setup partition couldn't be removed: "); wcat(Result, err); PostMessageW(Wnd, WM_DONE, 0, 0); return 0; }
        }
    }
    Say(100, L"Done");
    PostMessageW(Wnd, WM_DONE, 1, 0);
    return 0;
}

/* ------------------------------------------------------------ the wizard */
enum { PG_WELCOME, PG_PREPARE, PG_READY, PG_INSTALL, PG_DONE, PG_FAILED };
enum { ID_BACK = 1, ID_NEXT, ID_CANCEL, ID_BROWSE, ID_TEXT1 = 10, ID_TEXT2, ID_TEXT3, ID_RADIO1 = 20, ID_RADIO2, ID_CHECK,
       ID_PROGRESS = 30, ID_STATUS };
static int Page, Dpi = 96;
static HWND Ctl[40];
static HFONT Font, FontTitle;
static HBRUSH White, Footer;
static const BYTE *Logo;
static int LogoSize;

static int S(int v) { return MulDiv(v, Dpi, 96); }
#define W_CLIENT 600
#define H_CLIENT 450
#define HEADER 74
#define FOOTER 52

static HWND Make(LPCWSTR Class, DWORD Style, int Id, int X, int Y, int Wd, int Ht)
{
    HWND h = CreateWindowExW(0, Class, L"", WS_CHILD | Style, S(X), S(Y), S(Wd), S(Ht), Wnd, (HMENU)(ULONG_PTR)Id,
                             GetModuleHandleW(NULL), NULL);
    SendMessageW(h, WM_SETFONT, (WPARAM)Font, TRUE);
    Ctl[Id] = h;
    return h;
}
static void Show(int Id, BOOL On) { ShowWindow(Ctl[Id], On ? SW_SHOW : SW_HIDE); }
static void Text(int Id, LPCWSTR T) { SetWindowTextW(Ctl[Id], T); }
static BOOL Checked(int Id) { return SendMessageW(Ctl[Id], BM_GETCHECK, 0, 0) == BST_CHECKED; }

static LPCWSTR TitleText, SubText;

static void SetPage(int P)
{
    static WCHAR t1[1024], t2[1024], t3[1024];
    Page = P;
    for (int i = ID_BROWSE; i <= ID_STATUS; i++) if (Ctl[i]) Show(i, FALSE);
    Show(ID_BACK, TRUE); Show(ID_NEXT, TRUE); Show(ID_CANCEL, TRUE);
    EnableWindow(Ctl[ID_BACK], FALSE); EnableWindow(Ctl[ID_NEXT], TRUE); EnableWindow(Ctl[ID_CANCEL], TRUE);
    Text(ID_NEXT, L"&Next >");
    t1[0] = t2[0] = t3[0] = 0;
    switch (P) {
    case PG_WELCOME: {
        TitleText = L"Install Apex99";
        SubText = L"Restart this PC into Apex99 Setup";
        wcpy(t1, L"This puts Apex99 Setup on this PC and restarts into it, the way Windows Setup does. "
                 L"Nothing on your disks changes until you choose, in Apex99 Setup, where Apex99 goes.");
        if (HaveImage) {
            char d[64];
            hs_describe(&Image, d, sizeof(d));
            wcpy(t2, L"Apex99 disc: "); wcata(t2, d); wcat(t2, L"\nFrom "); wcat(t2, SourceName);
        } else
            wcpy(t2, L"No Apex99 disc was found. Choose the Apex99 .iso file you downloaded, or open the .iso in "
                     L"File Explorer and start SETUP-WINDOWS.EXE from it.");
        Text(ID_TEXT1, t1); Text(ID_TEXT2, t2);
        Show(ID_TEXT1, TRUE); Show(ID_TEXT2, TRUE); Show(ID_BROWSE, TRUE);
        if (AlreadyThere()) {
            Show(ID_RADIO1, TRUE); Show(ID_RADIO2, TRUE);
            Text(ID_RADIO1, L"Get Apex99 Setup ready, then restart into it");
            Text(ID_RADIO2, L"Remove Apex99 Setup from this PC");
        }
        EnableWindow(Ctl[ID_NEXT], HaveImage || Checked(ID_RADIO2));
        Text(ID_TEXT3, L"Requirements: a PC that starts with UEFI (most PCs since 2012). With Secure Boot on, the first start "
                       L"asks you once to enroll Apex99's key.");
        Show(ID_TEXT3, TRUE);
        break;
    }
    case PG_PREPARE:
    case PG_INSTALL:
        TitleText = P == PG_PREPARE ? L"Getting things ready" : RemoveMode ? L"Removing Apex99 Setup" : L"Installing Apex99 Setup";
        SubText = L"This takes a moment";
        Show(ID_PROGRESS, TRUE); Show(ID_STATUS, TRUE);
        EnableWindow(Ctl[ID_NEXT], FALSE); EnableWindow(Ctl[ID_CANCEL], FALSE);
        Progress = 0;
        break;
    case PG_READY: {
        TitleText = L"Ready to install";
        SubText = L"Check where Apex99 Setup goes";
        TARGET *t = OwnPart.Found ? &OwnPart : &Esp;
        BOOL fits = t->Found && t->Free >= Needed();
        wcpy(t1, L"Apex99 Setup takes "); wcatmb(t1, Needed());
        if (!Esp.Found && !OwnPart.Found) {
            wcat(t1, L". This PC has no EFI system partition, so it can't start Apex99 Setup this way. Write the Apex99 disc "
                     L"to a USB drive with Rufus instead.");
            EnableWindow(Ctl[ID_NEXT], FALSE);
        } else if (fits) {
            wcat(t1, OwnPart.Found ? L" and goes on the APEXSETUP partition (" : L" and goes on the EFI system partition (");
            wcatmb(t1, t->Free); wcat(t1, L" free), in a folder of its own, EFI\\ApexOS.");
        } else {
            wcat(t1, L", but the EFI system partition has only "); wcatmb(t1, Esp.Free);
            wcat(t1, L" free. Windows can make a small FAT32 partition for it by shrinking drive C:. Remove Apex99 Setup "
                     L"later (start this program again) and C: gets the space back.");
            ULONGLONG mb = Needed() / 1048576 + 64;
            WCHAR c[96] = L"Shrink drive C: by ";
            wcatn(c, mb < 256 ? 256 : mb); wcat(c, L" MB and make an \"APEXSETUP\" partition");
            Text(ID_CHECK, c); Show(ID_CHECK, TRUE);
            EnableWindow(Ctl[ID_NEXT], Checked(ID_CHECK));
        }
        wcpy(t2, L"Then this PC restarts into Apex99 Setup once; after that it starts Windows as usual, until you choose "
                 L"\"Apex99 Setup\" in its boot menu.\n\nWith Secure Boot on, the first start shows a blue \"Verification failed\" box: "
                 L"press Enter, press a key, choose Enroll key from disk, the EFI partition, EFI\\ApexOS, "
                 HS_KEY_NAME L", then Continue, Yes and Reboot.\n\nIf drive C: uses BitLocker, keep the recovery key at hand.");
        Text(ID_TEXT1, t1); Text(ID_TEXT2, t2);
        Show(ID_TEXT1, TRUE); Show(ID_TEXT2, TRUE);
        EnableWindow(Ctl[ID_BACK], TRUE);
        Text(ID_NEXT, L"&Install");
        break;
    }
    case PG_DONE:
        TitleText = RemoveMode ? L"Apex99 Setup was removed" : L"Apex99 Setup is ready";
        SubText = RemoveMode ? L"Windows starts as usual" : L"Restart to start it";
        if (RemoveMode)
            wcpy(t1, L"The boot entry and the files are gone.");
        else {
            wcpy(t1, L"The next time this PC starts, it starts Apex99 Setup.");
            Show(ID_RADIO1, TRUE); Show(ID_RADIO2, TRUE);
            Text(ID_RADIO1, L"Restart now");
            Text(ID_RADIO2, L"I'll restart later");
            SendMessageW(Ctl[ID_RADIO1], BM_SETCHECK, BST_CHECKED, 0);
            SendMessageW(Ctl[ID_RADIO2], BM_SETCHECK, 0, 0);
        }
        Text(ID_TEXT1, t1); Show(ID_TEXT1, TRUE);
        Text(ID_NEXT, L"&Finish");
        Show(ID_CANCEL, FALSE);
        break;
    case PG_FAILED:
        TitleText = L"Something went wrong";
        SubText = L"Apex99 Setup wasn't installed";
        Text(ID_TEXT1, Result); Show(ID_TEXT1, TRUE);
        EnableWindow(Ctl[ID_BACK], TRUE);
        Text(ID_NEXT, L"&Close");
        Show(ID_CANCEL, FALSE);
        break;
    }
    RECT r = { 0, 0, S(W_CLIENT), S(HEADER) };
    InvalidateRect(Wnd, &r, TRUE);
}

static void Browse(void)
{
    static WCHAR file[MAX_PATH];
    OPENFILENAMEW of;
    memset(&of, 0, sizeof(of));
    of.lStructSize = sizeof(of);
    of.hwndOwner = Wnd;
    of.lpstrFilter = L"Disc images (*.iso)\0*.iso\0All files\0*.*\0";
    of.lpstrFile = file;
    of.nMaxFile = MAX_PATH;
    of.lpstrTitle = L"Choose the Apex99 disc image";
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY;
    if (!GetOpenFileNameW(&of)) return;
    if (OpenSource(file, FALSE)) wcpy(SourceName, file);
    else MessageBoxW(Wnd, L"That file isn't an Apex99 disc image with UEFI support.", L"Apex99 Setup", MB_OK | MB_ICONWARNING);
    SetPage(PG_WELCOME);
}

static void Next(void)
{
    switch (Page) {
    case PG_WELCOME:
        RemoveMode = Checked(ID_RADIO2);
        if (RemoveMode) {
            if (MessageBoxW(Wnd, L"Remove Apex99 Setup's boot entry and files from this PC?", L"Apex99 Setup", MB_YESNO | MB_ICONWARNING) != IDYES) return;
            SetPage(PG_INSTALL);
            CreateThread(NULL, 0, RemoveThread, NULL, 0, NULL);
        } else {
            SetPage(PG_PREPARE);
            CreateThread(NULL, 0, PrepareThread, NULL, 0, NULL);
        }
        break;
    case PG_READY:
        MakePartition = Checked(ID_CHECK);
        SetPage(PG_INSTALL);
        CreateThread(NULL, 0, InstallThread, NULL, 0, NULL);
        break;
    case PG_DONE:
        if (!RemoveMode && Checked(ID_RADIO1)) {
            EnablePrivilege(L"SeShutdownPrivilege");
            ExitWindowsEx(EWX_REBOOT, 0x80020003);            /* planned: operating system, upgrade */
        }
        DestroyWindow(Wnd);
        break;
    case PG_FAILED:
        DestroyWindow(Wnd);
        break;
    }
}

static void PaintHeader(HDC dc)
{
    RECT r = { 0, 0, S(W_CLIENT), S(HEADER) };
    FillRect(dc, &r, White);
    /* the logo, on white */
    static BYTE px[96 * 96 * 4];
    for (int i = 0; i < LogoSize * LogoSize; i++) {
        const BYTE *s = Logo + i * 4;
        int inv = 255 - s[3];
        px[i * 4 + 0] = (BYTE)(s[0] + inv);
        px[i * 4 + 1] = (BYTE)(s[1] + inv);
        px[i * 4 + 2] = (BYTE)(s[2] + inv);
        px[i * 4 + 3] = 0;
    }
    BITMAPINFO bi;
    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = LogoSize;
    bi.bmiHeader.biHeight = -LogoSize;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    int ls = S(48), y = (S(HEADER) - ls) / 2;
    StretchDIBits(dc, S(18), y, ls, ls, 0, 0, LogoSize, LogoSize, px, &bi, DIB_RGB_COLORS, SRCCOPY);
    SetBkMode(dc, TRANSPARENT);
    SelectObject(dc, FontTitle);
    SetTextColor(dc, RGB(0, 51, 153));
    RECT t = { S(82), S(14), S(W_CLIENT - 20), S(44) };
    DrawTextW(dc, TitleText, -1, &t, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(dc, Font);
    SetTextColor(dc, RGB(80, 80, 80));
    RECT st = { S(82), S(44), S(W_CLIENT - 20), S(64) };
    DrawTextW(dc, SubText, -1, &st, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX);
}

static LRESULT WndProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        PaintHeader(dc);
        RECT body = { 0, S(HEADER), S(W_CLIENT), S(H_CLIENT - FOOTER) };
        FillRect(dc, &body, White);
        RECT line = { 0, S(HEADER) - 1, S(W_CLIENT), S(HEADER) };
        HBRUSH b = CreateSolidBrush(RGB(223, 223, 223));
        FillRect(dc, &line, b);
        RECT foot = { 0, S(H_CLIENT - FOOTER), S(W_CLIENT), S(H_CLIENT) };
        FillRect(dc, &foot, Footer);
        RECT fl = { 0, S(H_CLIENT - FOOTER), S(W_CLIENT), S(H_CLIENT - FOOTER) + 1 };
        FillRect(dc, &fl, b);
        DeleteObject(b);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_CTLCOLORSTATIC:
        SetBkColor((HDC)w, RGB(255, 255, 255));
        SetTextColor((HDC)w, RGB(0, 0, 0));
        return (LRESULT)White;
    case WM_CTLCOLORBTN:
        return (LRESULT)Footer;
    case WM_DRAWITEM: {
        DRAWITEMSTRUCT *d = (DRAWITEMSTRUCT *)l;
        if (d->CtlID != ID_PROGRESS) break;
        RECT r = d->rcItem;
        HBRUSH track = CreateSolidBrush(RGB(230, 230, 230)), fill = CreateSolidBrush(RGB(6, 176, 37));
        FillRect(d->hDC, &r, track);
        r.right = r.left + (r.right - r.left) * Progress / 100;
        FillRect(d->hDC, &r, fill);
        DeleteObject(track); DeleteObject(fill);
        return TRUE;
    }
    case WM_PROGRESS:
        Text(ID_STATUS, Status);
        InvalidateRect(Ctl[ID_PROGRESS], NULL, FALSE);
        return 0;
    case WM_DONE:
        if (!w) { SetPage(PG_FAILED); return 0; }
        if (Page == PG_PREPARE) { FindTargets(); SetPage(PG_READY); }
        else SetPage(PG_DONE);
        return 0;
    case WM_COMMAND:
        switch (LOWORD(w)) {
        case ID_NEXT: Next(); return 0;
        case ID_BACK: SetPage(PG_WELCOME); return 0;
        case ID_CANCEL: DestroyWindow(h); return 0;
        case ID_BROWSE: Browse(); return 0;
        case ID_RADIO1: case ID_RADIO2:
            if (Page == PG_WELCOME) EnableWindow(Ctl[ID_NEXT], HaveImage || Checked(ID_RADIO2));
            return 0;
        case ID_CHECK:
            EnableWindow(Ctl[ID_NEXT], Checked(ID_CHECK));
            return 0;
        }
        break;
    case WM_CLOSE:
        if (Page == PG_PREPARE || Page == PG_INSTALL) return 0;          /* not in the middle of it */
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static int Main(void)
{
    LoadApi();
    if (Api.SetProcessDPIAware) Api.SetProcessDPIAware();
    HDC dc = GetDC(NULL);
    Dpi = GetDeviceCaps(dc, LOGPIXELSY);
    ReleaseDC(NULL, dc);
    if (Dpi < 96) Dpi = 96;
    Logo = Dpi >= 168 ? hs_logo96 : Dpi >= 120 ? hs_logo72 : hs_logo48;
    LogoSize = Dpi >= 168 ? 96 : Dpi >= 120 ? 72 : 48;

    /* /preview: the wizard's pages without the checks (to look at them on any PC) */
    LPWSTR (*getCmd)(void) = GetProcAddress(LoadLibraryW(L"kernel32.dll"), "GetCommandLineW");
    BOOL preview = FALSE;
    if (getCmd) for (LPCWSTR c = getCmd(); *c; c++) if (c[0] == '/' && (c[1] == 'p' || c[1] == 'P') && (c[2] == 'r' || c[2] == 'R')) preview = TRUE;
    if (!preview && !IsUefi()) {
        MessageBoxW(NULL, L"This PC starts in legacy BIOS mode, so Apex99 Setup can't be started from Windows.\n\n"
                          L"Write the Apex99 disc to a USB drive with Rufus (or burn it to a DVD) and start the PC from it.",
                    L"Apex99 Setup", MB_OK | MB_ICONERROR);
        return 1;
    }
    FindOwnDisc();
    FindTargets();

    White = CreateSolidBrush(RGB(255, 255, 255));
    Footer = CreateSolidBrush(RGB(240, 240, 240));
    Font = CreateFontW(-MulDiv(9, Dpi, 72), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    FontTitle = CreateFontW(-MulDiv(15, Dpi, 72), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI Light");

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = L"ApexOSSetupWizard";
    RegisterClassExW(&wc);
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT r = { 0, 0, S(W_CLIENT), S(H_CLIENT) };
    AdjustWindowRectEx(&r, style, FALSE, 0);
    int ww = r.right - r.left, wh = r.bottom - r.top;
    Wnd = CreateWindowExW(0, wc.lpszClassName, L"Apex99 Setup", style, (GetSystemMetrics(SM_CXSCREEN) - ww) / 2,
                          (GetSystemMetrics(SM_CYSCREEN) - wh) / 2, ww, wh, NULL, NULL, wc.hInstance, NULL);

    int bx = W_CLIENT - 3 * 92 - 14, by = H_CLIENT - FOOTER + 13;
    Make(L"BUTTON", WS_VISIBLE | WS_TABSTOP, ID_BACK, bx, by, 86, 26);
    Make(L"BUTTON", WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, ID_NEXT, bx + 92, by, 86, 26);
    Make(L"BUTTON", WS_VISIBLE | WS_TABSTOP, ID_CANCEL, bx + 196, by, 86, 26);
    Text(ID_BACK, L"< &Back"); Text(ID_CANCEL, L"Cancel");
    Make(L"STATIC", SS_LEFT | SS_NOPREFIX, ID_TEXT1, 40, HEADER + 20, 520, 70);
    Make(L"STATIC", SS_LEFT | SS_NOPREFIX, ID_TEXT2, 40, HEADER + 96, 520, 150);
    Make(L"BUTTON", WS_TABSTOP, ID_BROWSE, 40, HEADER + 172, 120, 26);
    Text(ID_BROWSE, L"&Browse...");
    Make(L"BUTTON", WS_TABSTOP | BS_AUTORADIOBUTTON | WS_GROUP, ID_RADIO1, 40, HEADER + 214, 520, 22);
    Make(L"BUTTON", WS_TABSTOP | BS_AUTORADIOBUTTON, ID_RADIO2, 40, HEADER + 238, 520, 22);
    SendMessageW(Ctl[ID_RADIO1], BM_SETCHECK, BST_CHECKED, 0);
    Make(L"STATIC", SS_LEFT | SS_NOPREFIX, ID_TEXT3, 40, HEADER + 270, 520, 48);
    Make(L"BUTTON", WS_TABSTOP | BS_AUTOCHECKBOX | BS_MULTILINE, ID_CHECK, 40, HEADER + 250, 520, 36);
    Make(L"STATIC", SS_OWNERDRAW, ID_PROGRESS, 40, HEADER + 70, 520, 18);
    Make(L"STATIC", SS_LEFT | SS_NOPREFIX, ID_STATUS, 40, HEADER + 40, 520, 22);

    SetPage(PG_WELCOME);
    ShowWindow(Wnd, SW_SHOWNORMAL);
    UpdateWindow(Wnd);
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (IsDialogMessageW(Wnd, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

void Start(void) { ExitProcess((UINT)Main()); }
