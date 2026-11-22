/*
 * pxfile.c - the POSIX subsystem's files: paths, the file table and the file
 * system calls, on top of the I/O manager.
 *
 * Paths: POSIX programs see the drives as /c, /d, ... ("/c/Program Files/..."),
 * like Cygwin; "C:/..." and "C:\..." work too. /dev/null, /dev/zero,
 * /dev/urandom and /proc/self/exe exist; /tmp is C:\ApexOS\Temp.
 */
#include "pxp.h"

/* ------------------------------------------------------------ text */
VOID PxpUtf8ToWide(PCSTR In, PWCHAR Out, ULONG Chars)
{
    ULONG n = 0;
    const UCHAR *s = (const UCHAR *)In;
    while (*s && n + 1 < Chars) {
        ULONG c = *s++;
        if (c >= 0xC0 && c < 0xE0 && (*s & 0xC0) == 0x80) c = ((c & 0x1F) << 6) | (*s++ & 0x3F);
        else if (c >= 0xE0 && c < 0xF0 && (s[0] & 0xC0) == 0x80 && (s[1] & 0xC0) == 0x80) { c = ((c & 0x0F) << 12) | ((s[0] & 0x3F) << 6) | (s[1] & 0x3F); s += 2; }
        else if (c >= 0xF0) { while ((*s & 0xC0) == 0x80) s++; c = '?'; }
        Out[n++] = (WCHAR)c;
    }
    Out[n] = 0;
}

VOID PxpWideToUtf8(PCWSTR In, PCHAR Out, ULONG Size)
{
    ULONG n = 0;
    for (; *In && n + 4 < Size; In++) {
        ULONG c = *In;
        if (c < 0x80) Out[n++] = (CHAR)c;
        else if (c < 0x800) { Out[n++] = (CHAR)(0xC0 | (c >> 6)); Out[n++] = (CHAR)(0x80 | (c & 0x3F)); }
        else { Out[n++] = (CHAR)(0xE0 | (c >> 12)); Out[n++] = (CHAR)(0x80 | ((c >> 6) & 0x3F)); Out[n++] = (CHAR)(0x80 | (c & 0x3F)); }
    }
    Out[n] = 0;
}

/* C:\Program Files\X -> /c/Program Files/X */
VOID PxpDosToPosix(PCWSTR Dos, PCHAR Out, ULONG Size)
{
    CHAR u[300];
    PxpWideToUtf8(Dos, u, sizeof(u));
    if (u[0] && u[1] == ':') {
        _snprintf(Out, Size, "/%c%s", u[0] | 0x20, u + 2);
    } else _snprintf(Out, Size, "%s", u);
    for (PCHAR p = Out; *p; p++) if (*p == '\\') *p = '/';
    SIZE_T n = strlen(Out);
    if (n > 2 && Out[n - 1] == '/') Out[n - 1] = 0;
}

/* ------------------------------------------------------------ paths */
static BOOLEAN PxFdPosixPath(PPX_PROCESS P, LONG Fd, PCHAR Out, ULONG Size);

/* the POSIX path, made absolute and normalized: "/c/a/b" */
static LONG PxNormalize(PPX_PROCESS P, LONG DirFd, PCSTR Path, PCHAR Out, ULONG Size)
{
    CHAR buf[600];
    if (!Path || !*Path) return -PX_ENOENT;
    if (Path[0] && Path[1] == ':' && ((Path[0] | 0x20) >= 'a' && (Path[0] | 0x20) <= 'z'))
        _snprintf(buf, sizeof(buf), "/%c/%s", Path[0] | 0x20, Path + 2);
    else if (Path[0] == '/' || Path[0] == '\\')
        _snprintf(buf, sizeof(buf), "%s", Path);
    else {
        CHAR base[300];
        if (DirFd == -100) strncpy(base, P->Cwd, sizeof(base) - 1), base[sizeof(base) - 1] = 0;
        else if (!PxFdPosixPath(P, DirFd, base, sizeof(base))) return -PX_EBADF;
        _snprintf(buf, sizeof(buf), "%s/%s", base, Path);
    }
    /* split and rebuild, resolving . and .. */
    PCHAR comps[64];
    ULONG n = 0;
    for (PCHAR p = buf; *p;) {
        while (*p == '/' || *p == '\\') *p++ = 0;
        if (!*p) break;
        PCHAR c = p;
        while (*p && *p != '/' && *p != '\\') p++;
        if (*p) *p++ = 0;
        if (!strcmp(c, ".")) continue;
        if (!strcmp(c, "..")) { if (n > 0) n--; continue; }
        if (n < ARRAYSIZE(comps)) comps[n++] = c;
    }
    ULONG o = 0;
    Out[0] = 0;
    for (ULONG i = 0; i < n; i++) {
        ULONG l = (ULONG)strlen(comps[i]);
        if (o + l + 2 >= Size) return -PX_ENAMETOOLONG;
        Out[o++] = '/';
        memcpy(Out + o, comps[i], l);
        o += l;
    }
    if (!o) { Out[0] = '/'; o = 1; }
    Out[o] = 0;
    return 0;
}

/* Special: 0 an ordinary file, or 'R' the root, 'n' /dev/null, 'z' /dev/zero, 'r' /dev/urandom,
   'e' /proc/self/exe, 'c' /dev/tty (the console) */
LONG PxpTranslatePath(PPX_PROCESS P, LONG DirFd, PCSTR Path, PWCHAR Out, ULONG Chars, PCHAR Special)
{
    CHAR n[300];
    *Special = 0;
    Out[0] = 0;
    LONG r = PxNormalize(P, DirFd, Path, n, sizeof(n));
    if (r) return r;
    if (!strcmp(n, "/")) { *Special = 'R'; return 0; }
    if (!strcmp(n, "/dev/null")) { *Special = 'n'; return 0; }
    if (!strcmp(n, "/dev/zero")) { *Special = 'z'; return 0; }
    if (!strcmp(n, "/dev/urandom") || !strcmp(n, "/dev/random")) { *Special = 'r'; return 0; }
    if (!strcmp(n, "/dev/tty") || !strcmp(n, "/dev/stdout") || !strcmp(n, "/dev/stderr")) { *Special = 'c'; return 0; }
    if (!strcmp(n, "/proc/self/exe")) { *Special = 'e'; return 0; }
    CHAR dos[300];
    if (!strncmp(n, "/tmp", 4) && (n[4] == 0 || n[4] == '/')) _snprintf(dos, sizeof(dos), "C:\\ApexOS\\Temp%s", n + 4);
    else if (n[1] && (n[2] == 0 || n[2] == '/') && ((n[1] >= 'a' && n[1] <= 'z') || (n[1] >= 'A' && n[1] <= 'Z')))
        _snprintf(dos, sizeof(dos), "%c:%s", n[1] & ~0x20, n[2] ? n + 2 : "\\");
    else return -PX_ENOENT;                         /* /etc, /usr, /proc...: nothing there */
    for (PCHAR p = dos; *p; p++) if (*p == '/') *p = '\\';
    PxpUtf8ToWide(dos, Out, Chars);
    return 0;
}

/* ------------------------------------------------------------ the file table */
static PX_FILE *PxNewFile(UCHAR Type)
{
    PX_FILE *f = ExAllocatePoolZero(NonPagedPool, sizeof(PX_FILE), 'lfxP');
    if (f) { f->Type = Type; f->Refs = 1; f->Handle = NULL; }
    return f;
}

VOID PxpRelease(PX_FILE *F)
{
    if (__sync_sub_and_fetch(&F->Refs, 1)) return;
    if (F->Type == FD_CONSOLE && F->LineLen) { F->Line[F->LineLen] = 0; DbgPrint("%s\n", F->Line); }
    if (F->Type == FD_SOCKET) PxpSocketClose(F);
    if (F->Handle) ZwClose(F->Handle);
    if (F->Dir) ExFreePool(F->Dir);
    if (F->DirNames) ExFreePool(F->DirNames);
    ExFreePool(F);
}

LONG PxpAllocFd(PPX_PROCESS P, PX_FILE *F, LONG Min, BOOLEAN Cloexec)
{
    ExAcquireFastMutex(&P->Lock);
    for (LONG i = MAX(Min, 0); i < PX_MAX_FD; i++) {
        if (!P->Fd[i]) {
            P->Fd[i] = F;
            P->FdCloexec[i] = Cloexec;
            ExReleaseFastMutex(&P->Lock);
            return i;
        }
    }
    ExReleaseFastMutex(&P->Lock);
    return -PX_EMFILE;
}

PX_FILE *PxpGetFile(PPX_PROCESS P, LONG Fd)
{
    if (Fd < 0 || Fd >= PX_MAX_FD) return NULL;
    ExAcquireFastMutex(&P->Lock);
    PX_FILE *f = P->Fd[Fd];
    if (f) __sync_add_and_fetch(&f->Refs, 1);
    ExReleaseFastMutex(&P->Lock);
    return f;
}

static LONG PxClose(PPX_PROCESS P, LONG Fd)
{
    if (Fd < 0 || Fd >= PX_MAX_FD) return -PX_EBADF;
    ExAcquireFastMutex(&P->Lock);
    PX_FILE *f = P->Fd[Fd];
    P->Fd[Fd] = NULL;
    ExReleaseFastMutex(&P->Lock);
    if (!f) return -PX_EBADF;
    PxpRelease(f);
    return 0;
}

VOID PxpCloseAll(PPX_PROCESS P)
{
    for (LONG i = 0; i < PX_MAX_FD; i++) if (P->Fd[i]) PxClose(P, i);
}

VOID PxpInitStdio(PPX_PROCESS P)
{
    PX_FILE *in = PxNewFile(FD_NULL), *out = PxNewFile(FD_CONSOLE);
    if (!in || !out) return;
    in->Readable = TRUE;
    out->Writable = TRUE;
    P->Fd[0] = in;
    P->Fd[1] = out;
    out->Refs = 2;
    P->Fd[2] = out;
}

static BOOLEAN PxFdPosixPath(PPX_PROCESS P, LONG Fd, PCHAR Out, ULONG Size)
{
    PX_FILE *f = PxpGetFile(P, Fd);
    if (!f) return FALSE;
    BOOLEAN ok = f->Type == FD_DIR || f->Type == FD_FILE;
    if (ok) {
        if (!f->Path[0]) strcpy(Out, "/");
        else PxpDosToPosix(f->Path, Out, Size);
    }
    PxpRelease(f);
    return ok;
}

/* ------------------------------------------------------------ console output */
static VOID PxConsoleWrite(PPX_PROCESS P, PX_FILE *F, PCSTR Data, ULONG Len)
{
    for (ULONG i = 0; i < Len; i++) {
        CHAR c = Data[i];
        if (c == '\n' || F->LineLen >= sizeof(F->Line) - 1) {
            F->Line[F->LineLen] = 0;
            DbgPrint("[%s] %s\n", P->Name, F->Line);
            F->LineLen = 0;
            if (c == '\n') continue;
        }
        if (c != '\r') F->Line[F->LineLen++] = c;
    }
}

/* ------------------------------------------------------------ open */
#define O_ACCMODE   3
#define O_CREAT     0100
#define O_EXCL      0200
#define O_TRUNC     01000
#define O_APPEND    02000
#define O_NONBLOCK  04000
#define O_DIRECTORY 0200000
#define O_CLOEXEC   02000000

static NTSTATUS PxQueryStd(HANDLE H, FILE_STANDARD_INFORMATION *Si)
{
    return ZwQueryInformationFile(H, Si, sizeof(*Si), FileStandardInformation);
}

static LONG PxOpen(PPX_PROCESS P, LONG DirFd, PCSTR Path, ULONG Flags)
{
    WCHAR dos[300];
    CHAR special;
    LONG r = PxpTranslatePath(P, DirFd, Path, dos, ARRAYSIZE(dos), &special);
    if (r) return r;
    PX_FILE *f = NULL;
    switch (special) {
    case 'n': f = PxNewFile(FD_NULL); break;
    case 'z': f = PxNewFile(FD_ZERO); break;
    case 'r': f = PxNewFile(FD_RANDOM); break;
    case 'c': f = PxNewFile(FD_CONSOLE); break;
    case 'R': f = PxNewFile(FD_DIR); break;
    case 'e': return -PX_EACCES;
    }
    if (!special) {
        ULONG acc = Flags & O_ACCMODE;
        ULONG disp = FILE_OPEN;
        if ((Flags & O_CREAT) && (Flags & O_EXCL)) disp = FILE_CREATE;
        else if ((Flags & O_CREAT) && (Flags & O_TRUNC)) disp = FILE_OVERWRITE_IF;
        else if (Flags & O_CREAT) disp = FILE_OPEN_IF;
        else if ((Flags & O_TRUNC) && acc != 0) disp = FILE_OVERWRITE;
        HANDLE h;
        NTSTATUS st = ZwCreateFile(&h, dos, disp, (Flags & O_DIRECTORY) ? FILE_DIRECTORY_FILE : 0, FILE_ATTRIBUTE_ARCHIVE, NULL);
        if (!NT_SUCCESS(st)) return PxpErrno(st);
        FILE_STANDARD_INFORMATION si;
        BOOLEAN dir = NT_SUCCESS(PxQueryStd(h, &si)) && si.Directory;
        if (dir && acc != 0) { ZwClose(h); return -PX_EISDIR; }
        f = PxNewFile(dir ? FD_DIR : FD_FILE);
        if (!f) { ZwClose(h); return -PX_ENOMEM; }
        f->Handle = h;
        wcsncpy(f->Path, dos, ARRAYSIZE(f->Path) - 1);
    }
    if (!f) return -PX_ENOMEM;
    f->Flags = Flags;
    f->Readable = (Flags & O_ACCMODE) != 1;
    f->Writable = (Flags & O_ACCMODE) != 0;
    LONG fd = PxpAllocFd(P, f, 0, (Flags & O_CLOEXEC) != 0);
    if (fd < 0) PxpRelease(f);
    return fd;
}

/* ------------------------------------------------------------ read and write */
static LONG PxRead(PPX_PROCESS P, LONG Fd, PVOID Buf, ULONG Len, LONGLONG At)
{
    PX_FILE *f = PxpGetFile(P, Fd);
    if (!f) return -PX_EBADF;
    LONG r;
    switch (f->Type) {
    case FD_FILE: {
        LARGE_INTEGER o;
        o.QuadPart = At >= 0 ? At : f->Pos;
        ULONG got = 0;
        NTSTATUS st = Len ? ZwReadFile(f->Handle, Buf, Len, &o, &got) : STATUS_SUCCESS;
        if (st == STATUS_END_OF_FILE) { got = 0; st = STATUS_SUCCESS; }
        if (!NT_SUCCESS(st)) r = PxpErrno(st);
        else { r = (LONG)got; if (At < 0) f->Pos += got; }
        break;
    }
    case FD_NULL: case FD_CONSOLE: r = 0; break;
    case FD_ZERO: memset(Buf, 0, Len); r = (LONG)Len; break;
    case FD_RANDOM: for (ULONG i = 0; i < Len; i++) ((PUCHAR)Buf)[i] = (UCHAR)(__rdtsc() * 2654435761u >> 13) ^ (UCHAR)i; r = (LONG)Len; break;
    case FD_DIR: r = -PX_EISDIR; break;
    case FD_SOCKET: r = PxpSocketRead(f, Buf, Len); break;
    default: r = -PX_EINVAL;
    }
    PxpRelease(f);
    return r;
}

static LONG PxWrite(PPX_PROCESS P, LONG Fd, const VOID *Buf, ULONG Len, LONGLONG At)
{
    PX_FILE *f = PxpGetFile(P, Fd);
    if (!f) return -PX_EBADF;
    LONG r;
    switch (f->Type) {
    case FD_FILE: {
        if (!f->Writable) { r = -PX_EBADF; break; }
        LARGE_INTEGER o;
        if (At >= 0) o.QuadPart = At;
        else if (f->Flags & O_APPEND) {
            FILE_STANDARD_INFORMATION si;
            o.QuadPart = NT_SUCCESS(PxQueryStd(f->Handle, &si)) ? si.EndOfFile.QuadPart : f->Pos;
        } else o.QuadPart = f->Pos;
        ULONG put = 0;
        NTSTATUS st = Len ? ZwWriteFile(f->Handle, (PVOID)Buf, Len, &o, &put) : STATUS_SUCCESS;
        if (!NT_SUCCESS(st)) r = PxpErrno(st);
        else { r = (LONG)put; if (At < 0) f->Pos = o.QuadPart + put; }
        break;
    }
    case FD_CONSOLE: PxConsoleWrite(P, f, Buf, Len); r = (LONG)Len; break;
    case FD_NULL: case FD_ZERO: case FD_RANDOM: r = (LONG)Len; break;
    case FD_SOCKET: r = PxpSocketWrite(f, Buf, Len); break;
    default: r = -PX_EBADF;
    }
    PxpRelease(f);
    return r;
}

static LONG PxLseek(PPX_PROCESS P, LONG Fd, LONGLONG Off, LONG Whence, PLONGLONG Result)
{
    PX_FILE *f = PxpGetFile(P, Fd);
    if (!f) return -PX_EBADF;
    LONG r = 0;
    if (f->Type == FD_FILE) {
        LONGLONG base = 0;
        if (Whence == 1) base = f->Pos;
        else if (Whence == 2) {
            FILE_STANDARD_INFORMATION si;
            base = NT_SUCCESS(PxQueryStd(f->Handle, &si)) ? si.EndOfFile.QuadPart : 0;
        } else if (Whence != 0) r = -PX_EINVAL;
        if (!r) {
            if (base + Off < 0) r = -PX_EINVAL;
            else { f->Pos = base + Off; *Result = f->Pos; }
        }
    } else if (f->Type == FD_DIR) {
        if (Whence == 0 && Off == 0) { f->DirIndex = 0; *Result = 0; }
        else *Result = f->DirIndex;
    } else if (f->Type == FD_SOCKET || f->Type == FD_PIPE) r = -PX_ESPIPE;
    else *Result = 0;
    PxpRelease(f);
    return r;
}

/* ------------------------------------------------------------ directories */
static VOID PxDirAdd(PX_FILE *f, PULONG Cap, PULONG Used, PULONG NamesCap, PULONG NamesUsed, PCSTR Name, UCHAR Type)
{
    ULONG l = (ULONG)strlen(Name) + 1;
    if (*Used == *Cap) {
        PX_DIRENT *n = ExAllocatePoolWithTag(NonPagedPool, *Cap * 2 * sizeof(PX_DIRENT), 'rdxP');
        if (!n) return;
        memcpy(n, f->Dir, *Used * sizeof(PX_DIRENT));
        ExFreePool(f->Dir);
        f->Dir = n;
        *Cap *= 2;
    }
    if (*NamesUsed + l > *NamesCap) {
        PCHAR n = ExAllocatePoolWithTag(NonPagedPool, *NamesCap * 2 + l, 'rdxP');
        if (!n) return;
        memcpy(n, f->DirNames, *NamesUsed);
        ExFreePool(f->DirNames);
        f->DirNames = n;
        *NamesCap = *NamesCap * 2 + l;
    }
    memcpy(f->DirNames + *NamesUsed, Name, l);
    f->Dir[*Used].NameOffset = *NamesUsed;
    f->Dir[*Used].Type = Type;
    (*Used)++;
    *NamesUsed += l;
}

static BOOLEAN PxLoadDir(PX_FILE *f)
{
    if (f->DirLoaded) return TRUE;
    ULONG cap = 64, used = 0, namesCap = 4096, namesUsed = 0;
    f->Dir = ExAllocatePoolWithTag(NonPagedPool, cap * sizeof(PX_DIRENT), 'rdxP');
    f->DirNames = ExAllocatePoolWithTag(NonPagedPool, namesCap, 'rdxP');
    if (!f->Dir || !f->DirNames) return FALSE;
    PxDirAdd(f, &cap, &used, &namesCap, &namesUsed, ".", 4);
    PxDirAdd(f, &cap, &used, &namesCap, &namesUsed, "..", 4);
    if (!f->Path[0]) {
        /* the root: one folder per drive */
        for (WCHAR l = 'A'; l <= 'Z'; l++) {
            if (IoQueryDriveKind(l) == DRIVE_KIND_NONE) continue;
            CHAR n[2] = { (CHAR)(l | 0x20), 0 };
            PxDirAdd(f, &cap, &used, &namesCap, &namesUsed, n, 4);
        }
    } else {
        PUCHAR buf = ExAllocatePoolWithTag(NonPagedPool, 8192, 'rdxP');
        if (buf) {
            ULONG got;
            BOOLEAN restart = TRUE;
            while (NT_SUCCESS(ZwQueryDirectoryFile(f->Handle, buf, 8192, FALSE, restart, &got))) {
                restart = FALSE;
                for (PFILE_DIRECTORY_INFORMATION d = (PVOID)buf;; d = (PVOID)((PUCHAR)d + d->NextEntryOffset)) {
                    WCHAR w[260];
                    ULONG wl = MIN(d->FileNameLength / 2, 259u);
                    memcpy(w, d->FileName, wl * 2);
                    w[wl] = 0;
                    CHAR u[400];
                    PxpWideToUtf8(w, u, sizeof(u));
                    if (strcmp(u, ".") && strcmp(u, "..")) PxDirAdd(f, &cap, &used, &namesCap, &namesUsed, u, (d->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 4 : 8);
                    if (!d->NextEntryOffset) break;
                }
            }
            ExFreePool(buf);
        }
    }
    f->DirCount = used;
    f->DirLoaded = TRUE;
    return TRUE;
}

static LONG PxGetdents64(PPX_PROCESS P, LONG Fd, PUCHAR Buf, ULONG Len)
{
    PX_FILE *f = PxpGetFile(P, Fd);
    if (!f) return -PX_EBADF;
    if (f->Type != FD_DIR) { PxpRelease(f); return -PX_ENOTDIR; }
    if (!PxLoadDir(f)) { PxpRelease(f); return -PX_ENOMEM; }
    ULONG o = 0;
    while (f->DirIndex < f->DirCount) {
        PCSTR name = f->DirNames + f->Dir[f->DirIndex].NameOffset;
        ULONG nl = (ULONG)strlen(name);
        ULONG rec = (19 + nl + 1 + 7) & ~7u;
        if (o + rec > Len) break;
        PUCHAR e = Buf + o;
        memset(e, 0, rec);
        *(PULONGLONG)e = f->DirIndex + 1;                  /* d_ino */
        *(PLONGLONG)(e + 8) = f->DirIndex + 1;             /* d_off */
        *(PUSHORT)(e + 16) = (USHORT)rec;
        e[18] = f->Dir[f->DirIndex].Type;
        memcpy(e + 19, name, nl);
        o += rec;
        f->DirIndex++;
    }
    PxpRelease(f);
    if (!o && f->DirIndex < f->DirCount) return -PX_EINVAL;
    return (LONG)o;
}

/* ------------------------------------------------------------ stat */
typedef struct {
    ULONG stx_mask, stx_blksize;
    ULONGLONG stx_attributes;
    ULONG stx_nlink, stx_uid, stx_gid;
    USHORT stx_mode, pad1;
    ULONGLONG stx_ino, stx_size, stx_blocks, stx_attributes_mask;
    struct { LONGLONG tv_sec; ULONG tv_nsec; LONG pad; } stx_atime, stx_btime, stx_ctime, stx_mtime;
    ULONG stx_rdev_major, stx_rdev_minor, stx_dev_major, stx_dev_minor;
    ULONGLONG spare[14];
} PX_STATX;

static VOID PxFillTime(LONGLONG Nt, LONGLONG *Sec, ULONG *Nsec)
{
    if (Nt <= 116444736000000000LL) { *Sec = 0; *Nsec = 0; return; }
    ULONGLONG u = (ULONGLONG)(Nt - 116444736000000000LL);
    *Sec = (LONGLONG)(u / 10000000ULL);
    *Nsec = (ULONG)(u % 10000000ULL) * 100;
}

static LONG PxStatHandle(HANDLE H, WCHAR Drive, PX_STATX *x, UCHAR Kind)
{
    memset(x, 0, sizeof(*x));
    x->stx_mask = 0x7ff;
    x->stx_blksize = 4096;
    x->stx_nlink = 1;
    x->stx_uid = x->stx_gid = 1000;
    x->stx_dev_major = 8;
    x->stx_dev_minor = (ULONG)(Drive ? (Drive | 0x20) - 'a' : 0);
    if (Kind == 'R') { x->stx_mode = 0040755; return 0; }
    if (Kind == 'n' || Kind == 'z' || Kind == 'r' || Kind == 'c') { x->stx_mode = 0020666; x->stx_rdev_major = 1; return 0; }
    FILE_STANDARD_INFORMATION si;
    NTSTATUS st = PxQueryStd(H, &si);
    if (!NT_SUCCESS(st)) return PxpErrno(st);
    FILE_BASIC_INFORMATION bi;
    if (NT_SUCCESS(ZwQueryInformationFile(H, &bi, sizeof(bi), FileBasicInformation))) {
        PxFillTime(bi.LastWriteTime.QuadPart, &x->stx_mtime.tv_sec, &x->stx_mtime.tv_nsec);
        PxFillTime(bi.LastAccessTime.QuadPart ? bi.LastAccessTime.QuadPart : bi.LastWriteTime.QuadPart, &x->stx_atime.tv_sec, &x->stx_atime.tv_nsec);
        PxFillTime(bi.CreationTime.QuadPart ? bi.CreationTime.QuadPart : bi.LastWriteTime.QuadPart, &x->stx_btime.tv_sec, &x->stx_btime.tv_nsec);
        x->stx_ctime = x->stx_mtime;
        x->stx_mode = (bi.FileAttributes & FILE_ATTRIBUTE_READONLY) ? 0444 : 0644;
    } else x->stx_mode = 0644;
    if (si.Directory) x->stx_mode = 0040755;
    else x->stx_mode |= 0100000;
    x->stx_size = si.Directory ? 4096 : (ULONGLONG)si.EndOfFile.QuadPart;
    x->stx_blocks = (x->stx_size + 511) / 512;
    /* an inode number: the path's hash would be nicer; the handle's object address is stable while open */
    x->stx_ino = (ULONG)(ULONG_PTR)H * 2654435761u;
    return 0;
}

static LONG PxStatx(PPX_PROCESS P, LONG DirFd, PCSTR Path, ULONG Flags, PX_STATX *x)
{
    if ((Flags & 0x1000) && (!Path || !*Path)) {         /* AT_EMPTY_PATH: the fd itself */
        PX_FILE *f = PxpGetFile(P, DirFd);
        if (!f) return -PX_EBADF;
        LONG r;
        if (f->Type == FD_FILE || (f->Type == FD_DIR && f->Handle)) r = PxStatHandle(f->Handle, f->Path[0], x, 0);
        else if (f->Type == FD_DIR) r = PxStatHandle(NULL, 0, x, 'R');
        else if (f->Type == FD_SOCKET) { r = PxStatHandle(NULL, 0, x, 'n'); x->stx_mode = 0140777; }
        else r = PxStatHandle(NULL, 0, x, 'c');
        PxpRelease(f);
        return r;
    }
    WCHAR dos[300];
    CHAR special;
    LONG r = PxpTranslatePath(P, DirFd, Path, dos, ARRAYSIZE(dos), &special);
    if (r) return r;
    if (special == 'e') { memset(x, 0, sizeof(*x)); x->stx_mode = 0100755; x->stx_size = 1; return 0; }
    if (special) return PxStatHandle(NULL, 0, x, special);
    HANDLE h;
    NTSTATUS st = ZwOpenFile(&h, dos, 0);
    if (!NT_SUCCESS(st)) return PxpErrno(st);
    r = PxStatHandle(h, dos[0], x, 0);
    ZwClose(h);
    return r;
}

/* ------------------------------------------------------------ changing the file system */
static LONG PxUnlink(PPX_PROCESS P, LONG DirFd, PCSTR Path, BOOLEAN Dir)
{
    WCHAR dos[300];
    CHAR special;
    LONG r = PxpTranslatePath(P, DirFd, Path, dos, ARRAYSIZE(dos), &special);
    if (r) return r;
    if (special) return -PX_EACCES;
    HANDLE h;
    NTSTATUS st = ZwOpenFile(&h, dos, Dir ? FILE_DIRECTORY_FILE : FILE_NON_DIRECTORY_FILE);
    if (!NT_SUCCESS(st)) return PxpErrno(st);
    FILE_DISPOSITION_INFORMATION d = { TRUE };
    st = ZwSetInformationFile(h, &d, sizeof(d), FileDispositionInformation);
    ZwClose(h);
    return NT_SUCCESS(st) ? 0 : PxpErrno(st);
}

static LONG PxMkdir(PPX_PROCESS P, LONG DirFd, PCSTR Path)
{
    WCHAR dos[300];
    CHAR special;
    LONG r = PxpTranslatePath(P, DirFd, Path, dos, ARRAYSIZE(dos), &special);
    if (r) return r;
    if (special) return -PX_EEXIST;
    HANDLE h;
    NTSTATUS st = ZwCreateFile(&h, dos, FILE_CREATE, FILE_DIRECTORY_FILE, 0, NULL);
    if (!NT_SUCCESS(st)) return PxpErrno(st);
    ZwClose(h);
    return 0;
}

static LONG PxRename(PPX_PROCESS P, LONG OldFd, PCSTR Old, LONG NewFd, PCSTR New)
{
    WCHAR from[300], to[300];
    CHAR s1, s2;
    LONG r = PxpTranslatePath(P, OldFd, Old, from, ARRAYSIZE(from), &s1);
    if (!r) r = PxpTranslatePath(P, NewFd, New, to, ARRAYSIZE(to), &s2);
    if (r) return r;
    if (s1 || s2) return -PX_EACCES;
    if (_wcsicmp(from, to) == 0) return 0;
    if ((from[0] | 0x20) != (to[0] | 0x20)) return -PX_EXDEV;
    /* POSIX replaces an existing file */
    HANDLE h;
    if (NT_SUCCESS(ZwOpenFile(&h, to, FILE_NON_DIRECTORY_FILE))) {
        FILE_DISPOSITION_INFORMATION d = { TRUE };
        ZwSetInformationFile(h, &d, sizeof(d), FileDispositionInformation);
        ZwClose(h);
    }
    NTSTATUS st = ZwOpenFile(&h, from, 0);
    if (!NT_SUCCESS(st)) return PxpErrno(st);
    /* the new name, relative to the volume ("\Dir\Name") */
    ULONG nl = (ULONG)wcslen(to + 2);
    ULONG size = sizeof(FILE_RENAME_INFORMATION) + nl * 2;
    FILE_RENAME_INFORMATION *ri = ExAllocatePoolZero(NonPagedPool, size, 'nrxP');
    if (!ri) { ZwClose(h); return -PX_ENOMEM; }
    ri->ReplaceIfExists = TRUE;
    ri->FileNameLength = nl * 2;
    memcpy(ri->FileName, to + 2, nl * 2);
    st = ZwSetInformationFile(h, ri, size, FileRenameInformation);
    ExFreePool(ri);
    ZwClose(h);
    return NT_SUCCESS(st) ? 0 : PxpErrno(st);
}

static LONG PxTruncate(PX_FILE *f, LONGLONG Len)
{
    if (f->Type != FD_FILE) return -PX_EINVAL;
    FILE_END_OF_FILE_INFORMATION e;
    e.EndOfFile.QuadPart = Len;
    NTSTATUS st = ZwSetInformationFile(f->Handle, &e, sizeof(e), FileEndOfFileInformation);
    return NT_SUCCESS(st) ? 0 : PxpErrno(st);
}

static LONG PxChdir(PPX_PROCESS P, LONG DirFd, PCSTR Path)
{
    CHAR n[300];
    LONG r = PxNormalize(P, DirFd, Path ? Path : ".", n, sizeof(n));
    if (r) return r;
    PX_STATX x;
    r = PxStatx(P, -100, n, 0, &x);
    if (r) return r;
    if ((x.stx_mode & 0170000) != 0040000) return -PX_ENOTDIR;
    strncpy(P->Cwd, n, sizeof(P->Cwd) - 1);
    return 0;
}

static LONG PxDup(PPX_PROCESS P, LONG Old, LONG New, BOOLEAN Exact, BOOLEAN Cloexec)
{
    PX_FILE *f = PxpGetFile(P, Old);
    if (!f) return -PX_EBADF;
    if (!Exact) {
        LONG fd = PxpAllocFd(P, f, New, Cloexec);
        if (fd < 0) PxpRelease(f);
        return fd;
    }
    if (New < 0 || New >= PX_MAX_FD) { PxpRelease(f); return -PX_EBADF; }
    if (New == Old) { PxpRelease(f); return New; }
    ExAcquireFastMutex(&P->Lock);
    PX_FILE *old = P->Fd[New];
    P->Fd[New] = f;
    P->FdCloexec[New] = Cloexec;
    ExReleaseFastMutex(&P->Lock);
    if (old) PxpRelease(old);
    return New;
}

/* ------------------------------------------------------------ the file system calls */
LONG PxpFileSyscall(PPX_PROCESS P, PX_FRAME *f, BOOLEAN *Handled)
{
    *Handled = TRUE;
    LONG a = f->Ebx, b = f->Ecx, c = f->Edx, d = f->Esi, e = f->Edi;
    switch (f->Eax) {
    case 3: return PxRead(P, a, (PVOID)b, (ULONG)c, -1);
    case 4: return PxWrite(P, a, (PVOID)b, (ULONG)c, -1);
    case 180: return PxRead(P, a, (PVOID)b, (ULONG)c, (LONGLONG)((ULONGLONG)(ULONG)d | ((ULONGLONG)(ULONG)e << 32)));     /* pread64 */
    case 181: return PxWrite(P, a, (PVOID)b, (ULONG)c, (LONGLONG)((ULONGLONG)(ULONG)d | ((ULONGLONG)(ULONG)e << 32)));    /* pwrite64 */
    case 145: case 146: {                                   /* readv, writev */
        PULONG iov = (PULONG)b;
        LONG total = 0;
        for (LONG i = 0; i < c; i++) {
            if (!iov[i * 2 + 1]) continue;
            LONG r = f->Eax == 145 ? PxRead(P, a, (PVOID)iov[i * 2], iov[i * 2 + 1], -1) : PxWrite(P, a, (PVOID)iov[i * 2], iov[i * 2 + 1], -1);
            if (r < 0) return total ? total : r;
            total += r;
            if ((ULONG)r < iov[i * 2 + 1]) break;
        }
        return total;
    }
    case 5: return PxOpen(P, -100, (PCSTR)a, (ULONG)b);
    case 295: return PxOpen(P, a, (PCSTR)b, (ULONG)c);     /* openat */
    case 8: return PxOpen(P, -100, (PCSTR)a, O_CREAT | O_TRUNC | 1);   /* creat */
    case 6: return PxClose(P, a);
    case 19: { LONGLONG r; LONG s = PxLseek(P, a, b, c, &r); return s ? s : (LONG)r; }
    case 140: {                                             /* _llseek */
        LONGLONG r;
        LONG s = PxLseek(P, a, (LONGLONG)(((ULONGLONG)(ULONG)b << 32) | (ULONG)c), e, &r);
        if (s) return s;
        *(PLONGLONG)d = r;
        return 0;
    }
    case 383: return PxStatx(P, a, (PCSTR)b, (ULONG)c, (PX_STATX *)e);    /* statx */
    case 33: case 307: case 439: {                          /* access, faccessat, faccessat2 */
        PX_STATX x;
        return f->Eax == 33 ? PxStatx(P, -100, (PCSTR)a, 0, &x) : PxStatx(P, a, (PCSTR)b, 0, &x);
    }
    case 220: return PxGetdents64(P, a, (PUCHAR)b, (ULONG)c);
    case 39: return PxMkdir(P, -100, (PCSTR)a);
    case 296: return PxMkdir(P, a, (PCSTR)b);
    case 40: return PxUnlink(P, -100, (PCSTR)a, TRUE);
    case 10: return PxUnlink(P, -100, (PCSTR)a, FALSE);
    case 301: return PxUnlink(P, a, (PCSTR)b, (c & 0x200) != 0);     /* unlinkat (AT_REMOVEDIR) */
    case 38: return PxRename(P, -100, (PCSTR)a, -100, (PCSTR)b);
    case 302: case 353: return PxRename(P, a, (PCSTR)b, c, (PCSTR)d);   /* renameat, renameat2 */
    case 12: return PxChdir(P, -100, (PCSTR)a);
    case 133: return PxChdir(P, a, ".");                    /* fchdir */
    case 183: {                                             /* getcwd */
        ULONG l = (ULONG)strlen(P->Cwd) + 1;
        if (l > (ULONG)b) return -PX_ERANGE;
        memcpy((PVOID)a, P->Cwd, l);
        return (LONG)l;
    }
    case 41: return PxDup(P, a, 0, FALSE, FALSE);
    case 63: return PxDup(P, a, b, TRUE, FALSE);
    case 330: return PxDup(P, a, b, TRUE, (c & O_CLOEXEC) != 0);    /* dup3 */
    case 55: case 221: {                                    /* fcntl, fcntl64 */
        if (b == 0 || b == 1030) return PxDup(P, a, c, FALSE, b == 1030);
        PX_FILE *x = PxpGetFile(P, a);
        if (!x) return -PX_EBADF;
        LONG r = 0;
        if (b == 1) r = P->FdCloexec[a];                    /* F_GETFD */
        else if (b == 2) P->FdCloexec[a] = (UCHAR)(c & 1);  /* F_SETFD */
        else if (b == 3) r = (LONG)x->Flags;                /* F_GETFL */
        else if (b == 4) x->Flags = (x->Flags & ~(O_APPEND | O_NONBLOCK)) | ((ULONG)c & (O_APPEND | O_NONBLOCK));
        PxpRelease(x);
        return r;                                           /* locks: always granted */
    }
    case 54: {                                              /* ioctl */
        PX_FILE *x = PxpGetFile(P, a);
        if (!x) return -PX_EBADF;
        LONG r = -PX_ENOTTY;
        if (b == 0x5421 && c) { if (*(PLONG)c) x->Flags |= O_NONBLOCK; else x->Flags &= ~O_NONBLOCK; r = 0; }   /* FIONBIO */
        else if (b == 0x541B && x->Type == FD_SOCKET) { *(PLONG)c = (PxpSocketPoll(x, 1) & 1) ? 1 : 0; r = 0; }  /* FIONREAD (roughly) */
        PxpRelease(x);
        return r;
    }
    case 85: case 305: {                                    /* readlink, readlinkat */
        PCSTR path = (PCSTR)(f->Eax == 85 ? a : b);
        PCHAR buf = (PCHAR)(f->Eax == 85 ? b : c);
        ULONG size = (ULONG)(f->Eax == 85 ? c : d);
        WCHAR dos[300];
        CHAR special;
        LONG r = PxpTranslatePath(P, f->Eax == 85 ? -100 : a, path, dos, ARRAYSIZE(dos), &special);
        if (r) return r;
        if (special != 'e') return -PX_EINVAL;              /* no symbolic links */
        CHAR exe[300];
        PxpDosToPosix(P->ImagePath, exe, sizeof(exe));
        ULONG l = MIN((ULONG)strlen(exe), size);
        memcpy(buf, exe, l);
        return (LONG)l;
    }
    case 118: case 148: return 0;                           /* fsync, fdatasync */
    case 93: case 194: {                                    /* ftruncate, ftruncate64 */
        PX_FILE *x = PxpGetFile(P, a);
        if (!x) return -PX_EBADF;
        LONG r = PxTruncate(x, f->Eax == 93 ? (LONGLONG)(ULONG)b : (LONGLONG)(((ULONGLONG)(ULONG)c << 32) | (ULONG)b));
        PxpRelease(x);
        return r;
    }
    case 92: case 193: {                                    /* truncate, truncate64 */
        LONG fd = PxOpen(P, -100, (PCSTR)a, 1);
        if (fd < 0) return fd;
        PX_FILE *x = PxpGetFile(P, fd);
        LONG r = PxTruncate(x, f->Eax == 92 ? (LONGLONG)(ULONG)b : (LONGLONG)(((ULONGLONG)(ULONG)c << 32) | (ULONG)b));
        PxpRelease(x);
        PxClose(P, fd);
        return r;
    }
    case 15: case 94: case 306: case 182: case 198: case 207: case 212: case 298: return 0;   /* chmod, chown... */
    case 60: return 022;                                    /* umask */
    case 30: case 271: case 320: case 412: return 0;        /* utime, utimes, utimensat(_time64) */
    case 268: case 269: {                                   /* statfs64, fstatfs64 */
        PULONG s = (PULONG)c;
        memset(s, 0, 84);
        s[0] = 0x4d44;                                      /* MSDOS_SUPER_MAGIC */
        s[1] = 4096;
        *(PULONGLONG)(s + 2) = 262144; *(PULONGLONG)(s + 4) = 131072; *(PULONGLONG)(s + 6) = 131072;
        s[14] = 255;
        return 0;
    }
    case 42: case 331: return -PX_ENFILE;                   /* pipe, pipe2: not yet */
    case 9: case 83: return -PX_EPERM;                      /* link, symlink */
    case 14: case 297: return -PX_EPERM;                    /* mknod */
    case 36: return 0;                                      /* sync */
    }
    *Handled = FALSE;
    return 0;
}
