/* host harness: runs an ApexOS file system driver (compiled with the kernel's headers) against an image file */
#include "../../kernel/inc/apex.h"
int printf(const char *, ...); int vprintf(const char *, __builtin_va_list); int open(const char *, int, ...); long pread(int, void *, unsigned long, long);
long pwrite(int, const void *, unsigned long, long); void *calloc(unsigned long, unsigned long); void free(void *); void exit(int);
int fopen_read(const char *); long read(int, void *, unsigned long); long write(int, const void *, unsigned long); int close(int);
int strcmp(const char *, const char *); char *getenv(const char *); long strtol(const char *, char **, int); int atoi(const char *);
static int Img; static long ImgOff;
NTSTATUS CcReadDevice(PDEVICE_OBJECT D, ULONGLONG O, PVOID B, ULONG L) { ULONG ss = D->SectorSize ? D->SectorSize : 512; if (O % ss || L % ss) { printf("!! unaligned read %llx %x\n", O, L); return STATUS_INVALID_PARAMETER; } return pread(Img, B, L, ImgOff + O) == (long)L ? 0 : STATUS_IO_DEVICE_ERROR; }
NTSTATUS CcWriteDevice(PDEVICE_OBJECT D, ULONGLONG O, PVOID B, ULONG L) { ULONG ss = D->SectorSize ? D->SectorSize : 512; if (O % ss || L % ss) { printf("!! unaligned write\n"); return STATUS_INVALID_PARAMETER; } return pwrite(Img, B, L, ImgOff + O) == (long)L ? 0 : STATUS_IO_DEVICE_ERROR; }
static long Allocs;
PVOID ExAllocatePoolWithTag(POOL_TYPE t, SIZE_T n, ULONG g) { Allocs++; PULONG p = calloc(1, n + 16); p[0] = 0xA110C; p[1] = (ULONG)n; return p + 4; }
PVOID ExAllocatePoolZero(POOL_TYPE t, SIZE_T n, ULONG g) { return ExAllocatePoolWithTag(t, n, g); }
VOID ExFreePoolWithTag(PVOID p, ULONG t) { PULONG q = (PULONG)p - 4; if (q[0] != 0xA110C) { printf("!! bad free\n"); exit(3); } q[0] = 0; Allocs--; free(q); }

VOID ExInitializeFastMutex(PFAST_MUTEX m) {} VOID ExAcquireFastMutex(PFAST_MUTEX m) {} VOID ExReleaseFastMutex(PFAST_MUTEX m) {}
static PDEVICE_OBJECT Ctl, Vol;
NTSTATUS IoCreateDevice(PDRIVER_OBJECT Drv, ULONG Ext, PCWSTR Name, ULONG Type, ULONG Ch, BOOLEAN Ex, PDEVICE_OBJECT *Out)
{ PDEVICE_OBJECT d = calloc(1, sizeof(DEVICE_OBJECT)); d->DeviceExtension = Ext ? calloc(1, Ext) : NULL; d->DriverObject = Drv; *Out = d; if (!Ext) Ctl = d; else Vol = d; return 0; }
VOID IoDeleteDevice(PDEVICE_OBJECT d) { Vol = NULL; }
NTSTATUS IoRegisterFileSystem(PDEVICE_OBJECT d) { return 0; }
VOID IoCompleteRequest(PIRP i, CCHAR b) {}
VOID KeQuerySystemTime(PLARGE_INTEGER t) { t->QuadPart = 133500000000000000LL; }
WCHAR RtlUpcaseUnicodeChar(WCHAR c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
static int Leap(int y) { return (y % 4 == 0 && y % 100) || y % 400 == 0; }
VOID RtlTimeToTimeFields(PLARGE_INTEGER t, PTIME_FIELDS f) { LONGLONG s = t->QuadPart / 10000000; f->Milliseconds = (t->QuadPart / 10000) % 1000; f->Second = s % 60; f->Minute = (s / 60) % 60; f->Hour = (s / 3600) % 24; LONG d = (LONG)(s / 86400); int y = 1601; while (d >= 365 + Leap(y)) { d -= 365 + Leap(y); y++; } static const int md[] = {31,28,31,30,31,30,31,31,30,31,30,31}; int m = 0; while (d >= md[m] + (m == 1 && Leap(y))) { d -= md[m] + (m == 1 && Leap(y)); m++; } f->Year = y; f->Month = m + 1; f->Day = d + 1; f->Weekday = 0; }
BOOLEAN RtlTimeFieldsToTime(PTIME_FIELDS f, PLARGE_INTEGER t) { LONGLONG d = 0; for (int y = 1601; y < f->Year; y++) d += 365 + Leap(y); static const int md[] = {31,28,31,30,31,30,31,31,30,31,30,31}; for (int m = 0; m < f->Month - 1; m++) d += md[m] + (m == 1 && Leap(f->Year)); d += f->Day - 1; t->QuadPart = (((d * 24 + f->Hour) * 60 + f->Minute) * 60 + f->Second) * 10000000LL + f->Milliseconds * 10000LL; return TRUE; }
ULONG DbgPrint(PCSTR f, ...) { char g[300]; int j = 0; for (int i = 0; f[i] && j < 290; i++) { if (f[i] == '%' && f[i+1] == 'S') { g[j++] = '%'; g[j++] = 'p'; i++; } else g[j++] = f[i]; } g[j] = 0; __builtin_va_list a; __builtin_va_start(a, f); printf("[drv] "); vprintf(g, a); __builtin_va_end(a); return 0; }
PWCHAR wcschr(PCWSTR s, WCHAR c) { for (; *s; s++) if (*s == c) return (PWCHAR)s; return c ? NULL : (PWCHAR)s; }
SIZE_T wcslen(PCWSTR s) { SIZE_T n = 0; while (s[n]) n++; return n; }
PWCHAR wcsstr(PCWSTR a, PCWSTR b) { for (; *a; a++) { SIZE_T i = 0; while (b[i] && a[i] == b[i]) i++; if (!b[i]) return (PWCHAR)a; } return NULL; }

NTSTATUS IoReadWriteDevice(PDEVICE_OBJECT D, BOOLEAN W, ULONGLONG O, PVOID B, ULONG L) { return W ? CcWriteDevice(D, O, B, L) : CcReadDevice(D, O, B, L); }
ULONGLONG KeQueryTickCount(VOID) { return 123456; }
long lseek(int, long, int);
#ifdef FORMATTER
extern NTSTATUS FORMATTER(PDEVICE_OBJECT, ULONGLONG, ULONGLONG, PCSTR);
#endif
extern NTSTATUS DRIVER_ENTRY(PDRIVER_OBJECT, PUNICODE_STRING);
static DRIVER_OBJECT Drv; static DEVICE_OBJECT Real; static VPB Vpb;
static NTSTATUS Call(PDEVICE_OBJECT d, UCHAR Major, UCHAR Minor, PFILE_OBJECT fo, IRP *irp)
{ irp->CurrentLocation = 0; PIO_STACK_LOCATION sp = &irp->Stack[0]; sp->MajorFunction = Major; sp->MinorFunction = Minor; sp->FileObject = fo; sp->DeviceObject = d; return Drv.MajorFunction[Major](d, irp); }
static void ToW(PWCHAR o, const char *s) { int n = 0; const unsigned char *u = (const unsigned char *)s;
    while (*u) { unsigned c = *u++; if (c >= 0xE0 && u[0] && u[1]) { c = ((c & 15) << 12) | ((u[0] & 63) << 6) | (u[1] & 63); u += 2; }
        else if (c >= 0xC0 && u[0]) { c = ((c & 31) << 6) | (u[0] & 63); u++; } o[n++] = c == '/' ? '\\' : c; } o[n] = 0; }
static NTSTATUS Open(PFILE_OBJECT fo, const char *path, ULONG disp, ULONG opts, ULONG_PTR *info)
{ memset(fo, 0, sizeof(*fo)); ToW(fo->FileNameBuffer, path); fo->FileName.Buffer = fo->FileNameBuffer; fo->FileName.Length = (USHORT)(wcslen(fo->FileNameBuffer) * 2);
  IRP irp; memset(&irp, 0, sizeof(irp)); irp.Stack[0].Parameters.Create.Options = (disp << 24) | opts; NTSTATUS st = Call(Vol, IRP_MJ_CREATE, 0, fo, &irp); if (info) *info = irp.IoStatus.Information; return st; }
static void Close(PFILE_OBJECT fo) { IRP irp; memset(&irp, 0, sizeof(irp)); Call(Vol, IRP_MJ_CLEANUP, 0, fo, &irp); Call(Vol, IRP_MJ_CLOSE, 0, fo, &irp); }
static NTSTATUS Rw(PFILE_OBJECT fo, BOOLEAN W, ULONGLONG off, PVOID b, ULONG len, ULONG_PTR *got)
{ IRP irp; memset(&irp, 0, sizeof(irp)); irp.SystemBuffer = b; irp.Stack[0].Parameters.Read.Length = len; irp.Stack[0].Parameters.Read.ByteOffset.QuadPart = off; NTSTATUS st = Call(Vol, W ? IRP_MJ_WRITE : IRP_MJ_READ, 0, fo, &irp); *got = irp.IoStatus.Information; return st; }
static NTSTATUS SetInfo(PFILE_OBJECT fo, ULONG cls, PVOID b, ULONG len)
{ IRP irp; memset(&irp, 0, sizeof(irp)); irp.SystemBuffer = b; irp.Stack[0].Parameters.SetFile.Length = len; irp.Stack[0].Parameters.SetFile.FileInformationClass = cls; return Call(Vol, IRP_MJ_SET_INFORMATION, 0, fo, &irp); }
static int Fail;
#define CHECK(x, what) do { NTSTATUS _s = (x); if (_s < 0) { printf("FAIL %s: %08x\n", what, _s); Fail++; } } while (0)
static unsigned Rand = 12345; static unsigned Rnd(void) { Rand = Rand * 1103515245 + 12345; return Rand >> 8; }
static void Pattern(PUCHAR b, ULONG n, ULONGLONG off, unsigned seed) { for (ULONG i = 0; i < n; i++) b[i] = (UCHAR)(((off + i) * 7 + seed * 13) ^ ((off + i) >> 9)); }

int main(int argc, char **argv)
{
    Img = open(argv[1], 2); ImgOff = 0;
    if (Img < 0) { printf("no image\n"); return 2; }
    DRIVER_ENTRY(&Drv, NULL);
    Real.SectorSize = 512; strcpy(Real.Description, "test disk");
#ifdef FORMATTER
    if (argc > 2 && !strcmp(argv[2], "format")) {      /* t_X IMAGE format [LABEL]: the formatter (Milestone 38) */
        long size = lseek(Img, 0, 2);
        NTSTATUS fs = FORMATTER(&Real, (ULONGLONG)size / 512, 2048, argc > 3 ? argv[3] : "APEXOS");
        printf("format: %08x\n", fs);
        return fs < 0;
    }
#endif
    IRP irp; memset(&irp, 0, sizeof(irp)); irp.Stack[0].Parameters.MountVolume.DeviceObject = &Real; irp.Stack[0].Parameters.MountVolume.Vpb = &Vpb;
    NTSTATUS st = Call(Ctl, IRP_MJ_FILE_SYSTEM_CONTROL, IRP_MN_MOUNT_VOLUME, NULL, &irp);
    printf("mount: %08x\n", st); if (st < 0) return 1;
    const char *mode = argv[2];
    static UCHAR buf[1 << 20], chk[1 << 20];
    FILE_OBJECT fo, f2; ULONG_PTR info;
    if (!strcmp(mode, "ls") || !strcmp(mode, "read")) {
        /* list the root and a folder, read every file in the root */
        const char *dir = argc > 3 ? argv[3] : "\\";
        CHECK(Open(&fo, dir, FILE_OPEN, FILE_DIRECTORY_FILE, &info), "open dir");
        for (int first = 1;; first = 0) {
            memset(&irp, 0, sizeof(irp)); irp.UserBuffer = buf; irp.Stack[0].Parameters.QueryDirectory.Length = 65536; irp.Stack[0].Parameters.QueryDirectory.RestartScan = first;
            st = Call(Vol, IRP_MJ_DIRECTORY_CONTROL, 0, &fo, &irp);
            if (st == STATUS_NO_MORE_FILES) break;
            if (st < 0) { printf("FAIL query %08x\n", st); Fail++; break; }
            for (PFILE_DIRECTORY_INFORMATION e = (PVOID)buf;; e = (PVOID)((PUCHAR)e + e->NextEntryOffset)) {
                printf("  %-40.*ls %10lld %08x\n", 0, L"", (long long)e->EndOfFile.QuadPart, e->FileAttributes);
                char n[300]; ULONG k; for (k = 0; k < e->FileNameLength / 2 && k < 299; k++) n[k] = (char)e->FileName[k]; n[k] = 0; printf("     -> %s\n", n);
                if (!e->NextEntryOffset) break;
            }
        }
        Close(&fo);
    }
    if (!strcmp(mode, "stress")) {
        /* many files and folders, writes of every size, renames, deletes; then a manifest for checking */
        int nfiles = argc > 3 ? atoi(argv[3]) : 300;
        CHECK(Open(&fo, "\\ApexTest", FILE_CREATE, FILE_DIRECTORY_FILE, &info), "mkdir"); Close(&fo);
        CHECK(Open(&fo, "\\ApexTest\\Sub", FILE_CREATE, FILE_DIRECTORY_FILE, &info), "mkdir sub"); Close(&fo);
        for (int i = 0; i < nfiles; i++) {
            char p[100]; int k = i % 3;
            const char *dir = k == 0 ? "\\ApexTest" : k == 1 ? "\\ApexTest\\Sub" : "";
            __builtin_sprintf(p, "%s\\File number %04d with a long name.dat", dir, i);
            st = Open(&fo, p, FILE_CREATE, FILE_NON_DIRECTORY_FILE, &info); if (st < 0) { printf("FAIL create %s %08x\n", p, st); Fail++; continue; }
            ULONG size = (i % 7 == 0) ? Rnd() % 300000 : (i % 5 == 0) ? 0 : Rnd() % 9000;
            for (ULONG o = 0; o < size;) { ULONG n = MIN(size - o, 1 + Rnd() % 70000); Pattern(buf, n, o, i); CHECK(Rw(&fo, TRUE, o, buf, n, &info), "write"); o += n; }
            if (i % 11 == 0) { FILE_END_OF_FILE_INFORMATION eof; eof.EndOfFile.QuadPart = size / 2; CHECK(SetInfo(&fo, FileEndOfFileInformation, &eof, sizeof(eof)), "truncate"); }
            Close(&fo);
            if (getenv("VERIFY") && i % 10 == 9) {
                for (int j = 0; j <= i; j++) {
                    char q[100]; int kk = j % 3; const char *dd = kk == 0 ? "\\ApexTest" : kk == 1 ? "\\ApexTest\\Sub" : "";
                    __builtin_sprintf(q, "%s\\File number %04d with a long name.dat", dd, j);
                    if (Open(&f2, q, FILE_OPEN, 0, &info) < 0) { printf("LOST after %d: %s\n", i, q); exit(5); }
                    Close(&f2);
                }
            }
        }
        /* rename some, delete some */
        for (int i = 0; i < nfiles; i += 4) {
            char p[100], q[200]; int k = i % 3;
            const char *dir = k == 0 ? "\\ApexTest" : k == 1 ? "\\ApexTest\\Sub" : "";
            __builtin_sprintf(p, "%s\\File number %04d with a long name.dat", dir, i);
            st = Open(&fo, p, FILE_OPEN, 0, &info); if (st < 0) { printf("FAIL open-rename %08x\n", st); Fail++; continue; }
            if (i % 8 == 0) { CHECK(SetInfo(&fo, FileDispositionInformation, &(FILE_DISPOSITION_INFORMATION){ TRUE }, 1), "delete"); }
            else {
                __builtin_sprintf(q, "%s\\Renamed %04d.BIN", k == 2 ? "\\ApexTest" : dir, i);
                FILE_RENAME_INFORMATION *r = (PVOID)chk; memset(r, 0, 600); ULONG l = 0; for (; q[l]; l++) r->FileName[l] = q[l]; r->FileNameLength = l * 2;
                CHECK(SetInfo(&fo, FileRenameInformation, r, sizeof(*r) + l * 2), "rename");
            }
            Close(&fo);
        }
        /* read back everything still there and compare */
        for (int i = 0; i < nfiles; i++) {
            if (i % 8 == 0) continue;
            char p[200]; int k = i % 3;
            const char *dir = k == 0 ? "\\ApexTest" : k == 1 ? "\\ApexTest\\Sub" : "";
            if (i % 4 == 0) __builtin_sprintf(p, "%s\\Renamed %04d.BIN", k == 2 ? "\\ApexTest" : dir, i);
            else __builtin_sprintf(p, "%s\\File number %04d with a long name.dat", dir, i);
            st = Open(&fo, p, FILE_OPEN, 0, &info);
            if (st < 0) { printf("FAIL reopen %s %08x\n", p, st); Fail++; continue; }
            FILE_STANDARD_INFORMATION si; memset(&irp, 0, sizeof(irp)); irp.UserBuffer = &si; irp.Stack[0].Parameters.QueryFile.Length = sizeof(si); irp.Stack[0].Parameters.QueryFile.FileInformationClass = FileStandardInformation;
            Call(Vol, IRP_MJ_QUERY_INFORMATION, 0, &fo, &irp);
            ULONGLONG size = si.EndOfFile.QuadPart;
            for (ULONGLONG o = 0; o < size;) { ULONG n = (ULONG)MIN(size - o, 65536ull); CHECK(Rw(&fo, FALSE, o, buf, n, &info), "read"); Pattern(chk, n, o, i); if (memcmp(buf, chk, n)) { printf("FAIL data %s at %llu\n", p, o); Fail++; break; } o += n; }
            printf("ok %s %llu\n", p, size);
            Close(&fo);
        }
    }
    if (!strcmp(mode, "get")) {
        CHECK(Open(&fo, argv[3], FILE_OPEN, 0, &info), "open");
        int out = open(argv[4], 0101 | 01000, 0644);
        for (ULONGLONG o = 0;; o += 65536) { st = Rw(&fo, FALSE, o, buf, 65536, &info); if (st < 0 || !info) break; write(out, buf, info); }
        close(out); Close(&fo);
    }
    if (!strcmp(mode, "many")) {
        /* empty files in one folder: index growth only */
        int nfiles = argc > 3 ? atoi(argv[3]) : 300;
        for (int i = 0; i < nfiles; i++) {
            char p[100]; __builtin_sprintf(p, "\\Many %05d with a fairly long file name to fill index blocks.txt", (i * 7919) % 100000);
            st = Open(&fo, p, FILE_CREATE, FILE_NON_DIRECTORY_FILE, &info); if (st < 0) { printf("FAIL create %s %08x\n", p, st); Fail++; continue; }
            Close(&fo);
        }
    }
    if (!strcmp(mode, "rmtree")) {
        /* delete what stress made */
        for (int pass = 0; pass < 2; pass++)
        for (int d = 0; d < 3; d++) {
            const char *dir = d == 0 ? "\\ApexTest\\Sub" : d == 1 ? "\\ApexTest" : "\\";
            for (;;) {
                CHECK(Open(&fo, dir, FILE_OPEN, FILE_DIRECTORY_FILE, &info), "open dir");
                memset(&irp, 0, sizeof(irp)); irp.UserBuffer = buf; irp.Stack[0].Parameters.QueryDirectory.Length = 65536; irp.Stack[0].Parameters.QueryDirectory.RestartScan = 1;
                st = Call(Vol, IRP_MJ_DIRECTORY_CONTROL, 0, &fo, &irp);
                Close(&fo);
                if (st < 0) break;
                int did = 0;
                for (PFILE_DIRECTORY_INFORMATION e = (PVOID)buf;; e = (PVOID)((PUCHAR)e + e->NextEntryOffset)) {
                    char n[300]; ULONG k; for (k = 0; k < e->FileNameLength / 2; k++) n[k] = (char)e->FileName[k]; n[k] = 0;
                    char p[400]; __builtin_sprintf(p, "%s%s%s", dir, d == 2 ? "" : "\\", n);
                    if ((d < 2 || !__builtin_memcmp(n, "File number", 11) || !__builtin_memcmp(n, "ApexTest", 8)) && (!(e->FileAttributes & 0x10) || pass)) {
                        if (Open(&f2, p, FILE_OPEN, 0, &info) >= 0) { st = SetInfo(&f2, FileDispositionInformation, &(FILE_DISPOSITION_INFORMATION){ TRUE }, 1); if (st < 0) printf("FAIL rm %s %08x\n", p, st), Fail++; else did++; Close(&f2); }
                    }
                    if (!e->NextEntryOffset) break;
                }
                if (!did) break;
            }
        }
    }
    memset(&irp, 0, sizeof(irp)); irp.Stack[0].Parameters.FileSystemControl.FsControlCode = FSCTL_APEX_MARK_CLEAN;
    Call(Vol, IRP_MJ_FILE_SYSTEM_CONTROL, 0, NULL, &irp);
    printf("leaked allocations: %ld, failures: %d\n", Allocs, Fail);
    return Fail ? 1 : 0;
}
