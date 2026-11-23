/*
 * px64.c - 64-bit Linux programs: processes, threads, ELF loading (Milestone 39). See px64.h.
 */
#include "px64.h"
#ifdef __x86_64__

extern VOID Px64SyscallEntry(VOID);
extern VOID Px64EnterProgram(PP64_REGS Regs) DECLSPEC_NORETURN;
extern VOID Px64CallOnStack(PVOID Func, ULONG_PTR Arg, ULONG_PTR StackTop) DECLSPEC_NORETURN;
extern BOOLEAN (*KiPx64FaultHandler)(PKTRAP_FRAME Frame, ULONG Code, ULONGLONG Address);
extern VOID (*KiPx64ClockHook)(PKTRAP_FRAME Frame);

static LIST_ENTRY P64Processes = { &P64Processes, &P64Processes };
static FAST_MUTEX P64ListLock;
static BOOLEAN P64Ready;
static ULONG P64NextPid = 3000;
static LONG P64NextTid = 30000;

PP64_THREAD P64CurrentThread(VOID) { return (PP64_THREAD)KeGetCurrentThread()->Px64Thread; }
PP64_PROCESS P64CurrentProcess(VOID) { PP64_THREAD t = P64CurrentThread(); return t ? t->Process : NULL; }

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
    if (Monotonic) return KeQueryTickCount() * 1000000ull + (__rdtsc() % 1000000ull);   /* ms ticks, smoothed */
    LARGE_INTEGER t;
    KeQuerySystemTime(&t);
    return (ULONGLONG)(t.QuadPart - 116444736000000000LL) * 100ull;
}

/* ------------------------------------------------------------ faults and the clock */

/* the interrupted thread goes on in the kernel, at P64ExitThread on the top of its kernel stack (the
   interrupt's own frame is lower down, so it's left behind) */
static VOID ToKernel(PKTRAP_FRAME Tf, PP64_THREAD t, LONG Code, BOOLEAN Group)
{
    Tf->Rip = (ULONG_PTR)P64ExitThread;
    Tf->Rdi = (ULONGLONG)(LONGLONG)Code;
    Tf->Rsi = Group;
    Tf->SegCs = 0x08;
    Tf->HardwareSegSs = 0x10;
    Tf->Rsp = ((t->KernelStack - 256) & ~15ull) - 8;
    Tf->EFlags = 0x2;                                       /* interrupts stay off until it's off the frame */
}

static BOOLEAN P64Fault(PKTRAP_FRAME Tf, ULONG Code, ULONGLONG Address)
{
    PP64_THREAD t = P64CurrentThread();
    if (!t) return FALSE;
    if (Tf->Vector == 14 && P64PageFault(Address, (Tf->ErrorCode & 2) != 0)) return TRUE;
    if ((Tf->SegCs & 3) != 3) return FALSE;                 /* the kernel itself, on a bad pointer: a real stop */
    /* signals come later: for now the program ends, saying where */
    PP64_PROCESS P = t->Process;
    DbgPrint("px64: [%u] %s: fault %08x at %llx (address %llx), rsp %llx - ending it\n", P->Pid, P->Name, Code, Tf->Rip, Address, Tf->Rsp);
    P->ExitCode = 139;
    P->Exiting = TRUE;
    ToKernel(Tf, t, 139, TRUE);
    return TRUE;
}

static VOID P64Clock(PKTRAP_FRAME Tf)
{
    PP64_THREAD t = P64CurrentThread();
    if (!t || !t->Process->Exiting || t->Exited || (Tf->SegCs & 3) != 3) return;
    ToKernel(Tf, t, t->Process->ExitCode, FALSE);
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

typedef struct { ULONGLONG Base, Entry, Phdr; ULONG Phnum; CHAR Interp[260]; } E64_IMAGE;

static NTSTATUS LoadElf(PP64_PROCESS P, PP64_FILE F, BOOLEAN Main, E64_IMAGE *Out, PCHAR Why)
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
        LONGLONG at = P64MapAt(P, Main ? 0x555555554000ull : 0, hi - lo, 0, 0x02 | 0x20, NULL, 0);    /* MAP_PRIVATE|MAP_ANONYMOUS */
        if (at < 0) { strcpy(Why, "no room in the address space"); return STATUS_NO_MEMORY; }
        base = (ULONGLONG)at - lo;
    }
    for (ULONG i = 0; i < eh->Phnum; i++) {
        if (ph[i].Type != 1) continue;
        ULONGLONG start = base + (ph[i].Vaddr & ~0xFFFull), end = base + ALIGN_UP(ph[i].Vaddr + ph[i].Memsz, 0x1000ull);
        ULONG prot = ((ph[i].Flags & 4) ? P64_PROT_READ : 0) | ((ph[i].Flags & 2) ? P64_PROT_WRITE : 0) | ((ph[i].Flags & 1) ? P64_PROT_EXEC : 0);
        /* writable while it's filled in, then as the program asked */
        if (P64MapAt(P, start, end - start, P64_PROT_READ | P64_PROT_WRITE, 0x02 | 0x20 | 0x10, NULL, 0) < 0) {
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
    Out->Entry = base + eh->Entry;
    Out->Phnum = eh->Phnum;
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------ processes */
typedef struct _P64_START {
    PP64_PROCESS Process;
    CHAR Path[260];                 /* POSIX */
    PCHAR Args;                     /* the command line after the program */
    PCHAR Env;                      /* NAME=value\0NAME=value\0\0, or NULL */
} P64_START;

static PUCHAR Push(PUCHAR *Sp, const VOID *Data, ULONG Len)
{
    *Sp -= Len;
    memcpy(*Sp, Data, Len);
    return *Sp;
}

static VOID P64MainThread(PVOID Ctx);

static VOID P64ThreadBody(PP64_THREAD t)
{
    PKTHREAD k = KeGetCurrentThread();
    t->Thread = k;
    k->Px64Thread = t;
    t->KernelStack = (ULONGLONG)(ULONG_PTR)k->StackBase + k->StackSize;
    MmAttachSpace(t->Process->Space);
}

static VOID P64ChildThread(PVOID Ctx)
{
    PP64_THREAD t = Ctx;
    P64ThreadBody(t);
    KeSetThreadTeb(NULL);
    if (t->Pending) {                                       /* CLONE_SETTLS */
        __asm__ volatile("wrmsr" :: "c"(0xC0000100u), "a"((ULONG)t->Pending), "d"((ULONG)(t->Pending >> 32)));
        t->Pending = 0;
    }
    { USHORT cw = 0x37F; ULONG mx = 0x1F80; __asm__ volatile("fninit; fldcw %0; ldmxcsr %1" :: "m"(cw), "m"(mx)); }
    Px64EnterProgram(&t->Start);
}

static PP64_THREAD NewThread(PP64_PROCESS P)
{
    PP64_THREAD t = ExAllocatePoolZero(NonPagedPool, sizeof(P64_THREAD), 'hT46');
    if (!t) return NULL;
    t->Process = P;
    t->Tid = InterlockedIncrement(&P64NextTid);
    ExAcquireFastMutex(&P64ListLock);
    InsertTailList(&P->Threads, &t->Link);
    P->ThreadCount++;
    ExReleaseFastMutex(&P64ListLock);
    return t;
}

NTSTATUS P64StartProgram(PCSTR Path, PCSTR Args, PCSTR Env, PULONG Pid)
{
    P64Init();
    PP64_PROCESS P = ExAllocatePoolZero(NonPagedPool, sizeof(P64_PROCESS), 'rP46');
    P64_START *s = ExAllocatePoolZero(NonPagedPool, sizeof(P64_START), 'sP46');
    if (!P || !s) { if (P) ExFreePool(P); if (s) ExFreePool(s); return STATUS_INSUFFICIENT_RESOURCES; }
    P->Space = MmCreateSpace();
    if (!P->Space) { ExFreePool(P); ExFreePool(s); return STATUS_INSUFFICIENT_RESOURCES; }
    InitializeListHead(&P->Threads);
    KeInitializeEvent(&P->Ended, NotificationEvent, FALSE);
    P64MemInit(P);
    P64FileInit(P);
    P->Umask = 022;
    strcpy(P->Cwd, "/c/ApexOS");
    strncpy(P->Exe, Path, sizeof(P->Exe) - 1);
    PCSTR leaf = Path;
    for (PCSTR c = Path; *c; c++) if (*c == '/') leaf = c + 1;
    strncpy(P->Name, leaf, sizeof(P->Name) - 1);
    ExAcquireFastMutex(&P64ListLock);
    P->Pid = P64NextPid++;
    InsertTailList(&P64Processes, &P->Link);
    ExReleaseFastMutex(&P64ListLock);
    s->Process = P;
    strncpy(s->Path, Path, sizeof(s->Path) - 1);
    if (Args && *Args) {
        SIZE_T n = strlen(Args) + 1;
        if ((s->Args = ExAllocatePoolWithTag(NonPagedPool, n, 'sP46')) != NULL) memcpy(s->Args, Args, n);
    }
    if (Env) {
        SIZE_T n = 0;
        while (Env[n] || Env[n + 1]) n++;
        if ((s->Env = ExAllocatePoolZero(NonPagedPool, n + 2, 'sP46')) != NULL) memcpy(s->Env, Env, n + 2);
    }
    PP64_THREAD t = NewThread(P);
    if (!t) return STATUS_INSUFFICIENT_RESOURCES;
    if (Pid) *Pid = P->Pid;
    CHAR name[24];
    _snprintf(name, sizeof(name), "px64 %.15s", P->Name);
    t->Start.Rax = (ULONG_PTR)s;
    return PsCreateSystemThread(NULL, P64MainThread, t, 8, name);
}

static VOID P64MainThread(PVOID Ctx)
{
    PP64_THREAD t = Ctx;
    P64_START *s = (P64_START *)(ULONG_PTR)t->Start.Rax;
    PP64_PROCESS P = t->Process;
    P64ThreadBody(t);
    KeSetThreadTeb(NULL);
    CHAR why[80] = "";
    E64_IMAGE img, interp;
    memset(&img, 0, sizeof(img));
    memset(&interp, 0, sizeof(interp));
    PP64_FILE f = NULL;
    NTSTATUS st = P64OpenForExec(s->Path, &f);
    if (!NT_SUCCESS(st)) strcpy(why, "the file can't be opened");
    else { st = LoadElf(P, f, TRUE, &img, why); P64FileRelease(f); }
    if (NT_SUCCESS(st) && img.Interp[0]) {
        st = P64OpenForExec(img.Interp, &f);
        if (!NT_SUCCESS(st)) _snprintf(why, sizeof(why), "its interpreter %.40s isn't there", img.Interp);
        else { st = LoadElf(P, f, FALSE, &interp, why); P64FileRelease(f); }
    }
    if (!NT_SUCCESS(st)) {
        DbgPrint("px64: [%u] %s can't start: %s\n", P->Pid, s->Path, why);
        P->ExitCode = 127;
        P64ExitThread(127, TRUE);
    }
    /* the heap starts after the program */
    P->BrkStart = P->Brk = ALIGN_UP(img.Base + 0x1000000ull, 0x1000ull);
    for (ULONG i = 0; i < P->VmaCount; i++) if (P->Vma[i].End > P->BrkStart && P->Vma[i].Start < img.Base + 0x40000000ull) P->BrkStart = P->Brk = P->Vma[i].End;

    /* the stack: 8 MB, argc, argv, envp, auxv */
    const ULONGLONG top = 0x7FFFFFFFF000ull, size = 8ull << 20;
    P64MapAt(P, top - size, size, P64_PROT_READ | P64_PROT_WRITE, 0x02 | 0x20 | 0x10, NULL, 0);
    P64UserRange(top - 0x10000, 0x10000, TRUE);
    PUCHAR sp = (PUCHAR)top;
    CHAR *argv[64], *envp[64];
    ULONG argc = 0, envc = 0;
    argv[argc++] = (PCHAR)Push(&sp, s->Path, (ULONG)strlen(s->Path) + 1);
    if (s->Args) {
        /* the command line: words split at spaces, "quoted" words kept whole */
        CHAR word[600];
        for (PCSTR p = s->Args; *p && argc < 63;) {
            while (*p == ' ') p++;
            if (!*p) break;
            ULONG n = 0;
            BOOLEAN q = FALSE;
            for (; *p && (q || *p != ' '); p++) { if (*p == '"') { q = !q; continue; } if (n + 1 < sizeof(word)) word[n++] = *p; }
            word[n] = 0;
            argv[argc++] = (PCHAR)Push(&sp, word, n + 1);
        }
    }
    static const PCSTR defaults[] = { "HOME=/c/ApexOS/Home", "PATH=/c/ApexOS/px64/bin", "LANG=en_US.UTF-8", "TERM=dumb",
                                      "USER=apex", "LOGNAME=apex", "TMPDIR=/tmp", NULL };
    for (ULONG i = 0; defaults[i] && envc < 63; i++) envp[envc++] = (PCHAR)Push(&sp, defaults[i], (ULONG)strlen(defaults[i]) + 1);
    if (s->Env) for (PCSTR e = s->Env; *e && envc < 63; e += strlen(e) + 1) envp[envc++] = (PCHAR)Push(&sp, e, (ULONG)strlen(e) + 1);
    UCHAR rnd[16];
    for (ULONG i = 0; i < 16; i++) rnd[i] = (UCHAR)((__rdtsc() * 2654435761u) >> (i % 13)) ^ (UCHAR)(i * 77);
    PUCHAR random = Push(&sp, rnd, 16);
    PUCHAR platform = Push(&sp, "x86_64", 7);
    sp = (PUCHAR)((ULONG_PTR)sp & ~15ull);
    ULONGLONG aux[][2] = {
        { 3, img.Phdr }, { 4, sizeof(E64_PHDR) }, { 5, img.Phnum }, { 6, 4096 }, { 7, interp.Base }, { 8, 0 },
        { 9, img.Entry }, { 11, 1000 }, { 12, 1000 }, { 13, 1000 }, { 14, 1000 }, { 23, 0 },
        { 25, (ULONG_PTR)random }, { 15, (ULONG_PTR)platform }, { 16, 0x078BFBFF }, { 17, 100 }, { 31, (ULONG_PTR)argv[0] }, { 0, 0 },
    };
    ULONG words = 1 + argc + 1 + envc + 1 + ARRAYSIZE(aux) * 2;
    if (words & 1) sp -= 8;
    sp -= words * 8;
    PULONGLONG w = (PULONGLONG)sp;
    *w++ = argc;
    for (ULONG i = 0; i < argc; i++) *w++ = (ULONG_PTR)argv[i];
    *w++ = 0;
    for (ULONG i = 0; i < envc; i++) *w++ = (ULONG_PTR)envp[i];
    *w++ = 0;
    for (ULONG i = 0; i < ARRAYSIZE(aux); i++) { *w++ = aux[i][0]; *w++ = aux[i][1]; }
    if (s->Args) ExFreePool(s->Args);
    if (s->Env) ExFreePool(s->Env);
    ExFreePool(s);
    DbgPrint("px64: [%u] %s: entry %llx%s, stack %llx\n", P->Pid, P->Name, interp.Entry ? interp.Entry : img.Entry,
             interp.Entry ? " (interpreter)" : "", (ULONGLONG)(ULONG_PTR)sp);
    memset(&t->Start, 0, sizeof(t->Start));
    t->Start.Rip = interp.Entry ? interp.Entry : img.Entry;
    t->Start.Rsp = (ULONG_PTR)sp;
    t->Start.Cs = 0x5B;                                     /* ring 3 */
    t->Start.Ss = 0x23;
    t->Start.Rflags = 0x202;
    { USHORT cw = 0x37F; ULONG mx = 0x1F80; __asm__ volatile("fninit; fldcw %0; ldmxcsr %1" :: "m"(cw), "m"(mx)); }
    Px64EnterProgram(&t->Start);
}

/* clone(CLONE_VM | CLONE_THREAD...): a thread of this process */
LONGLONG P64Clone(PP64_REGS R, ULONGLONG Flags, ULONGLONG Stack, PLONG ParentTid, PLONG ChildTid, ULONGLONG Tls)
{
    PP64_PROCESS P = P64CurrentProcess();
    if (!(Flags & 0x100)) return -L_ENOSYS;                 /* CLONE_VM: new processes aren't made this way yet */
    PP64_THREAD t = NewThread(P);
    if (!t) return -L_ENOMEM;
    t->Start = *R;
    t->Start.Rax = 0;
    if (Stack) t->Start.Rsp = Stack;
    t->SigMask = P64CurrentThread()->SigMask;
    if ((Flags & 0x00100000) && ParentTid && P64UserRange((ULONG_PTR)ParentTid, 4, TRUE)) *ParentTid = t->Tid;   /* CLONE_PARENT_SETTID */
    if (Flags & 0x00200000) t->ClearTid = ChildTid;                                                              /* CLONE_CHILD_CLEARTID */
    if ((Flags & 0x01000000) && ChildTid && P64UserRange((ULONG_PTR)ChildTid, 4, TRUE)) *ChildTid = t->Tid;      /* CLONE_CHILD_SETTID */
    CHAR name[24];
    _snprintf(name, sizeof(name), "px64 %.15s", P->Name);
    LONG tid = t->Tid;
    PKTHREAD k;
    /* CLONE_SETTLS: the new thread's FS base, set once it runs (KiSwapContext keeps it per thread) */
    t->Pending = (Flags & 0x80000) ? Tls : 0;
    if (!NT_SUCCESS(PsCreateSystemThread(&k, P64ChildThread, t, 8, name))) return -L_EAGAIN;
    return tid;
}

/* ------------------------------------------------------------ ending */
extern VOID P64FutexWake(PLONG Addr, LONG Count);

static VOID P64ThreadFinal(ULONG_PTR Ctx)
{
    PP64_THREAD t = (PP64_THREAD)Ctx;
    PP64_PROCESS P = t->Process;
    ExAcquireFastMutex(&P64ListLock);
    RemoveEntryList(&t->Link);
    BOOLEAN last = --P->ThreadCount == 0;
    if (last) RemoveEntryList(&P->Link);
    ExReleaseFastMutex(&P64ListLock);
    KeGetCurrentThread()->Px64Thread = NULL;
    ExFreePool(t);
    if (last) {
        DbgPrint("px64: [%u] %s ended (exit code %d)\n", P->Pid, P->Name, P->ExitCode);
        P64FileFreeAll(P);
        P64MemFree(P);
        MmAttachSpace(NULL);
        MmDeleteSpace(P->Space);
        KeSetEvent(&P->Ended, 0, FALSE);
        ExFreePool(P);                                      /* nobody waits on it yet (no wait4) */
    } else MmAttachSpace(NULL);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

VOID P64ExitThread(LONG Code, BOOLEAN Group)
{
    PP64_THREAD t = P64CurrentThread();
    if (!t) PsTerminateSystemThread(STATUS_SUCCESS);
    PP64_PROCESS P = t->Process;
    if (Group && !P->Exiting) { P->Exiting = TRUE; P->ExitCode = Code; }
    else if (P->ThreadCount == 1 && !P->Exiting) P->ExitCode = Code;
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
