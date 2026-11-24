/*
 * px64sys.c - 64-bit Linux programs' system calls (Milestone 39): the table, threads and time,
 * futexes. Files are px64file.c's, sockets and epoll px64net.c's, signals px64sig.c's, memory
 * px64mem.c's, processes px64.c's.
 */
#include "px64.h"
#ifdef __x86_64__

LONGLONG P64Clone(PP64_REGS R, ULONGLONG Flags, ULONGLONG Stack, PLONG ParentTid, PLONG ChildTid, ULONGLONG Tls);

/* ------------------------------------------------------------ futexes (keyed by the physical address,
   so private ones and ones in memory shared between processes both work) */
typedef struct _P64_WAITER { LIST_ENTRY Link; ULONG_PTR Key; PP64_THREAD Thread; BOOLEAN Woken; ULONG Bits; } P64_WAITER;
static LIST_ENTRY Waiters = { &Waiters, &Waiters };

static ULONG_PTR FutexKey(PLONG Addr)
{
    BOOLEAN w;
    PVOID k = MmQueryPage64((ULONG_PTR)Addr, &w);
    return k ? (ULONG_PTR)k : (ULONG_PTR)Addr;
}

static LONG FutexWait(PLONG Addr, LONG Val, LONGLONG TimeoutNs, ULONG Bits, BOOLEAN Absolute, BOOLEAN Realtime)
{
    if (((ULONG_PTR)Addr & 3) || !P64UserRange((ULONG_PTR)Addr, 4, FALSE)) return -L_EFAULT;
    if (!Bits) return -L_EINVAL;
    ULONGLONG deadline = 0;
    if (TimeoutNs >= 0) {
        if (Absolute) {
            LONGLONG now = (LONGLONG)P64NowNs(!Realtime);
            TimeoutNs = TimeoutNs > now ? TimeoutNs - now : 0;
        }
        deadline = P64Deadline(TimeoutNs);
    }
    P64_WAITER w;
    w.Thread = P64CurrentThread();
    w.Woken = FALSE;
    w.Bits = Bits;
    KIRQL f;
    KeRaiseIrql(DISPATCH_LEVEL, &f);
    w.Key = FutexKey(Addr);
    if (*(volatile LONG *)Addr != Val) { KeLowerIrql(f); return -L_EAGAIN; }
    InsertTailList(&Waiters, &w.Link);
    KeLowerIrql(f);
    LONG r = 0;
    for (;;) {
        if (*(volatile BOOLEAN *)&w.Woken) { r = 0; break; }
        LONG b = P64Block(deadline, TRUE);
        if (*(volatile BOOLEAN *)&w.Woken) { r = 0; break; }
        if (b) { r = b; break; }
    }
    KeRaiseIrql(DISPATCH_LEVEL, &f);
    if (!w.Woken) RemoveEntryList(&w.Link);
    else r = 0;
    KeLowerIrql(f);
    if (!r) P64CurrentThread()->Interrupted = FALSE;
    return r;
}

static LONG FutexWake(PLONG Addr, LONG Count, ULONG Bits)
{
    KIRQL f;
    KeRaiseIrql(DISPATCH_LEVEL, &f);
    ULONG_PTR key = FutexKey(Addr);
    LONG n = 0;
    for (PLIST_ENTRY e = Waiters.Flink; e != &Waiters && n < Count;) {
        P64_WAITER *w = CONTAINING_RECORD(e, P64_WAITER, Link);
        e = e->Flink;
        if (w->Key == key && (w->Bits & Bits)) {
            RemoveEntryList(&w->Link);
            w->Woken = TRUE;
            P64WakeThread(w->Thread);
            n++;
        }
    }
    KeLowerIrql(f);
    return n;
}

VOID P64FutexWake(PLONG Addr, LONG Count) { FutexWake(Addr, Count, ~0u); }

static LONG FutexRequeue(PLONG Addr, LONG Wake, LONG Move, PLONG To)
{
    KIRQL f;
    KeRaiseIrql(DISPATCH_LEVEL, &f);
    ULONG_PTR key = FutexKey(Addr), to = FutexKey(To);
    LONG n = 0, m = 0;
    for (PLIST_ENTRY e = Waiters.Flink; e != &Waiters;) {
        P64_WAITER *w = CONTAINING_RECORD(e, P64_WAITER, Link);
        e = e->Flink;
        if (w->Key != key) continue;
        if (n < Wake) { RemoveEntryList(&w->Link); w->Woken = TRUE; P64WakeThread(w->Thread); n++; }
        else if (m < Move) { w->Key = to; m++; }
        else break;
    }
    KeLowerIrql(f);
    return n + m;
}

static LONGLONG Futex(PLONG Addr, LONG Op, LONG Val, ULONGLONG Timeout, PLONG Addr2, LONG Val3)
{
    LONG cmd = Op & 127;
    LONGLONG ns = -1;
    if ((cmd == 0 || cmd == 9) && Timeout) {
        if (!P64UserRange(Timeout, 16, FALSE)) return -L_EFAULT;
        ns = ((PLONGLONG)Timeout)[0] * 1000000000LL + ((PLONGLONG)Timeout)[1];
    }
    switch (cmd) {
    case 0: return FutexWait(Addr, Val, ns, ~0u, FALSE, FALSE);                 /* FUTEX_WAIT: a relative time */
    case 9: return FutexWait(Addr, Val, ns, (ULONG)Val3, TRUE, (Op & 256) != 0); /* FUTEX_WAIT_BITSET: an absolute one */
    case 1: return FutexWake(Addr, Val, ~0u);               /* FUTEX_WAKE */
    case 10: return FutexWake(Addr, Val, (ULONG)Val3);      /* FUTEX_WAKE_BITSET */
    case 3: case 4:                                         /* FUTEX_REQUEUE, FUTEX_CMP_REQUEUE */
        if (cmd == 4 && (!P64UserRange((ULONG_PTR)Addr, 4, FALSE) || *Addr != Val3)) return -L_EAGAIN;
        return FutexRequeue(Addr, Val, (LONG)Timeout, Addr2);
    case 5: {                                               /* FUTEX_WAKE_OP */
        if (!P64UserRange((ULONG_PTR)Addr2, 4, TRUE)) return -L_EFAULT;
        ULONG op = ((ULONG)Val3 >> 28) & 7, cmp = ((ULONG)Val3 >> 24) & 15;
        LONG oparg = ((LONG)Val3 << 8) >> 20, cmparg = ((LONG)Val3 << 20) >> 20;
        if ((ULONG)Val3 & (8u << 28)) oparg = 1 << (oparg & 31);
        LONG old = *Addr2, nv = old;
        switch (op) { case 0: nv = oparg; break; case 1: nv = old + oparg; break; case 2: nv = old | oparg; break;
                      case 3: nv = old & ~oparg; break; case 4: nv = old ^ oparg; break; }
        *Addr2 = nv;
        LONG n = FutexWake(Addr, Val, ~0u);
        BOOLEAN c = FALSE;
        switch (cmp) { case 0: c = old == cmparg; break; case 1: c = old != cmparg; break; case 2: c = old < cmparg; break;
                       case 3: c = old <= cmparg; break; case 4: c = old > cmparg; break; case 5: c = old >= cmparg; break; }
        if (c) n += FutexWake(Addr2, (LONG)Timeout, ~0u);
        return n;
    }
    }
    return -L_ENOSYS;
}

/* ------------------------------------------------------------ the rest */
static LONG Uname(PCHAR U)
{
    if (!P64UserRange((ULONG_PTR)U, 65 * 6, TRUE)) return -L_EFAULT;
    memset(U, 0, 65 * 6);
    strcpy(U, "Linux");
    strcpy(U + 65, "apexos");
    strcpy(U + 130, "6.1.0-apexos");
    strcpy(U + 195, "#1 SMP ApexOS px64");
    strcpy(U + 260, "x86_64");
    return 0;
}

static LONG ClockGet(ULONG Clock, PLONGLONG Ts)
{
    if (!P64UserRange((ULONG_PTR)Ts, 16, TRUE)) return -L_EFAULT;
    ULONGLONG ns = P64NowNs(Clock != 0 && Clock != 5 && Clock != 8 && Clock != 11);   /* REALTIME(_COARSE), TAI, BOOTTIME_ALARM... */
    Ts[0] = (LONGLONG)(ns / 1000000000ull);
    Ts[1] = (LONGLONG)(ns % 1000000000ull);
    return 0;
}

static LONG Sleep(LONGLONG Ns)
{
    if (Ns <= 0) { KeYieldExecution(); return 0; }
    ULONGLONG deadline = P64Deadline(Ns);
    for (;;) {
        LONG r = P64Block(deadline, TRUE);
        if (r == -L_ETIMEDOUT) return 0;
        if (r == -L_EINTR) return r;
    }
}

static LONGLONG Random(PUCHAR Buf, ULONGLONG Len)
{
    if (!P64UserRange((ULONG_PTR)Buf, Len, TRUE)) return -L_EFAULT;
    static ULONGLONG s = 0x9E3779B97F4A7C15ull;
    for (ULONGLONG i = 0; i < Len; i++) {
        s ^= __rdtsc();
        s ^= s << 13; s ^= s >> 7; s ^= s << 17;
        Buf[i] = (UCHAR)s;
    }
    return (LONGLONG)Len;
}

static ULONG Warned[16];
static LONGLONG Unknown(ULONG Nr)
{
    if (Nr < 512 && !(Warned[Nr / 32] & (1u << (Nr % 32)))) {
        Warned[Nr / 32] |= 1u << (Nr % 32);
        PP64_PROCESS P = P64CurrentProcess();
        DbgPrint("px64: [%u] %s: system call %u isn't there yet\n", P->Pid, P->Name, Nr);
    }
    return -L_ENOSYS;
}

static LONG Waitid(ULONG Which, ULONG Id, PUCHAR Info, ULONG Options)
{
    LONG status = 0;
    if (Info && !P64UserRange((ULONG_PTR)Info, 128, TRUE)) return -L_EFAULT;
    LONGLONG pid = P64Wait4(Which == 1 ? (LONG)Id : -1, &status, Options & 1);
    if (pid < 0) return (LONG)pid;
    if (Info) {
        memset(Info, 0, 128);
        if (pid) {
            ((PLONG)Info)[0] = 17;
            ((PLONG)Info)[2] = (status & 0x7F) ? 2 : 1;
            ((PULONG)Info)[4] = (ULONG)pid;
            ((PULONG)Info)[5] = 1000;
            ((PLONG)Info)[6] = (status & 0x7F) ? (status & 0x7F) : (status >> 8) & 0xFF;
        }
    }
    return 0;
}

/* status arguments are kernel memory here (P64Wait4 checks a program's) */
static BOOLEAN KernelPtr(PVOID P) { ULONG_PTR a = (ULONG_PTR)P; return (a >= 0x80000000ull && a < 0x100000000ull) || a >= 0xFFFF800000000000ull; }

VOID P64SystemCall(PP64_REGS R)
{
    PP64_THREAD t = P64CurrentThread();
    PP64_PROCESS P = t ? t->Process : NULL;
    if (!P) { R->Rax = (ULONGLONG)-L_ENOSYS; return; }
    if (P->Exiting) P64ExitThread(P->ExitCode, FALSE);
    ULONG nr = (ULONG)R->Rax;
    ULONGLONG a[6] = { R->Rdi, R->Rsi, R->Rdx, R->R10, R->R8, R->R9 };
    BOOLEAN handled;
    LONGLONG r = P64FileSyscall(nr, a, &handled);
    if (!handled) r = P64NetSyscall(nr, a, &handled);
    if (!handled) r = P64SigSyscall(nr, a, &handled);
    if (!handled && nr >= 1100 && nr < 1200) r = P64WinSyscall(nr, a, &handled);
    if (!handled) switch (nr) {
    case 9: r = P64Mmap(a[0], a[1], (ULONG)a[2], (ULONG)a[3], (LONG)a[4], a[5]); break;
    case 10: r = P64Mprotect(a[0], a[1], (ULONG)a[2]); break;
    case 11: r = P64Munmap(a[0], a[1]); break;
    case 12: r = P64Brk(a[0]); break;
    case 25: r = P64Mremap(a[0], a[1], a[2], (ULONG)a[3], a[4]); break;
    case 26: case 27: r = 0; break;                         /* msync, mincore */
    case 28: r = P64Madvise(a[0], a[1], (LONG)a[2]); break;
    case 149: case 150: case 151: case 152: case 325: r = 0; break;   /* mlock... */
    case 60: P64ExitThread(((LONG)a[0] & 0xFF) << 8, FALSE);
    case 231: P64ExitThread(((LONG)a[0] & 0xFF) << 8, TRUE);
    case 15: r = P64SigReturn(R); break;                   /* rt_sigreturn: every register comes back */
    case 158:                                               /* arch_prctl */
        if (a[0] == 0x1002 || a[0] == 0x1001) {             /* ARCH_SET_FS, ARCH_SET_GS */
            if (a[1] >= MM_HIGH_LIMIT) { r = -L_EPERM; break; }
            ULONG msr = a[0] == 0x1002 ? 0xC0000100u : 0xC0000101u;
            __asm__ volatile("wrmsr" :: "c"(msr), "a"((ULONG)a[1]), "d"((ULONG)(a[1] >> 32)));
            if (a[0] == 0x1002) t->FsBase = a[1]; else t->GsBase = a[1];
            r = 0;
        } else if (a[0] == 0x1003 || a[0] == 0x1004) {      /* ARCH_GET_FS, ARCH_GET_GS */
            ULONG lo, hi, msr = a[0] == 0x1003 ? 0xC0000100u : 0xC0000101u;
            __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
            r = P64UserRange(a[1], 8, TRUE) ? (*(PULONGLONG)a[1] = ((ULONGLONG)hi << 32) | lo, 0) : -L_EFAULT;
        } else r = -L_EINVAL;
        break;
    case 218: t->ClearTid = (PLONG)a[0]; r = t->Tid; break;  /* set_tid_address */
    case 273: case 334: r = nr == 334 ? -L_ENOSYS : 0; break; /* set_robust_list, rseq */
    case 274: r = -L_ENOSYS; break;                         /* get_robust_list */
    case 39: r = P->Pid; break;                             /* getpid */
    case 110: r = P->ParentPid ? P->ParentPid : 1; break;   /* getppid */
    case 186: r = t->Tid; break;                            /* gettid */
    case 102: case 104: case 107: case 108: r = 1000; break; /* getuid, getgid, geteuid, getegid */
    case 118: case 120:                                     /* getresuid, getresgid */
        for (int i = 0; i < 3; i++) if (P64UserRange(a[i], 4, TRUE)) *(PULONG)a[i] = 1000;
        r = 0;
        break;
    case 115: r = 0; break;                                 /* getgroups: none */
    case 105: case 106: case 113: case 114: case 116: case 117: case 119: case 122: case 123: r = 0; break;   /* setuid... */
    case 112: P->Sid = P->Pgid = P->Pid; r = P->Pid; break; /* setsid */
    case 109: if (!a[0] || (ULONG)a[0] == P->Pid) P->Pgid = a[1] ? (ULONG)a[1] : P->Pid; r = 0; break;   /* setpgid */
    case 121: r = (!a[0] || (ULONG)a[0] == P->Pid) ? P->Pgid : (LONGLONG)a[0]; break;   /* getpgid */
    case 124: r = P->Sid; break;                            /* getsid */
    case 111: r = P->Pgid; break;                           /* getpgrp */
    case 63: r = Uname((PCHAR)a[0]); break;
    case 228: r = ClockGet((ULONG)a[0], (PLONGLONG)a[1]); break;
    case 229:                                               /* clock_getres */
        if (a[1] && P64UserRange(a[1], 16, TRUE)) { ((PLONGLONG)a[1])[0] = 0; ((PLONGLONG)a[1])[1] = 1000; }
        r = 0;
        break;
    case 96:                                                /* gettimeofday */
        if (a[0] && P64UserRange(a[0], 16, TRUE)) { ULONGLONG ns = P64NowNs(FALSE); ((PLONGLONG)a[0])[0] = (LONGLONG)(ns / 1000000000ull); ((PLONGLONG)a[0])[1] = (LONGLONG)(ns % 1000000000ull / 1000); }
        r = 0;
        break;
    case 201:                                               /* time */
        r = (LONGLONG)(P64NowNs(FALSE) / 1000000000ull);
        if (a[0] && P64UserRange(a[0], 8, TRUE)) *(PLONGLONG)a[0] = r;
        break;
    case 35: case 230: {                                    /* nanosleep, clock_nanosleep */
        ULONGLONG ts = nr == 35 ? a[0] : a[2];
        if (!P64UserRange(ts, 16, FALSE)) { r = -L_EFAULT; break; }
        LONGLONG ns = ((PLONGLONG)ts)[0] * 1000000000LL + ((PLONGLONG)ts)[1];
        if (nr == 230 && (a[1] & 1)) ns -= (LONGLONG)P64NowNs(a[0] != 0);   /* TIMER_ABSTIME */
        r = Sleep(ns);
        break;
    }
    case 24: KeYieldExecution(); r = 0; break;              /* sched_yield */
    case 202: r = Futex((PLONG)a[0], (LONG)a[1], (LONG)a[2], a[3], (PLONG)a[4], (LONG)a[5]); break;
    case 56: r = P64Clone(R, a[0], a[1], (PLONG)a[2], (PLONG)a[3], a[4]); break;
    case 58: r = P64Clone(R, 0x100 | 0x4000 | 17, 0, NULL, NULL, 0); break;   /* vfork */
    case 57: case 435: r = -L_ENOSYS; break;                /* fork, clone3: not in px64 */
    case 59: r = P64Execve(R, (PCSTR)a[0], a[1], a[2]); if (!r) { R->Rax = 0; return; } break;
    case 322:                                               /* execveat: only the plain-path form */
        r = ((LONG)a[0] == -100 || ((PCSTR)a[1] && P64UserRange(a[1], 1, FALSE) && *(PCSTR)a[1] == '/')) ? P64Execve(R, (PCSTR)a[1], a[2], a[3]) : -L_ENOSYS;
        if (!r) { R->Rax = 0; return; }
        break;
    case 61: r = P64Wait4((LONG)a[0], (PLONG)a[1], (ULONG)a[2]); if (a[3] && P64UserRange(a[3], 144, TRUE)) memset((PVOID)a[3], 0, 144); break;
    case 247: r = Waitid((ULONG)a[0], (ULONG)a[1], (PUCHAR)a[2], (ULONG)a[3]); break;
    case 1000: P64Detach(P); r = 0; break;                  /* px64's own: daemonize (Wine's server) */
    case 302: case 97:                                      /* prlimit64, getrlimit */
        if (nr == 97 ? a[1] : a[3]) {
            PULONGLONG l = (PULONGLONG)(nr == 97 ? a[1] : a[3]);
            ULONG res = (ULONG)(nr == 97 ? a[0] : a[1]);
            if (P64UserRange((ULONG_PTR)l, 16, TRUE)) {
                l[0] = l[1] = ~0ull;
                if (res == 3) l[0] = 8ull << 20;            /* RLIMIT_STACK */
                if (res == 7) l[0] = l[1] = P64_MAX_FD;     /* RLIMIT_NOFILE */
            }
        }
        r = 0;
        break;
    case 160: r = 0; break;                                 /* setrlimit */
    case 318: r = Random((PUCHAR)a[0], a[1]); break;        /* getrandom */
    case 99: {                                              /* sysinfo */
        if (!P64UserRange(a[0], 112, TRUE)) { r = -L_EFAULT; break; }
        PULONGLONG s = (PULONGLONG)a[0];
        memset(s, 0, 112);
        s[0] = KeQueryTickCount() / 1000;
        s[4] = (ULONGLONG)MmStatistics.TotalPages * 4096;
        s[5] = (ULONGLONG)MmStatistics.FreePages * 4096;
        ((PULONG)a[0])[26] = 1;                             /* mem_unit */
        r = 0;
        break;
    }
    case 98: if (a[1] && P64UserRange(a[1], 144, TRUE)) memset((PVOID)a[1], 0, 144); r = 0; break;   /* getrusage */
    case 100:                                               /* times */
        if (a[0] && P64UserRange(a[0], 32, TRUE)) memset((PVOID)a[0], 0, 32);
        r = (LONGLONG)KeQueryTickCount() / 10;
        break;
    case 157:                                               /* prctl */
        if (a[0] == 15) {                                   /* PR_SET_NAME */
            if (P64UserRange(a[1], 16, FALSE)) { CHAR n[16]; memcpy(n, (PVOID)a[1], 15); n[15] = 0; memset(P->Name, 0, sizeof(P->Name)); strcpy(P->Name, n); }
            r = 0;
        } else if (a[0] == 16) {                            /* PR_GET_NAME */
            r = P64UserRange(a[1], 16, TRUE) ? (memcpy((PVOID)a[1], P->Name, 15), ((PCHAR)a[1])[15] = 0, 0) : -L_EFAULT;
        } else if (a[0] == 1 || a[0] == 4 || a[0] == 38 || a[0] == 36) r = 0;   /* PDEATHSIG, SET_DUMPABLE, NO_NEW_PRIVS, CHILD_SUBREAPER */
        else r = -L_EINVAL;                                 /* syscall user dispatch and the rest: not here */
        break;
    case 203: r = 0; break;                                 /* sched_setaffinity */
    case 204:                                               /* sched_getaffinity: one processor */
        if (a[1] >= 8 && P64UserRange(a[2], 8, TRUE)) { *(PULONGLONG)a[2] = 1; r = 8; } else r = -L_EINVAL;
        break;
    case 309:                                               /* getcpu */
        if (a[0] && P64UserRange(a[0], 4, TRUE)) *(PULONG)a[0] = 0;
        if (a[1] && P64UserRange(a[1], 4, TRUE)) *(PULONG)a[1] = 0;
        r = 0;
        break;
    case 141: case 140: case 142: case 143: case 144: case 145: case 146: case 147: case 148: r = nr == 140 ? 20 : 0; break;   /* priorities, scheduler */
    case 323: case 324: case 425: case 426: case 427: r = -L_ENOSYS; break;   /* userfaultfd, membarrier, io_uring */
    default: r = Unknown(nr);
    }
    UNREFERENCED_PARAMETER(KernelPtr);
    if (nr != 15) R->Rax = (ULONGLONG)r;
    if (P->Exiting) P64ExitThread(P->ExitCode, FALSE);
    if (t->Pending || t->Interrupted) P64DeliverSignals(R, &r, nr);
    if (nr != 15) R->Rax = (ULONGLONG)r;
}
#endif
