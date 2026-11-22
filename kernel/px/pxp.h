/*
 * pxp.h - the POSIX subsystem's private definitions (kernel/px)
 */
#pragma once
#include "../inc/apex.h"
#include "../ke/ki.h"

/* Linux errno values (what musl expects back, negated) */
enum {
    PX_EPERM = 1, PX_ENOENT = 2, PX_ESRCH = 3, PX_EINTR = 4, PX_EIO = 5, PX_ENXIO = 6, PX_E2BIG = 7, PX_EBADF = 9,
    PX_ECHILD = 10, PX_EAGAIN = 11, PX_ENOMEM = 12, PX_EACCES = 13, PX_EFAULT = 14, PX_EBUSY = 16, PX_EEXIST = 17,
    PX_EXDEV = 18, PX_ENODEV = 19, PX_ENOTDIR = 20, PX_EISDIR = 21, PX_EINVAL = 22, PX_ENFILE = 23, PX_EMFILE = 24,
    PX_ENOTTY = 25, PX_EFBIG = 27, PX_ENOSPC = 28, PX_ESPIPE = 29, PX_EROFS = 30, PX_EPIPE = 32, PX_ERANGE = 34,
    PX_ENAMETOOLONG = 36, PX_ENOSYS = 38, PX_ENOTEMPTY = 39, PX_ELOOP = 40, PX_ETIMEDOUT = 110,
    PX_ENOTSOCK = 88, PX_EDESTADDRREQ = 89, PX_EPROTOTYPE = 91, PX_ENOPROTOOPT = 92, PX_EPROTONOSUPPORT = 93,
    PX_EOPNOTSUPP = 95, PX_EAFNOSUPPORT = 97, PX_EADDRINUSE = 98, PX_EADDRNOTAVAIL = 99, PX_ENETDOWN = 100,
    PX_ENETUNREACH = 101, PX_ECONNABORTED = 103, PX_ECONNRESET = 104, PX_EISCONN = 106, PX_ENOTCONN = 107,
    PX_ECONNREFUSED = 111, PX_EHOSTUNREACH = 113, PX_EALREADY = 114, PX_EINPROGRESS = 115,
};

#define PX_MAX_FD 256

enum { FD_NONE, FD_CONSOLE, FD_FILE, FD_DIR, FD_NULL, FD_ZERO, FD_RANDOM, FD_SOCKET, FD_PIPE };

typedef struct _PX_DIRENT { ULONG NameOffset; UCHAR Type; } PX_DIRENT;

typedef struct _PX_FILE {
    LONG Refs;
    UCHAR Type;
    ULONG Flags;                    /* O_ flags given to open (O_APPEND, O_NONBLOCK...) */
    HANDLE Handle;
    LONGLONG Pos;
    BOOLEAN Readable, Writable;
    WCHAR Path[260];                /* the DOS path it was opened by */
    /* FD_DIR: the listing, read when it is first needed */
    PX_DIRENT *Dir;
    PCHAR DirNames;
    ULONG DirCount, DirIndex;
    BOOLEAN DirLoaded;
    /* FD_CONSOLE: a line being collected for the debug output */
    CHAR Line[160];
    ULONG LineLen;
    /* FD_SOCKET / FD_PIPE */
    PVOID Object;
} PX_FILE;

typedef struct _PX_REGION { PUCHAR Base; ULONG Pages; } PX_REGION;

typedef struct _PX_PROCESS {
    LIST_ENTRY Link;
    ULONG Pid;
    CHAR Name[32];
    FAST_MUTEX Lock;                /* the file table and the mappings */
    PX_FILE *Fd[PX_MAX_FD];
    UCHAR FdCloexec[PX_MAX_FD];
    CHAR Cwd[260];                  /* POSIX form: /c/Program Files/... */
    PX_REGION *Regions;
    ULONG RegionCount, RegionCap;
    ULONG MappedPages;
    LIST_ENTRY Threads;
    ULONG ThreadCount;
    BOOLEAN Exiting;
    BOOLEAN Crashed;
    LONG ExitCode;
    PVOID ImageBase;
    WCHAR ImagePath[260];
    PUCHAR MainStack;
    ULONG MainStackPages;
    PKTHREAD Dead[64];              /* threads that ended, for the reaper to wait on */
    ULONG DeadCount;
} PX_PROCESS, *PPX_PROCESS;

typedef struct _PX_THREAD {
    LIST_ENTRY Link;
    PPX_PROCESS Process;
    PKTHREAD Thread;
    LONG Tid;
    PLONG ClearTid;                 /* CLONE_CHILD_CLEARTID / set_tid_address */
    /* how the thread starts */
    PVOID Func, Arg, Stack;
    ULONG TlsBase;
    BOOLEAN Main;
    ULONG CrashCode, CrashAddress, CrashEip;   /* why it crashed (PxProgramFault) */
} PX_THREAD, *PPX_THREAD;

typedef struct _PX_FRAME { LONG Eax, Ebx, Ecx, Edx, Esi, Edi, Ebp; } PX_FRAME;

/* a program's address as the kernel keeps it: 64-bit ApexOS sees the upper 2 GB both at
   0x8xxxxxxx and sign-extended at 0xFFFFFFFF8xxxxxxx, so anything stored or compared (mapped
   regions, futexes, tid addresses) is first put in the low form */
#define PXP(x) ((PVOID)(ULONG_PTR)(ULONG)(ULONG_PTR)(x))

/* px.c */
PPX_THREAD PxpCurrentThread(VOID);
LONG       PxpErrno(NTSTATUS St);
VOID       PxpFutexWake(PLONG Addr, LONG Count);
ULONGLONG  PxpNowNs(BOOLEAN Monotonic);

/* pxfile.c */
LONG  PxpTranslatePath(PPX_PROCESS P, LONG DirFd, PCSTR Path, PWCHAR Out, ULONG Chars, PCHAR Special);
LONG  PxpAllocFd(PPX_PROCESS P, PX_FILE *F, LONG Min, BOOLEAN Cloexec);
PX_FILE *PxpGetFile(PPX_PROCESS P, LONG Fd);           /* referenced; PxpRelease when done */
VOID  PxpRelease(PX_FILE *F);
VOID  PxpCloseAll(PPX_PROCESS P);
VOID  PxpInitStdio(PPX_PROCESS P);
LONG  PxpFileSyscall(PPX_PROCESS P, PX_FRAME *f, BOOLEAN *Handled);
VOID  PxpUtf8ToWide(PCSTR In, PWCHAR Out, ULONG Chars);
VOID  PxpWideToUtf8(PCWSTR In, PCHAR Out, ULONG Size);
VOID  PxpDosToPosix(PCWSTR Dos, PCHAR Out, ULONG Size);

/* pxnet.c */
LONG  PxpNetSyscall(PPX_PROCESS P, PX_FRAME *f, BOOLEAN *Handled);
LONG  PxpSocketRead(PX_FILE *F, PVOID Buf, ULONG Len);
LONG  PxpSocketWrite(PX_FILE *F, const VOID *Buf, ULONG Len);
VOID  PxpSocketClose(PX_FILE *F);
ULONG PxpSocketPoll(PX_FILE *F, ULONG Events);          /* POLLIN/POLLOUT bits ready now */

