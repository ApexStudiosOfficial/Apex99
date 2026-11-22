/*
 * setuplinux.c - ApexOS Setup for Linux (Setup-Linux on the ApexOS discs), Milestone 32.
 *
 * The same job as SETUP-WINDOWS.EXE (see hostsetup/core.h): from a running Linux, put ApexOS Setup
 * on the EFI system partition, add an "ApexOS Setup" boot entry, make it next (BootNext), restart.
 *
 * One static program with no libraries to need: the window is drawn by itself and talks the X11
 * protocol directly (on Wayland desktops, through XWayland), in ApexOS's own fonts; without a
 * display it asks its questions in the terminal. The window runs as you; what needs root (the EFI
 * partition and the firmware's variables) runs as this same program with --apply, through pkexec
 * (which asks for your password) or as root already (sudo).
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <poll.h>
#include <dirent.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/ioctl.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include "../core.h"
#include "assets.h"

/* ================================================================ the disc image */
static int ImgFd = -1;
static HS_IMAGE Image;
static char ImagePath[512];
static int HaveImage;

static int FdRead(void *Ctx, hs_u64 Off, void *Buf, hs_u32 Len)
{
    int fd = *(int *)Ctx;
    hs_u8 *o = Buf;
    while (Len) {
        ssize_t n = pread(fd, o, Len, (off_t)Off);
        if (n <= 0) return 0;
        o += n; Off += (hs_u64)n; Len -= (hs_u32)n;
    }
    return 1;
}

static int OpenImage(const char *Path)
{
    if (ImgFd >= 0) close(ImgFd);
    HaveImage = 0;
    ImgFd = open(Path, O_RDONLY | O_CLOEXEC);
    if (ImgFd < 0) return 0;
    memset(&Image, 0, sizeof(Image));
    Image.Read = FdRead;
    Image.Ctx = &ImgFd;
    if (hs_open(&Image) != HS_OK) { close(ImgFd); ImgFd = -1; return 0; }
    snprintf(ImagePath, sizeof(ImagePath), "%s", Path);
    HaveImage = 1;
    return 1;
}

/* the line of /proc/self/mountinfo for the mount holding Path: its source and type */
static int MountOf(const char *Path, char *Source, size_t SMax, char *Type, size_t TMax, char *Point, size_t PMax)
{
    FILE *f = fopen("/proc/self/mountinfo", "r");
    if (!f) return 0;
    char line[2048];
    size_t best = 0;
    int ok = 0;
    while (fgets(line, sizeof(line), f)) {
        char mp[1024], fs[64], src[512];
        /* id parent maj:min root mountpoint options [optional...] - fstype source superoptions */
        if (sscanf(line, "%*s %*s %*s %*s %1023s", mp) != 1) continue;
        char *dash = strstr(line, " - ");
        if (!dash || sscanf(dash + 3, "%63s %511s", fs, src) != 2) continue;
        size_t l = strlen(mp);
        if (strncmp(Path, mp, l) || (Path[l] && Path[l] != '/' && l > 1)) continue;
        if (l >= best) {
            best = l; ok = 1;
            snprintf(Source, SMax, "%s", src); snprintf(Type, TMax, "%s", fs); snprintf(Point, PMax, "%s", mp);
        }
    }
    fclose(f);
    return ok;
}

/* the disc this program was started from: a DVD, or an .iso opened (loop-mounted) by the desktop */
static void FindOwnDisc(void)
{
    char exe[1024], src[512], fs[64], mp[1024];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n <= 0) return;
    exe[n] = 0;
    if (!MountOf(exe, src, sizeof(src), fs, sizeof(fs), mp, sizeof(mp)) || strcmp(fs, "iso9660")) return;
    if (!strncmp(src, "/dev/loop", 9)) {
        char bf[256], file[512];
        snprintf(bf, sizeof(bf), "/sys/block/%s/loop/backing_file", src + 5);
        FILE *f = fopen(bf, "r");
        if (f && fgets(file, sizeof(file), f)) { file[strcspn(file, "\n")] = 0; if (OpenImage(file)) { fclose(f); return; } }
        if (f) fclose(f);
    }
    OpenImage(src);
}

/* ApexOS .iso files lying about: the Downloads folder, the home folder, here */
#define MAX_FOUND 6
static char Found[MAX_FOUND][512];
static int NFound;
static void FindIsoFiles(void)
{
    const char *home = getenv("HOME");
    char dirs[3][512];
    snprintf(dirs[0], 512, "%s/Downloads", home ? home : "/root");
    snprintf(dirs[1], 512, "%s", home ? home : "/root");
    if (!getcwd(dirs[2], 512)) dirs[2][0] = 0;
    for (int d = 0; d < 3; d++) {
        DIR *dir = opendir(dirs[d]);
        if (!dir) continue;
        struct dirent *e;
        while ((e = readdir(dir)) && NFound < MAX_FOUND) {
            size_t l = strlen(e->d_name);
            if (l < 5 || strcasecmp(e->d_name + l - 4, ".iso") || strncasecmp(e->d_name, "ApexOS", 6)) continue;
            char p[1024];
            snprintf(p, sizeof(p), "%s/%s", dirs[d], e->d_name);
            int dup = 0;
            for (int i = 0; i < NFound; i++) if (!strcmp(Found[i], p)) dup = 1;
            if (!dup && strlen(p) < 512) snprintf(Found[NFound++], 512, "%s", p);
        }
        closedir(dir);
    }
}

/* ================================================================ the EFI system partition */
static char EspPath[512];
static unsigned long long EspFree;

static void FindEsp(void)
{
    static const char *places[] = { "/boot/efi", "/efi", "/boot" };
    EspPath[0] = 0;
    if (getenv("APEXSETUP_ESP")) {
        snprintf(EspPath, sizeof(EspPath), "%s", getenv("APEXSETUP_ESP"));
        struct statvfs v;
        if (!statvfs(EspPath, &v)) EspFree = (unsigned long long)v.f_bavail * v.f_frsize;
        return;
    }
    for (int i = 0; i < 3; i++) {
        char src[512], fs[64], mp[1024];
        if (!MountOf(places[i], src, sizeof(src), fs, sizeof(fs), mp, sizeof(mp))) continue;
        if (strcmp(mp, places[i]) || strcmp(fs, "vfat")) continue;
        snprintf(EspPath, sizeof(EspPath), "%s", places[i]);
        struct statvfs v;
        if (!statvfs(EspPath, &v)) EspFree = (unsigned long long)v.f_bavail * v.f_frsize;
        char p[640];
        struct stat st;
        snprintf(p, sizeof(p), "%s/EFI/ApexOS/" HS_IMAGE_NAME, EspPath);
        if (!stat(p, &st)) EspFree += (unsigned long long)st.st_size;            /* ours to replace */
        return;
    }
}

/* the partition behind a mounted directory: number, start, size, GUID (from the disk's GPT) */
static int PartitionOf(const char *Mount, HS_PARTITION *P, int *IsEsp, char *Err)
{
    if (getenv("APEXSETUP_FAKE_PART")) {                     /* testing: partition 1 of a GPT disk */
        memset(P, 0, sizeof(*P));
        P->Number = 1; P->StartLba = 2048; P->SizeLba = 1048576; P->Gpt = 1;
        for (int i = 0; i < 16; i++) P->Signature[i] = (hs_u8)(0x11 * i);
        *IsEsp = 1;
        return 1;
    }
    struct stat st;
    if (stat(Mount, &st)) { sprintf(Err, "%s isn't there", Mount); return 0; }
    char sys[128], link[1024], buf[64];
    snprintf(sys, sizeof(sys), "/sys/dev/block/%u:%u", major(st.st_dev), minor(st.st_dev));
    ssize_t n = readlink(sys, link, sizeof(link) - 1);
    if (n <= 0) { sprintf(Err, "%s isn't on a disk partition", Mount); return 0; }
    link[n] = 0;
    char *last = strrchr(link, '/');
    if (!last) return 0;
    *last = 0;
    char *disk = strrchr(link, '/');
    if (!disk) return 0;
    disk++;
    unsigned long long num = 0, start = 0, size = 0, lbs = 512;
    const char *names[3] = { "partition", "start", "size" };
    unsigned long long *vals[3] = { &num, &start, &size };
    for (int i = 0; i < 3; i++) {
        char p[192];
        snprintf(p, sizeof(p), "%s/%s", sys, names[i]);
        FILE *f = fopen(p, "r");
        if (!f || !fgets(buf, sizeof(buf), f)) { if (f) fclose(f); sprintf(Err, "%s isn't on a disk partition", Mount); return 0; }
        fclose(f);
        *vals[i] = strtoull(buf, NULL, 10);
    }
    char p[192];
    snprintf(p, sizeof(p), "/sys/block/%s/queue/logical_block_size", disk);
    FILE *f = fopen(p, "r");
    if (f && fgets(buf, sizeof(buf), f)) lbs = strtoull(buf, NULL, 10);
    if (f) fclose(f);
    if (!lbs) lbs = 512;
    P->Number = (hs_u32)num;
    P->StartLba = start * 512 / lbs;          /* sysfs counts 512-byte sectors */
    P->SizeLba = size * 512 / lbs;
    snprintf(p, sizeof(p), "/dev/%s", disk);
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) { sprintf(Err, "can't read %s (%s)", p, strerror(errno)); return 0; }
    static hs_u8 sec[4096];
    *IsEsp = 0;
    if (pread(fd, sec, lbs, (off_t)lbs) == (ssize_t)lbs && !memcmp(sec, "EFI PART", 8)) {
        hs_u64 entries = *(hs_u64 *)(sec + 72);
        hs_u32 count = *(hs_u32 *)(sec + 80), esz = *(hs_u32 *)(sec + 84);
        static hs_u8 ent[512];
        if (num < 1 || num > count || esz > sizeof(ent) ||
            pread(fd, ent, esz, (off_t)(entries * lbs + (num - 1) * esz)) != (ssize_t)esz) { close(fd); sprintf(Err, "can't read the partition table of %s", p); return 0; }
        P->Gpt = 1;
        memcpy(P->Signature, ent + 16, 16);
        *IsEsp = !memcmp(ent, hs_esp_type, 16);
    } else if (pread(fd, sec, 512, 0) == 512 && sec[510] == 0x55 && sec[511] == 0xAA) {
        P->Gpt = 0;
        memcpy(P->Signature, sec + 440, 4);
        *IsEsp = num >= 1 && num <= 4 && sec[446 + (num - 1) * 16 + 4] == 0xEF;
    } else { close(fd); sprintf(Err, "%s has no partition table", p); return 0; }
    close(fd);
    return 1;
}

/* ================================================================ the firmware's variables */
#define GLOBAL "-8be4df61-93ca-11d2-aa0d-00e098032b8c"
/* for testing without a UEFI PC: APEXSETUP_EFIVARS (a folder), APEXSETUP_ESP, APEXSETUP_FAKE_UEFI */
static const char *EfiVars(void) { const char *e = getenv("APEXSETUP_EFIVARS"); return e ? e : "/sys/firmware/efi/efivars"; }
static int IsUefi(void) { return getenv("APEXSETUP_FAKE_UEFI") || !access("/sys/firmware/efi", F_OK); }

static int ReadVar(const char *Name, hs_u8 *Buf, int Max)
{
    char p[400];
    snprintf(p, sizeof(p), "%s/%s" GLOBAL, EfiVars(), Name);
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    static hs_u8 tmp[4096];
    int n = (int)read(fd, tmp, sizeof(tmp));
    close(fd);
    if (n < 4) return -1;
    n -= 4;
    if (n > Max) n = Max;
    memcpy(Buf, tmp + 4, (size_t)n);
    return n;
}

static void Mutable(const char *Path)
{
    int fd = open(Path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    long flags = 0;
    if (!ioctl(fd, 0x80086601 /* FS_IOC_GETFLAGS */, &flags) && (flags & 0x10)) {
        flags &= ~0x10L;                                    /* FS_IMMUTABLE_FL: efivarfs sets it */
        ioctl(fd, 0x40086602 /* FS_IOC_SETFLAGS */, &flags);
    }
    close(fd);
}

static int WriteVar(const char *Name, const void *Data, int Len)
{
    char p[400];
    snprintf(p, sizeof(p), "%s/%s" GLOBAL, EfiVars(), Name);
    if (!Len) { Mutable(p); return unlink(p) == 0 || errno == ENOENT; }
    Mutable(p);
    static hs_u8 buf[4096];
    hs_u32 attr = 7;                                        /* non-volatile, boot and runtime */
    memcpy(buf, &attr, 4);
    memcpy(buf + 4, Data, (size_t)Len);
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return 0;
    int ok = write(fd, buf, (size_t)Len + 4) == Len + 4;
    close(fd);
    return ok;
}

static int FindOurEntry(void)
{
    static hs_u8 opt[1024];
    char name[16];
    for (int n = 0; n < 0x100; n++) {
        snprintf(name, sizeof(name), "Boot%04X", n);
        int sz = ReadVar(name, opt, sizeof(opt));
        if (sz > 0 && hs_is_our_option(opt, (hs_u32)sz)) return n;
    }
    return -1;
}

/* ================================================================ the root part (--apply, --remove) */
static int Human;                    /* the terminal version: words for people, not for the window */
static void Report(int Percent, const char *Text)
{
    if (Human) printf("\r  %3d%%  %-60s", Percent, Text); else printf("P %d %s\n", Percent, Text);
    fflush(stdout);
}
static int Fail(const char *Text) { printf(Human ? "\n%s\n" : "ERR %s\n", Text); fflush(stdout); return 1; }

static int WriteFileAll(const char *Path, const void *Data, size_t Size, int From, int To)
{
    int fd = open(Path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return 0;
    const hs_u8 *p = Data;
    for (size_t at = 0; at < Size; ) {
        size_t n = Size - at > 4194304 ? 4194304 : Size - at;
        if (write(fd, p + at, n) != (ssize_t)n) { close(fd); return 0; }
        at += n;
        if (To > From) Report(From + (int)((unsigned long long)at * (unsigned)(To - From) / Size), "Copying ApexOS Setup...");
    }
    fsync(fd);
    close(fd);
    return 1;
}

static int Apply(const char *ImageArg, const char *Packed, const char *Esp, int Reboot)
{
    char err[512] = "", p[700];
    if (geteuid()) return Fail("This step needs root.");
    if (!IsUefi()) return Fail("This PC didn't start with UEFI.");
    if (!OpenImage(ImageArg)) return Fail("That isn't an ApexOS disc image with UEFI support.");
    HS_PARTITION part;
    int isEsp = 0;
    if (!PartitionOf(Esp, &part, &isEsp, err)) return Fail(err);
    if (!isEsp) { snprintf(err, sizeof(err), "%s isn't the EFI system partition.", Esp); return Fail(err); }
    Report(5, "Copying the files that start ApexOS Setup...");
    snprintf(p, sizeof(p), "%s/EFI", Esp); mkdir(p, 0755);
    snprintf(p, sizeof(p), "%s/EFI/ApexOS", Esp); mkdir(p, 0755);
    static hs_u8 file[4 * 1048576];
    for (int i = 0; i < 3; i++) {
        hs_u32 n = hs_read_file(&Image, hs_efi_files[i].Disc, file, sizeof(file));
        snprintf(p, sizeof(p), "%s/EFI/ApexOS/%s", Esp, hs_efi_files[i].Name);
        if (!n || !WriteFileAll(p, file, n, 0, 0)) { snprintf(err, sizeof(err), "Couldn't copy %s.", hs_efi_files[i].Name); return Fail(err); }
    }
    char key[40];
    if (hs_find_prefix(&Image, "ENROLL", key, sizeof(key))) {
        hs_u32 n = hs_read_file(&Image, key, file, sizeof(file));
        snprintf(p, sizeof(p), "%s/EFI/ApexOS/" HS_KEY_NAME, Esp);
        if (n) WriteFileAll(p, file, n, 0, 0);
    }
    /* the compressed disc, made by the window (as you) */
    int fd = open(Packed, O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (fd < 0 || fstat(fd, &st)) return Fail("The prepared ApexOS Setup is gone.");
    hs_u8 *data = malloc((size_t)st.st_size);
    if (!data || read(fd, data, (size_t)st.st_size) != st.st_size) return Fail("The prepared ApexOS Setup couldn't be read.");
    close(fd);
    if (apxlz_size(data, (hs_u32)st.st_size) != Image.Size) return Fail("The prepared ApexOS Setup doesn't match the disc.");
    snprintf(p, sizeof(p), "%s/EFI/ApexOS/" HS_IMAGE_NAME, Esp);
    if (!WriteFileAll(p, data, (size_t)st.st_size, 10, 90)) return Fail("Couldn't write ApexOS Setup to the EFI partition (is it full?).");
    free(data);
    sync();

    Report(92, "Adding ApexOS Setup to the PC's boot entries...");
    int num = FindOurEntry();
    char name[16];
    static hs_u8 scratch[1024];
    for (int n = 0; n < 0x1000 && num < 0; n++) {
        snprintf(name, sizeof(name), "Boot%04X", n);
        if (ReadVar(name, scratch, sizeof(scratch)) < 0) num = n;
    }
    if (num < 0) return Fail("The firmware has no free boot entry.");
    static hs_u8 opt[512];
    hs_u32 len = hs_load_option(opt, &part, HS_ENTRY_NAME, HS_LOADER);
    snprintf(name, sizeof(name), "Boot%04X", num);
    if (!WriteVar(name, opt, (int)len)) { snprintf(err, sizeof(err), "The firmware didn't accept the boot entry (%s).", strerror(errno)); return Fail(err); }
    static hs_u16 order[512];
    int osz = ReadVar("BootOrder", (hs_u8 *)order, sizeof(order) - 2), cnt = osz > 0 ? osz / 2 : 0, found = 0;
    for (int i = 0; i < cnt; i++) if (order[i] == num) found = 1;
    if (!found) { order[cnt++] = (hs_u16)num; WriteVar("BootOrder", order, cnt * 2); }
    hs_u16 next = (hs_u16)num;
    if (!WriteVar("BootNext", &next, 2)) return Fail("The firmware didn't accept BootNext.");
    Report(100, "Done");
    printf(Human ? "\nApexOS Setup is ready: the next time this PC starts, it starts ApexOS Setup.\n" : "OK\n");
    fflush(stdout);
    if (Reboot && getenv("APEXSETUP_NO_REBOOT")) { printf("(would restart now)\n"); fflush(stdout); return 0; }
    if (Reboot) { sync(); execlp("systemctl", "systemctl", "reboot", (char *)NULL); execlp("reboot", "reboot", (char *)NULL); }
    return 0;
}

static int Remove(const char *Esp)
{
    char p[700];
    if (geteuid()) return Fail("This step needs root.");
    Report(20, "Removing the boot entry...");
    int num = FindOurEntry();
    if (num >= 0) {
        char name[16];
        snprintf(name, sizeof(name), "Boot%04X", num);
        WriteVar(name, NULL, 0);
        static hs_u16 order[512];
        int osz = ReadVar("BootOrder", (hs_u8 *)order, sizeof(order)), cnt = osz > 0 ? osz / 2 : 0, k = 0;
        for (int i = 0; i < cnt; i++) if (order[i] != num) order[k++] = order[i];
        if (k != cnt) WriteVar("BootOrder", order, k * 2);
        hs_u16 next;
        if (ReadVar("BootNext", (hs_u8 *)&next, 2) == 2 && next == num) WriteVar("BootNext", NULL, 0);
    }
    Report(60, "Removing the files...");
    if (Esp && *Esp) {
        static const char *names[] = { "shimx64.efi", "grubx64.efi", "mmx64.efi", HS_KEY_NAME, HS_IMAGE_NAME };
        for (int i = 0; i < 5; i++) { snprintf(p, sizeof(p), "%s/EFI/ApexOS/%s", Esp, names[i]); unlink(p); }
        snprintf(p, sizeof(p), "%s/EFI/ApexOS", Esp); rmdir(p);
    }
    sync();
    Report(100, "Done");
    printf("OK\n");
    fflush(stdout);
    return 0;
}

/* ================================================================ preparing (as you) */
static char PackedPath[256];
static unsigned long long PackedSize;
static volatile int Prog;
static char ProgText[256];

static int Prepare(void (*Tick)(void))
{
    hs_u32 size = (hs_u32)Image.Size;
    hs_u8 *disc = malloc(size), *packed = malloc(APXLZ_BOUND(size)), *work = malloc(APXLZ_WORK_BYTES);
    if (!disc || !packed || !work) return 0;
    for (hs_u32 at = 0; at < size; ) {
        hs_u32 n = size - at > 4194304 ? 4194304 : size - at;
        if (!FdRead(&ImgFd, at, disc + at, n)) { free(disc); free(packed); free(work); return 0; }
        at += n;
        Prog = (int)((unsigned long long)at * 60 / size);
        snprintf(ProgText, sizeof(ProgText), "Reading the ApexOS disc...");
        if (Tick) Tick();
    }
    Prog = 62;
    snprintf(ProgText, sizeof(ProgText), "Compressing...");
    if (Tick) Tick();
    hs_u32 psz = apxlz_compress(disc, size, packed, work);
    free(disc); free(work);
    const char *rt = getenv("XDG_RUNTIME_DIR");
    snprintf(PackedPath, sizeof(PackedPath), "%s/apexos-setup-%d.isz", rt && *rt ? rt : "/tmp", (int)getpid());
    int fd = open(PackedPath, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    int ok = fd >= 0 && write(fd, packed, psz) == (ssize_t)psz;
    if (fd >= 0) close(fd);
    chmod(PackedPath, 0644);                                   /* root reads it */
    free(packed);
    PackedSize = psz;
    Prog = 100;
    return ok;
}
static unsigned long long Needed(void) { return PackedSize + 4ull * 1048576; }

/* run the root part: as root already, or through pkexec; its output arrives on *Out */
static pid_t RunRoot(char **Args, int *Out)
{
    int pfd[2];
    if (pipe(pfd)) return -1;
    char self[1024];
    ssize_t n = readlink("/proc/self/exe", self, sizeof(self) - 1);
    if (n <= 0) return -1;
    self[n] = 0;
    pid_t pid = fork();
    if (pid == 0) {
        dup2(pfd[1], 1);
        close(pfd[0]);
        char *argv[16];
        int a = 0;
        if (geteuid()) argv[a++] = "pkexec";
        argv[a++] = self;
        for (int i = 0; Args[i] && a < 15; i++) argv[a++] = Args[i];
        argv[a] = NULL;
        execvp(argv[0], argv);
        printf("ERR %s\n", geteuid() ? "pkexec isn't installed: start this program with sudo instead." : "Couldn't start.");
        fflush(stdout);
        _exit(127);
    }
    close(pfd[1]);
    *Out = pfd[0];
    return pid;
}

/* ================================================================ drawing */
#define WIN_W 600
#define WIN_H 450
#define HEADER 74
#define FOOTER 52
static hs_u32 Px[WIN_W * WIN_H];

typedef struct { hs_u16 Ascent, Descent, Line, Count; const hs_u8 *Tab, *Blob; } FONT;
static FONT FUi, FBold, FTitle;
static void LoadFont(FONT *F, const hs_u8 *D)
{
    F->Count = *(const hs_u16 *)(D + 6);
    F->Ascent = (hs_u16)*(const short *)(D + 8);
    F->Descent = (hs_u16)*(const short *)(D + 10);
    F->Line = (hs_u16)*(const short *)(D + 12);
    F->Tab = D + 16;
    F->Blob = D + 16 + F->Count * 18;          /* entries: cp, advance, x0, y0, w, h, offset - 18 bytes */
}
static const hs_u8 *Glyph(FONT *F, unsigned Cp)
{
    for (int i = 0; i < F->Count; i++) if (*(const hs_u32 *)(F->Tab + i * 18) == Cp) return F->Tab + i * 18;
    return Cp != '?' ? Glyph(F, '?') : NULL;
}
static int TextWidth(FONT *F, const char *S, int N)
{
    int w = 0;
    for (int i = 0; i < N && S[i]; i++) { const hs_u8 *g = Glyph(F, (hs_u8)S[i]); if (g) w += *(const short *)(g + 4); }
    return (w + 8) / 16;
}
static void Blend(int X, int Y, hs_u32 Rgb, int A)
{
    if (X < 0 || Y < 0 || X >= WIN_W || Y >= WIN_H || !A) return;
    hs_u32 d = Px[Y * WIN_W + X];
    int r = (((Rgb >> 16) & 255) * A + ((d >> 16) & 255) * (255 - A)) / 255;
    int g = (((Rgb >> 8) & 255) * A + ((d >> 8) & 255) * (255 - A)) / 255;
    int b = ((Rgb & 255) * A + (d & 255) * (255 - A)) / 255;
    Px[Y * WIN_W + X] = (hs_u32)(r << 16 | g << 8 | b);
}
/* one line at baseline Y */
static void DrawText(FONT *F, int X, int Y, const char *S, int N, hs_u32 Rgb)
{
    int x16 = X * 16;
    for (int i = 0; i < N && S[i]; i++) {
        const hs_u8 *g = Glyph(F, (hs_u8)S[i]);
        if (!g) continue;
        short adv = *(const short *)(g + 4), x0 = *(const short *)(g + 6), y0 = *(const short *)(g + 8);
        hs_u16 w = *(const hs_u16 *)(g + 10), h = *(const hs_u16 *)(g + 12);
        const hs_u8 *a = F->Blob + *(const hs_u32 *)(g + 14);
        int gx = (x16 + 8) / 16 + x0;
        for (int yy = 0; yy < h; yy++)
            for (int xx = 0; xx < w; xx++) Blend(gx + xx, Y + y0 + yy, Rgb, a[yy * w + xx]);
        x16 += adv;
    }
}
/* word-wrapped, returns the height used */
static int DrawWrapped(FONT *F, int X, int Y, int W, const char *S, hs_u32 Rgb)
{
    int y = Y + F->Ascent;
    while (*S) {
        if (*S == '\n') { y += F->Line; S++; continue; }
        int best = 0, n = 0;
        while (S[n] && S[n] != '\n') {
            int e = n;
            while (S[e] && S[e] != ' ' && S[e] != '\n') e++;
            if (TextWidth(F, S, e) > W && best) break;
            best = e; n = e;
            if (S[n] == ' ') n++;
        }
        if (!best) best = n;
        DrawText(F, X, y, S, best, Rgb);
        S += best;
        while (*S == ' ') S++;
        if (*S == '\n') S++;
        y += F->Line;
    }
    return y - Y - F->Ascent + F->Descent;
}
static void Fill(int X, int Y, int W, int H, hs_u32 Rgb)
{
    for (int y = Y; y < Y + H; y++) for (int x = X; x < X + W; x++) if (x >= 0 && y >= 0 && x < WIN_W && y < WIN_H) Px[y * WIN_W + x] = Rgb;
}
static void Frame(int X, int Y, int W, int H, hs_u32 Rgb)
{
    Fill(X, Y, W, 1, Rgb); Fill(X, Y + H - 1, W, 1, Rgb); Fill(X, Y, 1, H, Rgb); Fill(X + W - 1, Y, 1, H, Rgb);
}
static void Logo(int X, int Y)
{
    for (int y = 0; y < 48; y++)
        for (int x = 0; x < 48; x++) {
            const hs_u8 *s = hs_logo48 + (y * 48 + x) * 4;
            hs_u32 d = Px[(Y + y) * WIN_W + X + x];
            int inv = 255 - s[3];
            int r = s[2] + ((d >> 16) & 255) * inv / 255, g = s[1] + ((d >> 8) & 255) * inv / 255, b = s[0] + (d & 255) * inv / 255;
            Px[(Y + y) * WIN_W + X + x] = (hs_u32)(r << 16 | g << 8 | b);
        }
}

/* things that can be clicked, made while drawing */
typedef struct { int X, Y, W, H, Id, Enabled; } HIT;
static HIT Hits[24];
static int NHits, Hover = -1;
enum { B_BACK = 1, B_NEXT, B_CANCEL, R_CHOICE = 10, C_CHECK = 30 };
static void AddHit(int X, int Y, int W, int H, int Id, int En) { if (NHits < 24) Hits[NHits++] = (HIT){ X, Y, W, H, Id, En }; }

static void Button(int X, int Y, const char *Label, int Id, int En, int Default)
{
    int w = 86, h = 26, hot = Hover == Id && En;
    Fill(X, Y, w, h, hot ? 0xE5F1FB : 0xE1E1E1);
    Frame(X, Y, w, h, !En ? 0xBFBFBF : hot || Default ? 0x0078D7 : 0xADADAD);
    if (Default && En) Frame(X + 1, Y + 1, w - 2, h - 2, 0x0078D7);
    int tw = TextWidth(&FUi, Label, 99);
    DrawText(&FUi, X + (w - tw) / 2, Y + 17, Label, 99, En ? 0x000000 : 0x8C8C8C);
    AddHit(X, Y, w, h, Id, En);
}
static void Radio(int X, int Y, int W, const char *Label, int Id, int On)
{
    int hot = Hover == Id;
    for (int y = 0; y < 13; y++)
        for (int x = 0; x < 13; x++) {
            int dx = 2 * x - 12, dy = 2 * y - 12, d = dx * dx + dy * dy;
            if (d <= 144 && d >= 100) Blend(X + x, Y + y, hot ? 0x0078D7 : 0x333333, 255);
            else if (d < 100) Blend(X + x, Y + y, 0xFFFFFF, 255);
            if (On && d <= 30) Blend(X + x, Y + y, 0x0078D7, 255);
        }
    int h = DrawWrapped(&FUi, X + 20, Y - 2, W - 20, Label, 0x000000);
    AddHit(X, Y - 3, W, h + 6, Id, 1);
}
static void Check(int X, int Y, int W, const char *Label, int Id, int On)
{
    int hot = Hover == Id;
    Fill(X, Y, 13, 13, On ? 0x0078D7 : 0xFFFFFF);
    Frame(X, Y, 13, 13, hot || On ? 0x0078D7 : 0x333333);
    if (On) for (int i = 0; i < 4; i++) { Fill(X + 2 + i, Y + 6 + i, 2, 2, 0xFFFFFF); Fill(X + 5 + i, Y + 8 - i, 2, 2, 0xFFFFFF); }
    int h = DrawWrapped(&FUi, X + 20, Y - 2, W - 20, Label, 0x000000);
    AddHit(X, Y - 3, W, h + 6, Id, 1);
}

/* ================================================================ the wizard */
enum { PG_WELCOME, PG_PREPARE, PG_READY, PG_INSTALL, PG_DONE, PG_FAILED };
static int Page, Choice, Present, RemoveMode, RestartNow = 1;
static char Result[512];
static int Choices;                 /* the disc it was started from (if any), then the .iso files */
static char ChoicePath[MAX_FOUND + 1][512];
static char ChoiceLabel[MAX_FOUND + 1][160];

static void BuildChoices(void)
{
    Choices = 0;
    char d[64];
    if (HaveImage) {
        hs_describe(&Image, d, sizeof(d));
        snprintf(ChoicePath[Choices], 512, "%s", ImagePath);
        snprintf(ChoiceLabel[Choices++], 160, "%s, from %s", d, ImagePath);
    }
    for (int i = 0; i < NFound && Choices <= MAX_FOUND; i++) {
        if (HaveImage && !strcmp(Found[i], ImagePath)) continue;
        if (!OpenImage(Found[i])) continue;
        hs_describe(&Image, d, sizeof(d));
        const char *b = strrchr(Found[i], '/');
        snprintf(ChoicePath[Choices], 512, "%s", Found[i]);
        snprintf(ChoiceLabel[Choices++], 160, "%s (%s)", d, b ? b + 1 : Found[i]);
    }
    if (Choices) OpenImage(ChoicePath[0]); else HaveImage = 0;
}

static void Paint(void)
{
    NHits = 0;
    Fill(0, 0, WIN_W, WIN_H, 0xFFFFFF);
    Fill(0, HEADER - 1, WIN_W, 1, 0xDFDFDF);
    Fill(0, WIN_H - FOOTER, WIN_W, FOOTER, 0xF0F0F0);
    Fill(0, WIN_H - FOOTER, WIN_W, 1, 0xDFDFDF);
    Logo(18, (HEADER - 48) / 2);
    const char *title = "", *sub = "";
    char t1[1024] = "", t2[1400] = "";
    int y = HEADER + 20, next = 0, back = 0, cancel = 1, x = 40, w = 520;
    const char *nextLabel = "Next >";
    switch (Page) {
    case PG_WELCOME:
        title = "Install ApexOS"; sub = "Restart this PC into ApexOS Setup";
        y += DrawWrapped(&FUi, x, y, w, "This puts ApexOS Setup on this PC and restarts into it, the way Windows Setup does. Nothing on "
                         "your disks changes until you choose, in ApexOS Setup, where ApexOS goes.", 0) + 18;
        if (Choices) {
            y += DrawWrapped(&FBold, x, y, w, Choices > 1 ? "Which ApexOS disc?" : "ApexOS disc:", 0) + 8;
            for (int i = 0; i < Choices; i++) {
                if (Choices > 1) { Radio(x, y, w, ChoiceLabel[i], R_CHOICE + i, Choice == i && !RemoveMode); y += 24; }
                else { y += DrawWrapped(&FUi, x, y, w, ChoiceLabel[i], 0) + 10; }
            }
        } else
            y += DrawWrapped(&FUi, x, y, w, "No ApexOS disc was found. Open the ApexOS .iso in your file manager and start Setup-Linux "
                             "from it, or put the .iso in your Downloads folder, or start this program with the .iso's path:\n"
                             "  Setup-Linux ~/ApexOS-Ultimate-x86-64.iso", 0) + 12;
        if (Present) {
            y += 8;
            Radio(x, y, w, "Remove ApexOS Setup from this PC", R_CHOICE + 9, RemoveMode);
            y += 26;
            if (Choices == 1) { Radio(x, y, w, "Get ApexOS Setup ready, then restart into it", R_CHOICE, !RemoveMode); y += 26; }
        }
        DrawWrapped(&FUi, x, WIN_H - FOOTER - 52, w, "Requirements: a PC that starts with UEFI (most PCs since 2012). With Secure Boot on, "
                    "the first start asks you once to enroll ApexOS's key.", 0x555555);
        next = Choices > 0 || RemoveMode;
        break;
    case PG_PREPARE:
    case PG_INSTALL:
        title = Page == PG_PREPARE ? "Getting things ready" : RemoveMode ? "Removing ApexOS Setup" : "Installing ApexOS Setup";
        sub = "This takes a moment";
        DrawWrapped(&FUi, x, HEADER + 40, w, ProgText, 0);
        Fill(x, HEADER + 70, w, 18, 0xE6E6E6);
        Fill(x, HEADER + 70, w * Prog / 100, 18, 0x06B025);
        cancel = 0;
        break;
    case PG_READY: {
        title = "Ready to install"; sub = "Check where ApexOS Setup goes";
        if (!EspPath[0]) {
            snprintf(t1, sizeof(t1), "No mounted EFI system partition was found (at /boot/efi, /efi or /boot), so ApexOS Setup can't "
                     "be started this way. Write the ApexOS disc to a USB drive instead.");
        } else if (EspFree < Needed()) {
            snprintf(t1, sizeof(t1), "ApexOS Setup takes %llu MB, but the EFI system partition (%s) has only %llu MB free. Write the "
                     "ApexOS disc to a USB drive instead, or make room there.", (Needed() + 1048575) / 1048576, EspPath, EspFree / 1048576);
        } else {
            snprintf(t1, sizeof(t1), "ApexOS Setup takes %llu MB and goes on the EFI system partition (%s, %llu MB free), in a folder of "
                     "its own, EFI/ApexOS.", (Needed() + 1048575) / 1048576, EspPath, EspFree / 1048576);
            next = 1;
        }
        y += DrawWrapped(&FUi, x, y, w, t1, 0) + 16;
        snprintf(t2, sizeof(t2), "Then this PC restarts into ApexOS Setup once; after that it starts as usual, until you choose "
                 "\"ApexOS Setup\" in its boot menu.\n\nWith Secure Boot on, the first start shows a blue \"Verification failed\" box: "
                 "press Enter, press a key, choose Enroll key from disk, the EFI partition, EFI/ApexOS, " HS_KEY_NAME ", then "
                 "Continue, Yes and Reboot.\n\nThe next step asks for your password (it changes the PC's boot entries).");
        y += DrawWrapped(&FUi, x, y, w, t2, 0) + 14;
        if (next) Check(x, y, w, "Restart when it's ready", C_CHECK, RestartNow);
        nextLabel = "Install";
        back = 1;
        break;
    }
    case PG_DONE:
        title = RemoveMode ? "ApexOS Setup was removed" : "ApexOS Setup is ready";
        sub = RemoveMode ? "This PC starts as usual" : "Restart to start it";
        DrawWrapped(&FUi, x, y, w, RemoveMode ? "The boot entry and the files are gone." :
                    "The next time this PC starts, it starts ApexOS Setup.", 0);
        nextLabel = "Finish"; next = 1; cancel = 0;
        break;
    case PG_FAILED:
        title = "Something went wrong"; sub = "ApexOS Setup wasn't installed";
        DrawWrapped(&FUi, x, y, w, Result, 0);
        nextLabel = "Close"; next = 1; back = 1; cancel = 0;
        break;
    }
    DrawText(&FTitle, 82, 38, title, 99, 0x003399);
    DrawText(&FUi, 82, 60, sub, 99, 0x505050);
    int bx = WIN_W - 3 * 92 - 14, by = WIN_H - FOOTER + 13;
    Button(bx, by, "< Back", B_BACK, back, 0);
    Button(bx + 92, by, nextLabel, B_NEXT, next, 1);
    if (cancel) Button(bx + 196, by, "Cancel", B_CANCEL, 1, 0);
}

/* ================================================================ X11, by hand */
static int Xfd = -1;
static hs_u32 Xid, Win, Gc, Root, Visual, RootDepth, AtomDelete, MaxReq;
static int XBpp = 32;

static int XWrite(const void *B, size_t N)
{
    const hs_u8 *p = B;
    while (N) { ssize_t w = write(Xfd, p, N); if (w <= 0) { if (errno == EINTR) continue; return 0; } p += w; N -= (size_t)w; }
    return 1;
}
static int XReadAll(void *B, size_t N)
{
    hs_u8 *p = B;
    while (N) { ssize_t r = read(Xfd, p, N); if (r <= 0) { if (r < 0 && errno == EINTR) continue; return 0; } p += r; N -= (size_t)r; }
    return 1;
}

static int XConnect(void)
{
    const char *d = getenv("DISPLAY");
    if (!d || !*d) return 0;
    const char *colon = strrchr(d, ':');
    if (!colon) return 0;
    int num = atoi(colon + 1);
    if (colon != d && strncmp(d, "unix", 4)) return 0;            /* local displays only */
    struct sockaddr_un a;
    memset(&a, 0, sizeof(a));
    a.sun_family = AF_UNIX;
    snprintf(a.sun_path, sizeof(a.sun_path), "/tmp/.X11-unix/X%d", num);
    Xfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (Xfd < 0 || connect(Xfd, (struct sockaddr *)&a, sizeof(a))) {
        /* the abstract socket some servers use */
        memset(a.sun_path, 0, sizeof(a.sun_path));
        snprintf(a.sun_path + 1, sizeof(a.sun_path) - 1, "/tmp/.X11-unix/X%d", num);
        if (Xfd >= 0) close(Xfd);
        Xfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (connect(Xfd, (struct sockaddr *)&a, (socklen_t)(sizeof(a.sun_family) + 1 + strlen(a.sun_path + 1)))) { close(Xfd); Xfd = -1; return 0; }
    }
    /* the cookie, from ~/.Xauthority */
    static hs_u8 cookie[64];
    int clen = 0;
    char path[512];
    const char *xa = getenv("XAUTHORITY"), *home = getenv("HOME");
    if (xa) snprintf(path, sizeof(path), "%s", xa); else snprintf(path, sizeof(path), "%s/.Xauthority", home ? home : "");
    FILE *f = fopen(path, "rb");
    if (f) {
        for (;;) {
            hs_u8 fam[2], lb[2];
            hs_u8 fields[4][256];
            int lens[4], ok = fread(fam, 1, 2, f) == 2;
            for (int i = 0; i < 4 && ok; i++) {
                ok = fread(lb, 1, 2, f) == 2;
                lens[i] = lb[0] << 8 | lb[1];
                ok = ok && lens[i] < 256 && fread(fields[i], 1, (size_t)lens[i], f) == (size_t)lens[i];
            }
            if (!ok) break;
            fields[1][lens[1]] = 0;
            int match = !lens[1] || atoi((char *)fields[1]) == num;
            if (match && lens[2] == 18 && !memcmp(fields[2], "MIT-MAGIC-COOKIE-1", 18) && lens[3] <= 64) {
                memcpy(cookie, fields[3], (size_t)lens[3]); clen = lens[3]; break;
            }
        }
        fclose(f);
    }
    hs_u8 req[12 + 20 + 64];
    memset(req, 0, sizeof(req));
    req[0] = 'l'; req[2] = 11;
    int nl = clen ? 18 : 0;
    req[6] = (hs_u8)nl; req[8] = (hs_u8)clen;
    int o = 12;
    if (clen) { memcpy(req + o, "MIT-MAGIC-COOKIE-1", 18); o += 20; memcpy(req + o, cookie, (size_t)clen); o += (clen + 3) & ~3; }
    if (!XWrite(req, (size_t)o)) return 0;
    hs_u8 hdr[8];
    if (!XReadAll(hdr, 8) || hdr[0] != 1) return 0;
    size_t extra = (size_t)(hdr[6] | hdr[7] << 8) * 4;
    hs_u8 *s = malloc(extra);
    if (!s || !XReadAll(s, extra)) return 0;
    Xid = *(hs_u32 *)(s + 4);
    hs_u16 vlen = *(hs_u16 *)(s + 16);
    MaxReq = *(hs_u16 *)(s + 18);
    int nformats = s[21];
    hs_u8 *fmt = s + 32 + ((vlen + 3) & ~3);
    hs_u8 *scr = fmt + nformats * 8;
    Root = *(hs_u32 *)scr;
    Visual = *(hs_u32 *)(scr + 32);
    RootDepth = scr[38];
    for (int i = 0; i < nformats; i++) if (fmt[i * 8] == RootDepth) XBpp = fmt[i * 8 + 1];
    free(s);
    return (RootDepth == 24 || RootDepth == 32) && XBpp == 32;
}

static hs_u32 XAtom(const char *Name)
{
    hs_u8 req[8 + 64];
    int n = (int)strlen(Name), len = 2 + (n + 3) / 4;
    memset(req, 0, sizeof(req));
    req[0] = 16; *(hs_u16 *)(req + 2) = (hs_u16)len; *(hs_u16 *)(req + 4) = (hs_u16)n;
    memcpy(req + 8, Name, (size_t)n);
    XWrite(req, (size_t)len * 4);
    for (;;) {                                               /* events may come first */
        hs_u8 r[32];
        if (!XReadAll(r, 32)) return 0;
        if (r[0] == 1) { if (*(hs_u32 *)(r + 4)) { hs_u8 skip[256]; XReadAll(skip, *(hs_u32 *)(r + 4) * 4); } return *(hs_u32 *)(r + 8); }
        if (r[0] == 0) return 0;
    }
}

static void XProp(hs_u32 Prop, hs_u32 Type, int Format, const void *Data, int Count)
{
    int bytes = Count * Format / 8, len = 6 + (bytes + 3) / 4;
    hs_u8 req[24 + 256];
    memset(req, 0, sizeof(req));
    req[0] = 18; *(hs_u16 *)(req + 2) = (hs_u16)len;
    *(hs_u32 *)(req + 4) = Win; *(hs_u32 *)(req + 8) = Prop; *(hs_u32 *)(req + 12) = Type;
    req[16] = (hs_u8)Format; *(hs_u32 *)(req + 20) = (hs_u32)Count;
    memcpy(req + 24, Data, (size_t)bytes);
    XWrite(req, (size_t)len * 4);
}

static int XOpenWindow(void)
{
    Win = Xid | 1; Gc = Xid | 2;
    hs_u8 cw[40];
    memset(cw, 0, sizeof(cw));
    cw[0] = 1; cw[1] = 0; *(hs_u16 *)(cw + 2) = 10;
    *(hs_u32 *)(cw + 4) = Win; *(hs_u32 *)(cw + 8) = Root;
    *(hs_u16 *)(cw + 16) = WIN_W; *(hs_u16 *)(cw + 18) = WIN_H; *(hs_u16 *)(cw + 22) = 1;
    *(hs_u32 *)(cw + 28) = 0x2 | 0x800;                       /* background pixel, event mask */
    *(hs_u32 *)(cw + 32) = 0xFFFFFF;
    *(hs_u32 *)(cw + 36) = 0x8000 | 0x4 | 0x8 | 0x40 | 0x1 | 0x20;   /* expose, buttons, motion, keys, leave */
    XWrite(cw, 40);
    hs_u8 gc[16] = { 55, 0, 4, 0 };
    *(hs_u32 *)(gc + 4) = Gc; *(hs_u32 *)(gc + 8) = Win;
    XWrite(gc, 16);
    const char *title = "ApexOS Setup";
    XProp(39, 31, 8, title, (int)strlen(title));             /* WM_NAME, STRING */
    hs_u32 utf8 = XAtom("UTF8_STRING");
    XProp(XAtom("_NET_WM_NAME"), utf8, 8, title, (int)strlen(title));
    hs_u32 protos = XAtom("WM_PROTOCOLS");
    AtomDelete = XAtom("WM_DELETE_WINDOW");
    XProp(protos, 4, 32, &AtomDelete, 1);
    hs_u32 hints[18];
    memset(hints, 0, sizeof(hints));
    hints[0] = 16 | 32;                                       /* PMinSize | PMaxSize: not resizable */
    hints[5] = hints[7] = WIN_W; hints[6] = hints[8] = WIN_H;
    XProp(40, 41, 32, hints, 18);                             /* WM_NORMAL_HINTS */
    const char *cls = "apexos-setup\0ApexOS Setup";
    XProp(67, 31, 8, cls, 26);                                /* WM_CLASS */
    hs_u8 map[8] = { 8, 0, 2, 0 };
    *(hs_u32 *)(map + 4) = Win;
    XWrite(map, 8);
    return 1;
}

static void XShow(void)
{
    Paint();
    int maxBytes = (int)(MaxReq ? MaxReq : 65535) * 4 - 24, rows = maxBytes / (WIN_W * 4);
    if (rows > 64) rows = 64;
    static hs_u8 req[24 + WIN_W * 4 * 64];
    for (int y = 0; y < WIN_H; y += rows) {
        int h = WIN_H - y < rows ? WIN_H - y : rows, bytes = WIN_W * 4 * h;
        req[0] = 72; req[1] = 2; *(hs_u16 *)(req + 2) = (hs_u16)(6 + bytes / 4);
        *(hs_u32 *)(req + 4) = Win; *(hs_u32 *)(req + 8) = Gc;
        *(hs_u16 *)(req + 12) = WIN_W; *(hs_u16 *)(req + 14) = (hs_u16)h;
        *(short *)(req + 16) = 0; *(short *)(req + 18) = (short)y;
        req[20] = 0; req[21] = (hs_u8)RootDepth; req[22] = req[23] = 0;
        memcpy(req + 24, Px + y * WIN_W, (size_t)bytes);
        XWrite(req, (size_t)(24 + bytes));
    }
}

/* ================================================================ the window's logic */
static pid_t Child = -1;
static int ChildOut = -1;
static char ChildBuf[2048];
static int ChildLen;
static int Quit;

static void StartRoot(int Remove)
{
    char a1[600], a2[600], a3[600];
    char *args[8];
    int n = 0;
    if (Remove) {
        args[n++] = "--remove";
        snprintf(a3, sizeof(a3), "--esp=%s", EspPath); args[n++] = a3;
    } else {
        args[n++] = "--apply";
        snprintf(a1, sizeof(a1), "--image=%s", ImagePath); args[n++] = a1;
        snprintf(a2, sizeof(a2), "--packed=%s", PackedPath); args[n++] = a2;
        snprintf(a3, sizeof(a3), "--esp=%s", EspPath); args[n++] = a3;
        if (RestartNow) args[n++] = "--reboot";
    }
    args[n] = NULL;
    ChildLen = 0;
    snprintf(ProgText, sizeof(ProgText), "Waiting for your password...");
    Prog = 0;
    Child = RunRoot(args, &ChildOut);
    if (Child < 0) { snprintf(Result, sizeof(Result), "Couldn't start the step that needs root."); Page = PG_FAILED; }
}

/* lines from the root part: P <percent> <text>, OK, ERR <text> */
static void ChildLine(char *L)
{
    if (L[0] == 'P' && L[1] == ' ') { Prog = atoi(L + 2); char *t = strchr(L + 2, ' '); if (t) snprintf(ProgText, sizeof(ProgText), "%s", t + 1); }
    else if (!strcmp(L, "OK")) Page = PG_DONE;
    else if (!strncmp(L, "ERR ", 4)) { snprintf(Result, sizeof(Result), "%s", L + 4); Page = PG_FAILED; }
}

static void PrepTick(void) { if (Xfd >= 0) XShow(); }

static void Click(int Id)
{
    switch (Id) {
    case B_CANCEL: Quit = 1; break;
    case B_BACK: Page = PG_WELCOME; break;
    case C_CHECK: RestartNow = !RestartNow; break;
    case B_NEXT:
        if (Page == PG_WELCOME) {
            if (RemoveMode) { Page = PG_INSTALL; StartRoot(1); }
            else {
                OpenImage(ChoicePath[Choice]);
                Page = PG_PREPARE;
                XShow();
                if (!Prepare(PrepTick)) { snprintf(Result, sizeof(Result), "The ApexOS disc couldn't be read (or there isn't enough memory)."); Page = PG_FAILED; }
                else { FindEsp(); Page = PG_READY; }
            }
        } else if (Page == PG_READY) { Page = PG_INSTALL; StartRoot(0); }
        else Quit = 1;
        break;
    default:
        if (Id >= R_CHOICE && Id < R_CHOICE + MAX_FOUND + 1) { Choice = Id - R_CHOICE; RemoveMode = 0; }
        else if (Id == R_CHOICE + 9) RemoveMode = 1;
    }
}

static int RunWindow(void)
{
    if (!XConnect() || !XOpenWindow()) return 0;
    while (!Quit) {
        struct pollfd pf[2] = { { Xfd, POLLIN, 0 }, { ChildOut, POLLIN, 0 } };
        int n = poll(pf, ChildOut >= 0 ? 2 : 1, 500);
        int redraw = 0;
        if (n > 0 && (pf[0].revents & POLLIN)) {
            hs_u8 ev[32];
            if (!XReadAll(ev, 32)) break;
            int type = ev[0] & 0x7F;
            if (type == 1) { hs_u32 more = *(hs_u32 *)(ev + 4); while (more--) { hs_u8 s[4]; XReadAll(s, 4); } }
            else if (type == 12 && !*(hs_u16 *)(ev + 16)) redraw = 1;           /* Expose, the last of them */
            else if (type == 6 || type == 8) {                                   /* motion, leave */
                int x = *(short *)(ev + 24), y = *(short *)(ev + 26), h = -1;
                for (int i = 0; i < NHits && type == 6; i++)
                    if (x >= Hits[i].X && y >= Hits[i].Y && x < Hits[i].X + Hits[i].W && y < Hits[i].Y + Hits[i].H && Hits[i].Enabled) h = Hits[i].Id;
                if (h != Hover) { Hover = h; redraw = 1; }
            } else if (type == 5 && ev[1] == 1) {                                /* left button released */
                int x = *(short *)(ev + 24), y = *(short *)(ev + 26);
                for (int i = 0; i < NHits; i++)
                    if (x >= Hits[i].X && y >= Hits[i].Y && x < Hits[i].X + Hits[i].W && y < Hits[i].Y + Hits[i].H && Hits[i].Enabled) {
                        Click(Hits[i].Id); redraw = 1; break;
                    }
            } else if (type == 2) {                                              /* keys: Enter, Escape */
                if (ev[1] == 36 || ev[1] == 104) { for (int i = 0; i < NHits; i++) if (Hits[i].Id == B_NEXT && Hits[i].Enabled) { Click(B_NEXT); redraw = 1; } }
                else if (ev[1] == 9 && Page != PG_INSTALL && Page != PG_PREPARE) Quit = 1;
            } else if (type == 33 && *(hs_u32 *)(ev + 12) == AtomDelete && Page != PG_INSTALL) Quit = 1;
        }
        if (ChildOut >= 0 && n > 0 && (pf[1].revents & (POLLIN | POLLHUP))) {
            ssize_t r = read(ChildOut, ChildBuf + ChildLen, sizeof(ChildBuf) - 1 - (size_t)ChildLen);
            if (r <= 0) {
                close(ChildOut); ChildOut = -1;
                int st = 0;
                waitpid(Child, &st, 0);
                if (Page == PG_INSTALL) {      /* it ended without a word: the password was refused */
                    snprintf(Result, sizeof(Result), "The step that needs root didn't run (the password was cancelled?).");
                    Page = PG_FAILED;
                }
            } else {
                ChildLen += (int)r;
                ChildBuf[ChildLen] = 0;
                char *nl;
                while ((nl = strchr(ChildBuf, '\n'))) {
                    *nl = 0;
                    ChildLine(ChildBuf);
                    ChildLen -= (int)(nl + 1 - ChildBuf);
                    memmove(ChildBuf, nl + 1, (size_t)ChildLen + 1);
                }
            }
            redraw = 1;
        }
        if (redraw) XShow();
    }
    if (PackedPath[0]) unlink(PackedPath);
    return 1;
}

/* ================================================================ without a display: the terminal */
static void TextTick(void) { printf("\r  %3d%%  %s   ", Prog, ProgText); fflush(stdout); }
static int Ask(const char *Q)
{
    char a[16];
    printf("%s [y/N] ", Q);
    fflush(stdout);
    return fgets(a, sizeof(a), stdin) && (a[0] == 'y' || a[0] == 'Y');
}
static int RunText(void)
{
    printf("\nApexOS Setup for Linux\n======================\n\nThis puts ApexOS Setup on this PC and restarts into it. Nothing on your disks\n"
           "changes until you choose, in ApexOS Setup, where ApexOS goes.\n\n");
    if (geteuid()) { printf("Run it as root:  sudo %s\n", "Setup-Linux"); return 1; }
    if (Present && Ask("ApexOS Setup is already on this PC. Remove it?")) { Human = 1; return Remove(EspPath) ? 1 : (printf("\nRemoved.\n"), 0); }
    if (!Choices) { printf("No ApexOS disc was found. Start this program with the .iso's path: Setup-Linux ApexOS.iso\n"); return 1; }
    for (int i = 0; i < Choices; i++) printf("  %d. %s\n", i + 1, ChoiceLabel[i]);
    int c = 0;
    if (Choices > 1) { char a[16]; printf("Which one? [1] "); fflush(stdout); if (fgets(a, sizeof(a), stdin) && atoi(a) > 0 && atoi(a) <= Choices) c = atoi(a) - 1; }
    OpenImage(ChoicePath[c]);
    if (!Prepare(TextTick)) { printf("\nThe ApexOS disc couldn't be read.\n"); return 1; }
    printf("\n");
    FindEsp();
    if (!EspPath[0]) { printf("No mounted EFI system partition was found.\n"); return 1; }
    if (EspFree < Needed()) { printf("ApexOS Setup takes %llu MB; %s has %llu MB free.\n", Needed() >> 20, EspPath, EspFree >> 20); return 1; }
    printf("ApexOS Setup (%llu MB) goes in %s/EFI/ApexOS, and becomes the next thing this PC starts.\n", Needed() >> 20, EspPath);
    if (!Ask("Go ahead?")) return 1;
    int reboot = Ask("Restart when it's ready?");
    Human = 1;
    int r = Apply(ImagePath, PackedPath, EspPath, reboot);
    unlink(PackedPath);
    return r;
}

/* ================================================================ */
int main(int argc, char **argv)
{
    const char *image = NULL, *packed = NULL, *esp = NULL;
    int apply = 0, remove = 0, reboot = 0, text = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--apply")) apply = 1;
        else if (!strcmp(argv[i], "--remove")) remove = 1;
        else if (!strcmp(argv[i], "--reboot")) reboot = 1;
        else if (!strcmp(argv[i], "--text")) text = 1;
        else if (!strncmp(argv[i], "--image=", 8)) image = argv[i] + 8;
        else if (!strncmp(argv[i], "--packed=", 9)) packed = argv[i] + 9;
        else if (!strncmp(argv[i], "--esp=", 6)) esp = argv[i] + 6;
        else if (!strcmp(argv[i], "--help")) { printf("Setup-Linux [--text] [ApexOS.iso]\n"); return 0; }
        else if (argv[i][0] != '-') { snprintf(Found[NFound < MAX_FOUND ? NFound++ : 0], 512, "%s", argv[i]); }
    }
    if (apply) return image && packed && esp ? Apply(image, packed, esp, reboot) : Fail("missing arguments");
    if (remove) return Remove(esp);

    signal(SIGPIPE, SIG_IGN);
    if (!IsUefi()) {
        fprintf(stderr, "This PC started in legacy BIOS mode, so ApexOS Setup can't be started from Linux.\n"
                        "Write the ApexOS disc to a USB drive (or a DVD) and start the PC from it.\n");
        if (!text && getenv("DISPLAY")) execlp("zenity", "zenity", "--error", "--title=ApexOS Setup", "--text=This PC started in "
                                               "legacy BIOS mode, so ApexOS Setup can't be started from Linux. Write the ApexOS disc "
                                               "to a USB drive (or a DVD) and start the PC from it.", (char *)NULL);
        return 1;
    }
    LoadFont(&FUi, hs_font_ui); LoadFont(&FBold, hs_font_bold); LoadFont(&FTitle, hs_font_title);
    FindOwnDisc();
    FindIsoFiles();
    BuildChoices();
    FindEsp();
    Present = FindOurEntry() >= 0;
    if (!text && RunWindow()) return 0;
    return RunText();
}
