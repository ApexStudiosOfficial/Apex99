/*
 * px.h - the POSIX subsystem (kernel/px), ApexOS's counterpart of NT's POSIX/Interix
 * subsystem (and of WSL's "pico processes").
 *
 * Programs ported from Linux are built against musl, a complete C library, for
 * i386 Linux. Their system calls don't go to Linux: musl calls through the vDSO
 * pointer ApexOS gives it (AT_SYSINFO), and the Px dispatcher turns each call into
 * ApexOS work: files through the I/O manager, memory from Mm, threads, futexes,
 * clocks and sockets. A POSIX process is a set of kernel threads sharing a file
 * table, a working directory and their memory mappings; there is no user mode yet,
 * so it runs in kernel mode like every other program.
 */
#pragma once

/* the program's C runtime start: called on the process's main thread with the
   Linux initial stack block (argc, argv..., NULL, envp..., NULL, auxv...) */
typedef VOID (*PX_CRT_START)(PLONG Block);

/* called by the loader for a POSIX program (an ELF image) on the desktop thread:
   creates the process and its main thread, then returns. Phdr/Phnum: the image's
   program headers, for musl to find its thread-local storage template. */
NTSTATUS PxStartProgram(PAPEX_PROGRAM_ARGS Args, PX_CRT_START CrtStart, PVOID Phdr, ULONG Phnum);

/* musl's __clone: a new thread of the calling process. Returns its id, or -errno. */
LONG     PxCloneThread(PVOID Func, PVOID Stack, PVOID Arg, PLONG ParentTid, PVOID Tls, PLONG ChildTid, ULONG Flags);

/* a program's own way to call the dispatcher (what AT_SYSINFO points to) */
VOID     PxSystemCallEntry(VOID);

/* is the calling thread part of a POSIX process? Its process id, or 0 */
ULONG    PxCurrentProcessId(VOID);

/* kernel-side: something to undo when a POSIX process ends (its windows, its sound) */
typedef VOID (*PX_EXIT_CALLBACK)(PVOID Context, ULONG Pid);
VOID     PxRegisterExitCallback(PX_EXIT_CALLBACK Callback, PVOID Context);
BOOLEAN  PxIsProcessRunning(ULONG Pid);
VOID     PxTerminateProcess(ULONG Pid, LONG ExitCode);       /* asks it to end, as if exit() was called */

/* for Task Manager */
typedef struct _PX_PROCESS_INFO {
    ULONG Pid;
    CHAR Name[32];
    ULONG Threads;
    ULONG MemoryKB;
} PX_PROCESS_INFO;
ULONG    PxEnumerateProcesses(PX_PROCESS_INFO *Out, ULONG Max);
