/*
 * px64file.c - a 64-bit Linux program's files (Milestone 39)
 *
 * Paths are POSIX ones over ApexOS's drives: /c/ApexOS/... is C:\ApexOS\..., /tmp is
 * C:\ApexOS\Temp, and /lib, /usr, /bin, /etc... are \SystemRoot\PX64\lib... (where the px64
 * runtime, musl's ld-musl-x86_64.so.1, lives). The root lists the drives and those. /dev/null,
 * /dev/zero, /dev/urandom, /dev/tty, /proc/self/exe and /proc/self/fd/N exist.
 *
 * Names may hold any character but '/': the ones Windows file systems refuse (\ : * ? " < > |,
 * control characters, a trailing dot or space) are kept as U+F000 plus the character, as Cygwin
 * and WSL do. A symbolic link is a small file holding "!<symlink>" and the target (made with the
 * System attribute); paths through links are followed (Wine's dosdevices\c: -> ../drive_c).
 *
 * Standard input reads nothing; standard output and error go to the debug log a line at a time.
 * Pipes are kernel buffers; memfd_create makes a memory object (px64mem.c); eventfd a counter.
 */
#include "px64.h"
#ifdef __x86_64__

#define O_ACCMODE   3
#define O_CREAT     0100
#define O_EXCL      0200
#define O_TRUNC     01000
#define O_APPEND    02000
#define O_NONBLOCK  04000
#define O_DIRECTORY 0200000
#define O_NOFOLLOW  0400000
#define O_CLOEXEC   02000000
#define AT_FDCWD    (-100)
#define AT_SYMLINK_NOFOLLOW 0x100
#define AT_EMPTY_PATH 0x1000
#define PIPE_SIZE   65536
#define POLLIN      0x001
#define POLLOUT     0x004
#define POLLERR     0x008
#define POLLHUP     0x010
#define POLLNVAL    0x020
#define POLLRDNORM  0x040
#define POLLWRNORM  0x100
#define LINK_MAGIC  "!<symlink>"
#define LINK_MAGIC_LEN 10

LONG P64SockRw(PP64_FILE F, PVOID Buf, ULONG Len, BOOLEAN Write);   /* px64net.c */
LONG P64SockPending(P64_SOCK *S);
BOOLEAN P64SocketUnbind(PCSTR Unix);

/* ------------------------------------------------------------ text */
static ULONG DecodeUtf8(const UCHAR **S)
{
    const UCHAR *s = *S;
    ULONG c = *s++;
    if (c >= 0xC0 && c < 0xE0 && (*s & 0xC0) == 0x80) c = ((c & 0x1F) << 6) | (*s++ & 0x3F);
    else if (c >= 0xE0 && c < 0xF0 && (s[0] & 0xC0) == 0x80 && (s[1] & 0xC0) == 0x80) { c = ((c & 0x0F) << 12) | ((s[0] & 0x3F) << 6) | (s[1] & 0x3F); s += 2; }
    else if (c >= 0xF0) { while ((*s & 0xC0) == 0x80) s++; c = '?'; }
    *S = s;
    return c;
}

/* back from a Windows name: the U+F0xx stand-ins become their characters again */
static VOID WideToUtf8(PCWSTR In, PCHAR Out, ULONG Size)
{
    ULONG n = 0;
    for (; *In && n + 4 < Size; In++) {
        ULONG c = *In;
        if (c > 0xF000 && c < 0xF080) c -= 0xF000;
        if (c < 0x80) Out[n++] = (CHAR)c;
        else if (c < 0x800) { Out[n++] = (CHAR)(0xC0 | (c >> 6)); Out[n++] = (CHAR)(0x80 | (c & 0x3F)); }
        else { Out[n++] = (CHAR)(0xE0 | (c >> 12)); Out[n++] = (CHAR)(0x80 | ((c >> 6) & 0x3F)); Out[n++] = (CHAR)(0x80 | (c & 0x3F)); }
    }
    Out[n] = 0;
}

/* ------------------------------------------------------------ paths */
PP64_FILE P64NewFile(UCHAR Type)
{
    PP64_FILE f = ExAllocatePoolZero(NonPagedPool, sizeof(P64_FILE), 'lF46');
    if (f) { f->Type = Type; f->Refs = 1; }
    return f;
}

static ULONGLONG PathIno(PCSTR Unix)
{
    ULONGLONG h = 1469598103934665603ull;
    for (PCSTR c = Unix; *c; c++) h = (h ^ (UCHAR)(*c >= 'A' && *c <= 'Z' ? *c | 0x20 : *c)) * 1099511628211ull;
    return (h & 0x7FFFFFFFFFFFull) | 0x10000;
}

/* the absolute, normalized POSIX path (P may be NULL for an absolute one) */
LONG P64Normalize(PP64_PROCESS P, LONG DirFd, PCSTR Path, PCHAR Out, ULONG Size)
{
    CHAR buf[700];
    if (!Path) return -L_EFAULT;
    ULONG_PTR pa = (ULONG_PTR)Path;
    BOOLEAN kernel = (pa >= 0x80000000ull && pa < 0x100000000ull) || pa >= 0xFFFF800000000000ull;   /* px64's own strings */
    if (!kernel && !P64UserRange(pa, 1, FALSE)) return -L_EFAULT;
    if (!*Path) return -L_ENOENT;
    if (Path[0] == '/' || !P) _snprintf(buf, sizeof(buf), "%s", Path);
    else {
        CHAR base[300] = "";
        if (DirFd == AT_FDCWD) strncpy(base, P->Cwd, sizeof(base) - 1);
        else {
            PP64_FILE f = P64FdGet(DirFd);
            if (!f) return -L_EBADF;
            strncpy(base, f->Unix, sizeof(base) - 1);
            P64FileRelease(f);
            if (!base[0]) return -L_ENOTDIR;
        }
        _snprintf(buf, sizeof(buf), "%s/%s", base, Path);
    }
    PCHAR comps[96];
    ULONG n = 0;
    for (PCHAR p = buf; *p;) {
        while (*p == '/') *p++ = 0;
        if (!*p) break;
        PCHAR c = p;
        while (*p && *p != '/') p++;
        if (*p) *p++ = 0;
        if (!strcmp(c, ".")) continue;
        if (!strcmp(c, "..")) { if (n) n--; continue; }
        if (n < ARRAYSIZE(comps)) comps[n++] = c;
    }
    ULONG o = 0;
    for (ULONG i = 0; i < n; i++) {
        ULONG l = (ULONG)strlen(comps[i]);
        if (o + l + 2 >= Size) return -L_ENAMETOOLONG;
        Out[o++] = '/';
        memcpy(Out + o, comps[i], l);
        o += l;
    }
    if (!o) Out[o++] = '/';
    Out[o] = 0;
    return 0;
}

static const PCSTR Fhs[] = { "lib", "lib64", "usr", "bin", "sbin", "etc", "opt", "var", "srv", NULL };

/* a normalized POSIX path as a DOS one: FALSE if it isn't on a drive */
static BOOLEAN MapPath(PCSTR N, PWCHAR Dos, ULONG Chars)
{
    WCHAR base[64];
    PCSTR rest = NULL;
    if (!strncmp(N, "/tmp", 4) && (N[4] == 0 || N[4] == '/')) { wcscpy(base, L"C:\\ApexOS\\Temp"); rest = N + 4; }
    else if (N[1] && (N[2] == 0 || N[2] == '/') && ((N[1] >= 'a' && N[1] <= 'z') || (N[1] >= 'A' && N[1] <= 'Z'))) {
        base[0] = (WCHAR)(N[1] & ~0x20); base[1] = ':'; base[2] = 0;
        rest = N + 2;
        if (!*rest) rest = "/";
    } else {
        for (ULONG i = 0; Fhs[i]; i++) {
            ULONG l = (ULONG)strlen(Fhs[i]);
            if (!strncmp(N + 1, Fhs[i], l) && (N[1 + l] == 0 || N[1 + l] == '/')) {
                wcscpy(base, L"\\SystemRoot\\PX64\\");
                ULONG b = (ULONG)wcslen(base);
                for (ULONG k = 0; k < l; k++) base[b + k] = (WCHAR)Fhs[i][k];
                base[b + l] = 0;
                rest = N + 1 + l;
                break;
            }
        }
        if (!rest) return FALSE;
    }
    ULONG o = (ULONG)wcslen(base);
    if (o + 1 >= Chars) return FALSE;
    memcpy(Dos, base, o * 2);
    const UCHAR *s = (const UCHAR *)rest;
    ULONG compStart = o;
    while (*s && o + 2 < Chars) {
        ULONG c = DecodeUtf8(&s);
        if (c == '/') {
            if (o > compStart && (Dos[o - 1] == '.' || Dos[o - 1] == ' '))
                Dos[o - 1] = (WCHAR)(0xF000 + Dos[o - 1]);  /* a trailing dot or space */
            Dos[o++] = '\\';
            compStart = o;
            continue;
        }
        if (c < 32 || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') c += 0xF000;
        Dos[o++] = (WCHAR)c;
    }
    if (o > compStart && (Dos[o - 1] == '.' || Dos[o - 1] == ' ')) Dos[o - 1] = (WCHAR)(0xF000 + Dos[o - 1]);
    Dos[o] = 0;
    return TRUE;
}

/* Special: 0 a file, 'R' the root, 'n' /dev/null, 'z' /dev/zero, 'r' /dev/urandom, 'e'
   /proc/self/exe, 'c' /dev/tty, 'p' /proc, /dev and /proc/self themselves, 'f' /proc/self/fd/N,
   'v' /etc/resolv.conf and 'h' /etc/hosts (px64inet.c makes them) */
static LONG TranslateNorm(PCSTR n, PWCHAR Dos, ULONG Chars, PCHAR Special)
{
    *Special = 0;
    Dos[0] = 0;
    if (!strcmp(n, "/")) { *Special = 'R'; return 0; }
    if (!strncmp(n, "/dev/", 5) || !strncmp(n, "/proc", 5)) {
        if (!strcmp(n, "/dev/null")) { *Special = 'n'; return 0; }
        if (!strcmp(n, "/dev/zero")) { *Special = 'z'; return 0; }
        if (!strcmp(n, "/dev/urandom") || !strcmp(n, "/dev/random")) { *Special = 'r'; return 0; }
        if (!strcmp(n, "/dev/tty") || !strcmp(n, "/dev/stdout") || !strcmp(n, "/dev/stderr")) { *Special = 'c'; return 0; }
        if (!strcmp(n, "/proc/self/exe")) { *Special = 'e'; return 0; }
        if (!strncmp(n, "/proc/self/fd/", 14) && n[14] >= '0' && n[14] <= '9') { *Special = 'f'; return 0; }
        if (!strcmp(n, "/proc") || !strcmp(n, "/proc/self") || !strcmp(n, "/proc/self/fd")) { *Special = 'p'; return 0; }
        return -L_ENOENT;
    }
    if (!strcmp(n, "/dev")) { *Special = 'p'; return 0; }
    if (!strcmp(n, "/etc/resolv.conf")) { *Special = 'v'; return 0; }    /* made from the network's settings */
    if (!strcmp(n, "/etc/hosts")) { *Special = 'h'; return 0; }
    return MapPath(n, Dos, Chars) ? 0 : -L_ENOENT;
}

/* what's at a DOS path: 0 nothing, 'd' a folder, 'f' a file, 'l' a symbolic link (Target filled) */
static CHAR Probe(PCWSTR Dos, PCHAR Target, ULONG Size, PHANDLE Keep)
{
    HANDLE h;
    if (Keep) *Keep = NULL;
    if (!NT_SUCCESS(ZwOpenFile(&h, Dos, 0))) return 0;
    FILE_STANDARD_INFORMATION si;
    CHAR kind = 'f';
    if (!NT_SUCCESS(ZwQueryInformationFile(h, &si, sizeof(si), FileStandardInformation))) kind = 'f';
    else if (si.Directory) kind = 'd';
    else if (si.EndOfFile.QuadPart > LINK_MAGIC_LEN && si.EndOfFile.QuadPart < 600) {
        CHAR buf[600];
        LARGE_INTEGER o = { .QuadPart = 0 };
        ULONG got = 0;
        if (NT_SUCCESS(ZwReadFile(h, buf, (ULONG)si.EndOfFile.QuadPart, &o, &got)) && got > LINK_MAGIC_LEN &&
            !memcmp(buf, LINK_MAGIC, LINK_MAGIC_LEN)) {
            if (Target) { ULONG l = MIN(got - LINK_MAGIC_LEN, Size - 1); memcpy(Target, buf + LINK_MAGIC_LEN, l); Target[l] = 0; }
            kind = 'l';
        }
    }
    if (Keep && kind != 'l') *Keep = h;
    else ZwClose(h);
    return kind;
}

/* the first PrefixLen characters of Cur (normalized) are a link to Target: the path that means */
static VOID Splice(PCHAR Cur, ULONG PrefixLen, PCSTR Target)
{
    CHAR rest[300], dir[300], buf[700];
    strncpy(rest, Cur + PrefixLen, sizeof(rest) - 1);
    rest[sizeof(rest) - 1] = 0;
    strncpy(dir, Cur, sizeof(dir) - 1);
    dir[MIN(PrefixLen, (ULONG)sizeof(dir) - 1)] = 0;
    PCHAR slash = strrchr(dir, '/');
    if (slash) slash[slash == dir ? 1 : 0] = 0;
    if (Target[0] == '/') _snprintf(buf, sizeof(buf), "%s%s", Target, rest);
    else _snprintf(buf, sizeof(buf), "%s/%s%s", dir, Target, rest);
    if (P64Normalize(NULL, AT_FDCWD, buf, Cur, 300)) strcpy(Cur, "/");
}

/* a path, with symbolic links on the way followed (and the last one too if FollowLast). Kind
   says what's at the end ('d', 'f', 'l', or 0 for nothing); Keep, if given, gets it opened. */
static LONG Resolve(PP64_PROCESS P, LONG DirFd, PCSTR Path, BOOLEAN FollowLast, PCHAR Norm, PWCHAR Dos, PCHAR Special,
                    PCHAR Kind, PCHAR Target, PHANDLE Keep)
{
    CHAR cur[300], tgt[300];
    if (Keep) *Keep = NULL;
    *Kind = 0;
    LONG r = P64Normalize(P, DirFd, Path, cur, sizeof(cur));
    if (r) return r;
    for (ULONG hops = 0; hops < 20; hops++) {
        r = TranslateNorm(cur, Dos, 300, Special);
        strcpy(Norm, cur);
        if (r || *Special) return r;
        CHAR k = Probe(Dos, tgt, sizeof(tgt), Keep);
        if (k == 'd' || k == 'f') { *Kind = k; return 0; }
        if (k == 'l') {
            if (!FollowLast) { *Kind = 'l'; if (Target) strcpy(Target, tgt); return 0; }
            Splice(cur, (ULONG)strlen(cur), tgt);
            continue;
        }
        /* nothing there: is it just the last part that's missing? */
        PCHAR last = strrchr(cur, '/');
        if (!last || last == cur) return 0;
        WCHAR pd[300];
        CHAR ps;
        *last = 0;
        BOOLEAN parentDir = !TranslateNorm(cur, pd, 300, &ps) && (ps || Probe(pd, NULL, 0, NULL) == 'd');
        *last = '/';
        if (parentDir) return 0;
        /* something on the way isn't a folder: look for a link */
        BOOLEAN spliced = FALSE;
        for (PCHAR c = cur + 1; *c; c++) {
            if (*c != '/') continue;
            *c = 0;
            CHAR sp;
            WCHAR d[300];
            LONG t = TranslateNorm(cur, d, 300, &sp);
            CHAR pk = t ? 0 : sp ? 'd' : Probe(d, tgt, sizeof(tgt), NULL);
            *c = '/';
            if (pk == 'd') continue;
            if (pk == 'l') { Splice(cur, (ULONG)(c - cur), tgt); spliced = TRUE; break; }
            return pk == 'f' ? -L_ENOTDIR : -L_ENOENT;
        }
        if (!spliced) return 0;
    }
    return -L_ELOOP;
}

/* ------------------------------------------------------------ the table */
VOID P64FileRelease(PP64_FILE F)
{
    if (!F || InterlockedDecrement(&F->Refs) > 0) return;
    P64EpollForget(F);
    if (F->Handle) ZwClose(F->Handle);
    if (F->Dir) ExFreePool(F->Dir);
    if (F->Pipe) {
        P64_PIPE *p = F->Pipe;
        ExAcquireFastMutex(&p->Lock);
        if (F->PipeWrite) p->Writers--; else p->Readers--;
        ExReleaseFastMutex(&p->Lock);
        P64WqWake(&p->Wq);
        if (InterlockedDecrement(&p->Refs) == 0) { ExFreePool(p->Buf); ExFreePool(p); }
    }
    if (F->Sock) P64SockRelease(F->Sock);
    if (F->Inet) P64InetRelease(F->Inet);
    if (F->Ep) P64EpollRelease(F->Ep);
    if (F->Shm) P64ShmRelease(F->Shm);
    if (F->EvWq) { P64WqWake(F->EvWq); ExFreePool(F->EvWq); }
    ExFreePool(F);
}

LONG P64FdAlloc(PP64_FILE F, LONG Min, BOOLEAN Cloexec)
{
    PP64_PROCESS P = P64CurrentProcess();
    ExAcquireFastMutex(&P->Lock);
    for (LONG i = MAX(Min, 0); i < P64_MAX_FD; i++)
        if (!P->Fd[i]) { P->Fd[i] = F; P->Cloexec[i] = Cloexec; ExReleaseFastMutex(&P->Lock); return i; }
    ExReleaseFastMutex(&P->Lock);
    return -L_EMFILE;
}

PP64_FILE P64FdGet(LONG Fd)
{
    PP64_PROCESS P = P64CurrentProcess();
    if (Fd < 0 || Fd >= P64_MAX_FD) return NULL;
    ExAcquireFastMutex(&P->Lock);
    PP64_FILE f = P->Fd[Fd];
    if (f) InterlockedIncrement(&f->Refs);
    ExReleaseFastMutex(&P->Lock);
    return f;
}

LONG P64Close(LONG Fd)
{
    PP64_PROCESS P = P64CurrentProcess();
    if (Fd < 0 || Fd >= P64_MAX_FD) return -L_EBADF;
    ExAcquireFastMutex(&P->Lock);
    PP64_FILE f = P->Fd[Fd];
    P->Fd[Fd] = NULL;
    ExReleaseFastMutex(&P->Lock);
    if (!f) return -L_EBADF;
    P64FileRelease(f);
    return 0;
}

VOID P64FileInit(PP64_PROCESS P)
{
    ExInitializeFastMutex(&P->Lock);
    PP64_FILE in = P64NewFile(P64F_NULL), out = P64NewFile(P64F_CONSOLE);
    if (!in || !out) return;
    in->Flags = 0;
    out->Flags = 1;
    out->Refs = 2;
    P->Fd[0] = in;
    P->Fd[1] = out;
    P->Fd[2] = out;
}

VOID P64FileCopyTable(PP64_PROCESS From, PP64_PROCESS To)
{
    ExInitializeFastMutex(&To->Lock);
    ExAcquireFastMutex(&From->Lock);
    for (LONG i = 0; i < P64_MAX_FD; i++) {
        if (!From->Fd[i]) continue;
        InterlockedIncrement(&From->Fd[i]->Refs);
        To->Fd[i] = From->Fd[i];
        To->Cloexec[i] = From->Cloexec[i];
    }
    ExReleaseFastMutex(&From->Lock);
}

VOID P64FileCloseOnExec(PP64_PROCESS P)
{
    for (LONG i = 0; i < P64_MAX_FD; i++) {
        if (!P->Fd[i] || !P->Cloexec[i]) continue;
        ExAcquireFastMutex(&P->Lock);
        PP64_FILE f = P->Fd[i];
        P->Fd[i] = NULL;
        P->Cloexec[i] = 0;
        ExReleaseFastMutex(&P->Lock);
        P64FileRelease(f);
    }
}

VOID P64FileFreeAll(PP64_PROCESS P)
{
    for (LONG i = 0; i < P64_MAX_FD; i++) {
        PP64_FILE f = P->Fd[i];
        if (f) { P->Fd[i] = NULL; P64FileRelease(f); }
    }
}

/* ------------------------------------------------------------ open */
static LONG FdFromProcPath(PCSTR Norm)
{
    LONG fd = 0;
    for (PCSTR c = Norm + 14; *c >= '0' && *c <= '9'; c++) fd = fd * 10 + (*c - '0');
    return fd;
}

static LONG OpenPath(PP64_PROCESS P, LONG DirFd, PCSTR Path, ULONG Flags, PP64_FILE *Out)
{
    CHAR norm[300], special, kind;
    WCHAR dos[300];
    HANDLE kept;
    LONG r = Resolve(P, DirFd, Path, !(Flags & O_NOFOLLOW), norm, dos, &special, &kind, NULL, &kept);
    if (r) return r;
    PP64_FILE f = NULL;
    switch (special) {
    case 'n': f = P64NewFile(P64F_NULL); break;
    case 'z': f = P64NewFile(P64F_ZERO); break;
    case 'r': f = P64NewFile(P64F_RANDOM); break;
    case 'c': f = P64NewFile(P64F_CONSOLE); break;
    case 'R': case 'p': f = P64NewFile(P64F_DIR); break;
    case 'e': return -L_EACCES;
    case 'v': case 'h': {                                   /* /etc/resolv.conf, /etc/hosts: a memory file */
        if ((Flags & O_ACCMODE) != 0) return -L_EACCES;
        CHAR text[512];
        ULONG n = P64EtcText(special, text, sizeof(text));
        f = P64NewFile(P64F_SHM);
        if (!f) return -L_ENOMEM;
        f->Shm = P64ShmCreate();
        if (!f->Shm) { P64FileRelease(f); return -L_ENOMEM; }
        P64ShmRw(f->Shm, text, n, 0, TRUE);
        break;
    }
    case 'f': {                                             /* /proc/self/fd/N: that file again */
        PP64_FILE o = P64FdGet(FdFromProcPath(norm));
        if (!o) return -L_ENOENT;
        *Out = o;
        return 1;
    }
    }
    if (!special) {
        if (kind == 'l') return -L_ELOOP;                   /* O_NOFOLLOW on a link */
        ULONG acc = Flags & O_ACCMODE, disp = FILE_OPEN;
        if ((Flags & O_CREAT) && (Flags & O_EXCL)) disp = FILE_CREATE;
        else if ((Flags & O_CREAT) && (Flags & O_TRUNC)) disp = FILE_OVERWRITE_IF;
        else if (Flags & O_CREAT) disp = FILE_OPEN_IF;
        else if ((Flags & O_TRUNC) && acc) disp = FILE_OVERWRITE;
        HANDLE h = NULL;
        if (kept && disp == FILE_OPEN) h = kept;
        else {
            if (kept) ZwClose(kept);
            if (!kind && disp == FILE_OPEN) return -L_ENOENT;
            if (kind && disp == FILE_CREATE) return -L_EEXIST;
            NTSTATUS st = ZwCreateFile(&h, dos, disp, (Flags & O_DIRECTORY) ? FILE_DIRECTORY_FILE : 0, FILE_ATTRIBUTE_ARCHIVE, NULL);
            if (!NT_SUCCESS(st)) return P64Errno(st);
        }
        FILE_STANDARD_INFORMATION si;
        BOOLEAN dir = NT_SUCCESS(ZwQueryInformationFile(h, &si, sizeof(si), FileStandardInformation)) && si.Directory;
        if (dir && acc) { ZwClose(h); return -L_EISDIR; }
        if (!dir && (Flags & O_DIRECTORY)) { ZwClose(h); return -L_ENOTDIR; }
        f = P64NewFile(dir ? P64F_DIR : P64F_FILE);
        if (!f) { ZwClose(h); return -L_ENOMEM; }
        f->Handle = h;
        wcsncpy(f->Path, dos, ARRAYSIZE(f->Path) - 1);
    }
    if (!f) return -L_ENOMEM;
    f->Flags = Flags & ~(O_CLOEXEC | O_CREAT | O_EXCL | O_TRUNC);
    strncpy(f->Unix, norm, sizeof(f->Unix) - 1);
    f->Ino = PathIno(norm);
    *Out = f;
    return 0;
}

static LONG Open(PP64_PROCESS P, LONG DirFd, PCSTR Path, ULONG Flags)
{
    PP64_FILE f;
    LONG r = OpenPath(P, DirFd, Path, Flags, &f);
    if (r < 0) return r;
    LONG fd = P64FdAlloc(f, 0, (Flags & O_CLOEXEC) != 0);
    if (fd < 0) P64FileRelease(f);
    return fd;
}

NTSTATUS P64OpenForExec(PCSTR Unix, PP64_FILE *Out)
{
    return OpenPath(P64CurrentProcess(), AT_FDCWD, Unix, 0, Out) < 0 ? STATUS_OBJECT_NAME_NOT_FOUND : STATUS_SUCCESS;
}

/* ------------------------------------------------------------ read and write */
static VOID ConsoleWrite(PP64_PROCESS P, PP64_FILE F, PCSTR Data, ULONGLONG Len)
{
    for (ULONGLONG i = 0; i < Len; i++) {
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

static LONG PipeRead(PP64_FILE F, PUCHAR Buf, ULONG Len)
{
    P64_PIPE *p = F->Pipe;
    P64_WAITENT we;
    BOOLEAN waiting = FALSE;
    LONG r;
    for (;;) {
        ExAcquireFastMutex(&p->Lock);
        if (p->Count) {
            ULONG n = MIN(Len, p->Count);
            ULONG first = MIN(n, p->Size - p->Head);
            memcpy(Buf, p->Buf + p->Head, first);
            memcpy(Buf + first, p->Buf, n - first);
            p->Head = (p->Head + n) % p->Size;
            p->Count -= n;
            ExReleaseFastMutex(&p->Lock);
            P64WqWake(&p->Wq);
            r = (LONG)n;
            break;
        }
        BOOLEAN eof = p->Writers == 0;
        ExReleaseFastMutex(&p->Lock);
        if (eof || !Len) { r = 0; break; }
        if (F->Flags & O_NONBLOCK) { r = -L_EAGAIN; break; }
        if (!waiting) { P64WqAdd(&p->Wq, &we); waiting = TRUE; continue; }
        r = P64Block(0, TRUE);
        if (r == -L_EINTR) break;
    }
    if (waiting) P64WqDel(&we);
    return r;
}

static LONG PipeWrite(PP64_FILE F, const UCHAR *Buf, ULONG Len)
{
    P64_PIPE *p = F->Pipe;
    P64_WAITENT we;
    BOOLEAN waiting = FALSE;
    ULONG done = 0;
    LONG r = 0;
    while (done < Len) {
        ExAcquireFastMutex(&p->Lock);
        if (!p->Readers) {
            ExReleaseFastMutex(&p->Lock);
            if (!done) { P64SendSignal(P64CurrentProcess(), P64CurrentThread(), 13, NULL); r = -L_EPIPE; }   /* SIGPIPE */
            break;
        }
        ULONG room = p->Size - p->Count;
        /* writes up to PIPE_BUF (4096) go in whole */
        if (room && (Len - done > 4096 || room >= Len - done)) {
            ULONG n = MIN(room, Len - done);
            for (ULONG i = 0; i < n; i++) p->Buf[(p->Head + p->Count + i) % p->Size] = Buf[done + i];
            p->Count += n;
            done += n;
            ExReleaseFastMutex(&p->Lock);
            P64WqWake(&p->Wq);
            continue;
        }
        ExReleaseFastMutex(&p->Lock);
        if (F->Flags & O_NONBLOCK) { if (!done) r = -L_EAGAIN; break; }
        if (!waiting) { P64WqAdd(&p->Wq, &we); waiting = TRUE; continue; }
        LONG b = P64Block(0, TRUE);
        if (b == -L_EINTR) { if (!done) r = b; break; }
    }
    if (waiting) P64WqDel(&we);
    return r ? r : (LONG)done;
}

static LONG EventRw(PP64_FILE F, PULONGLONG Buf, ULONGLONG Len, BOOLEAN Write)
{
    if (Len < 8) return -L_EINVAL;
    P64_WAITENT we;
    BOOLEAN waiting = FALSE;
    LONG r;
    for (;;) {
        KIRQL f;
        KeRaiseIrql(DISPATCH_LEVEL, &f);
        if (Write) {
            ULONGLONG v = *Buf;
            if (v == ~0ull) { KeLowerIrql(f); r = -L_EINVAL; break; }
            if (F->Count + v < F->Count || F->Count + v == ~0ull) { KeLowerIrql(f); r = -L_EAGAIN; break; }
            F->Count += v;
            KeLowerIrql(f);
            P64WqWake(F->EvWq);
            r = 8;
            break;
        }
        if (F->Count) {
            ULONGLONG v = (F->Flags & 1) ? 1 : F->Count;     /* EFD_SEMAPHORE */
            F->Count -= v;
            KeLowerIrql(f);
            *Buf = v;
            P64WqWake(F->EvWq);
            r = 8;
            break;
        }
        KeLowerIrql(f);
        if (F->Flags & O_NONBLOCK) { r = -L_EAGAIN; break; }
        if (!waiting) { P64WqAdd(F->EvWq, &we); waiting = TRUE; continue; }
        r = P64Block(0, TRUE);
        if (r == -L_EINTR) break;
    }
    if (waiting) P64WqDel(&we);
    return r;
}

LONG P64ReadFile(PP64_FILE F, PVOID Buf, ULONGLONG Len, LONGLONG Off, BOOLEAN UsePos)
{
    if (Len > 0x7FFFF000) Len = 0x7FFFF000;
    switch (F->Type) {
    case P64F_FILE: {
        LARGE_INTEGER o;
        o.QuadPart = UsePos ? F->Pos : Off;
        ULONG got = 0;
        NTSTATUS st = Len ? ZwReadFile(F->Handle, Buf, (ULONG)Len, &o, &got) : STATUS_SUCCESS;
        if (st == STATUS_END_OF_FILE) { got = 0; st = STATUS_SUCCESS; }
        if (!NT_SUCCESS(st)) return P64Errno(st);
        if (UsePos) F->Pos += got;
        return (LONG)got;
    }
    case P64F_SHM: {
        LONG r = P64ShmRw(F->Shm, Buf, Len, UsePos ? (ULONGLONG)F->Pos : (ULONGLONG)Off, FALSE);
        if (r > 0 && UsePos) F->Pos += r;
        return r;
    }
    case P64F_NULL: case P64F_CONSOLE: return 0;
    case P64F_ZERO: memset(Buf, 0, Len); return (LONG)Len;
    case P64F_RANDOM:
        for (ULONGLONG i = 0; i < Len; i++) ((PUCHAR)Buf)[i] = (UCHAR)((__rdtsc() * 2654435761u) >> 13) ^ (UCHAR)(i * 131);
        return (LONG)Len;
    case P64F_DIR: return -L_EISDIR;
    case P64F_PIPE: return F->PipeWrite ? -L_EBADF : PipeRead(F, Buf, (ULONG)Len);
    case P64F_SOCKET: return P64SockRw(F, Buf, (ULONG)Len, FALSE);
    case P64F_INET: return P64InetRw(F, Buf, (ULONG)Len, FALSE);
    case P64F_EVENT: return EventRw(F, Buf, Len, FALSE);
    }
    return -L_EINVAL;
}

static LONG WriteFile(PP64_PROCESS P, PP64_FILE F, const VOID *Buf, ULONGLONG Len, LONGLONG Off, BOOLEAN UsePos)
{
    if (Len > 0x7FFFF000) Len = 0x7FFFF000;
    switch (F->Type) {
    case P64F_FILE: {
        if (!(F->Flags & O_ACCMODE)) return -L_EBADF;
        LARGE_INTEGER o;
        if (!UsePos) o.QuadPart = Off;
        else if (F->Flags & O_APPEND) {
            FILE_STANDARD_INFORMATION si;
            o.QuadPart = NT_SUCCESS(ZwQueryInformationFile(F->Handle, &si, sizeof(si), FileStandardInformation)) ? si.EndOfFile.QuadPart : F->Pos;
        } else o.QuadPart = F->Pos;
        ULONG put = 0;
        NTSTATUS st = Len ? ZwWriteFile(F->Handle, (PVOID)Buf, (ULONG)Len, &o, &put) : STATUS_SUCCESS;
        if (!NT_SUCCESS(st)) return P64Errno(st);
        if (UsePos) F->Pos = o.QuadPart + put;
        return (LONG)put;
    }
    case P64F_SHM: {
        LONG r = P64ShmRw(F->Shm, (PVOID)Buf, Len, UsePos ? (ULONGLONG)F->Pos : (ULONGLONG)Off, TRUE);
        if (r > 0 && UsePos) F->Pos += r;
        return r;
    }
    case P64F_CONSOLE: ConsoleWrite(P, F, Buf, Len); return (LONG)Len;
    case P64F_NULL: case P64F_ZERO: case P64F_RANDOM: return (LONG)Len;
    case P64F_PIPE: return F->PipeWrite ? PipeWrite(F, Buf, (ULONG)Len) : -L_EBADF;
    case P64F_SOCKET: return P64SockRw(F, (PVOID)Buf, (ULONG)Len, TRUE);
    case P64F_INET: return P64InetRw(F, (PVOID)Buf, (ULONG)Len, TRUE);
    case P64F_EVENT: return EventRw(F, (PULONGLONG)Buf, Len, TRUE);
    }
    return -L_EBADF;
}

static LONG Rw(LONG Fd, PVOID Buf, ULONGLONG Len, LONGLONG Off, BOOLEAN UsePos, BOOLEAN Write)
{
    if (!P64UserRange((ULONG_PTR)Buf, Len, !Write)) return -L_EFAULT;
    PP64_FILE f = P64FdGet(Fd);
    if (!f) return -L_EBADF;
    LONG r = Write ? WriteFile(P64CurrentProcess(), f, Buf, Len, Off, UsePos) : P64ReadFile(f, Buf, Len, Off, UsePos);
    P64FileRelease(f);
    return r;
}

/* ------------------------------------------------------------ folders */
static VOID DirAdd(PP64_FILE f, PULONG Cap, PCSTR Name, UCHAR Type, ULONGLONG Ino)
{
    ULONG nl = (ULONG)strlen(Name), rec = (19 + nl + 1 + 7) & ~7u;
    if (f->DirSize + rec > *Cap) {
        ULONG cap = MAX(*Cap * 2, f->DirSize + rec + 4096);
        PUCHAR n = ExAllocatePoolWithTag(NonPagedPool, cap, 'rD46');
        if (!n) return;
        if (f->Dir) { memcpy(n, f->Dir, f->DirSize); ExFreePool(f->Dir); }
        f->Dir = n;
        *Cap = cap;
    }
    PUCHAR e = f->Dir + f->DirSize;
    memset(e, 0, rec);
    *(PULONGLONG)e = Ino;
    *(PLONGLONG)(e + 8) = f->DirSize + rec;              /* d_off: where the next one starts */
    *(PUSHORT)(e + 16) = (USHORT)rec;
    e[18] = Type;
    memcpy(e + 19, Name, nl);
    f->DirSize += rec;
}

static BOOLEAN LoadDir(PP64_FILE f)
{
    if (f->DirLoaded) return TRUE;
    ULONG cap = 0;
    DirAdd(f, &cap, ".", 4, 1);
    DirAdd(f, &cap, "..", 4, 2);
    if (!f->Handle) {
        if (!strcmp(f->Unix, "/")) {
            for (WCHAR l = 'A'; l <= 'Z'; l++) {
                if (IoQueryDriveKind(l) == DRIVE_KIND_NONE) continue;
                CHAR n[2] = { (CHAR)(l | 0x20), 0 };
                DirAdd(f, &cap, n, 4, 100 + l);
            }
            DirAdd(f, &cap, "tmp", 4, 3);
            DirAdd(f, &cap, "dev", 4, 4);
            DirAdd(f, &cap, "proc", 4, 5);
            for (ULONG i = 0; Fhs[i]; i++) DirAdd(f, &cap, Fhs[i], 4, 10 + i);
        } else if (!strcmp(f->Unix, "/proc/self/fd")) {
            PP64_PROCESS P = P64CurrentProcess();
            for (LONG i = 0; i < P64_MAX_FD; i++) {
                if (!P->Fd[i]) continue;
                CHAR n[12];
                _snprintf(n, sizeof(n), "%d", i);
                DirAdd(f, &cap, n, 10, 1000 + i);
            }
        }
    } else {
        PUCHAR buf = ExAllocatePoolWithTag(NonPagedPool, 8192, 'rD46');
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
                    CHAR u[400], full[700];
                    WideToUtf8(w, u, sizeof(u));
                    _snprintf(full, sizeof(full), "%s/%s", f->Unix, u);
                    if (strcmp(u, ".") && strcmp(u, "..")) {
                        UCHAR type = (d->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 4 : 8;
                        if (type == 8 && d->EndOfFile.QuadPart > LINK_MAGIC_LEN && d->EndOfFile.QuadPart < 600) type = 0;   /* maybe a link: DT_UNKNOWN */
                        DirAdd(f, &cap, u, type, PathIno(full));
                    }
                    if (!d->NextEntryOffset) break;
                }
            }
            ExFreePool(buf);
        }
    }
    f->DirLoaded = TRUE;
    return TRUE;
}

static LONG Getdents64(LONG Fd, PUCHAR Buf, ULONG Len)
{
    if (!P64UserRange((ULONG_PTR)Buf, Len, TRUE)) return -L_EFAULT;
    PP64_FILE f = P64FdGet(Fd);
    if (!f) return -L_EBADF;
    if (f->Type != P64F_DIR) { P64FileRelease(f); return -L_ENOTDIR; }
    LoadDir(f);
    ULONG o = 0;
    while (f->DirPos < f->DirSize) {
        USHORT rec = *(PUSHORT)(f->Dir + f->DirPos + 16);
        if (o + rec > Len) break;
        memcpy(Buf + o, f->Dir + f->DirPos, rec);
        o += rec;
        f->DirPos += rec;
    }
    LONG r = (!o && f->DirPos < f->DirSize) ? -L_EINVAL : (LONG)o;
    P64FileRelease(f);
    return r;
}

/* ------------------------------------------------------------ stat */
typedef struct {                                    /* struct stat (x86-64) */
    ULONGLONG st_dev, st_ino, st_nlink;
    ULONG st_mode, st_uid, st_gid, pad0;
    ULONGLONG st_rdev;
    LONGLONG st_size, st_blksize, st_blocks;
    LONGLONG st_atime, st_atime_ns, st_mtime, st_mtime_ns, st_ctime, st_ctime_ns;
    LONGLONG unused[3];
} L_STAT;

static VOID FillTime(LONGLONG Nt, LONGLONG *Sec, LONGLONG *Nsec)
{
    if (Nt <= 116444736000000000LL) { *Sec = 0; *Nsec = 0; return; }
    ULONGLONG u = (ULONGLONG)(Nt - 116444736000000000LL);
    *Sec = (LONGLONG)(u / 10000000ULL);
    *Nsec = (LONGLONG)(u % 10000000ULL) * 100;
}

/* everything is the user's own (uid 1000) and private to it (Wine's server folder must be 0700) */
static LONG StatHandle(HANDLE H, PCSTR Unix, CHAR Kind, L_STAT *s)
{
    memset(s, 0, sizeof(*s));
    s->st_nlink = 1;
    s->st_uid = s->st_gid = 1000;
    s->st_blksize = 4096;
    s->st_dev = 0x800 | (Unix[0] == '/' && Unix[1] ? (UCHAR)Unix[1] : 0);
    s->st_ino = PathIno(Unix);
    if (Kind == 'R' || Kind == 'p') { s->st_mode = 0040700; s->st_nlink = 2; return 0; }
    if (Kind == 'n' || Kind == 'z' || Kind == 'r' || Kind == 'c') {
        /* the real device numbers: /dev/null 1,3, /dev/zero 1,5, /dev/urandom 1,9, the console a pty (136,0) -
           Wine turns its debug output off when standard error is /dev/null */
        s->st_mode = 0020666;
        s->st_rdev = Kind == 'n' ? 0x103 : Kind == 'z' ? 0x105 : Kind == 'r' ? 0x109 : 0x8800;
        return 0;
    }
    if (Kind == 'e') { s->st_mode = 0100755; s->st_size = 1; return 0; }
    if (Kind == 'v' || Kind == 'h') { CHAR t[512]; s->st_mode = 0100444; s->st_size = P64EtcText(Kind, t, sizeof(t)); return 0; }
    if (Kind == 's') { s->st_mode = 0140700; return 0; }
    FILE_STANDARD_INFORMATION si;
    NTSTATUS st = ZwQueryInformationFile(H, &si, sizeof(si), FileStandardInformation);
    if (!NT_SUCCESS(st)) return P64Errno(st);
    FILE_BASIC_INFORMATION bi;
    ULONG mode = 0700;
    if (NT_SUCCESS(ZwQueryInformationFile(H, &bi, sizeof(bi), FileBasicInformation))) {
        FillTime(bi.LastWriteTime.QuadPart, &s->st_mtime, &s->st_mtime_ns);
        FillTime(bi.LastAccessTime.QuadPart ? bi.LastAccessTime.QuadPart : bi.LastWriteTime.QuadPart, &s->st_atime, &s->st_atime_ns);
        s->st_ctime = s->st_mtime;
        s->st_ctime_ns = s->st_mtime_ns;
        if (bi.FileAttributes & FILE_ATTRIBUTE_READONLY) mode = 0500;
    }
    s->st_mode = si.Directory ? 0040700 : (0100000 | mode);    /* everything may be run */
    s->st_size = si.Directory ? 4096 : si.EndOfFile.QuadPart;
    s->st_blocks = (s->st_size + 511) / 512;
    return 0;
}

static LONG StatFile(PP64_FILE f, L_STAT *s)
{
    LONG r;
    if (f->Handle) r = StatHandle(f->Handle, f->Unix, 0, s);
    else if (f->Type == P64F_DIR) r = StatHandle(NULL, f->Unix[0] ? f->Unix : "/", 'R', s);
    else if (f->Type == P64F_PIPE) { r = StatHandle(NULL, "", 'n', s); s->st_mode = 0010600; s->st_rdev = 0; }
    else if (f->Type == P64F_SOCKET || f->Type == P64F_INET) { r = StatHandle(NULL, "", 's', s); }
    else if (f->Type == P64F_SHM) { r = StatHandle(NULL, "", 'n', s); s->st_mode = 0100700; s->st_rdev = 0; s->st_size = (LONGLONG)f->Shm->Size; s->st_blocks = (s->st_size + 511) / 512; }
    else if (f->Type == P64F_EPOLL || f->Type == P64F_EVENT) { r = StatHandle(NULL, "", 'n', s); s->st_mode = 0600; s->st_rdev = 0; }
    else r = StatHandle(NULL, "", f->Type == P64F_CONSOLE ? 'c' : 'n', s);
    if (!f->Handle && f->Type != P64F_DIR) s->st_ino = 0x100000000ull | ((ULONG_PTR)f >> 4);
    return r;
}

static BOOLEAN EmptyPath(ULONGLONG Path) { return !Path || (P64UserRange(Path, 1, FALSE) && !*(PCSTR)Path); }

static LONG StatPath(PP64_PROCESS P, LONG DirFd, PCSTR Path, ULONG Flags, L_STAT *s)
{
    if ((Flags & AT_EMPTY_PATH) && EmptyPath((ULONG_PTR)Path)) {
        PP64_FILE f = P64FdGet(DirFd);
        if (!f) return -L_EBADF;
        LONG r = StatFile(f, s);
        P64FileRelease(f);
        return r;
    }
    CHAR norm[300], special, kind, target[300];
    WCHAR dos[300];
    HANDLE h;
    LONG r = Resolve(P, DirFd, Path, !(Flags & AT_SYMLINK_NOFOLLOW), norm, dos, &special, &kind, target, &h);
    if (r) return r;
    if (special == 'f') {
        PP64_FILE f = P64FdGet(FdFromProcPath(norm));
        if (!f) return -L_ENOENT;
        r = StatFile(f, s);
        P64FileRelease(f);
        return r;
    }
    if (special) return StatHandle(NULL, norm, special, s);
    if (kind == 'l') {
        StatHandle(NULL, norm, 'n', s);
        s->st_mode = 0120777;
        s->st_rdev = 0;
        s->st_size = (LONGLONG)strlen(target);
        return 0;
    }
    if (!kind) return P64SocketAt(norm) ? StatHandle(NULL, norm, 's', s) : -L_ENOENT;
    r = StatHandle(h, norm, 0, s);
    ZwClose(h);
    return r;
}

static VOID StatxFill(L_STAT *s, PUCHAR X)
{
    memset(X, 0, 256);
    *(PULONG)(X + 0) = 0x7FF;                       /* stx_mask */
    *(PULONG)(X + 4) = 4096;
    *(PULONG)(X + 16) = (ULONG)s->st_nlink;
    *(PULONG)(X + 20) = s->st_uid;
    *(PULONG)(X + 24) = s->st_gid;
    *(PUSHORT)(X + 28) = (USHORT)s->st_mode;
    *(PULONGLONG)(X + 32) = s->st_ino;
    *(PULONGLONG)(X + 40) = (ULONGLONG)s->st_size;
    *(PULONGLONG)(X + 48) = (ULONGLONG)s->st_blocks;
    *(PLONGLONG)(X + 64) = s->st_atime;  *(PULONG)(X + 72) = (ULONG)s->st_atime_ns;
    *(PLONGLONG)(X + 80) = s->st_mtime;  *(PULONG)(X + 88) = (ULONG)s->st_mtime_ns;
    *(PLONGLONG)(X + 96) = s->st_ctime;  *(PULONG)(X + 104) = (ULONG)s->st_ctime_ns;
    *(PLONGLONG)(X + 112) = s->st_mtime; *(PULONG)(X + 120) = (ULONG)s->st_mtime_ns;
    *(PULONG)(X + 136) = (ULONG)(s->st_dev >> 8); *(PULONG)(X + 140) = (ULONG)(s->st_dev & 0xFF);
}

/* ------------------------------------------------------------ changing the file system */
static LONG Unlink(PP64_PROCESS P, LONG DirFd, PCSTR Path, BOOLEAN Dir)
{
    CHAR norm[300], special, kind;
    WCHAR dos[300];
    LONG r = Resolve(P, DirFd, Path, FALSE, norm, dos, &special, &kind, NULL, NULL);
    if (r) return r;
    if (special) return -L_EACCES;
    if (!kind) return P64SocketUnbind(norm) ? 0 : -L_ENOENT;   /* a socket's name goes (the socket stays) */
    if (Dir && kind != 'd') return -L_ENOTDIR;
    if (!Dir && kind == 'd') return -L_EISDIR;
    HANDLE h;
    NTSTATUS st = ZwOpenFile(&h, dos, Dir ? FILE_DIRECTORY_FILE : FILE_NON_DIRECTORY_FILE);
    if (!NT_SUCCESS(st)) return P64Errno(st);
    FILE_DISPOSITION_INFORMATION d = { TRUE };
    st = ZwSetInformationFile(h, &d, sizeof(d), FileDispositionInformation);
    ZwClose(h);
    return NT_SUCCESS(st) ? 0 : P64Errno(st);
}

static LONG Mkdir(PP64_PROCESS P, LONG DirFd, PCSTR Path)
{
    CHAR norm[300], special, kind;
    WCHAR dos[300];
    LONG r = Resolve(P, DirFd, Path, FALSE, norm, dos, &special, &kind, NULL, NULL);
    if (r) return r;
    if (special || kind) return -L_EEXIST;
    HANDLE h;
    NTSTATUS st = ZwCreateFile(&h, dos, FILE_CREATE, FILE_DIRECTORY_FILE, 0, NULL);
    if (!NT_SUCCESS(st)) return P64Errno(st);
    ZwClose(h);
    return 0;
}

static LONG Symlink(PP64_PROCESS P, PCSTR Target, LONG DirFd, PCSTR Path)
{
    if (!P64UserRange((ULONG_PTR)Target, 1, FALSE)) return -L_EFAULT;
    ULONG tl = (ULONG)strlen(Target);
    if (!tl) return -L_ENOENT;
    if (tl > 500) return -L_ENAMETOOLONG;
    CHAR norm[300], special, kind;
    WCHAR dos[300];
    LONG r = Resolve(P, DirFd, Path, FALSE, norm, dos, &special, &kind, NULL, NULL);
    if (r) return r;
    if (special || kind || P64SocketAt(norm)) return -L_EEXIST;
    HANDLE h;
    NTSTATUS st = ZwCreateFile(&h, dos, FILE_CREATE, FILE_NON_DIRECTORY_FILE, FILE_ATTRIBUTE_SYSTEM, NULL);
    if (!NT_SUCCESS(st)) return P64Errno(st);
    CHAR buf[520];
    memcpy(buf, LINK_MAGIC, LINK_MAGIC_LEN);
    memcpy(buf + LINK_MAGIC_LEN, Target, tl);
    LARGE_INTEGER o = { .QuadPart = 0 };
    ULONG put;
    st = ZwWriteFile(h, buf, LINK_MAGIC_LEN + tl, &o, &put);
    ZwClose(h);
    return NT_SUCCESS(st) ? 0 : P64Errno(st);
}

static LONG Readlink(PP64_PROCESS P, LONG DirFd, PCSTR Path, PCHAR Buf, ULONGLONG Size)
{
    CHAR norm[300], special, kind, target[300];
    WCHAR dos[300];
    LONG r = Resolve(P, DirFd, Path, FALSE, norm, dos, &special, &kind, target, NULL);
    if (r) return r;
    if (special == 'e') strncpy(target, P->Exe, sizeof(target) - 1);
    else if (special == 'f') {
        PP64_FILE f = P64FdGet(FdFromProcPath(norm));
        if (!f) return -L_ENOENT;
        if (f->Unix[0]) strncpy(target, f->Unix, sizeof(target) - 1);
        else _snprintf(target, sizeof(target), "%s:[%llu]", f->Type == P64F_PIPE ? "pipe" : (f->Type == P64F_SOCKET || f->Type == P64F_INET) ? "socket" : "anon_inode",
                       0x100000000ull | ((ULONG_PTR)f >> 4));
        P64FileRelease(f);
    } else if (special || kind != 'l') return -L_EINVAL;
    target[sizeof(target) - 1] = 0;
    ULONG l = (ULONG)MIN(strlen(target), Size);
    if (!P64UserRange((ULONG_PTR)Buf, l, TRUE)) return -L_EFAULT;
    memcpy(Buf, target, l);
    return (LONG)l;
}

static LONG Rename(PP64_PROCESS P, LONG OldFd, PCSTR Old, LONG NewFd, PCSTR New)
{
    CHAR n1[300], n2[300], s1, s2, k1, k2;
    WCHAR from[300], to[300];
    LONG r = Resolve(P, OldFd, Old, FALSE, n1, from, &s1, &k1, NULL, NULL);
    if (!r) r = Resolve(P, NewFd, New, FALSE, n2, to, &s2, &k2, NULL, NULL);
    if (r) return r;
    if (s1 || s2) return -L_EACCES;
    if (!k1) return -L_ENOENT;
    if (!_wcsicmp(from, to)) return 0;
    if (from[0] != '\\' && to[0] != '\\' && (from[0] | 0x20) != (to[0] | 0x20)) return -L_EXDEV;
    HANDLE h;
    if (k2 && k2 != 'd' && NT_SUCCESS(ZwOpenFile(&h, to, FILE_NON_DIRECTORY_FILE))) {   /* POSIX replaces what's there */
        FILE_DISPOSITION_INFORMATION d = { TRUE };
        ZwSetInformationFile(h, &d, sizeof(d), FileDispositionInformation);
        ZwClose(h);
    }
    NTSTATUS st = ZwOpenFile(&h, from, 0);
    if (!NT_SUCCESS(st)) return P64Errno(st);
    PCWSTR dest = to[1] == ':' ? to + 2 : to;
    ULONG nl = (ULONG)wcslen(dest), size = sizeof(FILE_RENAME_INFORMATION) + nl * 2;
    FILE_RENAME_INFORMATION *ri = ExAllocatePoolZero(NonPagedPool, size, 'nR46');
    if (!ri) { ZwClose(h); return -L_ENOMEM; }
    ri->ReplaceIfExists = TRUE;
    ri->FileNameLength = nl * 2;
    memcpy(ri->FileName, dest, nl * 2);
    st = ZwSetInformationFile(h, ri, size, FileRenameInformation);
    ExFreePool(ri);
    ZwClose(h);
    return NT_SUCCESS(st) ? 0 : P64Errno(st);
}

static LONG Dup(LONG Old, LONG New, BOOLEAN Exact, BOOLEAN Cloexec)
{
    PP64_PROCESS P = P64CurrentProcess();
    PP64_FILE f = P64FdGet(Old);
    if (!f) return -L_EBADF;
    if (!Exact) {
        LONG fd = P64FdAlloc(f, New, Cloexec);
        if (fd < 0) P64FileRelease(f);
        return fd;
    }
    if (New < 0 || New >= P64_MAX_FD) { P64FileRelease(f); return -L_EBADF; }
    if (New == Old) { P64FileRelease(f); return New; }
    ExAcquireFastMutex(&P->Lock);
    PP64_FILE old = P->Fd[New];
    P->Fd[New] = f;
    P->Cloexec[New] = Cloexec;
    ExReleaseFastMutex(&P->Lock);
    if (old) P64FileRelease(old);
    return New;
}

static LONG Pipe(PLONG Fds, ULONG Flags)
{
    if (!P64UserRange((ULONG_PTR)Fds, 8, TRUE)) return -L_EFAULT;
    P64_PIPE *p = ExAllocatePoolZero(NonPagedPool, sizeof(P64_PIPE), 'pP46');
    PUCHAR buf = ExAllocatePoolWithTag(NonPagedPool, PIPE_SIZE, 'pP46');
    PP64_FILE r = P64NewFile(P64F_PIPE), w = P64NewFile(P64F_PIPE);
    if (!p || !buf || !r || !w) {
        if (p) ExFreePool(p);
        if (buf) ExFreePool(buf);
        if (r) ExFreePool(r);
        if (w) ExFreePool(w);
        return -L_ENFILE;
    }
    P64WqInit(&p->Wq);
    ExInitializeFastMutex(&p->Lock);
    p->Buf = buf;
    p->Size = PIPE_SIZE;
    p->Refs = 2;
    p->Readers = p->Writers = 1;
    r->Pipe = w->Pipe = p;
    w->PipeWrite = TRUE;
    r->Flags = Flags & O_NONBLOCK;
    w->Flags = (Flags & O_NONBLOCK) | 1;
    LONG a = P64FdAlloc(r, 0, (Flags & O_CLOEXEC) != 0);
    if (a < 0) { P64FileRelease(r); P64FileRelease(w); return a; }
    LONG b = P64FdAlloc(w, 0, (Flags & O_CLOEXEC) != 0);
    if (b < 0) { P64Close(a); P64FileRelease(w); return b; }
    Fds[0] = a;
    Fds[1] = b;
    return 0;
}

static LONG MemfdCreate(ULONG Flags)
{
    PP64_FILE f = P64NewFile(P64F_SHM);
    if (!f) return -L_ENOMEM;
    if (!(f->Shm = P64ShmCreate())) { ExFreePool(f); return -L_ENOMEM; }
    f->Flags = 2;                                           /* O_RDWR */
    LONG fd = P64FdAlloc(f, 0, (Flags & 1) != 0);           /* MFD_CLOEXEC */
    if (fd < 0) P64FileRelease(f);
    return fd;
}

static LONG EventFd(ULONG Init, ULONG Flags)
{
    PP64_FILE f = P64NewFile(P64F_EVENT);
    if (!f) return -L_ENOMEM;
    if (!(f->EvWq = ExAllocatePoolZero(NonPagedPool, sizeof(P64_WQ), 'vE46'))) { ExFreePool(f); return -L_ENOMEM; }
    P64WqInit(f->EvWq);
    f->Count = Init;
    f->Flags = 2 | (Flags & O_NONBLOCK) | (Flags & 1);      /* EFD_SEMAPHORE kept in bit 0 */
    LONG fd = P64FdAlloc(f, 0, (Flags & O_CLOEXEC) != 0);
    if (fd < 0) P64FileRelease(f);
    return fd;
}

/* ------------------------------------------------------------ poll */
ULONG P64PollFile(PP64_FILE f, ULONG Events)
{
    ULONG r = 0;
    switch (f->Type) {
    case P64F_PIPE: {
        P64_PIPE *p = f->Pipe;
        ExAcquireFastMutex(&p->Lock);
        if (!f->PipeWrite) { if (p->Count) r |= POLLIN | POLLRDNORM; if (!p->Writers) r |= POLLHUP; }
        else { if (p->Size - p->Count >= 4096) r |= POLLOUT | POLLWRNORM; if (!p->Readers) r |= POLLERR; }
        ExReleaseFastMutex(&p->Lock);
        break;
    }
    case P64F_SOCKET: r = P64SockPoll(f->Sock, Events); break;
    case P64F_INET: r = P64InetPoll(f->Inet, Events); break;
    case P64F_EPOLL: r = P64EpollPoll(f->Ep, Events); break;
    case P64F_EVENT: if (f->Count) r |= POLLIN | POLLRDNORM; if (f->Count < ~0ull - 1) r |= POLLOUT | POLLWRNORM; break;
    default: r = POLLIN | POLLOUT | POLLRDNORM | POLLWRNORM;
    }
    return r & (Events | POLLERR | POLLHUP | POLLNVAL);
}

P64_WQ *P64FileWq(PP64_FILE F)
{
    switch (F->Type) {
    case P64F_PIPE: return &F->Pipe->Wq;
    case P64F_SOCKET: return P64SockWq(F->Sock);
    case P64F_INET: return P64InetWq(F->Inet);
    case P64F_EPOLL: return P64EpollWq(F->Ep);
    case P64F_EVENT: return F->EvWq;
    }
    return NULL;
}

/* Fds: struct pollfd[N] in kernel memory (copied in and out by the callers) */
static LONG PollKernel(PUCHAR Fds, ULONG N, LONGLONG TimeoutNs)
{
    ULONGLONG deadline = P64Deadline(TimeoutNs);
    P64_WAITENT stackWe[16];
    PP64_FILE stackF[16];
    P64_WAITENT *we = N <= 16 ? stackWe : ExAllocatePoolZero(NonPagedPool, N * sizeof(P64_WAITENT), 'lP46');
    PP64_FILE *files = N <= 16 ? stackF : ExAllocatePoolZero(NonPagedPool, N * sizeof(PP64_FILE), 'lP46');
    if (!we || !files) { if (N > 16) { if (we) ExFreePool(we); if (files) ExFreePool(files); } return -L_ENOMEM; }
    for (ULONG i = 0; i < N; i++) {
        LONG fd = *(PLONG)(Fds + i * 8);
        files[i] = fd >= 0 ? P64FdGet(fd) : NULL;
        we[i].Thread = NULL;
    }
    BOOLEAN registered = FALSE;
    LONG ready;
    for (;;) {
        ready = 0;
        for (ULONG i = 0; i < N; i++) {
            LONG fd = *(PLONG)(Fds + i * 8);
            USHORT ev = *(PUSHORT)(Fds + i * 8 + 4);
            PUSHORT rev = (PUSHORT)(Fds + i * 8 + 6);
            *rev = 0;
            if (fd < 0) continue;
            if (!files[i]) { *rev = POLLNVAL; ready++; continue; }
            *rev = (USHORT)P64PollFile(files[i], ev);
            if (*rev) ready++;
        }
        if (ready || !TimeoutNs) break;
        if (!registered) {
            for (ULONG i = 0; i < N; i++) {
                P64_WQ *q = files[i] ? P64FileWq(files[i]) : NULL;
                if (q) P64WqAdd(q, &we[i]);
            }
            registered = TRUE;
            continue;                                       /* look again: a change since is seen now */
        }
        LONG b = P64Block(deadline, TRUE);
        if (b == -L_ETIMEDOUT) break;
        if (b == -L_EINTR) { ready = b; break; }
    }
    for (ULONG i = 0; i < N; i++) {
        if (we[i].Thread) P64WqDel(&we[i]);
        if (files[i]) P64FileRelease(files[i]);
    }
    if (N > 16) { ExFreePool(we); ExFreePool(files); }
    return ready;
}

static LONG Poll(ULONGLONG UserFds, ULONG N, LONGLONG TimeoutNs)
{
    if (N > P64_MAX_FD) return -L_EINVAL;
    if (!P64UserRange(UserFds, (ULONGLONG)N * 8, TRUE)) return -L_EFAULT;
    PUCHAR k = ExAllocatePoolWithTag(NonPagedPool, MAX(N, 1u) * 8, 'lP46');
    if (!k) return -L_ENOMEM;
    memcpy(k, (PVOID)UserFds, N * 8);
    LONG r = PollKernel(k, N, TimeoutNs);
    if (r >= 0 && P64UserRange(UserFds, (ULONGLONG)N * 8, TRUE)) memcpy((PVOID)UserFds, k, N * 8);
    ExFreePool(k);
    return r;
}

/* select(2), on PollKernel */
static LONG Select(ULONG N, PULONGLONG R, PULONGLONG W, PULONGLONG E, LONGLONG TimeoutNs)
{
    if (N > 1024) return -L_EINVAL;
    ULONG words = (N + 63) / 64;
    if ((R && !P64UserRange((ULONG_PTR)R, words * 8, TRUE)) || (W && !P64UserRange((ULONG_PTR)W, words * 8, TRUE)) ||
        (E && !P64UserRange((ULONG_PTR)E, words * 8, TRUE))) return -L_EFAULT;
    PUCHAR pf = ExAllocatePoolZero(NonPagedPool, MAX(N, 1u) * 8, 'lS46');
    if (!pf) return -L_ENOMEM;
    ULONG k = 0;
    for (ULONG i = 0; i < N; i++) {
        ULONGLONG b = 1ull << (i % 64);
        USHORT ev = (R && (R[i / 64] & b) ? POLLIN : 0) | (W && (W[i / 64] & b) ? POLLOUT : 0) | (E && (E[i / 64] & b) ? 2 : 0);
        if (!ev) continue;
        *(PLONG)(pf + k * 8) = (LONG)i;
        *(PUSHORT)(pf + k * 8 + 4) = ev;
        k++;
    }
    LONG r = PollKernel(pf, k, TimeoutNs);
    if (r >= 0) {
        if (R) memset(R, 0, words * 8);
        if (W) memset(W, 0, words * 8);
        if (E) memset(E, 0, words * 8);
        r = 0;
        for (ULONG j = 0; j < k; j++) {
            LONG fd = *(PLONG)(pf + j * 8);
            USHORT ev = *(PUSHORT)(pf + j * 8 + 4), rev = *(PUSHORT)(pf + j * 8 + 6);
            ULONGLONG b = 1ull << (fd % 64);
            if (R && (ev & POLLIN) && (rev & (POLLIN | POLLHUP | POLLERR))) { R[fd / 64] |= b; r++; }
            if (W && (ev & POLLOUT) && (rev & (POLLOUT | POLLERR))) { W[fd / 64] |= b; r++; }
            if (E && (ev & 2) && (rev & 2)) { E[fd / 64] |= b; r++; }
        }
    }
    ExFreePool(pf);
    return r;
}

/* ------------------------------------------------------------ the file system calls */
static LONGLONG StatOut(LONG r, L_STAT *s, ULONGLONG Buf)
{
    if (r) return r;
    if (!P64UserRange(Buf, sizeof(*s), TRUE)) return -L_EFAULT;
    memcpy((PVOID)Buf, s, sizeof(*s));
    return 0;
}

static LONG FdStat(LONG Fd, L_STAT *s)
{
    PP64_FILE f = P64FdGet(Fd);
    if (!f) return -L_EBADF;
    LONG r = StatFile(f, s);
    P64FileRelease(f);
    return r;
}

LONGLONG P64FileSyscall(ULONG Nr, ULONGLONG *A, PBOOLEAN Handled)
{
    PP64_PROCESS P = P64CurrentProcess();
    *Handled = TRUE;
    switch (Nr) {
    case 0: return Rw((LONG)A[0], (PVOID)A[1], A[2], 0, TRUE, FALSE);
    case 1: return Rw((LONG)A[0], (PVOID)A[1], A[2], 0, TRUE, TRUE);
    case 17: return Rw((LONG)A[0], (PVOID)A[1], A[2], (LONGLONG)A[3], FALSE, FALSE);     /* pread64 */
    case 18: return Rw((LONG)A[0], (PVOID)A[1], A[2], (LONGLONG)A[3], FALSE, TRUE);      /* pwrite64 */
    case 19: case 20: case 295: case 296: {                 /* readv, writev, preadv, pwritev */
        BOOLEAN w = Nr == 20 || Nr == 296, pos = Nr >= 295;
        PULONGLONG iov = (PULONGLONG)A[1];
        if (A[2] > 1024 || !P64UserRange((ULONG_PTR)iov, A[2] * 16, FALSE)) return -L_EFAULT;
        PP64_FILE f = P64FdGet((LONG)A[0]);
        if (!f) return -L_EBADF;
        BOOLEAN stream = f->Type == P64F_PIPE || f->Type == P64F_SOCKET || f->Type == P64F_INET;
        ULONGLONG total = 0;
        for (ULONGLONG i = 0; i < A[2]; i++) total += iov[i * 2 + 1];
        /* a pipe or socket gets the pieces in one go (so a message isn't split) */
        if (stream && A[2] > 1 && total <= 65536) {
            PUCHAR tmp = ExAllocatePoolWithTag(NonPagedPool, MAX(total, 1ull), 'vI46');
            if (!tmp) { P64FileRelease(f); return -L_ENOMEM; }
            LONG r;
            if (w) {
                ULONGLONG o = 0;
                for (ULONGLONG i = 0; i < A[2]; i++) {
                    if (!P64UserRange(iov[i * 2], iov[i * 2 + 1], FALSE)) { ExFreePool(tmp); P64FileRelease(f); return -L_EFAULT; }
                    memcpy(tmp + o, (PVOID)iov[i * 2], iov[i * 2 + 1]);
                    o += iov[i * 2 + 1];
                }
                r = WriteFile(P, f, tmp, total, 0, TRUE);
            } else {
                r = P64ReadFile(f, tmp, total, 0, TRUE);
                ULONGLONG o = 0;
                for (ULONGLONG i = 0; i < A[2] && r > 0 && o < (ULONGLONG)r; i++) {
                    ULONGLONG n = MIN(iov[i * 2 + 1], (ULONGLONG)r - o);
                    if (!P64UserRange(iov[i * 2], n, TRUE)) { r = -L_EFAULT; break; }
                    memcpy((PVOID)iov[i * 2], tmp + o, n);
                    o += n;
                }
            }
            ExFreePool(tmp);
            P64FileRelease(f);
            return r;
        }
        P64FileRelease(f);
        LONGLONG done = 0, off = (LONGLONG)A[3];
        for (ULONGLONG i = 0; i < A[2]; i++) {
            if (!iov[i * 2 + 1]) continue;
            LONG r = Rw((LONG)A[0], (PVOID)iov[i * 2], iov[i * 2 + 1], off, !pos, w);
            if (r < 0) return done ? done : r;
            done += r;
            off += r;
            if ((ULONGLONG)r < iov[i * 2 + 1]) break;
        }
        return done;
    }
    case 2: return Open(P, AT_FDCWD, (PCSTR)A[0], (ULONG)A[1]);
    case 257: return Open(P, (LONG)A[0], (PCSTR)A[1], (ULONG)A[2]);                     /* openat */
    case 85: return Open(P, AT_FDCWD, (PCSTR)A[0], O_CREAT | O_TRUNC | 1);              /* creat */
    case 3: return P64Close((LONG)A[0]);
    case 436:                                               /* close_range */
        for (ULONG i = (ULONG)A[0]; i <= (ULONG)MIN(A[1], (ULONGLONG)P64_MAX_FD - 1); i++) {
            if (!P->Fd[i]) continue;
            if (A[2] & 4) P->Cloexec[i] = 1;                /* CLOSE_RANGE_CLOEXEC */
            else P64Close((LONG)i);
        }
        return 0;
    case 8: {                                               /* lseek */
        PP64_FILE f = P64FdGet((LONG)A[0]);
        if (!f) return -L_EBADF;
        LONGLONG r;
        if (f->Type == P64F_FILE || f->Type == P64F_SHM) {
            LONGLONG base = 0;
            if (A[2] == 1) base = f->Pos;
            else if (A[2] == 2) {
                if (f->Type == P64F_SHM) base = (LONGLONG)f->Shm->Size;
                else { FILE_STANDARD_INFORMATION si; base = NT_SUCCESS(ZwQueryInformationFile(f->Handle, &si, sizeof(si), FileStandardInformation)) ? si.EndOfFile.QuadPart : 0; }
            }
            r = (A[2] > 2 || base + (LONGLONG)A[1] < 0) ? -L_EINVAL : (f->Pos = base + (LONGLONG)A[1]);
        } else if (f->Type == P64F_DIR) { if (A[2] == 0) f->DirPos = (ULONG)A[1]; r = f->DirPos; }
        else if (f->Type == P64F_PIPE || f->Type == P64F_SOCKET || f->Type == P64F_INET) r = -L_ESPIPE;
        else r = 0;
        P64FileRelease(f);
        return r;
    }
    case 4: { L_STAT s; return StatOut(StatPath(P, AT_FDCWD, (PCSTR)A[0], 0, &s), &s, A[1]); }                     /* stat */
    case 6: { L_STAT s; return StatOut(StatPath(P, AT_FDCWD, (PCSTR)A[0], AT_SYMLINK_NOFOLLOW, &s), &s, A[1]); }   /* lstat */
    case 5: { L_STAT s; return StatOut(FdStat((LONG)A[0], &s), &s, A[1]); }                                        /* fstat */
    case 262: {                                             /* newfstatat */
        L_STAT s;
        if ((A[3] & AT_EMPTY_PATH) && EmptyPath(A[1])) return StatOut(FdStat((LONG)A[0], &s), &s, A[2]);
        return StatOut(StatPath(P, (LONG)A[0], (PCSTR)A[1], (ULONG)A[3] & ~AT_EMPTY_PATH, &s), &s, A[2]);
    }
    case 332: {                                             /* statx */
        if (!P64UserRange(A[4], 256, TRUE)) return -L_EFAULT;
        L_STAT s;
        LONG r = ((A[2] & AT_EMPTY_PATH) && EmptyPath(A[1])) ? FdStat((LONG)A[0], &s)
                                                             : StatPath(P, (LONG)A[0], (PCSTR)A[1], (ULONG)A[2] & ~AT_EMPTY_PATH, &s);
        if (r) return r;
        StatxFill(&s, (PUCHAR)A[4]);
        return 0;
    }
    case 21: case 269: case 439: {                          /* access, faccessat, faccessat2 */
        L_STAT s;
        return Nr == 21 ? StatPath(P, AT_FDCWD, (PCSTR)A[0], 0, &s) : StatPath(P, (LONG)A[0], (PCSTR)A[1], 0, &s);
    }
    case 217: return Getdents64((LONG)A[0], (PUCHAR)A[1], (ULONG)A[2]);
    case 83: return Mkdir(P, AT_FDCWD, (PCSTR)A[0]);
    case 258: return Mkdir(P, (LONG)A[0], (PCSTR)A[1]);
    case 84: return Unlink(P, AT_FDCWD, (PCSTR)A[0], TRUE);
    case 87: return Unlink(P, AT_FDCWD, (PCSTR)A[0], FALSE);
    case 263: return Unlink(P, (LONG)A[0], (PCSTR)A[1], (A[2] & 0x200) != 0);          /* unlinkat */
    case 82: return Rename(P, AT_FDCWD, (PCSTR)A[0], AT_FDCWD, (PCSTR)A[1]);
    case 264: case 316: return Rename(P, (LONG)A[0], (PCSTR)A[1], (LONG)A[2], (PCSTR)A[3]);
    case 88: return Symlink(P, (PCSTR)A[0], AT_FDCWD, (PCSTR)A[1]);
    case 266: return Symlink(P, (PCSTR)A[0], (LONG)A[1], (PCSTR)A[2]);                /* symlinkat */
    case 89: return Readlink(P, AT_FDCWD, (PCSTR)A[0], (PCHAR)A[1], A[2]);
    case 267: return Readlink(P, (LONG)A[0], (PCSTR)A[1], (PCHAR)A[2], A[3]);
    case 80: case 81: {                                     /* chdir, fchdir */
        CHAR n[300];
        if (Nr == 80) {
            CHAR special, kind;
            WCHAR dos[300];
            LONG r = Resolve(P, AT_FDCWD, (PCSTR)A[0], TRUE, n, dos, &special, &kind, NULL, NULL);
            if (r) return r;
            if (!special && kind != 'd') return kind ? -L_ENOTDIR : -L_ENOENT;
        } else {
            PP64_FILE f = P64FdGet((LONG)A[0]);
            if (!f) return -L_EBADF;
            BOOLEAN dir = f->Type == P64F_DIR;
            strncpy(n, f->Unix, sizeof(n) - 1);
            n[sizeof(n) - 1] = 0;
            P64FileRelease(f);
            if (!dir) return -L_ENOTDIR;
        }
        strncpy(P->Cwd, n, sizeof(P->Cwd) - 1);
        return 0;
    }
    case 79: {                                              /* getcwd */
        ULONG l = (ULONG)strlen(P->Cwd) + 1;
        if (l > A[1]) return -L_ERANGE;
        if (!P64UserRange(A[0], l, TRUE)) return -L_EFAULT;
        memcpy((PVOID)A[0], P->Cwd, l);
        return l;
    }
    case 32: return Dup((LONG)A[0], 0, FALSE, FALSE);
    case 33: return Dup((LONG)A[0], (LONG)A[1], TRUE, FALSE);
    case 292: return Dup((LONG)A[0], (LONG)A[1], TRUE, (A[2] & O_CLOEXEC) != 0);       /* dup3 */
    case 72: {                                              /* fcntl */
        LONG fd = (LONG)A[0], cmd = (LONG)A[1];
        if (cmd == 0 || cmd == 1030) return Dup(fd, (LONG)A[2], FALSE, cmd == 1030);
        PP64_FILE f = P64FdGet(fd);
        if (!f) return -L_EBADF;
        LONGLONG r = 0;
        if (cmd == 1) r = P->Cloexec[fd];                   /* F_GETFD */
        else if (cmd == 2) P->Cloexec[fd] = (UCHAR)(A[2] & 1);
        else if (cmd == 3) r = f->Type == P64F_EVENT ? (f->Flags & ~1u) : f->Flags;   /* F_GETFL */
        else if (cmd == 4) f->Flags = (f->Flags & ~(O_APPEND | O_NONBLOCK)) | ((ULONG)A[2] & (O_APPEND | O_NONBLOCK));
        else if (cmd == 5 || cmd == 36) {                   /* F_GETLK: no locks held */
            if (P64UserRange(A[2], 2, TRUE)) *(PSHORT)A[2] = 2;   /* F_UNLCK */
        } else if (cmd == 1031 || cmd == 1032) r = PIPE_SIZE;   /* F_SETPIPE_SZ, F_GETPIPE_SZ */
        P64FileRelease(f);
        return r;                                           /* F_SETLK and friends: always granted; seals: none */
    }
    case 73: return 0;                                      /* flock */
    case 16: {                                              /* ioctl */
        PP64_FILE f = P64FdGet((LONG)A[0]);
        if (!f) return -L_EBADF;
        LONG r = -L_ENOTTY;
        if (A[1] == 0x5421 && P64UserRange(A[2], 4, FALSE)) {                 /* FIONBIO */
            if (*(PLONG)A[2]) f->Flags |= O_NONBLOCK; else f->Flags &= ~O_NONBLOCK;
            r = 0;
        } else if (A[1] == 0x541B && P64UserRange(A[2], 4, TRUE)) {           /* FIONREAD */
            LONG n = 0;
            if (f->Type == P64F_PIPE) n = (LONG)f->Pipe->Count;
            else if (f->Type == P64F_SOCKET) n = P64SockPending(f->Sock);
            else if (f->Type == P64F_INET) n = P64InetPending(f->Inet);
            *(PLONG)A[2] = n;
            r = 0;
        } else if (A[1] == 0x5451 || A[1] == 0x5450) {                        /* FIOCLEX, FIONCLEX */
            P->Cloexec[A[0]] = A[1] == 0x5451;
            r = 0;
        }
        P64FileRelease(f);
        return r;
    }
    case 74: case 75: case 162: case 277: case 285: case 221: return 0;   /* fsync, fdatasync, sync, sync_file_range, fallocate, fadvise64 */
    case 77: case 76: {                                     /* ftruncate, truncate */
        LONG fd = Nr == 77 ? (LONG)A[0] : Open(P, AT_FDCWD, (PCSTR)A[0], 1);
        if (fd < 0) return fd;
        PP64_FILE f = P64FdGet(fd);
        LONG r = -L_EINVAL;
        if (f && f->Type == P64F_FILE) {
            FILE_END_OF_FILE_INFORMATION e;
            e.EndOfFile.QuadPart = (LONGLONG)A[1];
            NTSTATUS st = ZwSetInformationFile(f->Handle, &e, sizeof(e), FileEndOfFileInformation);
            r = NT_SUCCESS(st) ? 0 : P64Errno(st);
        } else if (f && f->Type == P64F_SHM) r = P64ShmResize(f->Shm, A[1]);
        if (f) P64FileRelease(f);
        if (Nr == 76) P64Close(fd);
        return r;
    }
    case 90: case 91: case 92: case 93: case 94: case 268: case 260: return 0;   /* chmod, chown... */
    case 95: { ULONG old = P->Umask; P->Umask = (ULONG)A[0] & 0777; return old; }
    case 132: case 235: case 280: case 261: return 0;       /* utime, utimes, utimensat, futimesat */
    case 137: case 138: {                                   /* statfs, fstatfs */
        ULONGLONG s = A[1];
        if (!P64UserRange(s, 120, TRUE)) return -L_EFAULT;
        memset((PVOID)s, 0, 120);
        ((PULONGLONG)s)[0] = 0x4d44;
        ((PULONGLONG)s)[1] = 4096;
        ((PULONGLONG)s)[2] = 262144; ((PULONGLONG)s)[3] = 131072; ((PULONGLONG)s)[4] = 131072;
        ((PULONGLONG)s)[8] = 255;
        return 0;
    }
    case 22: return Pipe((PLONG)A[0], 0);
    case 293: return Pipe((PLONG)A[0], (ULONG)A[1]);
    case 319: return MemfdCreate((ULONG)A[1]);
    case 284: return EventFd((ULONG)A[0], 0);
    case 290: return EventFd((ULONG)A[0], (ULONG)A[1]);
    case 7: return Poll(A[0], (ULONG)A[1], (LONG)A[2] < 0 ? -1 : (LONGLONG)(LONG)A[2] * 1000000);
    case 271: {                                             /* ppoll */
        LONGLONG ns = -1;
        if (A[2]) { if (!P64UserRange(A[2], 16, FALSE)) return -L_EFAULT; ns = ((PLONGLONG)A[2])[0] * 1000000000LL + ((PLONGLONG)A[2])[1]; }
        PP64_THREAD t = P64CurrentThread();
        ULONGLONG old = t->SigMask;
        if (A[3] && P64UserRange(A[3], 8, FALSE)) { t->SavedMask = old; t->RestoreMask = TRUE; t->SigMask = *(PULONGLONG)A[3] & ~(P64_SIG(9) | P64_SIG(19)); }
        LONG r = Poll(A[0], (ULONG)A[1], ns);
        if (r != -L_EINTR && A[3]) { t->SigMask = old; t->RestoreMask = FALSE; }
        return r;
    }
    case 23: case 270: {                                    /* select, pselect6 */
        LONGLONG ns = -1;
        if (A[4]) {
            if (!P64UserRange(A[4], 16, FALSE)) return -L_EFAULT;
            ns = ((PLONGLONG)A[4])[0] * 1000000000LL + ((PLONGLONG)A[4])[1] * (Nr == 23 ? 1000 : 1);
        }
        return Select((ULONG)A[0], (PULONGLONG)A[1], (PULONGLONG)A[2], (PULONGLONG)A[3], ns);
    }
    case 86: case 265: return -L_EPERM;                     /* link, linkat */
    case 133: case 259: return -L_EPERM;                    /* mknod */
    case 191: case 192: case 193: case 194: case 195: case 196: return -L_ENODATA;    /* getxattr, listxattr... */
    case 188: case 189: case 190: case 197: case 198: case 199: return -L_EOPNOTSUPP; /* setxattr, removexattr... */
    case 253: case 254: case 255: case 294: return -L_ENOSYS;                        /* inotify */
    }
    *Handled = FALSE;
    return 0;
}
#endif
