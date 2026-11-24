/*
 * px64win.c - 64-bit Linux programs' windows on the ApexOS desktop (Milestone 39): px64's own
 * system calls 1100-1107 over the host windows of apexwin/hostwin.c, for Wine's display driver
 * (ports/wine/winapex.drv). A window belongs to the process that made it and goes with it.
 *
 *   1100 info(HW_INFO *)                          the screen and its work area
 *   1101 create(x, y, w, h, flags, title)         a window (hidden), its id
 *   1102 destroy(id)
 *   1103 setpos(id, x, y, w, h, ops)              HWP_MOVE, SHOW, HIDE, RAISE
 *   1104 title(id, utf8)
 *   1105 present(id, bits, pitch, x<<32|y, w<<32|h)   a rectangle of the window's picture changed
 *   1106 wait(HW_EVENT *, max, timeout ms)        input (keys, mouse, focus...), for all its windows
 *   1107 activate(id)
 */
#include "px64.h"
#include "../../apexwin/hostwin.h"
#ifdef __x86_64__

static BOOLEAN CopyString(ULONGLONG U, PCHAR Out, ULONG Size)
{
    Out[0] = 0;
    if (!U) return TRUE;
    for (ULONG i = 0; i + 1 < Size; i++) {
        if (!P64UserRange(U + i, 1, FALSE)) return FALSE;
        Out[i] = ((PCSTR)U)[i];
        if (!Out[i]) return TRUE;
    }
    Out[Size - 1] = 0;
    return TRUE;
}

LONGLONG P64WinSyscall(ULONG Nr, ULONGLONG *A, PBOOLEAN Handled)
{
    PP64_PROCESS P = P64CurrentProcess();
    ULONG owner = P->Pid;
    *Handled = TRUE;
    switch (Nr) {
    case 1100: {
        HW_INFO i;
        HwGetInfo(&i);
        if (!P64UserRange(A[0], sizeof(i), TRUE)) return -L_EFAULT;
        memcpy((PVOID)A[0], &i, sizeof(i));
        return 0;
    }
    case 1101: {
        CHAR t[128];
        if (!CopyString(A[5], t, sizeof(t))) return -L_EFAULT;
        LONG id = HwCreate(owner, (LONG)A[0], (LONG)A[1], (LONG)A[2], (LONG)A[3], (ULONG)A[4], t);
        return id ? id : -L_ENOMEM;
    }
    case 1102: HwDestroy(owner, (LONG)A[0]); return 0;
    case 1103: HwSetPos(owner, (LONG)A[0], (LONG)A[1], (LONG)A[2], (LONG)A[3], (LONG)A[4], (ULONG)A[5]); return 0;
    case 1104: {
        CHAR t[128];
        if (!CopyString(A[1], t, sizeof(t))) return -L_EFAULT;
        HwSetTitle(owner, (LONG)A[0], t);
        return 0;
    }
    case 1105: {
        LONG x = (LONG)(A[3] >> 32), y = (LONG)A[3], w = (LONG)(A[4] >> 32), h = (LONG)A[4];
        LONG pitch = (LONG)A[2];
        if (w <= 0 || h <= 0 || x < 0 || y < 0 || pitch < w * 4 || w > 8192 || h > 8192) return -L_EINVAL;
        ULONGLONG first = A[1] + (ULONGLONG)y * pitch + (ULONGLONG)x * 4, span = (ULONGLONG)(h - 1) * pitch + (ULONGLONG)w * 4;
        if (!P64UserRange(first, span, FALSE)) return -L_EFAULT;
        HwPresent(owner, (LONG)A[0], (const ULONG *)A[1], pitch, x, y, w, h);
        return 0;
    }
    case 1106: {
        LONG max = (LONG)MIN(A[1], 64ull);
        if (max <= 0) return -L_EINVAL;
        if (!P64UserRange(A[0], (ULONGLONG)max * sizeof(HW_EVENT), TRUE)) return -L_EFAULT;
        HW_EVENT ev[64];
        LONGLONG timeout = (LONG)A[2];
        ULONGLONG deadline = timeout < 0 ? 0 : P64Deadline(timeout * 1000000);
        PP64_THREAD t = P64CurrentThread();
        for (;;) {
            LONG n = HwPoll(owner, ev, max);
            if (n) { memcpy((PVOID)A[0], ev, n * sizeof(HW_EVENT)); return n; }
            if (!timeout) return 0;
            HwSetWaiter(owner, &t->Wake);
            LONG r = P64Block(deadline, TRUE);
            HwSetWaiter(owner, NULL);
            if (r == -L_EINTR) return r;
            if (r == -L_ETIMEDOUT) return 0;
        }
    }
    case 1107: HwActivate(owner, (LONG)A[0]); return 0;
    }
    *Handled = FALSE;
    return 0;
}

VOID P64WinProcessEnded(ULONG Pid) { HwOwnerEnded(Pid); }
#endif
