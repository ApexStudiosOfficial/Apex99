/*
 * px64.h - px64: 64-bit Linux programs on ApexOS x86-64 (Milestone 39), for Wine.
 *
 * Programs are ELF x86-64 binaries built against musl (build64/px64/sysroot, tools/px64cc.sh).
 * They're the one thing in ApexOS that runs in ring 3. Each process has its own address space
 * (MM_SPACE: the low 2 GB and 4 GB - 128 TB); memory is mapped lazily, a page at a time, when
 * it's first touched. System calls are the Linux x86-64 ones, entered with `syscall`
 * (IA32_LSTAR: Px64SyscallEntry).
 *
 *   px64.c      processes, threads, ELF loading, clone/execve/wait4
 *   px64mem.c   the address space: mappings (VMAs), page faults, brk, shared memory objects
 *   px64file.c  file descriptors: files, folders, the console, pipes, /dev, POSIX paths, symlinks
 *   px64net.c   Unix domain sockets (with SCM_RIGHTS) and epoll
 *   px64inet.c  TCP and UDP over IPv4 (the kernel's network stack)
 *   px64sig.c   wait queues, signals (delivery, sigreturn, kill)
 *   px64win.c   windows on the desktop (apexwin/hostwin.c), for Wine's display driver
 *   px64sys.c   the system call table
 */
#pragma once
#include "../inc/apex.h"
#include "../ke/ki.h"

#ifdef __x86_64__
#define InterlockedIncrement(p) __sync_add_and_fetch((p), 1)
#define InterlockedDecrement(p) __sync_sub_and_fetch((p), 1)
#ifndef STATUS_SHARING_VIOLATION
#define STATUS_SHARING_VIOLATION ((NTSTATUS)0xC0000043)
#endif

/* Linux errno values (negated on return) */
enum {
    L_EPERM = 1, L_ENOENT = 2, L_ESRCH = 3, L_EINTR = 4, L_EIO = 5, L_ENXIO = 6, L_E2BIG = 7, L_ENOEXEC = 8, L_EBADF = 9,
    L_ECHILD = 10, L_EAGAIN = 11, L_ENOMEM = 12, L_EACCES = 13, L_EFAULT = 14, L_EBUSY = 16, L_EEXIST = 17,
    L_EXDEV = 18, L_ENODEV = 19, L_ENOTDIR = 20, L_EISDIR = 21, L_EINVAL = 22, L_ENFILE = 23, L_EMFILE = 24,
    L_ENOTTY = 25, L_EFBIG = 27, L_ENOSPC = 28, L_ESPIPE = 29, L_EROFS = 30, L_EPIPE = 32, L_ERANGE = 34,
    L_ENAMETOOLONG = 36, L_ENOSYS = 38, L_ENOTEMPTY = 39, L_ELOOP = 40, L_ENODATA = 61, L_ENOTSOCK = 88,
    L_EDESTADDRREQ = 89, L_EMSGSIZE = 90, L_EPROTOTYPE = 91, L_ENOPROTOOPT = 92, L_EPROTONOSUPPORT = 93,
    L_EOPNOTSUPP = 95, L_EAFNOSUPPORT = 97, L_EADDRINUSE = 98, L_EADDRNOTAVAIL = 99, L_ECONNRESET = 104,
    L_EISCONN = 106, L_ENOTCONN = 107, L_ETIMEDOUT = 110, L_ECONNREFUSED = 111, L_EALREADY = 114,
    L_EINPROGRESS = 115, L_ENETUNREACH = 101, L_ECONNABORTED = 103, L_EHOSTUNREACH = 113,
};

/* the registers at a system call (and what it returns to): the tail is an iretq frame */
typedef struct _P64_REGS {
    ULONGLONG R15, R14, R13, R12, R11, R10, R9, R8, Rbp, Rdi, Rsi, Rdx, Rcx, Rbx, Rax;
    ULONGLONG Rip, Cs, Rflags, Rsp, Ss;
} P64_REGS, *PP64_REGS;

typedef struct _P64_THREAD P64_THREAD, *PP64_THREAD;
typedef struct _P64_PROCESS P64_PROCESS, *PP64_PROCESS;

/* ---------------------------------------------------------------- waiting (px64sig.c)
   A thread that blocks puts a P64_WAITENT on the queue of everything it waits for, then sleeps on
   its own Wake event; whoever changes one of those things wakes the queue. Signals wake it too. */
typedef struct _P64_WQ { LIST_ENTRY Head; } P64_WQ;
typedef struct _P64_WAITENT { LIST_ENTRY Link; PP64_THREAD Thread; } P64_WAITENT;
VOID      P64WqInit(P64_WQ *Q);
VOID      P64WqAdd(P64_WQ *Q, P64_WAITENT *E);
VOID      P64WqDel(P64_WAITENT *E);
VOID      P64WqWake(P64_WQ *Q);
LONG      P64Block(ULONGLONG Deadline, BOOLEAN Interruptible);   /* 0: woken (maybe for nothing), -ETIMEDOUT, -EINTR */
ULONGLONG P64Deadline(LONGLONG TimeoutNs);                        /* < 0: none (0) */

/* ---------------------------------------------------------------- files */
#define P64_MAX_FD 1024
enum { P64F_CONSOLE = 1, P64F_FILE, P64F_DIR, P64F_NULL, P64F_ZERO, P64F_RANDOM, P64F_PIPE, P64F_SOCKET,
       P64F_EPOLL, P64F_SHM, P64F_EVENT, P64F_INET };

typedef struct _P64_PIPE {
    LONG Refs;
    P64_WQ Wq;                      /* data arrived, room appeared, or an end closed */
    FAST_MUTEX Lock;
    PUCHAR Buf;
    ULONG Size, Head, Count;
    LONG Readers, Writers;
} P64_PIPE;

/* a memory object: memfd_create's, mapped MAP_SHARED by several processes (wineserver's) */
typedef struct _P64_SHM {
    LONG Refs;
    FAST_MUTEX Lock;
    ULONGLONG Size;
    PVOID *Pages;                   /* kernel addresses of the pages, NULL until touched */
    ULONG PageCap;
} P64_SHM;

typedef struct _P64_SOCK P64_SOCK;
typedef struct _P64_INET P64_INET;
typedef struct _P64_EPOLL P64_EPOLL;

typedef struct _P64_FILE {
    LONG Refs;
    UCHAR Type;
    ULONG Flags;                    /* O_ flags (O_APPEND, O_NONBLOCK, O_RDWR...) */
    HANDLE Handle;
    LONGLONG Pos;
    WCHAR Path[260];                /* the DOS path */
    CHAR Unix[260];                 /* the POSIX path it was opened by */
    ULONGLONG Ino;
    /* P64F_DIR */
    PUCHAR Dir;                     /* a buffer of linux_dirent64 records, read when first needed */
    ULONG DirSize, DirPos;
    BOOLEAN DirLoaded;
    /* P64F_CONSOLE: a line being collected for the debug output */
    CHAR Line[200];
    ULONG LineLen;
    /* P64F_PIPE */
    P64_PIPE *Pipe;
    BOOLEAN PipeWrite;
    P64_SOCK *Sock;                 /* P64F_SOCKET */
    P64_INET *Inet;                 /* P64F_INET */
    P64_EPOLL *Ep;                  /* P64F_EPOLL */
    P64_SHM *Shm;                   /* P64F_SHM */
    ULONGLONG Count;                /* P64F_EVENT */
    P64_WQ *EvWq;                   /* P64F_EVENT */
} P64_FILE, *PP64_FILE;

/* ---------------------------------------------------------------- memory */
#define P64_PROT_READ   1
#define P64_PROT_WRITE  2
#define P64_PROT_EXEC   4
typedef struct _P64_VMA {
    ULONGLONG Start, End;           /* page aligned, End exclusive */
    ULONG Prot;
    ULONG Flags;                    /* MAP_SHARED, MAP_PRIVATE, MAP_ANONYMOUS... */
    PP64_FILE File;                 /* a file mapping: its pages are read in when touched */
    ULONGLONG Offset;               /* the file offset of Start */
} P64_VMA;

/* an address space and its mappings: a process's own, or shared with a vfork child until it execs */
typedef struct _P64_MM {
    LONG Refs;
    FAST_MUTEX Lock;
    PMM_SPACE Space;
    P64_VMA *Vma;                   /* sorted by address */
    ULONG VmaCount, VmaCap;
    ULONGLONG BrkStart, Brk;
    ULONGLONG MmapTop;              /* where top-down mappings are looked for */
    ULONG Pages;                    /* pages in use */
} P64_MM, *PP64_MM;

/* ---------------------------------------------------------------- processes and threads */
typedef struct _P64_SIGACTION { ULONGLONG Handler, Flags, Restorer, Mask; } P64_SIGACTION;
typedef struct _P64_SIGINFO {                                       /* siginfo_t, 128 bytes */
    LONG Signo, Errno, Code, Pad;
    union { ULONGLONG F[14]; ULONGLONG Addr; struct { ULONG Pid, Uid; LONG Status; } K; };
} P64_SIGINFO;
#define P64_SIG(n) (1ull << ((n) - 1))

struct _P64_PROCESS {
    LIST_ENTRY Link;
    ULONG Pid, ParentPid, Pgid, Sid;
    CHAR Name[32];
    FAST_MUTEX Lock;                /* the file table */
    PP64_MM Mm;
    PP64_FILE Fd[P64_MAX_FD];
    UCHAR Cloexec[P64_MAX_FD];
    CHAR Cwd[260];                  /* POSIX form: /c/ApexOS/... */
    CHAR Exe[260];                  /* /proc/self/exe */
    LIST_ENTRY Threads;
    ULONG ThreadCount;
    BOOLEAN Exiting;
    LONG ExitCode;                  /* the wait status: code << 8, or the signal */
    P64_SIGACTION Sig[65];
    ULONGLONG Pending;              /* signals sent to the process that no thread could take yet */
    ULONG Umask;
    P64_WQ ChildWq;                 /* a child ended (wait4) */
    PP64_THREAD VforkParent;        /* CLONE_VFORK: the thread waiting until this one execs or ends */
    BOOLEAN VforkDone;
};

struct _P64_THREAD {
    LIST_ENTRY Link;
    PP64_PROCESS Process;
    PKTHREAD Thread;
    LONG Tid;
    PLONG ClearTid;                 /* CLONE_CHILD_CLEARTID / set_tid_address */
    P64_REGS Start;                 /* the registers it starts with */
    ULONGLONG FsBase, GsBase;       /* ... and its FS and GS bases */
    KEVENT Wake;                    /* P64Block sleeps on this */
    ULONGLONG SigMask;
    ULONGLONG AltStack, AltSize;
    ULONGLONG Pending;              /* signals waiting */
    P64_SIGINFO Info[65];
    BOOLEAN Interrupted;            /* the last P64Block ended for a signal (SA_RESTART decides) */
    BOOLEAN RestoreMask;            /* rt_sigsuspend: SavedMask comes back after the handler */
    ULONGLONG SavedMask;
    BOOLEAN Exited;
    ULONGLONG KernelStack;          /* the top of its kernel stack */
};

PP64_THREAD  P64CurrentThread(VOID);
PP64_PROCESS P64CurrentProcess(VOID);
LONG         P64Errno(NTSTATUS St);
ULONGLONG    P64NowNs(BOOLEAN Monotonic);
VOID         P64ExitThread(LONG Status, BOOLEAN Group) DECLSPEC_NORETURN;   /* Status: a wait status */
PP64_PROCESS P64FindProcess(ULONG Pid);              /* under P64ListLock */
PP64_THREAD  P64FindThread(LONG Tid);                /* under P64ListLock */
VOID         P64LockList(VOID);
VOID         P64UnlockList(VOID);
VOID         P64Detach(PP64_PROCESS P);              /* daemonize: the parent's wait4 sees it end with 0 */
LONGLONG     P64Execve(PP64_REGS R, PCSTR Path, ULONGLONG Argv, ULONGLONG Envp);
LONGLONG     P64Wait4(LONG Pid, PLONG Status, ULONG Options);

/* px64mem.c */
PP64_MM   P64MmCreate(VOID);
VOID      P64MmRelease(PP64_MM M);
PP64_MM   P64CurrentMm(VOID);
LONGLONG  P64Mmap(ULONGLONG Addr, ULONGLONG Len, ULONG Prot, ULONG Flags, LONG Fd, ULONGLONG Off);
LONG      P64Munmap(ULONGLONG Addr, ULONGLONG Len);
LONG      P64Mprotect(ULONGLONG Addr, ULONGLONG Len, ULONG Prot);
LONGLONG  P64Mremap(ULONGLONG Old, ULONGLONG OldLen, ULONGLONG NewLen, ULONG Flags, ULONGLONG NewAddr);
LONGLONG  P64Brk(ULONGLONG Addr);
LONG      P64Madvise(ULONGLONG Addr, ULONGLONG Len, LONG Advice);
BOOLEAN   P64PageFault(ULONGLONG Address, BOOLEAN Write);
BOOLEAN   P64UserRange(ULONGLONG Addr, ULONGLONG Len, BOOLEAN Write);    /* mapped and accessible (faulting pages in) */
LONGLONG  P64MapAt(PP64_MM M, ULONGLONG Addr, ULONGLONG Len, ULONG Prot, ULONG Flags, PP64_FILE File, ULONGLONG Off);
P64_SHM  *P64ShmCreate(VOID);
VOID      P64ShmRelease(P64_SHM *S);
PVOID     P64ShmPage(P64_SHM *S, ULONGLONG Index, BOOLEAN Create);
LONG      P64ShmRw(P64_SHM *S, PVOID Buf, ULONGLONG Len, ULONGLONG Off, BOOLEAN Write);
LONG      P64ShmResize(P64_SHM *S, ULONGLONG Size);

/* px64file.c */
VOID      P64FileInit(PP64_PROCESS P);
VOID      P64FileFreeAll(PP64_PROCESS P);
VOID      P64FileCopyTable(PP64_PROCESS From, PP64_PROCESS To);
VOID      P64FileCloseOnExec(PP64_PROCESS P);
PP64_FILE P64NewFile(UCHAR Type);
PP64_FILE P64FdGet(LONG Fd);                     /* referenced; P64FileRelease when done */
VOID      P64FileRelease(PP64_FILE F);
LONG      P64FdAlloc(PP64_FILE F, LONG Min, BOOLEAN Cloexec);
LONG      P64Close(LONG Fd);
LONG      P64ReadFile(PP64_FILE F, PVOID Buf, ULONGLONG Len, LONGLONG Off, BOOLEAN UsePos);
LONGLONG  P64FileSyscall(ULONG Nr, ULONGLONG *A, PBOOLEAN Handled);
NTSTATUS  P64OpenForExec(PCSTR Unix, PP64_FILE *Out);
LONG      P64Normalize(PP64_PROCESS P, LONG DirFd, PCSTR Path, PCHAR Out, ULONG Size);
ULONG     P64PollFile(PP64_FILE F, ULONG Events);  /* POLLIN... ready now */
P64_WQ   *P64FileWq(PP64_FILE F);                 /* what wakes when it changes (NULL: always ready) */

/* px64net.c */
LONGLONG  P64NetSyscall(ULONG Nr, ULONGLONG *A, PBOOLEAN Handled);
ULONG     P64SockPoll(P64_SOCK *S, ULONG Events);
P64_WQ   *P64SockWq(P64_SOCK *S);
VOID      P64SockRelease(P64_SOCK *S);
BOOLEAN   P64SocketAt(PCSTR Unix);               /* a socket is bound at that path (stat sees S_IFSOCK) */
ULONG     P64EpollPoll(P64_EPOLL *E, ULONG Events);
P64_WQ   *P64EpollWq(P64_EPOLL *E);
VOID      P64EpollRelease(P64_EPOLL *E);
VOID      P64EpollForget(PP64_FILE F);           /* F is going: it leaves every epoll set */

/* px64inet.c */
LONG      P64InetSocket(ULONG Type, ULONG Proto);
LONGLONG  P64InetSyscall(PP64_FILE F, ULONG Nr, ULONGLONG *A);   /* a socket call on an AF_INET socket */
ULONG     P64InetPoll(P64_INET *S, ULONG Events);
P64_WQ   *P64InetWq(P64_INET *S);
LONG      P64InetRw(PP64_FILE F, PVOID Buf, ULONG Len, BOOLEAN Write);
LONG      P64InetPending(P64_INET *S);
VOID      P64InetRelease(P64_INET *S);
ULONG     P64EtcText(CHAR Kind, PCHAR Out, ULONG Size);   /* /etc/resolv.conf ('v'), /etc/hosts ('h') */

/* px64sig.c */
LONG      P64SendSignal(PP64_PROCESS P, PP64_THREAD T, LONG Sig, P64_SIGINFO *Info);   /* T NULL: any thread of P */
LONG      P64Kill(LONG Pid, LONG Sig);
LONG      P64Tgkill(LONG Tgid, LONG Tid, LONG Sig);
VOID      P64DeliverSignals(PP64_REGS R, LONGLONG *Ret, ULONG Nr);   /* on the way back to the program */
LONGLONG  P64SigReturn(PP64_REGS R);
BOOLEAN   P64FaultSignal(PP64_REGS R, ULONG Vector, ULONGLONG ErrorCode, ULONGLONG Address);
BOOLEAN   P64SignalPending(PP64_THREAD T);
VOID      P64WakeThread(PP64_THREAD T);
LONGLONG  P64SigSyscall(ULONG Nr, ULONGLONG *A, PBOOLEAN Handled);

/* px64win.c */
LONGLONG  P64WinSyscall(ULONG Nr, ULONGLONG *A, PBOOLEAN Handled);
VOID      P64WinProcessEnded(ULONG Pid);

/* px64sys.c */
VOID      P64SystemCall(PP64_REGS R);

#endif
