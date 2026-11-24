/*
 * px64sig.c - 64-bit Linux programs: waiting and signals (Milestone 39). See px64.h.
 *
 * Waiting: a blocked thread sleeps on its own Wake event, with a P64_WAITENT on the wait queue
 * of each thing it waits for. Changing one of those wakes its queue; a signal wakes the thread.
 *
 * Signals are delivered the Linux x86-64 way: on the way back to the program (after a system
 * call, or at a clock tick that interrupted it) a frame goes on its stack - the return address
 * (sa_restorer), a ucontext (the registers, a pointer to the FXSAVE area, the old mask) and the
 * siginfo - and the handler runs; rt_sigreturn puts everything back from the ucontext, which the
 * handler may have changed (Wine does). Faults in the program become SIGSEGV, SIGILL, SIGFPE,
 * SIGBUS or SIGTRAP with the CPU's trap number, error code and fault address in the context.
 */
#include "px64.h"
#ifdef __x86_64__

#define SA_NOCLDSTOP 1
#define SA_SIGINFO   4
#define SA_ONSTACK   0x08000000
#define SA_RESTART   0x10000000
#define SA_NODEFER   0x40000000
#define SA_RESETHAND 0x80000000u
#define SIG_DFL 0
#define SIG_IGN 1
enum { SIGHUP = 1, SIGINT, SIGQUIT, SIGILL, SIGTRAP, SIGABRT, SIGBUS, SIGFPE, SIGKILL, SIGUSR1, SIGSEGV, SIGUSR2,
       SIGPIPE, SIGALRM, SIGTERM, SIGSTKFLT, SIGCHLD, SIGCONT, SIGSTOP, SIGTSTP, SIGTTIN, SIGTTOU, SIGURG, SIGXCPU,
       SIGXFSZ, SIGVTALRM, SIGPROF, SIGWINCH, SIGIO, SIGPWR, SIGSYS };

/* ------------------------------------------------------------ wait queues */
#define LOCK(f)   KIRQL f; KeRaiseIrql(DISPATCH_LEVEL, &f)
#define UNLOCK(f) KeLowerIrql(f)

VOID P64WqInit(P64_WQ *Q) { InitializeListHead(&Q->Head); }

VOID P64WqAdd(P64_WQ *Q, P64_WAITENT *E)
{
    E->Thread = P64CurrentThread();
    LOCK(f);
    InsertTailList(&Q->Head, &E->Link);
    UNLOCK(f);
}

VOID P64WqDel(P64_WAITENT *E)
{
    LOCK(f);
    RemoveEntryList(&E->Link);
    UNLOCK(f);
}

VOID P64WqWake(P64_WQ *Q)
{
    if (!Q || !Q->Head.Flink) return;
    LOCK(f);
    for (PLIST_ENTRY e = Q->Head.Flink; e != &Q->Head; e = e->Flink)
        KeSetEvent(&CONTAINING_RECORD(e, P64_WAITENT, Link)->Thread->Wake, 0, FALSE);
    UNLOCK(f);
}

VOID P64WakeThread(PP64_THREAD T) { KeSetEvent(&T->Wake, 0, FALSE); }

ULONGLONG P64Deadline(LONGLONG TimeoutNs)
{
    if (TimeoutNs < 0) return 0;
    return P64NowNs(TRUE) + (ULONGLONG)TimeoutNs + 1;
}

BOOLEAN P64SignalPending(PP64_THREAD T)
{
    if (!T) return FALSE;
    return (T->Pending & ~T->SigMask) != 0;
}

LONG P64Block(ULONGLONG Deadline, BOOLEAN Interruptible)
{
    PP64_THREAD t = P64CurrentThread();
    if (Interruptible && (P64SignalPending(t) || t->Process->Exiting)) { t->Interrupted = TRUE; return -L_EINTR; }
    LARGE_INTEGER to, *pto = NULL;
    if (Deadline) {
        ULONGLONG now = P64NowNs(TRUE);
        if (now >= Deadline) return -L_ETIMEDOUT;
        to.QuadPart = -(LONGLONG)((Deadline - now + 99) / 100);
        pto = &to;
    }
    KeWaitForSingleObject(&t->Wake, UserRequest, KernelMode, FALSE, pto);
    if (Interruptible && (P64SignalPending(t) || t->Process->Exiting)) { t->Interrupted = TRUE; return -L_EINTR; }
    if (Deadline && P64NowNs(TRUE) >= Deadline) return -L_ETIMEDOUT;
    return 0;
}

/* ------------------------------------------------------------ sending */
static BOOLEAN DefaultIgnored(LONG Sig)
{
    return Sig == SIGCHLD || Sig == SIGCONT || Sig == SIGURG || Sig == SIGWINCH || (Sig >= SIGSTOP && Sig <= SIGTTOU);
}

/* the whole process goes (SIGKILL, or a signal whose default is to end it) */
static VOID Terminate(PP64_PROCESS P, LONG Status)
{
    P64LockList();
    if (!P->Exiting) { P->Exiting = TRUE; P->ExitCode = Status; }
    for (PLIST_ENTRY e = P->Threads.Flink; e != &P->Threads; e = e->Flink)
        P64WakeThread(CONTAINING_RECORD(e, P64_THREAD, Link));
    P64UnlockList();
}

LONG P64SendSignal(PP64_PROCESS P, PP64_THREAD T, LONG Sig, P64_SIGINFO *Info)
{
    if (Sig < 0 || Sig > 64) return -L_EINVAL;
    if (!Sig) return 0;
    if (Sig == SIGKILL) { Terminate(P, SIGKILL); return 0; }
    ULONGLONG h = P->Sig[Sig].Handler;
    if (h == SIG_IGN || (h == SIG_DFL && DefaultIgnored(Sig))) return 0;
    P64LockList();
    if (!T) {
        /* a thread that doesn't block it, else the first one */
        for (PLIST_ENTRY e = P->Threads.Flink; e != &P->Threads; e = e->Flink) {
            PP64_THREAD c = CONTAINING_RECORD(e, P64_THREAD, Link);
            if (c->Exited) continue;
            if (!T) T = c;
            if (!(c->SigMask & P64_SIG(Sig))) { T = c; break; }
        }
    }
    if (T) {
        if (Info) T->Info[Sig] = *Info;
        else { memset(&T->Info[Sig], 0, sizeof(P64_SIGINFO)); T->Info[Sig].Signo = Sig; }
        T->Info[Sig].Signo = Sig;
        T->Pending |= P64_SIG(Sig);
        P64WakeThread(T);
    }
    P64UnlockList();
    return 0;
}

static VOID SenderInfo(P64_SIGINFO *I, LONG Sig, LONG Code)
{
    memset(I, 0, sizeof(*I));
    I->Signo = Sig;
    I->Code = Code;                                         /* SI_USER 0, SI_TKILL -6 */
    PP64_PROCESS me = P64CurrentProcess();
    I->K.Pid = me ? me->Pid : 0;
    I->K.Uid = 1000;
}

LONG P64Kill(LONG Pid, LONG Sig)
{
    PP64_PROCESS me = P64CurrentProcess();
    if (Pid == 0 || Pid == -1) Pid = (LONG)me->Pid;         /* the process group, everyone: only ourselves */
    if (Pid < 0) Pid = -Pid;
    P64LockList();
    PP64_PROCESS P = P64FindProcess((ULONG)Pid);
    P64UnlockList();
    if (!P || P->Exiting) return -L_ESRCH;
    P64_SIGINFO i;
    SenderInfo(&i, Sig, 0);
    return P64SendSignal(P, NULL, Sig, &i);
}

LONG P64Tgkill(LONG Tgid, LONG Tid, LONG Sig)
{
    P64LockList();
    PP64_THREAD t = P64FindThread(Tid);
    PP64_PROCESS P = t ? t->Process : NULL;
    P64UnlockList();
    if (!t || t->Exited || (Tgid > 0 && P->Pid != (ULONG)Tgid)) return -L_ESRCH;
    P64_SIGINFO i;
    SenderInfo(&i, Sig, -6);
    return P64SendSignal(P, t, Sig, &i);
}

/* ------------------------------------------------------------ delivering */
typedef struct {
    ULONGLONG Flags, Link;
    ULONGLONG SsSp; ULONG SsFlags, SsPad; ULONGLONG SsSize;
    ULONGLONG Gregs[23];            /* r8 r9 r10 r11 r12 r13 r14 r15 rdi rsi rbp rbx rdx rax rcx rsp rip eflags csgsfs err trapno oldmask cr2 */
    ULONGLONG FpState;
    ULONGLONG Reserved1[8];
    ULONGLONG SigMask;
} L_UCONTEXT;                       /* the kernel's struct ucontext (x86-64), 304 bytes */

static UCHAR FxBuf[512] __attribute__((aligned(16)));                 /* px64 runs on one processor, interrupts mostly on: */
static FAST_MUTEX FxLock;                                   /* the buffer is guarded */
static BOOLEAN FxReady;

static VOID FxLockAcquire(VOID)
{
    if (!FxReady) { ExInitializeFastMutex(&FxLock); FxReady = TRUE; }
    ExAcquireFastMutex(&FxLock);
}

static BOOLEAN BuildFrame(PP64_THREAD t, PP64_REGS R, LONG Sig, P64_SIGINFO *Info, P64_SIGACTION *Act,
                          ULONGLONG Trap, ULONGLONG Err, ULONGLONG Cr2)
{
    ULONGLONG sp = R->Rsp;
    BOOLEAN onAlt = t->AltStack && sp > t->AltStack && sp <= t->AltStack + t->AltSize;
    if ((Act->Flags & SA_ONSTACK) && t->AltStack && !onAlt) { sp = t->AltStack + t->AltSize; onAlt = TRUE; }
    else sp -= 128;                                         /* the red zone */
    sp -= 512;
    sp &= ~63ull;
    ULONGLONG fp = sp;
    sp -= 8 + sizeof(L_UCONTEXT) + sizeof(P64_SIGINFO);
    sp &= ~15ull;
    sp -= 8;                                                /* as if called: (rsp + 8) % 16 == 0 */
    if (!P64UserRange(sp, fp + 512 - sp, TRUE)) return FALSE;
    L_UCONTEXT *uc = (L_UCONTEXT *)(sp + 8);
    P64_SIGINFO *si = (P64_SIGINFO *)(sp + 8 + sizeof(L_UCONTEXT));
    FxLockAcquire();
    __asm__ volatile("fxsave64 %0" : "=m"(FxBuf));
    memcpy((PVOID)fp, FxBuf, 512);
    ExReleaseFastMutex(&FxLock);
    memset(uc, 0, sizeof(*uc));
    uc->Flags = 2;                                          /* UC_SIGCONTEXT_SS */
    uc->SsSp = t->AltStack;
    uc->SsFlags = !t->AltStack ? 2 : onAlt ? 1 : 0;         /* SS_DISABLE, SS_ONSTACK */
    uc->SsSize = t->AltSize;
    ULONGLONG *g = uc->Gregs;
    g[0] = R->R8; g[1] = R->R9; g[2] = R->R10; g[3] = R->R11; g[4] = R->R12; g[5] = R->R13; g[6] = R->R14; g[7] = R->R15;
    g[8] = R->Rdi; g[9] = R->Rsi; g[10] = R->Rbp; g[11] = R->Rbx; g[12] = R->Rdx; g[13] = R->Rax; g[14] = R->Rcx;
    g[15] = R->Rsp; g[16] = R->Rip; g[17] = R->Rflags;
    g[18] = 0x5B | (0x23ull << 48);                         /* cs, gs, fs, ss */
    ULONGLONG oldMask = t->RestoreMask ? t->SavedMask : t->SigMask;
    t->RestoreMask = FALSE;
    g[19] = Err; g[20] = Trap; g[21] = oldMask; g[22] = Cr2;
    uc->FpState = fp;
    uc->SigMask = oldMask;
    *si = *Info;
    si->Signo = Sig;
    *(PULONGLONG)sp = Act->Restorer;
    R->Rip = Act->Handler;
    R->Rsp = sp;
    R->Rdi = (ULONGLONG)Sig;
    R->Rsi = (ULONGLONG)si;
    R->Rdx = (ULONGLONG)uc;
    R->Rax = 0;
    R->Rflags = (R->Rflags & ~(0x100ull | 0x400ull | 0x40000ull)) | 0x202;   /* TF, DF, AC off */
    R->Cs = 0x5B;
    R->Ss = 0x23;
    t->SigMask |= Act->Mask | ((Act->Flags & SA_NODEFER) ? 0 : P64_SIG(Sig));
    t->SigMask &= ~(P64_SIG(SIGKILL) | P64_SIG(SIGSTOP));
    if (Act->Flags & SA_RESETHAND) t->Process->Sig[Sig].Handler = SIG_DFL;
    { USHORT cw = 0x37F; ULONG mx = 0x1F80; __asm__ volatile("fninit; fldcw %0; ldmxcsr %1" :: "m"(cw), "m"(mx)); }
    return TRUE;
}

/* the system calls that start again after a handler with SA_RESTART (the others say EINTR) */
static BOOLEAN Restartable(ULONG Nr)
{
    switch (Nr) {
    case 0: case 1: case 17: case 18: case 19: case 20: case 43: case 44: case 45: case 46: case 47: case 42:
    case 61: case 202: case 288: case 295: case 296: case 299: case 307: case 72:
        return TRUE;
    }
    return FALSE;
}

static VOID Die(PP64_PROCESS P, LONG Sig, PCSTR Why, PP64_REGS R)
{
    DbgPrint("px64: [%u] %s: %s (signal %d) at %llx, rsp %llx - ending it\n", P->Pid, P->Name, Why, Sig, R->Rip, R->Rsp);
    P64ExitThread(Sig, TRUE);
}

VOID P64DeliverSignals(PP64_REGS R, LONGLONG *Ret, ULONG Nr)
{
    PP64_THREAD t = P64CurrentThread();
    PP64_PROCESS P = t->Process;
    BOOLEAN interrupted = t->Interrupted;
    t->Interrupted = FALSE;
    BOOLEAN framed = FALSE;
    for (;;) {
        ULONGLONG ready = t->Pending & ~t->SigMask;
        if (!ready) break;
        LONG sig = 1;
        while (!(ready & 1)) { ready >>= 1; sig++; }
        t->Pending &= ~P64_SIG(sig);
        P64_SIGACTION act = P->Sig[sig];
        if (act.Handler == SIG_IGN) continue;
        if (act.Handler == SIG_DFL) {
            if (DefaultIgnored(sig)) continue;
            DbgPrint("px64: [%u] %s: signal %d\n", P->Pid, P->Name, sig);
            P64ExitThread(sig, TRUE);
        }
        if (Ret && interrupted && *Ret == -L_EINTR && (act.Flags & SA_RESTART) && Restartable(Nr)) {
            R->Rip -= 2;                                    /* the syscall instruction again, with its number */
            R->Rax = Nr;
            *Ret = Nr;
        }
        if (!BuildFrame(t, R, sig, &t->Info[sig], &act, 0, 0, 0)) Die(P, SIGSEGV, "no room for a signal frame", R);
        framed = TRUE;
        break;
    }
    if (!framed && t->RestoreMask) { t->SigMask = t->SavedMask; t->RestoreMask = FALSE; }
    /* interrupted, but nothing ran: the call goes on as if nothing happened */
    if (!framed && Ret && interrupted && *Ret == -L_EINTR && Restartable(Nr)) {
        R->Rip -= 2;
        R->Rax = Nr;
        *Ret = Nr;
    }
}

LONGLONG P64SigReturn(PP64_REGS R)
{
    PP64_THREAD t = P64CurrentThread();
    L_UCONTEXT *uc = (L_UCONTEXT *)R->Rsp;
    if (!P64UserRange((ULONG_PTR)uc, sizeof(*uc), FALSE)) Die(t->Process, SIGSEGV, "rt_sigreturn without a frame", R);
    ULONGLONG *g = uc->Gregs;
    R->R8 = g[0]; R->R9 = g[1]; R->R10 = g[2]; R->R11 = g[3]; R->R12 = g[4]; R->R13 = g[5]; R->R14 = g[6]; R->R15 = g[7];
    R->Rdi = g[8]; R->Rsi = g[9]; R->Rbp = g[10]; R->Rbx = g[11]; R->Rdx = g[12]; R->Rax = g[13]; R->Rcx = g[14];
    R->Rsp = g[15]; R->Rip = g[16];
    R->Rflags = (g[17] & 0x254DD5ull) | 0x202;              /* the flags a program may set; IF stays on */
    R->Cs = 0x5B;
    R->Ss = 0x23;
    t->SigMask = uc->SigMask & ~(P64_SIG(SIGKILL) | P64_SIG(SIGSTOP));
    ULONGLONG fp = uc->FpState;
    if (fp && P64UserRange(fp, 512, FALSE)) {
        FxLockAcquire();
        memcpy(FxBuf, (PVOID)fp, 512);
        ULONG mask = *(PULONG)(FxBuf + 28);
        *(PULONG)(FxBuf + 24) &= mask ? mask : 0xFFBF;      /* reserved MXCSR bits would fault */
        __asm__ volatile("fxrstor64 %0" :: "m"(FxBuf));
        ExReleaseFastMutex(&FxLock);
    }
    return (LONGLONG)R->Rax;
}

/* a fault in the program: its signal, or the end */
BOOLEAN P64FaultSignal(PP64_REGS R, ULONG Vector, ULONGLONG ErrorCode, ULONGLONG Address)
{
    PP64_THREAD t = P64CurrentThread();
    PP64_PROCESS P = t->Process;
    LONG sig = SIGSEGV, code = 0x80;                        /* SI_KERNEL */
    ULONGLONG addr = 0;
    switch (Vector) {
    case 14: code = (ErrorCode & 1) ? 2 : 1; addr = Address; break;     /* SEGV_ACCERR, SEGV_MAPERR */
    case 0: sig = SIGFPE; code = 1; addr = R->Rip; break;  /* FPE_INTDIV */
    case 16: case 19: sig = SIGFPE; code = 7; addr = R->Rip; break;     /* FPE_FLTINV */
    case 6: sig = SIGILL; code = 2; addr = R->Rip; break;  /* ILL_ILLOPN */
    case 3: sig = SIGTRAP; code = 0x80; addr = R->Rip; break;
    case 1: sig = SIGTRAP; code = 2; addr = R->Rip; break; /* TRAP_TRACE */
    case 17: sig = SIGBUS; code = 1; addr = Address; break;
    }
    if (Vector == 14 && Address < 0x10000 && P64UserRange(R->Rip, 16, FALSE)) {
        /* a NULL pointer: what was running, for finding why */
        PUCHAR c = (PUCHAR)R->Rip;
        DbgPrint("px64: [%u] %s (tid %d): NULL access %llx at %llx: %02x %02x %02x %02x %02x %02x %02x %02x | rax %llx rbx %llx rcx %llx rdx %llx rsi %llx rdi %llx rsp %llx rbp %llx r8 %llx r9 %llx r12 %llx r13 %llx r14 %llx r15 %llx\n",
                 P->Pid, P->Name, t->Tid, Address, R->Rip, c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7],
                 R->Rax, R->Rbx, R->Rcx, R->Rdx, R->Rsi, R->Rdi, R->Rsp, R->Rbp, R->R8, R->R9, R->R12, R->R13, R->R14, R->R15);
    }
    P64_SIGACTION act = P->Sig[sig];
    if (act.Handler == SIG_DFL || act.Handler == SIG_IGN || (t->SigMask & P64_SIG(sig))) {
        DbgPrint("px64: [%u] %s: fault (vector %u, error %llx) at %llx (address %llx), rsp %llx - ending it\n",
                 P->Pid, P->Name, Vector, ErrorCode, R->Rip, Address, R->Rsp);
        return FALSE;
    }
    P64_SIGINFO i;
    memset(&i, 0, sizeof(i));
    i.Signo = sig;
    i.Code = code;
    i.Addr = addr;                                          /* si_addr */
    if (!BuildFrame(t, R, sig, &i, &act, Vector, ErrorCode, Vector == 14 ? Address : 0)) return FALSE;
    return TRUE;
}

/* ------------------------------------------------------------ the system calls */
LONGLONG P64SigSyscall(ULONG Nr, ULONGLONG *A, PBOOLEAN Handled)
{
    PP64_THREAD t = P64CurrentThread();
    PP64_PROCESS P = t->Process;
    *Handled = TRUE;
    switch (Nr) {
    case 13:                                                /* rt_sigaction */
        if (A[0] == 0 || A[0] > 64) return -L_EINVAL;
        if (A[1] && (A[0] == SIGKILL || A[0] == SIGSTOP)) return -L_EINVAL;
        if (A[2]) { if (!P64UserRange(A[2], 32, TRUE)) return -L_EFAULT; memcpy((PVOID)A[2], &P->Sig[A[0]], 32); }
        if (A[1]) {
            if (!P64UserRange(A[1], 32, FALSE)) return -L_EFAULT;
            memcpy(&P->Sig[A[0]], (PVOID)A[1], 32);
            if (P->Sig[A[0]].Handler == SIG_IGN) t->Pending &= ~P64_SIG(A[0]);
        }
        return 0;
    case 14: {                                              /* rt_sigprocmask */
        ULONGLONG old = t->SigMask;
        if (A[1]) {
            if (!P64UserRange(A[1], 8, FALSE)) return -L_EFAULT;
            ULONGLONG m = *(PULONGLONG)A[1] & ~(P64_SIG(SIGKILL) | P64_SIG(SIGSTOP));
            if (A[0] == 0) t->SigMask |= m; else if (A[0] == 1) t->SigMask &= ~m; else if (A[0] == 2) t->SigMask = m; else return -L_EINVAL;
        }
        if (A[2]) { if (!P64UserRange(A[2], 8, TRUE)) return -L_EFAULT; *(PULONGLONG)A[2] = old; }
        return 0;
    }
    case 127:                                               /* rt_sigpending */
        if (!P64UserRange(A[0], 8, TRUE)) return -L_EFAULT;
        *(PULONGLONG)A[0] = t->Pending & t->SigMask;
        return 0;
    case 131: {                                             /* sigaltstack */
        if (A[1]) {
            if (!P64UserRange(A[1], 24, TRUE)) return -L_EFAULT;
            ((PULONGLONG)A[1])[0] = t->AltStack;
            ((PULONG)A[1])[2] = t->AltStack ? 0 : 2;
            ((PULONG)A[1])[3] = 0;
            ((PULONGLONG)A[1])[2] = t->AltSize;
        }
        if (A[0]) {
            if (!P64UserRange(A[0], 24, FALSE)) return -L_EFAULT;
            if (((PULONG)A[0])[2] & 2) { t->AltStack = 0; t->AltSize = 0; }
            else { t->AltStack = ((PULONGLONG)A[0])[0]; t->AltSize = ((PULONGLONG)A[0])[2]; }
        }
        return 0;
    }
    case 130: {                                             /* rt_sigsuspend */
        if (!P64UserRange(A[0], 8, FALSE)) return -L_EFAULT;
        t->SavedMask = t->SigMask;
        t->RestoreMask = TRUE;
        t->SigMask = *(PULONGLONG)A[0] & ~(P64_SIG(SIGKILL) | P64_SIG(SIGSTOP));
        while (P64Block(0, TRUE) != -L_EINTR) {}
        t->Interrupted = FALSE;                             /* the handler runs with the suspended mask; the old one comes back after it */
        return -L_EINTR;
    }
    case 62: return P64Kill((LONG)A[0], (LONG)A[1]);       /* kill */
    case 200: return P64Tgkill(-1, (LONG)A[0], (LONG)A[1]); /* tkill */
    case 234: return P64Tgkill((LONG)A[0], (LONG)A[1], (LONG)A[2]);   /* tgkill */
    case 129: {                                             /* rt_sigqueueinfo */
        P64_SIGINFO i;
        if (!P64UserRange(A[2], sizeof(i), FALSE)) return -L_EFAULT;
        memcpy(&i, (PVOID)A[2], sizeof(i));
        P64LockList();
        PP64_PROCESS p = P64FindProcess((ULONG)A[0]);
        P64UnlockList();
        return p ? P64SendSignal(p, NULL, (LONG)A[1], &i) : -L_ESRCH;
    }
    }
    *Handled = FALSE;
    return 0;
}
#endif
