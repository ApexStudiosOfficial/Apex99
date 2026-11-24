/*
 * px64.c - 64-bit Linux programs: processes, threads, ELF loading, clone/execve/wait4
 * (Milestone 39). See px64.h.
 *
 * New processes come from the shell (P64StartProgram) or from clone(CLONE_VM | CLONE_VFORK),
 * which is how musl's posix_spawn makes them: the child runs in its parent's address space,
 * the parent waiting, until it calls execve (which gives it its own) or ends. A plain fork isn't
 * there (Wine's Unix side is built to spawn instead: ports/wine). A process that ends stays as a
 * zombie until its parent's wait4, and its parent gets SIGCHLD.
 */
#include "px64.h"
#ifdef __x86_64__

extern VOID Px64SyscallEntry(VOID);
extern VOID Px64EnterProgram(PP64_REGS Regs) DECLSPEC_NORETURN;
extern VOID Px64CallOnStack(PVOID Func, ULONG_PTR Arg, ULONG_PTR StackTop) DECLSPEC_NORETURN;
extern BOOLEAN (*KiPx64FaultHandler)(PKTRAP_FRAME Frame, ULONG Code, ULONGLONG Address);
extern VOID (*KiPx64ClockHook)(PKTRAP_FRAME Frame);

#define CLONE_VM        0x100
#define CLONE_VFORK     0x4000
#define CLONE_THREAD    0x10000
#define CLONE_SETTLS    0x80000
#define CLONE_PARENT_SETTID  0x00100000
#define CLONE_CHILD_CLEARTID 0x00200000
#define CLONE_CHILD_SETTID   0x01000000

static LIST_ENTRY P64Processes = { &P64Processes, &P64Processes };
static LIST_ENTRY P64Zombies = { &P64Zombies, &P64Zombies };
static FAST_MUTEX P64ListLock;
static BOOLEAN P64Ready;
static ULONG P64NextPid = 3000;
static LONG P64NextTid = 30000;

typedef struct { LIST_ENTRY Link; ULONG Pid, ParentPid; LONG Status; } P64_ZOMBIE;

PP64_THREAD P64CurrentThread(VOID) { return (PP64_THREAD)KeGetCurrentThread()->Px64Thread; }
PP64_PROCESS P64CurrentProcess(VOID) { PP64_THREAD t = P64CurrentThread(); return t ? t->Process : NULL; }
VOID P64LockList(VOID) { ExAcquireFastMutex(&P64ListLock); }
VOID P64UnlockList(VOID) { ExReleaseFastMutex(&P64ListLock); }

PP64_PROCESS P64FindProcess(ULONG Pid)
{
    for (PLIST_ENTRY e = P64Processes.Flink; e != &P64Processes; e = e->Flink) {
        PP64_PROCESS p = CONTAINING_RECORD(e, P64_PROCESS, Link);
        if (p->Pid == Pid) return p;
    }
    return NULL;
}

PP64_THREAD P64FindThread(LONG Tid)
{
    for (PLIST_ENTRY e = P64Processes.Flink; e != &P64Processes; e = e->Flink) {
        PP64_PROCESS p = CONTAINING_RECORD(e, P64_PROCESS, Link);
        for (PLIST_ENTRY f = p->Threads.Flink; f != &p->Threads; f = f->Flink) {
            PP64_THREAD t = CONTAINING_RECORD(f, P64_THREAD, Link);
            if (t->Tid == Tid) return t;
        }
    }
    return NULL;
}

LONG P64Errno(NTSTATUS St)
{
    switch (St) {
    case STATUS_OBJECT_NAME_NOT_FOUND: case STATUS_OBJECT_PATH_NOT_FOUND: case STATUS_NO_SUCH_FILE: return -L_ENOENT;
    case STATUS_OBJECT_NAME_COLLISION: return -L_EEXIST;
    case STATUS_ACCESS_DENIED: case STATUS_SHARING_VIOLATION: return -L_EACCES;
    case STATUS_FILE_IS_A_DIRECTORY: return -L_EISDIR;
    case STATUS_NOT_A_DIRECTORY: return -L_ENOTDIR;
    case STATUS_DIRECTORY_NOT_EMPTY: return -L_ENOTEMPTY;
    case STATUS_DISK_FULL: return -L_ENOSPC;
    case STATUS_MEDIA_WRITE_PROTECTED: return -L_EROFS;
    case STATUS_INSUFFICIENT_RESOURCES: return -L_ENOMEM;
    case STATUS_OBJECT_NAME_INVALID: return -L_EINVAL;
    }
    return -L_EIO;
}

ULONGLONG P64NowNs(BOOLEAN Monotonic)
{
    if (Monotonic) {
        static ULONGLONG last;
        ULONGLONG ns = KeQueryInterruptTimeNs();
        if (ns <= last) ns = last + 1;                      /* never backwards */
        last = ns;
        return ns;
    }
    LARGE_INTEGER t;
    KeQuerySystemTime(&t);
    return (ULONGLONG)(t.QuadPart - 116444736000000000LL) * 100ull;
}

static VOID SetBases(ULONGLONG Fs, ULONGLONG Gs)
{
    __asm__ volatile("wrmsr" :: "c"(0xC0000100u), "a"((ULONG)Fs), "d"((ULONG)(Fs >> 32)));
    __asm__ volatile("wrmsr" :: "c"(0xC0000101u), "a"((ULONG)Gs), "d"((ULONG)(Gs >> 32)));
}

static ULONGLONG ReadMsr(ULONG Msr)
{
    ULONG lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(Msr));
    return ((ULONGLONG)hi << 32) | lo;
}

static VOID FpuReset(VOID)
{
    USHORT cw = 0x37F;
    ULONG mx = 0x1F80;
    __asm__ volatile("fninit; fldcw %0; ldmxcsr %1" :: "m"(cw), "m"(mx));
}

/* ------------------------------------------------------------ faults and the clock */
static VOID FromTrap(PKTRAP_FRAME Tf, PP64_REGS R)
{
    R->R15 = Tf->R15; R->R14 = Tf->R14; R->R13 = Tf->R13; R->R12 = Tf->R12; R->R11 = Tf->R11; R->R10 = Tf->R10;
    R->R9 = Tf->R9; R->R8 = Tf->R8; R->Rbp = Tf->Rbp; R->Rdi = Tf->Rdi; R->Rsi = Tf->Rsi; R->Rdx = Tf->Rdx;
    R->Rcx = Tf->Rcx; R->Rbx = Tf->Rbx; R->Rax = Tf->Rax; R->Rip = Tf->Rip; R->Cs = Tf->SegCs; R->Rflags = Tf->EFlags;
    R->Rsp = Tf->Rsp; R->Ss = Tf->HardwareSegSs;
}

static VOID ToTrap(PP64_REGS R, PKTRAP_FRAME Tf)
{
    Tf->R15 = R->R15; Tf->R14 = R->R14; Tf->R13 = R->R13; Tf->R12 = R->R12; Tf->R11 = R->R11; Tf->R10 = R->R10;
    Tf->R9 = R->R9; Tf->R8 = R->R8; Tf->Rbp = R->Rbp; Tf->Rdi = R->Rdi; Tf->Rsi = R->Rsi; Tf->Rdx = R->Rdx;
    Tf->Rcx = R->Rcx; Tf->Rbx = R->Rbx; Tf->Rax = R->Rax; Tf->Rip = R->Rip; Tf->SegCs = 0x5B; Tf->EFlags = R->Rflags;
    Tf->Rsp = R->Rsp; Tf->HardwareSegSs = 0x23;
}

/* the interrupted thread goes on in the kernel, at Func(Arg, Arg2) near the top of its kernel
   stack (the interrupt's own frame is left behind) */
static VOID ToKernel(PKTRAP_FRAME Tf, PP64_THREAD t, PVOID Func, ULONGLONG Arg, ULONGLONG Arg2)
{
    Tf->Rip = (ULONG_PTR)Func;
    Tf->Rdi = Arg;
    Tf->Rsi = Arg2;
    Tf->SegCs = 0x08;
    Tf->HardwareSegSs = 0x10;
    Tf->Rsp = ((t->KernelStack - 256) & ~15ull) - 8;
    Tf->EFlags = 0x2;                                       /* interrupts stay off until it's off the frame */
}

/* a clock tick found a signal waiting for a thread running in the program: deliver it here, in
   the thread itself, then go back */
static VOID P64SignalTrampoline(VOID)
{
    _enable();
    PP64_THREAD t = P64CurrentThread();
    P64_REGS r = t->Start;
    if (t->Process->Exiting) P64ExitThread(t->Process->ExitCode, FALSE);
    P64DeliverSignals(&r, NULL, 0);
    t->Start = r;
    Px64EnterProgram(&t->Start);
}

static BOOLEAN P64Fault(PKTRAP_FRAME Tf, ULONG Code, ULONGLONG Address)
{
    UNREFERENCED_PARAMETER(Code);
    PP64_THREAD t = P64CurrentThread();
    if (!t) return FALSE;
    if (Tf->Vector == 14 && P64PageFault(Address, (Tf->ErrorCode & 2) != 0)) return TRUE;
    if ((Tf->SegCs & 3) != 3) return FALSE;                 /* the kernel itself, on a bad pointer: a real stop */
    P64_REGS r;
    FromTrap(Tf, &r);
    if (P64FaultSignal(&r, (ULONG)Tf->Vector, Tf->ErrorCode, Address)) { ToTrap(&r, Tf); return TRUE; }
    LONG sig = Tf->Vector == 0 || Tf->Vector == 16 || Tf->Vector == 19 ? 8 : Tf->Vector == 6 ? 4 : Tf->Vector == 3 || Tf->Vector == 1 ? 5 : 11;
    ToKernel(Tf, t, (PVOID)P64ExitThread, (ULONGLONG)sig, TRUE);
    return TRUE;
}

static VOID P64Clock(PKTRAP_FRAME Tf)
{
    PP64_THREAD t = P64CurrentThread();
    if (!t || t->Exited || (Tf->SegCs & 3) != 3) return;
    if (t->Process->Exiting) { ToKernel(Tf, t, (PVOID)P64ExitThread, (ULONGLONG)(LONGLONG)t->Process->ExitCode, FALSE); return; }
    if (P64SignalPending(t)) {
        FromTrap(Tf, &t->Start);
        ToKernel(Tf, t, (PVOID)P64SignalTrampoline, 0, 0);
    }
}

static VOID P64InitCpu(VOID)
{
    /* syscall: EFER.SCE, STAR (kernel CS 08, SS 10), LSTAR, FMASK (IF, TF, DF, AC off) */
    ULONG lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0xC0000080u));
    __asm__ volatile("wrmsr" :: "c"(0xC0000080u), "a"(lo | 1), "d"(hi));
    __asm__ volatile("wrmsr" :: "c"(0xC0000081u), "a"(0u), "d"(0x00100008u));
    ULONGLONG entry = (ULONGLONG)(ULONG_PTR)Px64SyscallEntry;
    __asm__ volatile("wrmsr" :: "c"(0xC0000082u), "a"((ULONG)entry), "d"((ULONG)(entry >> 32)));
    __asm__ volatile("wrmsr" :: "c"(0xC0000084u), "a"(0x47700u), "d"(0u));
}

VOID Px64InitializeProcessor(VOID) { if (P64Ready) P64InitCpu(); }

static VOID P64Init(VOID)
{
    if (P64Ready) return;
    ExInitializeFastMutex(&P64ListLock);
    MmEnableWriteProtect();
    __writecr4(__readcr4() & ~((1ull << 20) | (1ull << 21)));   /* SMEP, SMAP: the kernel reads and writes programs' memory directly */
    P64InitCpu();
    KiPx64FaultHandler = P64Fault;
    KiPx64ClockHook = P64Clock;
    P64Ready = TRUE;
}

/* ------------------------------------------------------------ ELF */
typedef struct { UCHAR Ident[16]; USHORT Type, Machine; ULONG Version; ULONGLONG Entry, Phoff, Shoff; ULONG Flags;
                 USHORT Ehsize, Phentsize, Phnum, Shentsize, Shnum, Shstrndx; } E64_EHDR;
typedef struct { ULONG Type, Flags; ULONGLONG Offset, Vaddr, Paddr, Filesz, Memsz, Align; } E64_PHDR;

typedef struct { ULONGLONG Base, Entry, Phdr, End; ULONG Phnum; CHAR Interp[260]; } E64_IMAGE;

static NTSTATUS LoadElf(PP64_MM M, PP64_FILE F, BOOLEAN Main, E64_IMAGE *Out, PCHAR Why)
{
    UCHAR hdr[1024];
    LONG got = P64ReadFile(F, hdr, sizeof(hdr), 0, FALSE);
    E64_EHDR *eh = (E64_EHDR *)hdr;
    if (got < (LONG)sizeof(E64_EHDR) || memcmp(hdr, "\x7f" "ELF", 4) || eh->Ident[4] != 2 || eh->Machine != 62) {
        strcpy(Why, "not a 64-bit x86 ELF program");
        return STATUS_INVALID_IMAGE_FORMAT;
    }
    if ((eh->Type != 2 && eh->Type != 3) || eh->Phentsize != sizeof(E64_PHDR) || eh->Phnum > 16 ||
        eh->Phoff + (ULONGLONG)eh->Phnum * sizeof(E64_PHDR) > (ULONGLONG)got) {
        strcpy(Why, "its program headers can't be read");
        return STATUS_INVALID_IMAGE_FORMAT;
    }
    E64_PHDR *ph = (E64_PHDR *)(hdr + eh->Phoff);
    ULONGLONG lo = ~0ull, hi = 0;
    for (ULONG i = 0; i < eh->Phnum; i++) {
        if (ph[i].Type == 3 && Main) {                      /* PT_INTERP */
            ULONG n = (ULONG)MIN(ph[i].Filesz, 259ull);
            if (P64ReadFile(F, Out->Interp, n, (LONGLONG)ph[i].Offset, FALSE) != (LONG)n) { strcpy(Why, "bad interpreter"); return STATUS_INVALID_IMAGE_FORMAT; }
            Out->Interp[n] = 0;
        }
        if (ph[i].Type != 1) continue;
        lo = MIN(lo, ph[i].Vaddr & ~0xFFFull);
        hi = MAX(hi, ALIGN_UP(ph[i].Vaddr + ph[i].Memsz, 0x1000ull));
    }
    if (lo >= hi) { strcpy(Why, "nothing to load"); return STATUS_INVALID_IMAGE_FORMAT; }
    ULONGLONG base = 0;
    if (eh->Type == 3) {                                    /* position-independent: pick a place */
        LONGLONG at = P64MapAt(M, Main ? 0x555555554000ull : 0, hi - lo, 0, 0x02 | 0x20, NULL, 0);    /* MAP_PRIVATE|MAP_ANONYMOUS */
        if (at < 0) { strcpy(Why, "no room in the address space"); return STATUS_NO_MEMORY; }
        base = (ULONGLONG)at - lo;
    }
    for (ULONG i = 0; i < eh->Phnum; i++) {
        if (ph[i].Type != 1) continue;
        ULONGLONG start = base + (ph[i].Vaddr & ~0xFFFull), end = base + ALIGN_UP(ph[i].Vaddr + ph[i].Memsz, 0x1000ull);
        ULONG prot = ((ph[i].Flags & 4) ? P64_PROT_READ : 0) | ((ph[i].Flags & 2) ? P64_PROT_WRITE : 0) | ((ph[i].Flags & 1) ? P64_PROT_EXEC : 0);
        /* writable while it's filled in, then as the program asked */
        if (P64MapAt(M, start, end - start, P64_PROT_READ | P64_PROT_WRITE, 0x02 | 0x20 | 0x10, NULL, 0) < 0) {
            strcpy(Why, "a segment couldn't be mapped");
            return STATUS_NO_MEMORY;
        }
        if (ph[i].Filesz) {
            ULONGLONG dst = base + ph[i].Vaddr;
            if (!P64UserRange(dst, ph[i].Filesz, TRUE) ||
                P64ReadFile(F, (PVOID)dst, ph[i].Filesz, (LONGLONG)ph[i].Offset, FALSE) != (LONG)ph[i].Filesz) {
                strcpy(Why, "a segment couldn't be read");
                return STATUS_INVALID_IMAGE_FORMAT;
            }
        }
        P64Mprotect(start, end - start, prot);
        if (ph[i].Offset == 0 && !Out->Phdr) Out->Phdr = base + ph[i].Vaddr + eh->Phoff;
    }
    for (ULONG i = 0; i < eh->Phnum; i++) if (ph[i].Type == 6) Out->Phdr = base + ph[i].Vaddr;   /* PT_PHDR */
    Out->Base = base;
    Out->End = base + hi;
    Out->Entry = base + eh->Entry;
    Out->Phnum = eh->Phnum;
    return STATUS_SUCCESS;
}

/* a program's argument and environment strings, copied into the kernel */
typedef struct { PCHAR Buf; ULONG Used, Size; ULONG Argc, Envc; PCHAR Argv[1024], Envp[1024]; } P64_ARGS;

static BOOLEAN ArgAdd(P64_ARGS *A, PCSTR S, BOOLEAN Env)
{
    ULONG l = (ULONG)strlen(S) + 1;
    if (A->Used + l > A->Size || (Env ? A->Envc : A->Argc) >= 1023) return FALSE;
    memcpy(A->Buf + A->Used, S, l);
    if (Env) A->Envp[A->Envc++] = A->Buf + A->Used; else A->Argv[A->Argc++] = A->Buf + A->Used;
    A->Used += l;
    return TRUE;
}

static P64_ARGS *ArgsNew(VOID)
{
    P64_ARGS *a = ExAllocatePoolZero(NonPagedPool, sizeof(P64_ARGS), 'aA46');
    if (!a) return NULL;
    a->Size = 256 * 1024;
    if (!(a->Buf = ExAllocatePoolWithTag(NonPagedPool, a->Size, 'aA46'))) { ExFreePool(a); return NULL; }
    return a;
}

static VOID ArgsFree(P64_ARGS *A) { if (A) { ExFreePool(A->Buf); ExFreePool(A); } }

/* the program at Path (or the interpreter of a #! script) into the current (new) address space,
   with its stack; R gets the registers it starts with */
static LONG LoadProgram(PP64_PROCESS P, PCSTR Path, P64_ARGS *A, PP64_REGS R, PCHAR Why)
{
    PP64_MM M = P->Mm;
    CHAR path[300];
    strncpy(path, Path, sizeof(path) - 1);
    path[sizeof(path) - 1] = 0;
    PP64_FILE f = NULL;
    if (!NT_SUCCESS(P64OpenForExec(path, &f))) { strcpy(Why, "the file can't be opened"); return -L_ENOENT; }
    UCHAR head[256];
    LONG got = P64ReadFile(f, head, sizeof(head) - 1, 0, FALSE);
    if (got > 2 && head[0] == '#' && head[1] == '!') {      /* a script: its interpreter runs it */
        head[got] = 0;
        PCHAR s = (PCHAR)head + 2, e;
        while (*s == ' ' || *s == '\t') s++;
        for (e = s; *e && *e != '\n' && *e != ' ' && *e != '\t' && *e != '\r'; e++) {}
        CHAR interp[200], arg[200] = "";
        ULONG n = (ULONG)MIN((ULONG_PTR)(e - s), 199ull);
        memcpy(interp, s, n);
        interp[n] = 0;
        if (*e == ' ' || *e == '\t') {
            PCHAR a = e;
            while (*a == ' ' || *a == '\t') a++;
            PCHAR z = a;
            while (*z && *z != '\n') z++;
            while (z > a && (z[-1] == ' ' || z[-1] == '\t' || z[-1] == '\r')) z--;
            n = (ULONG)MIN((ULONG_PTR)(z - a), 199ull);
            memcpy(arg, a, n);
            arg[n] = 0;
        }
        P64FileRelease(f);
        /* argv becomes interp [arg] path argv[1...] */
        P64_ARGS *b = ArgsNew();
        if (!b) return -L_ENOMEM;
        ArgAdd(b, interp, FALSE);
        if (arg[0]) ArgAdd(b, arg, FALSE);
        ArgAdd(b, path, FALSE);
        for (ULONG i = 1; i < A->Argc; i++) ArgAdd(b, A->Argv[i], FALSE);
        for (ULONG i = 0; i < A->Envc; i++) ArgAdd(b, A->Envp[i], TRUE);
        LONG r = -L_ELOOP;
        if (strcmp(interp, path)) r = LoadProgram(P, interp, b, R, Why);
        ArgsFree(b);
        return r;
    }
    E64_IMAGE img, interp;
    memset(&img, 0, sizeof(img));
    memset(&interp, 0, sizeof(interp));
    NTSTATUS st = LoadElf(M, f, TRUE, &img, Why);
    P64FileRelease(f);
    if (NT_SUCCESS(st) && img.Interp[0]) {
        st = P64OpenForExec(img.Interp, &f);
        if (!NT_SUCCESS(st)) _snprintf(Why, 80, "its interpreter %.40s isn't there", img.Interp);
        else { st = LoadElf(M, f, FALSE, &interp, Why); P64FileRelease(f); }
    }
    if (!NT_SUCCESS(st)) return st == STATUS_NO_MEMORY ? -L_ENOMEM : -L_ENOEXEC;
    /* the heap starts after the program */
    M->BrkStart = M->Brk = ALIGN_UP(img.End, 0x1000ull);

    /* the stack: 8 MB, then argc, argv, envp, auxv and the strings at its top */
    const ULONGLONG top = 0x7FFFFFFFF000ull, size = 8ull << 20;
    if (P64MapAt(M, top - size, size, P64_PROT_READ | P64_PROT_WRITE, 0x02 | 0x20 | 0x10, NULL, 0) < 0) { strcpy(Why, "no room for the stack"); return -L_ENOMEM; }
    ULONGLONG need = ALIGN_UP(A->Used + 4096 + (A->Argc + A->Envc + 64) * 8 + 0x10000, 4096ull);
    if (!P64UserRange(top - need, need, TRUE)) { strcpy(Why, "the stack can't be set up"); return -L_ENOMEM; }
    PUCHAR sp = (PUCHAR)top;
    sp -= 16;                                               /* an end marker */
    sp -= strlen(path) + 1;
    PCHAR execfn = (PCHAR)sp;
    strcpy(execfn, path);
    sp -= A->Used;
    memcpy(sp, A->Buf, A->Used);
    LONGLONG delta = (LONGLONG)((ULONG_PTR)sp - (ULONG_PTR)A->Buf);
    UCHAR rnd[16];
    for (ULONG i = 0; i < 16; i++) rnd[i] = (UCHAR)((__rdtsc() * 2654435761u) >> (i % 13)) ^ (UCHAR)(i * 77);
    sp -= 16;
    memcpy(sp, rnd, 16);
    PUCHAR random = sp;
    sp -= 8;
    memcpy(sp, "x86_64", 7);
    PUCHAR platform = sp;
    sp = (PUCHAR)((ULONG_PTR)sp & ~15ull);
    ULONGLONG aux[][2] = {
        { 3, img.Phdr }, { 4, sizeof(E64_PHDR) }, { 5, img.Phnum }, { 6, 4096 }, { 7, interp.Base }, { 8, 0 },
        { 9, img.Entry }, { 11, 1000 }, { 12, 1000 }, { 13, 1000 }, { 14, 1000 }, { 23, 0 }, { 17, 100 },
        { 25, (ULONG_PTR)random }, { 15, (ULONG_PTR)platform }, { 16, 0x078BFBFF }, { 26, 0 }, { 31, (ULONG_PTR)execfn }, { 0, 0 },
    };
    ULONG words = 1 + A->Argc + 1 + A->Envc + 1 + ARRAYSIZE(aux) * 2;
    if (words & 1) sp -= 8;
    sp -= words * 8;
    PULONGLONG w = (PULONGLONG)sp;
    *w++ = A->Argc;
    for (ULONG i = 0; i < A->Argc; i++) *w++ = (ULONG_PTR)A->Argv[i] + delta;
    *w++ = 0;
    for (ULONG i = 0; i < A->Envc; i++) *w++ = (ULONG_PTR)A->Envp[i] + delta;
    *w++ = 0;
    for (ULONG i = 0; i < ARRAYSIZE(aux); i++) { *w++ = aux[i][0]; *w++ = aux[i][1]; }
    memset(R, 0, sizeof(*R));
    R->Rip = interp.Entry ? interp.Entry : img.Entry;
    R->Rsp = (ULONG_PTR)sp;
    R->Cs = 0x5B;                                           /* ring 3 */
    R->Ss = 0x23;
    R->Rflags = 0x202;
    strncpy(P->Exe, path, sizeof(P->Exe) - 1);
    PCSTR leaf = path;
    for (PCSTR c = path; *c; c++) if (*c == '/') leaf = c + 1;
    memset(P->Name, 0, sizeof(P->Name));
    strncpy(P->Name, leaf, sizeof(P->Name) - 1);
    DbgPrint("px64: [%u] %s: entry %llx%s, stack %llx\n", P->Pid, P->Name, R->Rip, interp.Entry ? " (interpreter)" : "", R->Rsp);
    return 0;
}

/* ------------------------------------------------------------ processes */
static PP64_THREAD NewThread(PP64_PROCESS P)
{
    PP64_THREAD t = ExAllocatePoolZero(NonPagedPool, sizeof(P64_THREAD), 'hT46');
    if (!t) return NULL;
    t->Process = P;
    t->Tid = InterlockedIncrement(&P64NextTid);
    KeInitializeEvent(&t->Wake, SynchronizationEvent, FALSE);
    ExAcquireFastMutex(&P64ListLock);
    InsertTailList(&P->Threads, &t->Link);
    P->ThreadCount++;
    ExReleaseFastMutex(&P64ListLock);
    return t;
}

static PP64_PROCESS NewProcess(VOID)
{
    PP64_PROCESS P = ExAllocatePoolZero(NonPagedPool, sizeof(P64_PROCESS), 'rP46');
    if (!P) return NULL;
    InitializeListHead(&P->Threads);
    P64WqInit(&P->ChildWq);
    P->Umask = 022;
    ExAcquireFastMutex(&P64ListLock);
    P->Pid = P64NextPid++;
    P->Pgid = P->Sid = P->Pid;
    InsertTailList(&P64Processes, &P->Link);
    ExReleaseFastMutex(&P64ListLock);
    return P;
}

static VOID P64ThreadBody(PP64_THREAD t)
{
    PKTHREAD k = KeGetCurrentThread();
    t->Thread = k;
    k->Px64Thread = t;
    t->KernelStack = (ULONGLONG)(ULONG_PTR)k->StackBase + k->StackSize;
    MmAttachSpace(t->Process->Mm->Space);
    KeSetThreadTeb(NULL);
    SetBases(t->FsBase, t->GsBase);
}

static VOID P64ChildThread(PVOID Ctx)
{
    PP64_THREAD t = Ctx;
    P64ThreadBody(t);
    FpuReset();
    Px64EnterProgram(&t->Start);
}

typedef struct { PCHAR Path; P64_ARGS *Args; } P64_START;

static VOID P64MainThread(PVOID Ctx)
{
    PP64_THREAD t = Ctx;
    P64_START *s = (P64_START *)(ULONG_PTR)t->Start.Rax;
    PP64_PROCESS P = t->Process;
    P64ThreadBody(t);
    CHAR why[80] = "";
    LONG r = LoadProgram(P, s->Path, s->Args, &t->Start, why);
    ArgsFree(s->Args);
    if (r) DbgPrint("px64: [%u] %s can't start: %s\n", P->Pid, s->Path, why);
    ExFreePool(s->Path);
    ExFreePool(s);
    if (r) P64ExitThread(127 << 8, TRUE);
    FpuReset();
    Px64EnterProgram(&t->Start);
}

/* the shell's door: Args is the command line after the program ("quoted" words kept whole),
   Env NAME=value\0NAME=value\0\0 or NULL */
NTSTATUS P64StartProgram(PCSTR Path, PCSTR Args, PCSTR Env, PULONG Pid)
{
    P64Init();
    P64_ARGS *a = ArgsNew();
    P64_START *s = ExAllocatePoolZero(NonPagedPool, sizeof(P64_START), 'sP46');
    PP64_PROCESS P = NewProcess();
    if (!a || !s || !P) return STATUS_INSUFFICIENT_RESOURCES;
    if (!(P->Mm = P64MmCreate())) return STATUS_INSUFFICIENT_RESOURCES;
    P64FileInit(P);
    strcpy(P->Cwd, "/c/ApexOS");
    strncpy(P->Exe, Path, sizeof(P->Exe) - 1);
    PCSTR leaf = Path;
    for (PCSTR c = Path; *c; c++) if (*c == '/') leaf = c + 1;
    strncpy(P->Name, leaf, sizeof(P->Name) - 1);
    ArgAdd(a, Path, FALSE);
    if (Args) {
        CHAR word[600];
        for (PCSTR p = Args; *p;) {
            while (*p == ' ') p++;
            if (!*p) break;
            ULONG n = 0;
            BOOLEAN q = FALSE;
            for (; *p && (q || *p != ' '); p++) { if (*p == '"') { q = !q; continue; } if (n + 1 < sizeof(word)) word[n++] = *p; }
            word[n] = 0;
            ArgAdd(a, word, FALSE);
        }
    }
    static const PCSTR defaults[] = { "HOME=/c/ApexOS/Home", "PATH=/usr/bin:/bin", "LANG=en_US.UTF-8", "TERM=dumb",
                                      "USER=apex", "LOGNAME=apex", "TMPDIR=/tmp", NULL };
    for (ULONG i = 0; defaults[i]; i++) {
        BOOLEAN given = FALSE;
        ULONG k = (ULONG)(strchr(defaults[i], '=') - defaults[i]) + 1;
        if (Env) for (PCSTR e = Env; *e; e += strlen(e) + 1) if (!strncmp(e, defaults[i], k)) given = TRUE;
        if (!given) ArgAdd(a, defaults[i], TRUE);
    }
    if (Env) for (PCSTR e = Env; *e; e += strlen(e) + 1) ArgAdd(a, e, TRUE);
    SIZE_T n = strlen(Path) + 1;
    if (!(s->Path = ExAllocatePoolWithTag(NonPagedPool, n, 'sP46'))) return STATUS_INSUFFICIENT_RESOURCES;
    memcpy(s->Path, Path, n);
    s->Args = a;
    PP64_THREAD t = NewThread(P);
    if (!t) return STATUS_INSUFFICIENT_RESOURCES;
    if (Pid) *Pid = P->Pid;
    CHAR name[24];
    _snprintf(name, sizeof(name), "px64 %.15s", P->Name);
    t->Start.Rax = (ULONG_PTR)s;
    return PsCreateSystemThread(NULL, P64MainThread, t, 8, name);
}

/* clone: a thread of this process (CLONE_THREAD), or a new process sharing this one's memory
   until it execs (CLONE_VM | CLONE_VFORK: musl's posix_spawn, and vfork) */
LONGLONG P64Clone(PP64_REGS R, ULONGLONG Flags, ULONGLONG Stack, PLONG ParentTid, PLONG ChildTid, ULONGLONG Tls)
{
    PP64_THREAD me = P64CurrentThread();
    PP64_PROCESS P = me->Process;
    ULONGLONG fs = ReadMsr(0xC0000100u), gs = ReadMsr(0xC0000101u);
    if (Flags & CLONE_THREAD) {
        if (!(Flags & CLONE_VM)) return -L_EINVAL;
        PP64_THREAD t = NewThread(P);
        if (!t) return -L_ENOMEM;
        t->Start = *R;
        t->Start.Rax = 0;
        if (Stack) t->Start.Rsp = Stack;
        t->SigMask = me->SigMask;
        t->FsBase = (Flags & CLONE_SETTLS) ? Tls : fs;
        t->GsBase = gs;
        if ((Flags & CLONE_PARENT_SETTID) && ParentTid && P64UserRange((ULONG_PTR)ParentTid, 4, TRUE)) *ParentTid = t->Tid;
        if (Flags & CLONE_CHILD_CLEARTID) t->ClearTid = ChildTid;
        if ((Flags & CLONE_CHILD_SETTID) && ChildTid && P64UserRange((ULONG_PTR)ChildTid, 4, TRUE)) *ChildTid = t->Tid;
        CHAR name[24];
        _snprintf(name, sizeof(name), "px64 %.15s", P->Name);
        LONG tid = t->Tid;
        if (!NT_SUCCESS(PsCreateSystemThread(NULL, P64ChildThread, t, 8, name))) return -L_EAGAIN;
        return tid;
    }
    if (!(Flags & CLONE_VM) || !(Flags & CLONE_VFORK)) return -L_ENOSYS;   /* fork: not in px64 */
    PP64_PROCESS C = NewProcess();
    if (!C) return -L_ENOMEM;
    C->ParentPid = P->Pid;
    C->Pgid = P->Pgid;
    C->Sid = P->Sid;
    C->Mm = P->Mm;
    InterlockedIncrement(&P->Mm->Refs);
    P64FileCopyTable(P, C);
    memcpy(C->Cwd, P->Cwd, sizeof(C->Cwd));
    memcpy(C->Exe, P->Exe, sizeof(C->Exe));
    memcpy(C->Name, P->Name, sizeof(C->Name));
    memcpy(C->Sig, P->Sig, sizeof(C->Sig));
    C->Umask = P->Umask;
    C->VforkParent = me;
    PP64_THREAD t = NewThread(C);
    if (!t) return -L_ENOMEM;
    t->Start = *R;
    t->Start.Rax = 0;
    if (Stack) t->Start.Rsp = Stack;
    t->SigMask = me->SigMask;
    t->FsBase = (Flags & CLONE_SETTLS) ? Tls : fs;
    t->GsBase = gs;
    t->AltStack = me->AltStack;
    t->AltSize = me->AltSize;
    ULONG pid = C->Pid;
    CHAR name[24];
    _snprintf(name, sizeof(name), "px64 %.15s", C->Name);
    if (!NT_SUCCESS(PsCreateSystemThread(NULL, P64ChildThread, t, 8, name))) return -L_EAGAIN;
    /* the parent waits until the child has its own memory (execve) or has gone */
    while (!*(volatile BOOLEAN *)&C->VforkDone) P64Block(P64Deadline(50000000), FALSE);
    return pid;
}

/* execve: the process gets a new address space with the program in it */
LONGLONG P64Execve(PP64_REGS R, PCSTR Path, ULONGLONG Argv, ULONGLONG Envp)
{
    PP64_THREAD t = P64CurrentThread();
    PP64_PROCESS P = t->Process;
    CHAR path[300];
    LONG r = P64Normalize(P, -100, Path, path, sizeof(path));
    if (r) return r;
    P64_ARGS *a = ArgsNew();
    if (!a) return -L_ENOMEM;
    for (ULONG pass = 0; pass < 2; pass++) {
        ULONGLONG v = pass ? Envp : Argv;
        if (!v) continue;
        for (ULONG i = 0;; i++) {
            if (!P64UserRange(v + i * 8, 8, FALSE)) { ArgsFree(a); return -L_EFAULT; }
            ULONGLONG s = ((PULONGLONG)v)[i];
            if (!s) break;
            ULONGLONG l = 0;
            while (P64UserRange(s + l, 1, FALSE) && ((PCSTR)s)[l]) if (++l > 128 * 1024) break;
            if (!P64UserRange(s + l, 1, FALSE)) { ArgsFree(a); return -L_EFAULT; }
            if (l > 128 * 1024 || !ArgAdd(a, (PCSTR)s, pass == 1)) { ArgsFree(a); return -L_E2BIG; }
        }
    }
    if (!a->Argc) ArgAdd(a, path, FALSE);
    PP64_MM old = P->Mm, m = P64MmCreate();
    if (!m) { ArgsFree(a); return -L_ENOMEM; }
    P->Mm = m;
    MmAttachSpace(m->Space);
    P64_REGS nr;
    CHAR why[80] = "";
    CHAR oldExe[260], oldName[32];
    memcpy(oldExe, P->Exe, sizeof(oldExe));
    memcpy(oldName, P->Name, sizeof(oldName));
    r = LoadProgram(P, path, a, &nr, why);
    ArgsFree(a);
    if (r) {
        DbgPrint("px64: [%u] %s: execve %s: %s\n", P->Pid, P->Name, path, why);
        P->Mm = old;
        MmAttachSpace(old->Space);
        P64MmRelease(m);
        MmAttachSpace(old->Space);
        memcpy(P->Exe, oldExe, sizeof(oldExe));
        memcpy(P->Name, oldName, sizeof(oldName));
        return r;
    }
    /* no way back from here */
    P64MmRelease(old);
    MmAttachSpace(m->Space);
    P64FileCloseOnExec(P);
    for (ULONG i = 1; i <= 64; i++) {
        if (P->Sig[i].Handler > 1) P->Sig[i].Handler = 0;  /* caught signals go back to their defaults */
        P->Sig[i].Flags = 0;
        P->Sig[i].Mask = 0;
    }
    t->AltStack = t->AltSize = 0;
    t->ClearTid = NULL;
    if (P->VforkParent) {
        PP64_THREAD parent = P->VforkParent;
        P->VforkParent = NULL;
        P->VforkDone = TRUE;
        P64WakeThread(parent);
    }
    *R = nr;
    t->FsBase = t->GsBase = 0;
    SetBases(0, 0);
    FpuReset();
    return 0;
}

LONGLONG P64Wait4(LONG Pid, PLONG Status, ULONG Options)
{
    PP64_PROCESS P = P64CurrentProcess();
    if (Status && !P64UserRange((ULONG_PTR)Status, 4, TRUE)) return -L_EFAULT;
    P64_WAITENT we;
    BOOLEAN waiting = FALSE;
    LONGLONG r;
    for (;;) {
        ExAcquireFastMutex(&P64ListLock);
        P64_ZOMBIE *z = NULL;
        for (PLIST_ENTRY e = P64Zombies.Flink; e != &P64Zombies; e = e->Flink) {
            P64_ZOMBIE *c = CONTAINING_RECORD(e, P64_ZOMBIE, Link);
            if (c->ParentPid == P->Pid && (Pid <= 0 || c->Pid == (ULONG)Pid)) { z = c; break; }
        }
        if (z) {
            RemoveEntryList(&z->Link);
            ExReleaseFastMutex(&P64ListLock);
            if (Status) *Status = z->Status;
            r = z->Pid;
            ExFreePool(z);
            break;
        }
        BOOLEAN any = FALSE;
        for (PLIST_ENTRY e = P64Processes.Flink; e != &P64Processes && !any; e = e->Flink) {
            PP64_PROCESS c = CONTAINING_RECORD(e, P64_PROCESS, Link);
            if (c->ParentPid == P->Pid && (Pid <= 0 || c->Pid == (ULONG)Pid)) any = TRUE;
        }
        ExReleaseFastMutex(&P64ListLock);
        if (!any) { r = -L_ECHILD; break; }
        if (Options & 1) { r = 0; break; }                  /* WNOHANG */
        if (!waiting) { P64WqAdd(&P->ChildWq, &we); waiting = TRUE; continue; }
        r = P64Block(0, TRUE);
        if (r == -L_EINTR) break;
    }
    if (waiting) P64WqDel(&we);
    return r;
}

/* P ends as far as its parent can tell (Status), and is the parent's no more */
static VOID Orphan(PP64_PROCESS P, LONG Status)
{
    PP64_PROCESS parent = NULL;
    ExAcquireFastMutex(&P64ListLock);
    if (P->ParentPid > 1 && (parent = P64FindProcess(P->ParentPid)) != NULL && !parent->Exiting) {
        P64_ZOMBIE *z = ExAllocatePoolZero(NonPagedPool, sizeof(P64_ZOMBIE), 'zZ46');
        if (z) { z->Pid = P->Pid; z->ParentPid = P->ParentPid; z->Status = Status; InsertTailList(&P64Zombies, &z->Link); }
    } else parent = NULL;
    P->ParentPid = 1;
    ExReleaseFastMutex(&P64ListLock);
    if (parent) {
        P64WqWake(&parent->ChildWq);
        P64_SIGINFO i;
        memset(&i, 0, sizeof(i));
        i.Signo = 17;
        i.Code = (Status & 0x7F) ? 2 : 1;                   /* CLD_KILLED, CLD_EXITED */
        i.K.Pid = P->Pid;
        i.K.Uid = 1000;
        i.K.Status = (Status & 0x7F) ? (Status & 0x7F) : (Status >> 8) & 0xFF;
        P64SendSignal(parent, NULL, 17, &i);                /* SIGCHLD */
    }
}

VOID P64Detach(PP64_PROCESS P) { Orphan(P, 0); }

/* ------------------------------------------------------------ ending */
extern VOID P64FutexWake(PLONG Addr, LONG Count);

static VOID P64ThreadFinal(ULONG_PTR Ctx)
{
    PP64_THREAD t = (PP64_THREAD)Ctx;
    PP64_PROCESS P = t->Process;
    ExAcquireFastMutex(&P64ListLock);
    RemoveEntryList(&t->Link);
    BOOLEAN last = --P->ThreadCount == 0;
    ExReleaseFastMutex(&P64ListLock);
    if (!last) {
        KeGetCurrentThread()->Px64Thread = NULL;
        ExFreePool(t);
        MmAttachSpace(NULL);
        PsTerminateSystemThread(STATUS_SUCCESS);
    }
    LONG st = P->ExitCode;
    if (st & 0x7F) DbgPrint("px64: [%u] %s ended by signal %d\n", P->Pid, P->Name, st & 0x7F);
    else DbgPrint("px64: [%u] %s ended (exit code %d)\n", P->Pid, P->Name, (st >> 8) & 0xFF);
    /* its files go while it's still the current process (closing a socket may need it) */
    P64FileFreeAll(P);
    P64WinProcessEnded(P->Pid);
    KeGetCurrentThread()->Px64Thread = NULL;
    PP64_THREAD vp = P->VforkParent;
    P->VforkParent = NULL;
    P64MmRelease(P->Mm);
    P->Mm = NULL;
    MmAttachSpace(NULL);
    ExAcquireFastMutex(&P64ListLock);
    RemoveEntryList(&P->Link);
    /* its children are nobody's now; zombies only it would have waited for go */
    for (PLIST_ENTRY e = P64Processes.Flink; e != &P64Processes; e = e->Flink) {
        PP64_PROCESS c = CONTAINING_RECORD(e, P64_PROCESS, Link);
        if (c->ParentPid == P->Pid) c->ParentPid = 1;
    }
    for (PLIST_ENTRY e = P64Zombies.Flink; e != &P64Zombies;) {
        P64_ZOMBIE *z = CONTAINING_RECORD(e, P64_ZOMBIE, Link);
        e = e->Flink;
        if (z->ParentPid == P->Pid) { RemoveEntryList(&z->Link); ExFreePool(z); }
    }
    ExReleaseFastMutex(&P64ListLock);
    Orphan(P, st);
    if (vp) { P->VforkDone = TRUE; P64WakeThread(vp); }    /* the vfork parent looks at VforkDone */
    ExFreePool(t);
    /* P itself stays (it's small): a vfork parent may still be about to read VforkDone */
    PsTerminateSystemThread(STATUS_SUCCESS);
}

VOID P64ExitThread(LONG Status, BOOLEAN Group)
{
    PP64_THREAD t = P64CurrentThread();
    if (!t) PsTerminateSystemThread(STATUS_SUCCESS);
    PP64_PROCESS P = t->Process;
    _enable();
    if (Group) {
        ExAcquireFastMutex(&P64ListLock);
        if (!P->Exiting) { P->Exiting = TRUE; P->ExitCode = Status; }
        for (PLIST_ENTRY e = P->Threads.Flink; e != &P->Threads; e = e->Flink) {
            PP64_THREAD o = CONTAINING_RECORD(e, P64_THREAD, Link);
            if (o != t) P64WakeThread(o);
        }
        ExReleaseFastMutex(&P64ListLock);
    } else if (P->ThreadCount == 1 && !P->Exiting) P->ExitCode = Status;
    t->Exited = TRUE;
    if (t->ClearTid && P64UserRange((ULONG_PTR)t->ClearTid, 4, TRUE)) { *t->ClearTid = 0; P64FutexWake(t->ClearTid, 1); }
    Px64CallOnStack((PVOID)P64ThreadFinal, (ULONG_PTR)t, (t->KernelStack - 64) & ~15ull);
}

/* ------------------------------------------------------------ the shell's door: Run a 64-bit ELF */
NTSTATUS Px64RunElf(PCWSTR DosPath, PCWSTR Document)
{
    CHAR path[300], args[600] = "";
    ULONG n = 0;
    for (PCWSTR c = DosPath; *c && n + 4 < sizeof(path); c++) {
        WCHAR ch = *c;
        if (c == DosPath && c[1] == ':') { path[n++] = '/'; path[n++] = (CHAR)(ch | 0x20); c++; continue; }
        path[n++] = ch == '\\' ? '/' : ch < 0x80 ? (CHAR)ch : '?';
    }
    path[n] = 0;
    if (Document) {
        n = 0;
        for (PCWSTR c = Document; *c && n + 2 < sizeof(args); c++) args[n++] = *c < 0x80 ? (CHAR)*c : '?';
        args[n] = 0;
    }
    return P64StartProgram(path, args, NULL, NULL);
}
NTSTATUS Px64ProgramEntry(PAPEX_PROGRAM_ARGS Args) { return Px64RunElf(Args->ImagePath, Args->Document); }
#endif
