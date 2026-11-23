/*
 * px64.h - px64: 64-bit Linux programs on ApexOS x86-64 (Milestone 39), for Wine.
 *
 * Programs are ELF x86-64 binaries built against musl (build64/px64/sysroot) without the red
 * zone, since ApexOS runs everything in ring 0 (an interrupt pushes its frame right below the
 * stack pointer). Each process has its own address space (MM_SPACE: the low 2 GB and 4 GB -
 * 128 TB); memory is mapped lazily, a page at a time, when it's first touched. System calls are
 * the Linux x86-64 ones, entered with the `syscall` instruction (IA32_LSTAR: Px64SyscallEntry).
 *
 *   px64.c      processes, threads, ELF loading, the program's start
 *   px64mem.c   the address space: mappings (VMAs), page faults, brk
 *   px64file.c  file descriptors: files, folders, the console, pipes, /dev, POSIX paths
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
    L_ENAMETOOLONG = 36, L_ENOSYS = 38, L_ENOTEMPTY = 39, L_ELOOP = 40, L_ENOTSOCK = 88, L_EOPNOTSUPP = 95,
    L_ETIMEDOUT = 110,
};

/* the registers at a system call (and what it returns to): the tail is an iretq frame */
typedef struct _P64_REGS {
    ULONGLONG R15, R14, R13, R12, R11, R10, R9, R8, Rbp, Rdi, Rsi, Rdx, Rcx, Rbx, Rax;
    ULONGLONG Rip, Cs, Rflags, Rsp, Ss;
} P64_REGS, *PP64_REGS;

/* ---------------------------------------------------------------- files */
#define P64_MAX_FD 1024
enum { P64F_CONSOLE = 1, P64F_FILE, P64F_DIR, P64F_NULL, P64F_ZERO, P64F_RANDOM, P64F_PIPE };

typedef struct _P64_PIPE {
    LONG Refs;
    KEVENT Changed;                 /* data arrived, room appeared, or an end closed */
    FAST_MUTEX Lock;
    PUCHAR Buf;
    ULONG Size, Head, Count;
    LONG Readers, Writers;
} P64_PIPE;

typedef struct _P64_FILE {
    LONG Refs;
    UCHAR Type;
    ULONG Flags;                    /* O_ flags (O_APPEND, O_NONBLOCK, O_RDWR...) */
    HANDLE Handle;
    LONGLONG Pos;
    WCHAR Path[260];                /* the DOS path */
    CHAR Unix[260];                 /* the POSIX path it was opened by */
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

/* ---------------------------------------------------------------- processes and threads */
typedef struct _P64_SIGACTION { ULONGLONG Handler, Flags, Restorer, Mask; } P64_SIGACTION;

typedef struct _P64_PROCESS {
    LIST_ENTRY Link;
    ULONG Pid, ParentPid;
    CHAR Name[32];
    FAST_MUTEX Lock;                /* the file table */
    FAST_MUTEX VmLock;              /* the mappings */
    PMM_SPACE Space;
    PP64_FILE Fd[P64_MAX_FD];
    UCHAR Cloexec[P64_MAX_FD];
    CHAR Cwd[260];                  /* POSIX form: /c/ApexOS/... */
    CHAR Exe[260];                  /* /proc/self/exe */
    P64_VMA *Vma;                   /* sorted by address */
    ULONG VmaCount, VmaCap;
    ULONGLONG BrkStart, Brk;
    ULONGLONG MmapTop;              /* where top-down mappings are looked for */
    ULONG Pages;                    /* pages in use */
    LIST_ENTRY Threads;
    ULONG ThreadCount;
    BOOLEAN Exiting;
    LONG ExitCode;
    KEVENT Ended;
    P64_SIGACTION Sig[65];
    ULONG Umask;
} P64_PROCESS, *PP64_PROCESS;

typedef struct _P64_THREAD {
    LIST_ENTRY Link;
    PP64_PROCESS Process;
    PKTHREAD Thread;
    LONG Tid;
    PLONG ClearTid;                 /* CLONE_CHILD_CLEARTID / set_tid_address */
    P64_REGS Start;                 /* the registers it starts with */
    ULONGLONG SigMask;
    ULONGLONG AltStack, AltSize;
    ULONGLONG Pending;              /* signals waiting */
    BOOLEAN Exited;
    ULONGLONG KernelStack;          /* kernel/px64's entry stub returns here when the thread ends */
} P64_THREAD, *PP64_THREAD;

PP64_THREAD  P64CurrentThread(VOID);
PP64_PROCESS P64CurrentProcess(VOID);
LONG         P64Errno(NTSTATUS St);
ULONGLONG    P64NowNs(BOOLEAN Monotonic);
VOID         P64ExitThread(LONG Code, BOOLEAN Group) DECLSPEC_NORETURN;

/* px64mem.c */
VOID      P64MemInit(PP64_PROCESS P);
VOID      P64MemFree(PP64_PROCESS P);
LONGLONG  P64Mmap(ULONGLONG Addr, ULONGLONG Len, ULONG Prot, ULONG Flags, LONG Fd, ULONGLONG Off);
LONG      P64Munmap(ULONGLONG Addr, ULONGLONG Len);
LONG      P64Mprotect(ULONGLONG Addr, ULONGLONG Len, ULONG Prot);
LONGLONG  P64Mremap(ULONGLONG Old, ULONGLONG OldLen, ULONGLONG NewLen, ULONG Flags, ULONGLONG NewAddr);
LONGLONG  P64Brk(ULONGLONG Addr);
LONG      P64Madvise(ULONGLONG Addr, ULONGLONG Len, LONG Advice);
BOOLEAN   P64PageFault(ULONGLONG Address, BOOLEAN Write);
BOOLEAN   P64UserRange(ULONGLONG Addr, ULONGLONG Len, BOOLEAN Write);    /* mapped and accessible (faulting pages in) */
LONGLONG  P64MapAt(PP64_PROCESS P, ULONGLONG Addr, ULONGLONG Len, ULONG Prot, ULONG Flags, PP64_FILE File, ULONGLONG Off);

/* px64file.c */
VOID      P64FileInit(PP64_PROCESS P);
VOID      P64FileFreeAll(PP64_PROCESS P);
PP64_FILE P64FdGet(LONG Fd);                     /* referenced; P64FileRelease when done */
VOID      P64FileRelease(PP64_FILE F);
LONG      P64FdAlloc(PP64_FILE F, LONG Min, BOOLEAN Cloexec);
LONG      P64Close(LONG Fd);
LONG      P64ReadFile(PP64_FILE F, PVOID Buf, ULONGLONG Len, LONGLONG Off, BOOLEAN UsePos);
BOOLEAN   P64UnixToDos(PCSTR Unix, PWCHAR Dos, ULONG Chars);
LONGLONG  P64FileSyscall(ULONG Nr, ULONGLONG *A, PBOOLEAN Handled);
NTSTATUS  P64OpenForExec(PCSTR Unix, PP64_FILE *Out);

/* px64sys.c */
VOID      P64SystemCall(PP64_REGS R);

#endif
