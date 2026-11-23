/*
 * px64sys.c - 64-bit Linux programs' system calls (Milestone 39): the table, threads and time,
 * futexes, signals' bookkeeping. Files are px64file.c's, memory px64mem.c's.
 */
#include "px64.h"
#ifdef __x86_64__

LONGLONG P64Clone(PP64_REGS R, ULONGLONG Flags, ULONGLONG Stack, PLONG ParentTid, PLONG ChildTid, ULONGLONG Tls);

/* ------------------------------------------------------------ futexes (keyed by the physical address,
   so private ones and ones in memory shared between processes both work) */
typedef struct _P64_WAITER { LIST_ENTRY Link; ULONG_PTR Key; KEVENT Event; BOOLEAN Woken; ULONG Bits; } P64_WAITER;
static LIST_ENTRY Waiters = { &Waiters, &Waiters };

static ULONG_PTR FutexKey(PLONG Addr)
{
    BOOLEAN w;
    PVOID k = MmQueryPage64((ULONG_PTR)Addr, &w);
    return k ? (ULONG_PTR)k : (ULONG_PTR)Addr;
}

static LONG FutexWait(PLONG Addr, LONG Val, LONGLONG TimeoutNs, ULONG Bits)
{
    if (((ULONG_PTR)Addr & 3) || !P64UserRange((ULONG_PTR)Addr, 4, FALSE)) return -L_EFAULT;
    P64_WAITER w;
    KeInitializeEvent(&w.Event, NotificationEvent, FALSE);
    w.Woken = FALSE;
    w.Bits = Bits;
    KIRQL f;
    KeRaiseIrql(DISPATCH_LEVEL, &f);
    w.Key = FutexKey(Addr);
    if (*(volatile LONG *)Addr != Val) { KeLowerIrql(f); return -L_EAGAIN; }
    InsertTailList(&Waiters, &w.Link);
    KeLowerIrql(f);
    NTSTATUS st;
    if (TimeoutNs >= 0) {
        LARGE_INTEGER t;
        t.QuadPart = -(TimeoutNs / 100);
        if (t.QuadPart > -1) t.QuadPart = -1;
        st = KeWaitForSingleObject(&w.Event, UserRequest, KernelMode, FALSE, &t);
    } else st = KeWaitForSingleObject(&w.Event, UserRequest, KernelMode, FALSE, NULL);
    KeRaiseIrql(DISPATCH_LEVEL, &f);
    if (!w.Woken) RemoveEntryList(&w.Link);
    BOOLEAN woken = w.Woken;
    KeLowerIrql(f);
    if (woken) return 0;
    return st == STATUS_TIMEOUT ? -L_ETIMEDOUT : -L_EINTR;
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
            KeSetEvent(&w->Event, 0, FALSE);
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
        if (n < Wake) { RemoveEntryList(&w->Link); w->Woken = TRUE; KeSetEvent(&w->Event, 0, FALSE); n++; }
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
        if (cmd == 9) {                                     /* FUTEX_WAIT_BITSET: an absolute time */
            LONGLONG now = (LONGLONG)P64NowNs(!(Op & 256));
            ns = ns > now ? ns - now : 0;
        }
    }
    switch (cmd) {
    case 0: return FutexWait(Addr, Val, ns, ~0u);           /* FUTEX_WAIT */
    case 9: return FutexWait(Addr, Val, ns, (ULONG)Val3);   /* FUTEX_WAIT_BITSET */
    case 1: return FutexWake(Addr, Val, ~0u);               /* FUTEX_WAKE */
    case 10: return FutexWake(Addr, Val, (ULONG)Val3);      /* FUTEX_WAKE_BITSET */
    case 3: case 4:                                         /* FUTEX_REQUEUE, FUTEX_CMP_REQUEUE */
        if (cmd == 4 && (!P64UserRange((ULONG_PTR)Addr, 4, FALSE) || *Addr != Val3)) return -L_EAGAIN;
        return FutexRequeue(Addr, Val, (LONG)Timeout, Addr2);
    case 5: {                                               /* FUTEX_WAKE_OP: the common use is a plain wake of both */
        LONG n = FutexWake(Addr, Val, ~0u);
        return n + FutexWake(Addr2, (LONG)Timeout, ~0u);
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
    LARGE_INTEGER t;
    t.QuadPart = -(Ns + 99) / 100;
    if (t.QuadPart > -10000) t.QuadPart = -10000;
    KeDelayExecutionThread(KernelMode, FALSE, &t);
    return 0;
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

static ULONG Warned[8];
static LONGLONG Unknown(ULONG Nr)
{
    if (Nr < 256 && !(Warned[Nr / 32] & (1u << (Nr % 32)))) {
        Warned[Nr / 32] |= 1u << (Nr % 32);
        PP64_PROCESS P = P64CurrentProcess();
        DbgPrint("px64: [%u] %s: system call %u isn't there yet\n", P->Pid, P->Name, Nr);
    }
    return -L_ENOSYS;
}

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
    if (handled) { R->Rax = (ULONGLONG)r; return; }
    switch (nr) {
    case 9: r = P64Mmap(a[0], a[1], (ULONG)a[2], (ULONG)a[3], (LONG)a[4], a[5]); break;
    case 10: r = P64Mprotect(a[0], a[1], (ULONG)a[2]); break;
    case 11: r = P64Munmap(a[0], a[1]); break;
    case 12: r = P64Brk(a[0]); break;
    case 25: r = P64Mremap(a[0], a[1], a[2], (ULONG)a[3], a[4]); break;
    case 26: case 27: r = 0; break;                         /* msync, mincore */
    case 28: r = P64Madvise(a[0], a[1], (LONG)a[2]); break;
    case 149: case 150: case 151: case 152: r = 0; break;   /* mlock... */
    case 60: P64ExitThread((LONG)a[0] & 0xFF, FALSE);
    case 231: P64ExitThread((LONG)a[0] & 0xFF, TRUE);
    case 158:                                               /* arch_prctl */
        if (a[0] == 0x1002 || a[0] == 0x1001) {             /* ARCH_SET_FS, ARCH_SET_GS */
            ULONG msr = a[0] == 0x1002 ? 0xC0000100u : 0xC0000101u;
            __asm__ volatile("wrmsr" :: "c"(msr), "a"((ULONG)a[1]), "d"((ULONG)(a[1] >> 32)));
            r = 0;
        } else if (a[0] == 0x1003 || a[0] == 0x1004) {      /* ARCH_GET_FS, ARCH_GET_GS */
            ULONG lo, hi, msr = a[0] == 0x1003 ? 0xC0000100u : 0xC0000101u;
            __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
            r = P64UserRange(a[1], 8, TRUE) ? (*(PULONGLONG)a[1] = ((ULONGLONG)hi << 32) | lo, 0) : -L_EFAULT;
        } else r = -L_EINVAL;
        break;
    case 218: t->ClearTid = (PLONG)a[0]; r = t->Tid; break;  /* set_tid_address */
    case 273: case 334: r = nr == 334 ? -L_ENOSYS : 0; break; /* set_robust_list, rseq */
    case 39: r = P->Pid; break;                             /* getpid */
    case 110: r = P->ParentPid ? P->ParentPid : 1; break;   /* getppid */
    case 186: r = t->Tid; break;                            /* gettid */
    case 102: case 104: case 107: case 108: r = 1000; break; /* getuid, getgid, geteuid, getegid */
    case 118: case 120:                                     /* getresuid, getresgid */
        for (int i = 0; i < 3; i++) if (P64UserRange(a[i], 4, TRUE)) *(PULONG)a[i] = 1000;
        r = 0;
        break;
    case 105: case 106: case 113: case 114: case 117: case 119: r = 0; break;   /* setuid... */
    case 109: case 112: case 121: case 124: r = nr == 112 ? P->Pid : 0; break;  /* setpgid, setsid, getpgid, getsid */
    case 111: r = P->Pid; break;                            /* getpgrp */
    case 63: r = Uname((PCHAR)a[0]); break;
    case 228: r = ClockGet((ULONG)a[0], (PLONGLONG)a[1]); break;
    case 229:                                               /* clock_getres */
        if (a[1] && P64UserRange(a[1], 16, TRUE)) { ((PLONGLONG)a[1])[0] = 0; ((PLONGLONG)a[1])[1] = 1000000; }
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
        if (nr == 230 && (a[1] & 1)) ns -= (LONGLONG)P64NowNs(a[0] == 1);   /* TIMER_ABSTIME */
        r = Sleep(ns);
        break;
    }
    case 24: KeYieldExecution(); r = 0; break;              /* sched_yield */
    case 202: r = Futex((PLONG)a[0], (LONG)a[1], (LONG)a[2], a[3], (PLONG)a[4], (LONG)a[5]); break;
    case 56: r = P64Clone(R, a[0], a[1], (PLONG)a[2], (PLONG)a[3], a[4]); break;
    case 13:                                                /* rt_sigaction: kept, delivered later */
        if (a[0] == 0 || a[0] > 64 || a[0] == 9 || a[0] == 19) { r = -L_EINVAL; break; }
        if (a[2] && P64UserRange(a[2], 32, TRUE)) memcpy((PVOID)a[2], &P->Sig[a[0]], 32);
        if (a[1] && P64UserRange(a[1], 32, FALSE)) memcpy(&P->Sig[a[0]], (PVOID)a[1], 32);
        r = 0;
        break;
    case 14: {                                              /* rt_sigprocmask */
        ULONGLONG old = t->SigMask;
        if (a[1] && P64UserRange(a[1], 8, FALSE)) {
            ULONGLONG m = *(PULONGLONG)a[1] & ~((1ull << 8) | (1ull << 18));   /* SIGKILL, SIGSTOP */
            if (a[0] == 0) t->SigMask |= m; else if (a[0] == 1) t->SigMask &= ~m; else t->SigMask = m;
        }
        if (a[2] && P64UserRange(a[2], 8, TRUE)) *(PULONGLONG)a[2] = old;
        r = 0;
        break;
    }
    case 131:                                               /* sigaltstack */
        if (a[1] && P64UserRange(a[1], 24, TRUE)) { ((PULONGLONG)a[1])[0] = t->AltStack; ((PULONG)a[1])[2] = t->AltStack ? 0 : 2; ((PULONGLONG)a[1])[2] = t->AltSize; }
        if (a[0] && P64UserRange(a[0], 24, FALSE)) { t->AltStack = ((PULONGLONG)a[0])[0]; t->AltSize = ((PULONGLONG)a[0])[2]; if (((PULONG)a[0])[2] & 2) t->AltStack = 0; }
        r = 0;
        break;
    case 62: case 200: case 234:                            /* kill, tkill, tgkill: only the fatal ones for now */
        if ((nr == 62 ? a[1] : nr == 234 ? a[2] : a[1]) == 0) { r = 0; break; }
        r = 0;
        if ((nr == 62 && (ULONG)a[0] == P->Pid) || nr != 62) {
            LONG sig = (LONG)(nr == 62 ? a[1] : nr == 234 ? a[2] : a[1]);
            if (sig == 9 || sig == 6 || (sig == 15 && !P->Sig[15].Handler)) {
                DbgPrint("px64: [%u] %s: signal %d\n", P->Pid, P->Name, sig);
                P64ExitThread(128 + sig, TRUE);
            }
        }
        break;
    case 302: case 97:                                      /* prlimit64, getrlimit */
        if (nr == 97 ? a[1] : a[3]) {
            PULONGLONG l = (PULONGLONG)(nr == 97 ? a[1] : a[3]);
            ULONG res = (ULONG)(nr == 97 ? a[0] : a[1]);
            if (P64UserRange((ULONG_PTR)l, 16, TRUE)) {
                l[0] = l[1] = ~0ull;
                if (res == 3) l[0] = l[1] = 8ull << 20;     /* RLIMIT_STACK */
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
    case 100: r = (LONGLONG)KeQueryTickCount() / 10; break; /* times */
    case 157: r = 0; break;                                 /* prctl */
    case 203: r = 0; break;                                 /* sched_setaffinity */
    case 204:                                               /* sched_getaffinity: one processor */
        if (a[1] >= 8 && P64UserRange(a[2], 8, TRUE)) { *(PULONGLONG)a[2] = 1; r = 8; } else r = -L_EINVAL;
        break;
    case 141: case 140: case 142: case 143: case 144: case 145: case 146: case 147: case 148: r = 0; break;   /* priorities, scheduler */
    case 61: r = -L_ECHILD; break;                          /* wait4 */
    case 57: case 58: case 59: case 435: r = -L_ENOSYS; break;   /* fork, vfork, execve, clone3: not yet */
    default: r = Unknown(nr);
    }
    R->Rax = (ULONGLONG)r;
}
#endif
