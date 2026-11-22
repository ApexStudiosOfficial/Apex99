/*
 * u32msg.c - user32: messages. Each thread's queue (posted messages, messages sent from other
 * threads, input, paint, timers), sending and posting, GetMessage/PeekMessage, translating
 * keys, calling window procedures in the right character set, painting, the caret, the
 * keyboard state, and DefWindowProc.
 *
 * Input arrives from the desktop as raw entries in the queue of the window's thread
 * (WM_W32_MOUSE, WM_W32_SHELLKEY, ...). They are turned into real messages when the
 * thread looks at its queue, so the window under the pointer, the focus and the capture
 * are worked out by the thread that owns them.
 */
#include "w32.h"

BYTE W32KeyState[256];
static BYTE AsyncKeys[256];
static ULONG MessageAtoms;
static struct { WCHAR Name[64]; UINT Id; } RegMsgs[256];
static FAST_MUTEX RegLock;

PW32_WND W32WindowAt(PW32_WND top, POINT screen, BOOLEAN SkipDisabled);
VOID W32ShellSized(PW32_WND w, WPARAM Flags);
VOID W32ShellActivate(PW32_WND w, BOOLEAN On);
LONG W32MenuBarHeight(PW32_WND w);
BOOL W32SetPos(PW32_WND w, HWND After, int x, int y, int cx, int cy, UINT Flags);
extern LONG ShMouseX, ShMouseY;

/* ------------------------------------------------------------ the posted queue */
static inline ULONG QCount(PW32_THREAD t) { return (t->PTail - t->PHead + W32_QUEUE) % W32_QUEUE; }

BOOL W32PostThreadMessage(PW32_THREAD t, HWND h, UINT Msg, WPARAM wp, LPARAM lp)
{
    if (!t || t->Exited) return FALSE;
    ULONG f = KiDisableInterrupts();
    /* pointer moves: only the newest one waits */
    if (Msg == WM_W32_MOUSE && wp == 0 && QCount(t)) {
        ULONG last = (t->PTail + W32_QUEUE - 1) % W32_QUEUE;
        if (t->Posted[last].message == WM_W32_MOUSE && t->Posted[last].wParam == 0 && t->Posted[last].hwnd == h) {
            t->Posted[last].pt = (POINT){ ShMouseX, ShMouseY };
            t->Posted[last].time = (DWORD)KeQueryTickCount();
            KiRestoreInterrupts(f);
            KeSetEvent(&t->QueueEvent, 0, FALSE);
            return TRUE;
        }
    }
    if (QCount(t) >= W32_QUEUE - 1) { KiRestoreInterrupts(f); W32SetLastError(ERROR_NOT_ENOUGH_QUOTA); return FALSE; }
    MSG *m = &t->Posted[t->PTail];
    m->hwnd = h;
    m->message = Msg;
    m->wParam = wp;
    m->lParam = lp;
    m->time = (DWORD)KeQueryTickCount();
    m->pt = (POINT){ ShMouseX, ShMouseY };
    t->PTail = (t->PTail + 1) % W32_QUEUE;
    KiRestoreInterrupts(f);
    KeSetEvent(&t->QueueEvent, 0, FALSE);
    return TRUE;
}

BOOL W32PostMessage(PW32_WND w, HWND h, UINT Msg, WPARAM wp, LPARAM lp)
{
    if (!w) return FALSE;
    return W32PostThreadMessage(w->Thread, h, Msg, wp, lp);
}

static VOID QRemove(PW32_THREAD t, ULONG i)
{
    ULONG f = KiDisableInterrupts();
    for (ULONG k = i; k != (t->PTail + W32_QUEUE - 1) % W32_QUEUE; k = (k + 1) % W32_QUEUE) t->Posted[k] = t->Posted[(k + 1) % W32_QUEUE];
    t->PTail = (t->PTail + W32_QUEUE - 1) % W32_QUEUE;
    KiRestoreInterrupts(f);
}

PW32_THREAD W32FindThreadById(DWORD Tid);

/* ------------------------------------------------------------ character sets */
static BOOLEAN ListHasStrings(HWND h, BOOLEAN Combo)
{
    PW32_WND w = W32WndNoErr(h);
    if (!w) return TRUE;
    DWORD od = Combo ? 0x30 /* CBS_OWNERDRAWFIXED|VARIABLE */ : 0x30 /* LBS_OWNERDRAWFIXED|VARIABLE */;
    DWORD hs = Combo ? 0x200 /* CBS_HASSTRINGS */ : 0x40 /* LBS_HASSTRINGS */;
    return !(w->Style & od) || (w->Style & hs);
}

typedef enum { CV_NONE, CV_IN, CV_OUT, CV_CHAR, CV_CREATE, CV_GETLINE, CV_LBTEXT, CV_CBTEXT } CVKIND;
static CVKIND ConvKind(HWND h, UINT Msg)
{
    switch (Msg) {
    case WM_SETTEXT: case WM_SETTINGCHANGE: case 0x001B /* WM_DEVMODECHANGE */: case 0x00C2 /* EM_REPLACESEL */: return CV_IN;
    case WM_GETTEXT: return CV_OUT;
    case WM_CHAR: case WM_SYSCHAR: case WM_DEADCHAR: case 0x0107 /* WM_SYSDEADCHAR */: case 0x0286 /* WM_IME_CHAR */: case 0x00CC /* EM_SETPASSWORDCHAR */: return CV_CHAR;
    case WM_NCCREATE: case WM_CREATE: return CV_CREATE;
    case 0x00C4 /* EM_GETLINE */: return CV_GETLINE;
    case 0x0180: case 0x0181: case 0x018C: case 0x018D: case 0x018F: case 0x01A2:   /* LB_ADD/INSERT/SELECT/DIR/FIND/FINDEXACT */
        return ListHasStrings(h, FALSE) ? CV_IN : CV_NONE;
    case 0x0189: return ListHasStrings(h, FALSE) ? CV_LBTEXT : CV_NONE;               /* LB_GETTEXT */
    case 0x0143: case 0x014A: case 0x014C: case 0x014D: case 0x0158: case 0x0145:     /* CB_ADD/INSERT/FIND/SELECT/FINDEXACT/DIR */
        return ListHasStrings(h, TRUE) ? CV_IN : CV_NONE;
    case 0x0148: return ListHasStrings(h, TRUE) ? CV_CBTEXT : CV_NONE;                /* CB_GETLBTEXT */
    }
    return CV_NONE;
}

typedef LRESULT (CALLBACK *RAWPROC)(HWND, UINT, WPARAM, LPARAM);

static WCHAR CharAtoW(UCHAR c) { CHAR a = (CHAR)c; WCHAR w = c; W32AtoW(&w, 1, &a, 1); return w; }
static UCHAR CharWtoA(WCHAR c) { CHAR a = '?'; W32WtoA(&a, 1, &c, 1); return (UCHAR)a; }

/* call a window procedure, converting the arguments from ArgsUnicode to what it wants */
LRESULT W32CallProc(WNDPROC Proc, BOOLEAN ProcUnicode, HWND h, UINT Msg, WPARAM wp, LPARAM lp, BOOLEAN ArgsUnicode)
{
    if (!Proc) return 0;
    RAWPROC p = (RAWPROC)Proc;
    if (ProcUnicode == ArgsUnicode) return p(h, Msg, wp, lp);
    CVKIND k = ConvKind(h, Msg);
    if (k == CV_NONE || ((k == CV_IN || k == CV_OUT || k == CV_GETLINE || k == CV_LBTEXT || k == CV_CBTEXT) && !lp)) return p(h, Msg, wp, lp);
    LRESULT r = 0;
    switch (k) {
    case CV_IN:
        if ((ULONG_PTR)lp < 0x10000) return p(h, Msg, wp, lp);
        if (ProcUnicode) { PWCHAR s = W32DupAtoW((LPCSTR)lp); r = p(h, Msg, wp, (LPARAM)s); W32Free(s); }
        else { PCHAR s = W32DupWtoA((LPCWSTR)lp); r = p(h, Msg, wp, (LPARAM)s); W32Free(s); }
        return r;
    case CV_CHAR:
        if (ProcUnicode) return p(h, Msg, CharAtoW((UCHAR)wp), lp);
        return p(h, Msg, CharWtoA((WCHAR)wp), lp);
    case CV_OUT: {
        ULONG n = (ULONG)wp;
        if (!n) return p(h, Msg, wp, lp);
        if (ProcUnicode) {
            PWCHAR b = W32Alloc((n + 1) * sizeof(WCHAR));
            if (!b) return 0;
            b[0] = 0;
            r = p(h, Msg, wp, (LPARAM)b);
            b[MIN((ULONG)r, n - 1)] = 0;
            W32WtoA((PCHAR)lp, n, b, -1);
            r = (LRESULT)strlen((PCHAR)lp);
            W32Free(b);
        } else {
            PCHAR b = W32Alloc(n + 1);
            if (!b) return 0;
            b[0] = 0;
            r = p(h, Msg, wp, (LPARAM)b);
            b[MIN((ULONG)r, n - 1)] = 0;
            W32AtoW((PWCHAR)lp, n, b, -1);
            r = (LRESULT)wcslen((PWCHAR)lp);
            W32Free(b);
        }
        return r;
    }
    case CV_GETLINE: {
        WORD n = *(WORD *)lp;
        if (ProcUnicode) {
            PWCHAR b = W32Alloc((n + 2) * sizeof(WCHAR));
            if (!b) return 0;
            *(WORD *)b = n;
            r = p(h, Msg, wp, (LPARAM)b);
            if (r > 0) W32WtoA((PCHAR)lp, (ULONG)r, b, (int)r);
            W32Free(b);
        } else {
            PCHAR b = W32Alloc(n + 2);
            if (!b) return 0;
            *(WORD *)b = n;
            r = p(h, Msg, wp, (LPARAM)b);
            if (r > 0) W32AtoW((PWCHAR)lp, (ULONG)r, b, (int)r);
            W32Free(b);
        }
        return r;
    }
    case CV_LBTEXT: case CV_CBTEXT: {
        UINT lenMsg = k == CV_LBTEXT ? 0x018A : 0x0149;
        LRESULT len = p(h, lenMsg, wp, 0);
        if (len < 0) return len;
        if (ProcUnicode) {
            PWCHAR b = W32Alloc((len + 1) * sizeof(WCHAR));
            if (!b) return -1;
            r = p(h, Msg, wp, (LPARAM)b);
            if (r >= 0) { b[MIN(r, len)] = 0; W32WtoA((PCHAR)lp, (ULONG)len + 1, b, -1); }
            W32Free(b);
        } else {
            PCHAR b = W32Alloc(len + 1);
            if (!b) return -1;
            r = p(h, Msg, wp, (LPARAM)b);
            if (r >= 0) { b[MIN(r, len)] = 0; W32AtoW((PWCHAR)lp, (ULONG)len + 1, b, -1); }
            W32Free(b);
        }
        return r;
    }
    case CV_CREATE: {
        CREATESTRUCTW cs;
        memcpy(&cs, (PVOID)lp, sizeof(cs));
        PVOID n = NULL, c = NULL;
        if (ProcUnicode) {
            if (cs.lpszName && (ULONG_PTR)cs.lpszName >= 0x10000) cs.lpszName = n = W32DupAtoW((LPCSTR)cs.lpszName);
            if (cs.lpszClass && (ULONG_PTR)cs.lpszClass >= 0x10000) cs.lpszClass = c = W32DupAtoW((LPCSTR)cs.lpszClass);
        } else {
            if (cs.lpszName && (ULONG_PTR)cs.lpszName >= 0x10000) cs.lpszName = (LPCWSTR)(n = W32DupWtoA(cs.lpszName));
            if (cs.lpszClass && (ULONG_PTR)cs.lpszClass >= 0x10000) cs.lpszClass = (LPCWSTR)(c = W32DupWtoA(cs.lpszClass));
        }
        r = p(h, Msg, wp, (LPARAM)&cs);
        if (n) W32Free(n);
        if (c) W32Free(c);
        return r;
    }
    default: return p(h, Msg, wp, lp);
    }
}

/* ------------------------------------------------------------ sending */
static VOID ProcessSent(PW32_THREAD t)
{
    for (;;) {
        ULONG f = KiDisableInterrupts();
        W32_SENT *s = t->Sent;
        if (s) t->Sent = s->Next;
        KiRestoreInterrupts(f);
        if (!s) return;
        PW32_WND w = W32WndNoErr(s->Msg.hwnd);
        t->InSendMessage++;
        s->Result = w ? W32CallProc(w->Proc, w->Unicode, w->Handle, s->Msg.message, s->Msg.wParam, s->Msg.lParam, s->Unicode) : 0;
        t->InSendMessage--;
        s->Done = TRUE;
        KeSetEvent(&s->DoneEvent, 0, FALSE);
    }
}

LRESULT W32SendMessageRaw(PW32_WND w, UINT Msg, WPARAM wp, LPARAM lp, BOOLEAN Unicode);
LRESULT W32SendMessage(PW32_WND w, UINT Msg, WPARAM wp, LPARAM lp, BOOLEAN Unicode)
{
    if (!w) return 0;
    PW32_THREAD cur = W32CurrentThread();
    if (!w->Thread || w->Thread == cur)
        return W32CallProc(w->Proc, w->Unicode, w->Handle, Msg, wp, lp, Unicode);
    if (!cur) {
        /* ApexOS's own threads call straight in, in the program's address space */
        PMM_SPACE old = MmAttachSpace(w->Thread->Process->Space);
        LRESULT r = W32CallProc(w->Proc, w->Unicode, w->Handle, Msg, wp, lp, Unicode);
        MmAttachSpace(old);
        return r;
    }
    /* another thread: queue it there and wait, still answering messages sent to us */
    PW32_THREAD t = w->Thread;
    if (t->Exited) return 0;
    if (t->Process != cur->Process) {
        /* another program: its memory isn't ours, so what the pointers point at goes in the pool */
        PVOID copy = NULL;
        LRESULT r = 0;
        ULONG cs = Unicode ? 2 : 1;
        if ((Msg == WM_SETTEXT || Msg == WM_SETTINGCHANGE) && lp) {
            ULONG n = (ULONG)(Unicode ? wcslen((LPCWSTR)lp) : strlen((LPCSTR)lp)) + 1;
            copy = ExAllocatePoolWithTag(NonPagedPool, n * cs, 'xM23');
            if (!copy) return 0;
            memcpy(copy, (PVOID)lp, n * cs);
            r = W32SendMessageRaw(w, Msg, wp, (LPARAM)copy, Unicode);
        } else if (Msg == WM_GETTEXT && lp && wp) {
            copy = ExAllocatePoolZero(NonPagedPool, (ULONG)wp * cs + 2, 'xM23');
            if (!copy) return 0;
            r = W32SendMessageRaw(w, Msg, wp, (LPARAM)copy, Unicode);
            memcpy((PVOID)lp, copy, (ULONG)wp * cs);
        } else if (Msg == 0x004A /* WM_COPYDATA */ && lp) {
            typedef struct { ULONG_PTR Data; DWORD Bytes; PVOID Ptr; } CDS;
            CDS *src = (CDS *)lp;
            CDS *c = ExAllocatePoolWithTag(NonPagedPool, sizeof(CDS) + src->Bytes + 1, 'xM23');
            if (!c) return 0;
            *c = *src;
            c->Ptr = c + 1;
            if (src->Bytes && src->Ptr) memcpy(c + 1, src->Ptr, src->Bytes);
            copy = c;
            r = W32SendMessageRaw(w, Msg, wp, (LPARAM)c, Unicode);
        } else return W32SendMessageRaw(w, Msg, wp, lp, Unicode);
        ExFreePool(copy);
        return r;
    }
    return W32SendMessageRaw(w, Msg, wp, lp, Unicode);
}

/* to another thread's window, as it is */
LRESULT W32SendMessageRaw(PW32_WND w, UINT Msg, WPARAM wp, LPARAM lp, BOOLEAN Unicode)
{
    PW32_THREAD cur = W32CurrentThread();
    PW32_THREAD t = w->Thread;
    if (!cur || !t || t == cur) return W32SendMessage(w, Msg, wp, lp, Unicode);
    if (t->Exited) return 0;
    W32_SENT s;
    memset(&s, 0, sizeof(s));
    s.Msg = (MSG){ w->Handle, Msg, wp, lp, (DWORD)KeQueryTickCount(), { ShMouseX, ShMouseY } };
    s.Unicode = Unicode;
    KeInitializeEvent(&s.DoneEvent, NotificationEvent, FALSE);
    ULONG f = KiDisableInterrupts();
    W32_SENT **pp = &t->Sent;
    while (*pp) pp = &(*pp)->Next;
    *pp = &s;
    KiRestoreInterrupts(f);
    KeSetEvent(&t->QueueEvent, 0, FALSE);
    while (!s.Done) {
        KeClearEvent(&cur->QueueEvent);
        ProcessSent(cur);
        if (s.Done) break;
        if (t->Exited) {
            /* it ended without answering: take ours back out */
            f = KiDisableInterrupts();
            for (pp = &t->Sent; *pp; pp = &(*pp)->Next) if (*pp == &s) { *pp = s.Next; break; }
            KiRestoreInterrupts(f);
            return 0;
        }
        ULONG which;
        PW32_OBJECT none = NULL;
        UNREFERENCED_PARAMETER(none);
        PVOID objs[2] = { &s.DoneEvent, &cur->QueueEvent };
        LARGE_INTEGER to;
        to.QuadPart = KE_MS_TO_RELATIVE(100);
        KeWaitForMultipleObjects(2, objs, WaitAny, UserRequest, KernelMode, FALSE, &to, NULL);
        UNREFERENCED_PARAMETER(which);
        W32CheckExit();
    }
    return s.Result;
}

LRESULT WINAPI user32_SendMessageW(HWND h, UINT Msg, WPARAM wp, LPARAM lp)
{
    if (h == HWND_BROADCAST) return 0;
    PW32_WND w = W32Wnd(h);
    return w ? W32SendMessage(w, Msg, wp, lp, TRUE) : 0;
}
LRESULT WINAPI user32_SendMessageA(HWND h, UINT Msg, WPARAM wp, LPARAM lp)
{
    if (h == HWND_BROADCAST) return 0;
    PW32_WND w = W32Wnd(h);
    return w ? W32SendMessage(w, Msg, wp, lp, FALSE) : 0;
}
LRESULT WINAPI user32_SendMessageTimeoutW(HWND h, UINT Msg, WPARAM wp, LPARAM lp, UINT f, UINT t, PDWORD_PTR r)
{
    UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(t);
    LRESULT x = user32_SendMessageW(h, Msg, wp, lp);
    if (r) *r = (DWORD_PTR)x;
    return 1;
}
LRESULT WINAPI user32_SendMessageTimeoutA(HWND h, UINT Msg, WPARAM wp, LPARAM lp, UINT f, UINT t, PDWORD_PTR r)
{
    UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(t);
    LRESULT x = user32_SendMessageA(h, Msg, wp, lp);
    if (r) *r = (DWORD_PTR)x;
    return 1;
}
BOOL WINAPI user32_SendNotifyMessageW(HWND h, UINT m, WPARAM w, LPARAM l)
{
    PW32_WND x = W32Wnd(h);
    if (!x) return FALSE;
    if (x->Thread == W32CurrentThread()) { W32SendMessage(x, m, w, l, TRUE); return TRUE; }
    return W32PostMessage(x, h, m, w, l);
}
BOOL WINAPI user32_SendNotifyMessageA(HWND h, UINT m, WPARAM w, LPARAM l) { return user32_SendNotifyMessageW(h, m, w, l); }
BOOL WINAPI user32_SendMessageCallbackW(HWND h, UINT m, WPARAM w, LPARAM l, PVOID cb, ULONG_PTR d)
{
    LRESULT r = user32_SendMessageW(h, m, w, l);
    if (cb) ((VOID (CALLBACK *)(HWND, UINT, ULONG_PTR, LRESULT))cb)(h, m, d, r);
    return TRUE;
}
BOOL WINAPI user32_SendMessageCallbackA(HWND h, UINT m, WPARAM w, LPARAM l, PVOID cb, ULONG_PTR d) { return user32_SendMessageCallbackW(h, m, w, l, cb, d); }
BOOL WINAPI user32_InSendMessage(VOID) { PW32_THREAD t = W32CurrentThread(); return t && t->InSendMessage > 0; }
DWORD WINAPI user32_InSendMessageEx(PVOID r) { UNREFERENCED_PARAMETER(r); return user32_InSendMessage() ? 1 : 0; }
BOOL WINAPI user32_ReplyMessage(LRESULT r) { UNREFERENCED_PARAMETER(r); return FALSE; }

static BOOL PostI(HWND h, UINT Msg, WPARAM wp, LPARAM lp, BOOLEAN Unicode)
{
    if (h == HWND_BROADCAST) {
        HWND WINAPI user32_GetWindow(HWND, UINT);
        BOOL WINAPI user32_EnumWindows(PVOID, LPARAM);
        return TRUE;
    }
    if (!h) {
        PW32_THREAD t = W32CurrentThread();
        return W32PostThreadMessage(t, NULL, Msg, wp, lp);
    }
    PW32_WND w = W32Wnd(h);
    if (!w) return FALSE;
    /* strings can't be posted; characters can (they arrive as the receiver wants them) */
    if ((Msg == WM_CHAR || Msg == WM_SYSCHAR) && Unicode != w->Unicode) wp = Unicode ? CharWtoA((WCHAR)wp) : CharAtoW((UCHAR)wp);
    return W32PostMessage(w, h, Msg, wp, lp);
}
BOOL WINAPI user32_PostMessageW(HWND h, UINT Msg, WPARAM wp, LPARAM lp) { return PostI(h, Msg, wp, lp, TRUE); }
BOOL WINAPI user32_PostMessageA(HWND h, UINT Msg, WPARAM wp, LPARAM lp) { return PostI(h, Msg, wp, lp, FALSE); }
BOOL WINAPI user32_PostThreadMessageW(DWORD Tid, UINT Msg, WPARAM wp, LPARAM lp)
{
    PW32_THREAD t = W32FindThreadById(Tid);
    if (!t) { W32SetLastError(ERROR_INVALID_THREAD_ID); return FALSE; }
    return W32PostThreadMessage(t, NULL, Msg, wp, lp);
}
BOOL WINAPI user32_PostThreadMessageA(DWORD Tid, UINT Msg, WPARAM wp, LPARAM lp) { return user32_PostThreadMessageW(Tid, Msg, wp, lp); }
VOID WINAPI user32_PostQuitMessage(int Code)
{
    PW32_THREAD t = W32CurrentThread();
    if (!t) return;
    t->QuitPosted = TRUE;
    t->QuitCode = Code;
    KeSetEvent(&t->QueueEvent, 0, FALSE);
}
CLONG WINAPI user32_BroadcastSystemMessageW(DWORD f, PDWORD r, UINT m, WPARAM w, LPARAM l) { UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(r); UNREFERENCED_PARAMETER(m); UNREFERENCED_PARAMETER(w); UNREFERENCED_PARAMETER(l); return 1; }
CLONG WINAPI user32_BroadcastSystemMessageA(DWORD f, PDWORD r, UINT m, WPARAM w, LPARAM l) { return user32_BroadcastSystemMessageW(f, r, m, w, l); }

UINT WINAPI user32_RegisterWindowMessageW(LPCWSTR Name)
{
    if (!Name) return 0;
    ExAcquireFastMutex(&RegLock);
    for (ULONG i = 0; i < MessageAtoms; i++) if (!_wcsicmp(RegMsgs[i].Name, Name)) { ExReleaseFastMutex(&RegLock); return RegMsgs[i].Id; }
    UINT id = 0;
    if (MessageAtoms < ARRAYSIZE(RegMsgs)) {
        wcsncpy(RegMsgs[MessageAtoms].Name, Name, 63);
        id = RegMsgs[MessageAtoms].Id = 0xC100 + MessageAtoms;
        MessageAtoms++;
    }
    ExReleaseFastMutex(&RegLock);
    return id;
}
UINT WINAPI user32_RegisterWindowMessageA(LPCSTR Name)
{
    WCHAR w[64];
    if (!Name) return 0;
    W32AtoW(w, 64, Name, -1);
    return user32_RegisterWindowMessageW(w);
}

/* ------------------------------------------------------------ the caret */
typedef struct {
    HWND Wnd;
    LONG X, Y, W, H;
    int Hidden;                 /* ShowCaret/HideCaret count: shown at 0 */
    BOOLEAN On;                 /* drawn right now */
    ULONGLONG Next;
} CARET;
static CARET Caret;             /* one caret for the whole system, as in Windows */
static UINT BlinkMs = 530;

static VOID CaretDraw(VOID)
{
    PW32_WND w = W32WndNoErr(Caret.Wnd);
    if (!w || !W32IsVisible(w)) return;
    HDC dc = GdiCreateWindowDc(w, TRUE, FALSE);
    if (!dc) return;
    gdi32_PatBlt(dc, Caret.X, Caret.Y, Caret.W, Caret.H, DSTINVERT);
    GdiReleaseWindowDc(dc);
    Caret.On = !Caret.On;
}
static VOID CaretOff(VOID) { if (Caret.On) CaretDraw(); }
static VOID CaretTick(PW32_THREAD t)
{
    PW32_WND w = W32WndNoErr(Caret.Wnd);
    if (!w || w->Thread != t || Caret.Hidden > 0) return;
    ULONGLONG now = KeQueryTickCount();
    if (now >= Caret.Next) { CaretDraw(); Caret.Next = now + BlinkMs; }
}
BOOL WINAPI user32_CreateCaret(HWND h, HBITMAP b, int w, int hh)
{
    PW32_WND x = W32Wnd(h);
    if (!x) return FALSE;
    CaretOff();
    Caret.Wnd = h;
    Caret.W = w > 0 ? w : 1;
    Caret.H = hh > 0 ? hh : 16;
    if ((ULONG_PTR)b > 1) {
        BITMAP bm;
        if (gdi32_GetObjectW(b, sizeof(bm), &bm)) { Caret.W = bm.bmWidth; Caret.H = bm.bmHeight; }
    }
    Caret.Hidden = 1;
    Caret.On = FALSE;
    return TRUE;
}
BOOL WINAPI user32_DestroyCaret(VOID) { CaretOff(); Caret.Wnd = NULL; return TRUE; }
BOOL WINAPI user32_ShowCaret(HWND h)
{
    if (h && h != Caret.Wnd) return FALSE;
    if (Caret.Hidden > 0 && --Caret.Hidden == 0) { if (!Caret.On) CaretDraw(); Caret.Next = KeQueryTickCount() + BlinkMs; }
    return TRUE;
}
BOOL WINAPI user32_HideCaret(HWND h)
{
    if (h && h != Caret.Wnd) return FALSE;
    if (Caret.Hidden++ == 0) CaretOff();
    return TRUE;
}
BOOL WINAPI user32_SetCaretPos(int x, int y)
{
    if (!Caret.Wnd) return FALSE;
    if (Caret.X == x && Caret.Y == y) return TRUE;
    BOOLEAN on = Caret.On;
    CaretOff();
    Caret.X = x;
    Caret.Y = y;
    if (on || Caret.Hidden <= 0) { if (Caret.Hidden <= 0) { CaretDraw(); Caret.Next = KeQueryTickCount() + BlinkMs; } }
    return TRUE;
}
BOOL WINAPI user32_GetCaretPos(LPPOINT p) { if (!p) return FALSE; p->x = Caret.X; p->y = Caret.Y; return TRUE; }
UINT WINAPI user32_GetCaretBlinkTime(VOID) { return BlinkMs; }
BOOL WINAPI user32_SetCaretBlinkTime(UINT ms) { BlinkMs = ms ? ms : 530; return TRUE; }

/* ------------------------------------------------------------ painting */
VOID W32InvalidateRect(PW32_WND w, const RECT *r, BOOL Erase)
{
    if (!w || w->Destroyed) return;
    RECT cr = { 0, 0, w->Client.right - w->Client.left, w->Client.bottom - w->Client.top }, x;
    if (r) { if (!IntersectRect(&x, r, &cr)) return; } else x = cr;
    if (RectEmpty(&x)) return;
    if (RectEmpty(&w->Update)) w->Update = x; else UnionRect(&w->Update, &x);
    if (Erase) w->UpdateErase = TRUE;
    /* children under it paint again over what the parent paints: all of what it will paint
       (the update area is one rectangle, so it may have grown past x) */
    x = w->Update;
    for (PW32_WND c = w->FirstChild; c; c = c->Next) {
        if (!(c->Style & WS_VISIBLE) || c->Destroyed) continue;
        RECT ci;
        if (!IntersectRect(&ci, &x, &c->Rect)) continue;
        RECT local = { ci.left - c->Client.left, ci.top - c->Client.top, ci.right - c->Client.left, ci.bottom - c->Client.top };
        /* the border too */
        if (memcmp(&c->Rect, &c->Client, sizeof(RECT))) c->UpdateErase = c->UpdateErase || Erase;
        W32InvalidateRect(c, &local, Erase);
        if (RectEmpty(&c->Update) && memcmp(&c->Rect, &c->Client, sizeof(RECT))) {
            /* only the non-client part was hit: repaint the frame through an empty client update */
            c->Update = (RECT){ 0, 0, 1, 1 };
        }
    }
    if (w->Thread) KeSetEvent(&w->Thread->QueueEvent, 0, FALSE);
}

VOID W32ValidateRect(PW32_WND w, const RECT *r)
{
    if (!w) return;
    if (!r) { w->Update = (RECT){ 0, 0, 0, 0 }; w->UpdateErase = FALSE; return; }
    /* a rectangle covering the update area validates it; anything less leaves it */
    if (r->left <= w->Update.left && r->top <= w->Update.top && r->right >= w->Update.right && r->bottom >= w->Update.bottom) {
        w->Update = (RECT){ 0, 0, 0, 0 };
        w->UpdateErase = FALSE;
    }
}

BOOL WINAPI user32_InvalidateRect(HWND h, const RECT *r, BOOL Erase)
{
    if (!h) return TRUE;                    /* the desktop: nothing of ours */
    PW32_WND w = W32Wnd(h);
    if (!w) return FALSE;
    W32InvalidateRect(w, r, Erase);
    return TRUE;
}
BOOL WINAPI user32_ValidateRect(HWND h, const RECT *r) { PW32_WND w = W32Wnd(h); if (!w) return FALSE; W32ValidateRect(w, r); return TRUE; }
BOOL WINAPI user32_InvalidateRgn(HWND h, HRGN rg, BOOL Erase)
{
    RECT r;
    if (!rg) return user32_InvalidateRect(h, NULL, Erase);
    if (gdi32_GetRgnBox(rg, &r) == RGN_ERROR) return FALSE;
    return user32_InvalidateRect(h, &r, Erase);
}
BOOL WINAPI user32_ValidateRgn(HWND h, HRGN rg)
{
    RECT r;
    if (!rg) return user32_ValidateRect(h, NULL);
    gdi32_GetRgnBox(rg, &r);
    return user32_ValidateRect(h, &r);
}
BOOL WINAPI user32_GetUpdateRect(HWND h, LPRECT r, BOOL Erase)
{
    PW32_WND w = W32Wnd(h);
    if (!w) return FALSE;
    if (r) *r = w->Update;
    UNREFERENCED_PARAMETER(Erase);
    return !RectEmpty(&w->Update);
}
int WINAPI user32_GetUpdateRgn(HWND h, HRGN rg, BOOL Erase)
{
    BOOL WINAPI gdi32_SetRectRgn(HRGN, int, int, int, int);
    PW32_WND w = W32Wnd(h);
    if (!w) return RGN_ERROR;
    UNREFERENCED_PARAMETER(Erase);
    gdi32_SetRectRgn(rg, w->Update.left, w->Update.top, w->Update.right, w->Update.bottom);
    return RectEmpty(&w->Update) ? NULLREGION : SIMPLEREGION;
}
int WINAPI user32_ExcludeUpdateRgn(HDC hdc, HWND h)
{
    PW32_WND w = W32Wnd(h);
    if (!w) return RGN_ERROR;
    if (!RectEmpty(&w->Update)) return gdi32_ExcludeClipRect(hdc, w->Update.left, w->Update.top, w->Update.right, w->Update.bottom);
    return SIMPLEREGION;
}

/* a DC's visible region: the client (or a part), less children and siblings in front when the styles say so */
static HRGN VisRegion(PW32_WND w, const RECT *Part, BOOLEAN Client)
{
    RECT all = Client ? (RECT){ 0, 0, w->Client.right - w->Client.left, w->Client.bottom - w->Client.top }
                      : (RECT){ 0, 0, w->Rect.right - w->Rect.left, w->Rect.bottom - w->Rect.top };
    RECT r = all;
    if (Part && !IntersectRect(&r, &all, Part)) r = (RECT){ 0, 0, 0, 0 };
    HRGN rg = gdi32_CreateRectRgn(r.left, r.top, r.right, r.bottom);
    if (!rg) return NULL;
    LONG ox = Client ? 0 : w->Client.left - w->Rect.left, oy = Client ? 0 : w->Client.top - w->Rect.top;
    if (w->Style & WS_CLIPCHILDREN)
        for (PW32_WND c = w->FirstChild; c; c = c->Next) {
            if (!(c->Style & WS_VISIBLE) || c->Destroyed) continue;
            HRGN x = gdi32_CreateRectRgn(c->Rect.left + ox, c->Rect.top + oy, c->Rect.right + ox, c->Rect.bottom + oy);
            gdi32_CombineRgn(rg, rg, x, RGN_DIFF);
            gdi32_DeleteObject(x);
        }
    /* an open drop-down list stays on top of everything else in its window */
    PW32_WND top = W32TopOf(w);
    PW32_WND ov = top && top->Top && top->Top->Overlay ? W32WndNoErr(top->Top->Overlay) : NULL;
    if (ov && ov != w && (ov->Style & WS_VISIBLE)) {
        BOOLEAN inside = FALSE;
        for (PW32_WND p = w; p; p = (p->Style & WS_CHILD) ? p->Parent : NULL) if (p == ov) inside = TRUE;
        if (!inside) {
            POINT oo = W32ClientOrigin(ov), wo = W32ClientOrigin(w);
            LONG ox2 = oo.x - (ov->Client.left - ov->Rect.left) - wo.x + (Client ? 0 : w->Client.left - w->Rect.left);
            LONG oy2 = oo.y - (ov->Client.top - ov->Rect.top) - wo.y + (Client ? 0 : w->Client.top - w->Rect.top);
            HRGN x = gdi32_CreateRectRgn(ox2, oy2, ox2 + (ov->Rect.right - ov->Rect.left), oy2 + (ov->Rect.bottom - ov->Rect.top));
            gdi32_CombineRgn(rg, rg, x, RGN_DIFF);
            gdi32_DeleteObject(x);
        }
    }
    if ((w->Style & WS_CLIPSIBLINGS) && (w->Style & WS_CHILD) && w->Parent)
        for (PW32_WND s = w->Parent->FirstChild; s && s != w; s = s->Next) {
            if (!(s->Style & WS_VISIBLE) || s->Destroyed) continue;
            /* the sibling in this window's coordinates */
            LONG bx = (Client ? w->Client.left : w->Rect.left), by = (Client ? w->Client.top : w->Rect.top);
            HRGN x = gdi32_CreateRectRgn(s->Rect.left - bx, s->Rect.top - by, s->Rect.right - bx, s->Rect.bottom - by);
            gdi32_CombineRgn(rg, rg, x, RGN_DIFF);
            gdi32_DeleteObject(x);
        }
    return rg;
}

static HDC WindowDc(PW32_WND w, BOOLEAN Client, const RECT *Part, BOOLEAN Paint)
{
    if ((w->Class->Style & (CS_OWNDC | CS_CLASSDC)) && Client && !Paint) {
        if (!w->OwnDc || !GdiDc(w->OwnDc)) w->OwnDc = GdiCreateWindowDc(w, TRUE, FALSE);
        PGDI_DC dc = GdiDc(w->OwnDc);
        if (dc) GdiSetVisRgn(dc, VisRegion(w, NULL, TRUE));
        return w->OwnDc;
    }
    if ((w->Class->Style & (CS_OWNDC | CS_CLASSDC)) && Client && Paint) {
        if (!w->OwnDc || !GdiDc(w->OwnDc)) w->OwnDc = GdiCreateWindowDc(w, TRUE, FALSE);
        PGDI_DC dc = GdiDc(w->OwnDc);
        if (dc) GdiSetVisRgn(dc, VisRegion(w, Part, TRUE));
        return w->OwnDc;
    }
    HDC h = GdiCreateWindowDc(w, Client, Paint);
    PGDI_DC dc = GdiDc(h);
    if (dc) {
        GdiSetVisRgn(dc, VisRegion(w, Part, Client));
        /* the window's font isn't the DC's: Windows starts every DC with the system font */
    }
    return h;
}

HDC WINAPI user32_GetDC(HWND h)
{
    if (!h) return gdi32_CreateCompatibleDC(NULL);          /* the screen: drawing there is dropped */
    PW32_WND w = W32Wnd(h);
    return w ? WindowDc(w, TRUE, NULL, FALSE) : NULL;
}
HDC WINAPI user32_GetWindowDC(HWND h)
{
    if (!h) return gdi32_CreateCompatibleDC(NULL);
    PW32_WND w = W32Wnd(h);
    return w ? WindowDc(w, FALSE, NULL, FALSE) : NULL;
}
HDC WINAPI user32_GetDCEx(HWND h, HRGN Clip, DWORD Flags)
{
    HDC dc = (Flags & 1 /* DCX_WINDOW */) ? user32_GetWindowDC(h) : user32_GetDC(h);
    if (dc && Clip && (Flags & 0x80 /* DCX_INTERSECTRGN */)) gdi32_SelectClipRgn(dc, Clip);
    return dc;
}
int WINAPI user32_ReleaseDC(HWND h, HDC dc)
{
    PGDI_DC d = GdiDc(dc);
    if (!d) return 0;
    PW32_WND w = h ? W32WndNoErr(h) : d->Wnd;
    if (w && w->OwnDc == dc) return 1;
    if (d->Wnd) GdiReleaseWindowDc(dc);
    else gdi32_DeleteDC(dc);
    return 1;
}
HWND WINAPI user32_WindowFromDC(HDC h) { PGDI_DC d = GdiDc(h); return d && d->Wnd ? d->Wnd->Handle : NULL; }

HDC WINAPI user32_BeginPaint(HWND h, LPPAINTSTRUCT ps)
{
    PW32_WND w = W32Wnd(h);
    if (!w || !ps) return NULL;
    memset(ps, 0, sizeof(*ps));
    RECT upd = w->Update;
    BOOLEAN erase = w->UpdateErase;
    w->Update = (RECT){ 0, 0, 0, 0 };
    w->UpdateErase = FALSE;
    w->InPaint = TRUE;
    if (Caret.Wnd == h) CaretOff();
    if (w->Style & WS_CHILD) W32NcPaint(w);
    HDC dc = WindowDc(w, TRUE, &upd, TRUE);
    ps->hdc = dc;
    ps->rcPaint = upd;
    ps->fErase = TRUE;
    if (erase && dc) ps->fErase = W32SendMessage(w, WM_ERASEBKGND, (WPARAM)dc, 0, TRUE) == 0;
    return dc;
}
BOOL WINAPI user32_EndPaint(HWND h, const PAINTSTRUCT *ps)
{
    PW32_WND w = W32WndNoErr(h);
    if (w) w->InPaint = FALSE;
    if (ps && ps->hdc) user32_ReleaseDC(h, ps->hdc);
    if (Caret.Wnd == h && Caret.Hidden <= 0) { CaretDraw(); Caret.Next = KeQueryTickCount() + BlinkMs; }
    return TRUE;
}

VOID W32UpdateWindow(PW32_WND w)
{
    if (!w || RectEmpty(&w->Update) || !W32IsVisible(w)) return;
    W32SendMessage(w, WM_PAINT, 0, 0, TRUE);
}
BOOL WINAPI user32_UpdateWindow(HWND h)
{
    PW32_WND w = W32Wnd(h);
    if (!w) return FALSE;
    W32UpdateWindow(w);
    return TRUE;
}
static VOID UpdateTree(PW32_WND w)
{
    HWND h = w->Handle;
    W32UpdateWindow(w);
    if (!W32WndNoErr(h)) return;
    for (PW32_WND c = w->FirstChild; c; c = c->Next) UpdateTree(c);
}
#define RDW_INVALIDATE 0x0001
#define RDW_ERASE 0x0004
#define RDW_VALIDATE 0x0008
#define RDW_ALLCHILDREN 0x0080
#define RDW_UPDATENOW 0x0100
#define RDW_ERASENOW 0x0200
#define RDW_FRAME 0x0400
BOOL WINAPI user32_RedrawWindow(HWND h, const RECT *r, HRGN rg, UINT Flags)
{
    PW32_WND w = h ? W32Wnd(h) : NULL;
    if (!w) return h == NULL;
    RECT box;
    if (rg && gdi32_GetRgnBox(rg, &box) != RGN_ERROR) r = &box;
    if (Flags & RDW_INVALIDATE) W32InvalidateRect(w, r, (Flags & RDW_ERASE) != 0);
    if (Flags & RDW_VALIDATE) W32ValidateRect(w, r);
    if (Flags & RDW_FRAME) W32NcPaint(w);
    if (Flags & (RDW_UPDATENOW | RDW_ERASENOW)) {
        if (Flags & RDW_ALLCHILDREN) UpdateTree(w); else W32UpdateWindow(w);
    }
    return TRUE;
}

/* scrolling a window's pixels */
int WINAPI user32_ScrollWindowEx(HWND h, int dx, int dy, const RECT *Scroll, const RECT *Clip, HRGN UpdRgn, LPRECT Upd, UINT Flags)
{
    PW32_WND w = W32Wnd(h);
    if (!w) return RGN_ERROR;
    RECT cr = { 0, 0, w->Client.right - w->Client.left, w->Client.bottom - w->Client.top };
    RECT src = Scroll ? *Scroll : cr;
    RECT clip = Clip ? *Clip : cr;
    IntersectRect(&clip, &clip, &cr);
    HDC dc = WindowDc(w, TRUE, NULL, FALSE);
    if (dc) {
        gdi32_IntersectClipRect(dc, clip.left, clip.top, clip.right, clip.bottom);
        gdi32_BitBlt(dc, src.left + dx, src.top + dy, src.right - src.left, src.bottom - src.top, dc, src.left, src.top, SRCCOPY);
        user32_ReleaseDC(h, dc);
    }
    /* what was uncovered */
    RECT u = src;
    if (dx > 0) u.right = MIN(src.right, src.left + dx);
    else if (dx < 0) u.left = MAX(src.left, src.right + dx);
    if (dy > 0) u.bottom = MIN(src.bottom, src.top + dy);
    else if (dy < 0) u.top = MAX(src.top, src.bottom + dy);
    if (!dx && !dy) u = (RECT){ 0, 0, 0, 0 };
    if (dx && dy) u = src;
    IntersectRect(&u, &u, &clip);
    if (Upd) *Upd = u;
    if (UpdRgn) { BOOL WINAPI gdi32_SetRectRgn(HRGN, int, int, int, int); gdi32_SetRectRgn(UpdRgn, u.left, u.top, u.right, u.bottom); }
    /* SW_SCROLLCHILDREN moves the children too */
    if (Flags & 1)
        for (PW32_WND c = w->FirstChild; c; c = c->Next) {
            RECT r = c->Rect;
            r.left += dx; r.right += dx; r.top += dy; r.bottom += dy;
            W32SetWindowRect(c, r, FALSE);
        }
    if (Flags & (2 | 4)) W32InvalidateRect(w, &u, (Flags & 4) != 0);     /* SW_INVALIDATE, SW_ERASE */
    /* the update area moves with the pixels */
    if (!RectEmpty(&w->Update)) { w->Update.left += dx; w->Update.right += dx; w->Update.top += dy; w->Update.bottom += dy; IntersectRect(&w->Update, &w->Update, &cr); }
    return RectEmpty(&u) ? NULLREGION : SIMPLEREGION;
}
BOOL WINAPI user32_ScrollWindow(HWND h, int dx, int dy, const RECT *Scroll, const RECT *Clip)
{
    /* ScrollWindow moves the children when no rectangle is given */
    return user32_ScrollWindowEx(h, dx, dy, Scroll, Clip, NULL, NULL, 2 | 4 | (Scroll ? 0 : 1)) != RGN_ERROR;
}
BOOL WINAPI user32_ScrollDC(HDC hdc, int dx, int dy, const RECT *Scroll, const RECT *Clip, HRGN UpdRgn, LPRECT Upd)
{
    RECT s = Scroll ? *Scroll : (RECT){ 0, 0, 0, 0 };
    if (!Scroll) { RECT WINAPI_DUMMY; UNREFERENCED_PARAMETER(WINAPI_DUMMY); int WINAPI gdi32_GetClipBox(HDC, LPRECT); gdi32_GetClipBox(hdc, &s); }
    int sv = gdi32_SaveDC(hdc);
    if (Clip) gdi32_IntersectClipRect(hdc, Clip->left, Clip->top, Clip->right, Clip->bottom);
    gdi32_BitBlt(hdc, s.left + dx, s.top + dy, s.right - s.left, s.bottom - s.top, hdc, s.left, s.top, SRCCOPY);
    gdi32_RestoreDC(hdc, sv);
    RECT u = s;
    if (dx > 0) u.right = s.left + dx; else if (dx < 0) u.left = s.right + dx;
    if (dy > 0) u.bottom = s.top + dy; else if (dy < 0) u.top = s.bottom + dy;
    if (Upd) *Upd = u;
    if (UpdRgn) { BOOL WINAPI gdi32_SetRectRgn(HRGN, int, int, int, int); gdi32_SetRectRgn(UpdRgn, u.left, u.top, u.right, u.bottom); }
    return TRUE;
}

/* ------------------------------------------------------------ timers */
UINT_PTR WINAPI user32_SetTimer(HWND h, UINT_PTR Id, UINT Ms, TIMERPROC Proc)
{
    PW32_THREAD t = W32CurrentThread();
    if (!t) return 0;
    PW32_WND w = h ? W32Wnd(h) : NULL;
    if (h && !w) return 0;
    if (w && w->Thread) t = w->Thread;
    if (Ms < 10) Ms = 10;
    W32_TIMER *slot = NULL;
    if (h) for (int i = 0; i < 32; i++) if (t->Timers[i].Used && t->Timers[i].Hwnd == h && t->Timers[i].Id == Id) slot = &t->Timers[i];
    if (!slot) for (int i = 0; i < 32; i++) if (!t->Timers[i].Used) { slot = &t->Timers[i]; break; }
    if (!slot) { W32SetLastError(ERROR_NO_SYSTEM_RESOURCES); return 0; }
    if (!h) {
        /* thread timers get their own number */
        static UINT_PTR next = 0x7000;
        Id = ++next;
    }
    slot->Hwnd = h;
    slot->Id = Id;
    slot->Elapse = Ms;
    slot->Due = KeQueryTickCount() + Ms;
    slot->Proc = (PVOID)Proc;
    slot->Used = TRUE;
    KeSetEvent(&t->QueueEvent, 0, FALSE);
    return h ? (Id ? Id : 1) : Id;
}
UINT_PTR WINAPI user32_SetCoalescableTimer(HWND h, UINT_PTR Id, UINT Ms, TIMERPROC Proc, ULONG d) { UNREFERENCED_PARAMETER(d); return user32_SetTimer(h, Id, Ms, Proc); }
BOOL WINAPI user32_KillTimer(HWND h, UINT_PTR Id)
{
    PW32_THREAD t = W32CurrentThread();
    PW32_WND w = h ? W32WndNoErr(h) : NULL;
    if (w && w->Thread) t = w->Thread;
    if (!t) return FALSE;
    for (int i = 0; i < 32; i++) if (t->Timers[i].Used && t->Timers[i].Hwnd == h && t->Timers[i].Id == Id) { t->Timers[i].Used = FALSE; return TRUE; }
    return FALSE;
}
VOID W32KillWindowTimers(PW32_WND w)
{
    PW32_THREAD t = w->Thread;
    if (!t) return;
    for (int i = 0; i < 32; i++) if (t->Timers[i].Used && t->Timers[i].Hwnd == w->Handle) t->Timers[i].Used = FALSE;
}

VOID W32ForgetWindow(PW32_WND w)
{
    PW32_THREAD t = w->Thread;
    if (!t) return;
    if (t->Focus == w->Handle) t->Focus = NULL;
    if (t->Active == w->Handle) t->Active = NULL;
    if (t->Capture == w->Handle) t->Capture = NULL;
    if (Caret.Wnd == w->Handle) { Caret.Wnd = NULL; Caret.On = FALSE; }
    if (w->OwnDc) { GdiReleaseWindowDc(w->OwnDc); w->OwnDc = NULL; }
}

/* ------------------------------------------------------------ keys */
static const UCHAR ScanToVk[128] = {
    0, VK_ESCAPE, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', VK_OEM_MINUS, VK_OEM_PLUS, VK_BACK, VK_TAB,
    'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', VK_OEM_4, VK_OEM_6, VK_RETURN, VK_LCONTROL, 'A', 'S',
    'D', 'F', 'G', 'H', 'J', 'K', 'L', VK_OEM_1, VK_OEM_7, VK_OEM_3, VK_LSHIFT, VK_OEM_5, 'Z', 'X', 'C', 'V',
    'B', 'N', 'M', VK_OEM_COMMA, VK_OEM_PERIOD, VK_OEM_2, VK_RSHIFT, VK_MULTIPLY, VK_LMENU, VK_SPACE, VK_CAPITAL, VK_F1, VK_F1 + 1, VK_F1 + 2, VK_F1 + 3, VK_F1 + 4,
    VK_F1 + 5, VK_F1 + 6, VK_F1 + 7, VK_F1 + 8, VK_F1 + 9, VK_NUMLOCK, VK_SCROLL, VK_HOME, VK_UP, VK_PRIOR, VK_SUBTRACT, VK_LEFT, VK_CLEAR, VK_RIGHT, VK_ADD, VK_END,
    VK_DOWN, VK_NEXT, VK_INSERT, VK_DELETE, 0, 0, 0xE2, VK_F1 + 10, VK_F12, 0, 0, 0, 0, 0, 0, 0,
};

UINT W32VkFromScan(USHORT Scan, BOOLEAN E0, BOOLEAN NumLock)
{
    if (E0) {
        switch (Scan) {
        case 0x1C: return VK_RETURN;
        case 0x1D: return VK_RCONTROL;
        case 0x35: return VK_DIVIDE;
        case 0x38: return VK_RMENU;
        case 0x47: return VK_HOME;
        case 0x48: return VK_UP;
        case 0x49: return VK_PRIOR;
        case 0x4B: return VK_LEFT;
        case 0x4D: return VK_RIGHT;
        case 0x4F: return VK_END;
        case 0x50: return VK_DOWN;
        case 0x51: return VK_NEXT;
        case 0x52: return VK_INSERT;
        case 0x53: return VK_DELETE;
        case 0x5B: return VK_LWIN;
        case 0x5C: return VK_RWIN;
        case 0x5D: return VK_APPS;
        case 0x37: return VK_SNAPSHOT;
        }
        return 0;
    }
    if (Scan >= 0x47 && Scan <= 0x53 && Scan != 0x4A && Scan != 0x4E && NumLock) {
        static const UCHAR pad[] = { VK_NUMPAD0 + 7, VK_NUMPAD0 + 8, VK_NUMPAD0 + 9, 0, VK_NUMPAD0 + 4, VK_NUMPAD0 + 5, VK_NUMPAD0 + 6, 0,
                                     VK_NUMPAD0 + 1, VK_NUMPAD0 + 2, VK_NUMPAD0 + 3, VK_NUMPAD0, VK_DECIMAL };
        return pad[Scan - 0x47];
    }
    return Scan < 128 ? ScanToVk[Scan] : 0;
}

static USHORT ScanFromVk(UINT vk)
{
    for (USHORT s = 1; s < 128; s++) if (ScanToVk[s] == vk) return s;
    switch (vk) {
    case VK_SHIFT: return 0x2A;
    case VK_CONTROL: return 0x1D;
    case VK_MENU: return 0x38;
    case VK_DIVIDE: return 0x35;
    }
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD0 + 9) { static const UCHAR s[] = { 0x52, 0x4F, 0x50, 0x51, 0x4B, 0x4C, 0x4D, 0x47, 0x48, 0x49 }; return s[vk - VK_NUMPAD0]; }
    return 0;
}

/* the character a key makes, on a US keyboard */
static WCHAR CharOfVk(UINT vk, BOOLEAN Shift, BOOLEAN Caps, BOOLEAN Ctrl)
{
    if (vk >= 'A' && vk <= 'Z') {
        if (Ctrl) return (WCHAR)(vk - 'A' + 1);
        return (WCHAR)((Shift != Caps) ? vk : vk + 32);
    }
    if (Ctrl) {
        switch (vk) {
        case VK_OEM_4: return 0x1B;
        case VK_OEM_6: return 0x1D;
        case VK_OEM_5: return 0x1C;
        case VK_BACK: return 0x7F;
        case VK_RETURN: return 0x0A;
        }
        return 0;
    }
    if (vk >= '0' && vk <= '9') return Shift ? (WCHAR)")!@#$%^&*("[vk - '0'] : (WCHAR)vk;
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD0 + 9) return (WCHAR)('0' + vk - VK_NUMPAD0);
    switch (vk) {
    case VK_SPACE: return ' ';
    case VK_RETURN: return '\r';
    case VK_BACK: return '\b';
    case VK_TAB: return '\t';
    case VK_ESCAPE: return 0x1B;
    case VK_OEM_MINUS: return Shift ? '_' : '-';
    case VK_OEM_PLUS: return Shift ? '+' : '=';
    case VK_OEM_4: return Shift ? '{' : '[';
    case VK_OEM_6: return Shift ? '}' : ']';
    case VK_OEM_1: return Shift ? ':' : ';';
    case VK_OEM_7: return Shift ? '"' : '\'';
    case VK_OEM_3: return Shift ? '~' : '`';
    case VK_OEM_5: return Shift ? '|' : '\\';
    case VK_OEM_COMMA: return Shift ? '<' : ',';
    case VK_OEM_PERIOD: return Shift ? '>' : '.';
    case VK_OEM_2: return Shift ? '?' : '/';
    case VK_MULTIPLY: return '*';
    case VK_ADD: return '+';
    case VK_SUBTRACT: return '-';
    case VK_DECIMAL: return '.';
    case VK_DIVIDE: return '/';
    }
    return 0;
}

static VOID SetKey(BYTE *State, UINT vk, BOOLEAN Down)
{
    if (Down) {
        if (!(State[vk] & 0x80)) State[vk] ^= 1;      /* the toggle flips on each press */
        State[vk] |= 0x80;
    } else State[vk] &= ~0x80;
    UINT generic = 0;
    if (vk == VK_LSHIFT || vk == VK_RSHIFT) generic = VK_SHIFT;
    if (vk == VK_LCONTROL || vk == VK_RCONTROL) generic = VK_CONTROL;
    if (vk == VK_LMENU || vk == VK_RMENU) generic = VK_MENU;
    if (generic) {
        BOOLEAN any = (State[generic == VK_SHIFT ? VK_LSHIFT : generic == VK_CONTROL ? VK_LCONTROL : VK_LMENU] & 0x80) ||
                      (State[generic == VK_SHIFT ? VK_RSHIFT : generic == VK_CONTROL ? VK_RCONTROL : VK_RMENU] & 0x80);
        if (any && !(State[generic] & 0x80)) State[generic] ^= 1;
        State[generic] = (State[generic] & 1) | (any ? 0x80 : 0);
    }
}

SHORT WINAPI user32_GetKeyState(int vk)
{
    vk &= 0xFF;
    BYTE s = W32KeyState[vk];
    return (SHORT)(((s & 0x80) ? 0x8000 : 0) | (s & 1));
}
SHORT WINAPI user32_GetAsyncKeyState(int vk)
{
    vk &= 0xFF;
    BYTE s = AsyncKeys[vk];
    SHORT r = (SHORT)((s & 0x80) ? 0x8000 : 0);
    if (s & 0x40) { r |= 1; AsyncKeys[vk] &= ~0x40; }    /* pressed since the last call */
    return r;
}
BOOL WINAPI user32_GetKeyboardState(PBYTE s) { if (!s) return FALSE; memcpy(s, W32KeyState, 256); return TRUE; }
BOOL WINAPI user32_SetKeyboardState(PBYTE s) { if (!s) return FALSE; memcpy(W32KeyState, s, 256); return TRUE; }

UINT WINAPI user32_MapVirtualKeyW(UINT Code, UINT Type)
{
    switch (Type) {
    case 0: return ScanFromVk(Code);                               /* MAPVK_VK_TO_VSC */
    case 1: case 3: return W32VkFromScan((USHORT)Code, FALSE, FALSE); /* MAPVK_VSC_TO_VK(_EX) */
    case 2: { WCHAR c = CharOfVk(Code, FALSE, FALSE, FALSE); return c >= 'a' && c <= 'z' ? c - 32 : c; }   /* MAPVK_VK_TO_CHAR */
    }
    return 0;
}
UINT WINAPI user32_MapVirtualKeyA(UINT c, UINT t) { return user32_MapVirtualKeyW(c, t); }
UINT WINAPI user32_MapVirtualKeyExW(UINT c, UINT t, HANDLE l) { UNREFERENCED_PARAMETER(l); return user32_MapVirtualKeyW(c, t); }
UINT WINAPI user32_MapVirtualKeyExA(UINT c, UINT t, HANDLE l) { UNREFERENCED_PARAMETER(l); return user32_MapVirtualKeyW(c, t); }
SHORT WINAPI user32_VkKeyScanW(WCHAR ch)
{
    for (UINT vk = 1; vk < 256; vk++) {
        if (CharOfVk(vk, FALSE, FALSE, FALSE) == ch) return (SHORT)vk;
        if (CharOfVk(vk, TRUE, FALSE, FALSE) == ch) return (SHORT)(vk | 0x100);
    }
    return -1;
}
SHORT WINAPI user32_VkKeyScanA(CHAR ch) { return user32_VkKeyScanW((UCHAR)ch); }
SHORT WINAPI user32_VkKeyScanExW(WCHAR ch, HANDLE l) { UNREFERENCED_PARAMETER(l); return user32_VkKeyScanW(ch); }
SHORT WINAPI user32_VkKeyScanExA(CHAR ch, HANDLE l) { UNREFERENCED_PARAMETER(l); return user32_VkKeyScanW((UCHAR)ch); }
int WINAPI user32_ToUnicode(UINT vk, UINT scan, const BYTE *st, LPWSTR out, int n, UINT f)
{
    UNREFERENCED_PARAMETER(scan); UNREFERENCED_PARAMETER(f);
    if (!st) st = W32KeyState;
    WCHAR c = CharOfVk(vk, (st[VK_SHIFT] & 0x80) != 0, (st[VK_CAPITAL] & 1) != 0, (st[VK_CONTROL] & 0x80) != 0);
    if (!c || n < 1) return 0;
    out[0] = c;
    return 1;
}
int WINAPI user32_ToUnicodeEx(UINT vk, UINT scan, const BYTE *st, LPWSTR out, int n, UINT f, HANDLE l) { UNREFERENCED_PARAMETER(l); return user32_ToUnicode(vk, scan, st, out, n, f); }
int WINAPI user32_ToAscii(UINT vk, UINT scan, const BYTE *st, LPWORD out, UINT f)
{
    WCHAR c;
    int r = user32_ToUnicode(vk, scan, st, &c, 1, f);
    if (r) *out = CharWtoA(c);
    return r;
}
int WINAPI user32_ToAsciiEx(UINT vk, UINT scan, const BYTE *st, LPWORD out, UINT f, HANDLE l) { UNREFERENCED_PARAMETER(l); return user32_ToAscii(vk, scan, st, out, f); }
int WINAPI user32_GetKeyNameTextW(LONG lp, LPWSTR out, int n)
{
    static const struct { UINT Vk; PCWSTR Name; } names[] = {
        { VK_ESCAPE, L"Esc" }, { VK_BACK, L"Backspace" }, { VK_TAB, L"Tab" }, { VK_RETURN, L"Enter" }, { VK_LCONTROL, L"Ctrl" },
        { VK_LSHIFT, L"Shift" }, { VK_RSHIFT, L"Right Shift" }, { VK_LMENU, L"Alt" }, { VK_SPACE, L"Space" }, { VK_CAPITAL, L"Caps Lock" },
        { VK_HOME, L"Home" }, { VK_END, L"End" }, { VK_PRIOR, L"Page Up" }, { VK_NEXT, L"Page Down" }, { VK_INSERT, L"Insert" },
        { VK_DELETE, L"Delete" }, { VK_UP, L"Up" }, { VK_DOWN, L"Down" }, { VK_LEFT, L"Left" }, { VK_RIGHT, L"Right" } };
    UINT vk = W32VkFromScan((USHORT)((lp >> 16) & 0xFF), (lp >> 24) & 1, FALSE);
    WCHAR buf[16];
    PCWSTR name = NULL;
    for (ULONG i = 0; i < ARRAYSIZE(names); i++) if (names[i].Vk == vk) name = names[i].Name;
    if (!name && vk >= VK_F1 && vk <= VK_F12) { W32Swprintf(buf, 16, L"F%u", vk - VK_F1 + 1); name = buf; }
    if (!name) { WCHAR c = CharOfVk(vk, TRUE, FALSE, FALSE); if (c >= 'a' && c <= 'z') c -= 32; buf[0] = c ? c : L'?'; buf[1] = 0; name = buf; }
    if (n <= 0) return 0;
    wcsncpy(out, name, n - 1);
    out[n - 1] = 0;
    return (int)wcslen(out);
}
int WINAPI user32_GetKeyNameTextA(LONG lp, LPSTR out, int n)
{
    WCHAR w[32];
    user32_GetKeyNameTextW(lp, w, 32);
    W32WtoA(out, n, w, -1);
    return (int)strlen(out);
}
HANDLE WINAPI user32_GetKeyboardLayout(DWORD t) { UNREFERENCED_PARAMETER(t); return (HANDLE)0x04090409; }
int WINAPI user32_GetKeyboardLayoutList(int n, HANDLE *l) { if (n > 0 && l) l[0] = (HANDLE)0x04090409; return 1; }
HANDLE WINAPI user32_ActivateKeyboardLayout(HANDLE l, UINT f) { UNREFERENCED_PARAMETER(l); UNREFERENCED_PARAMETER(f); return (HANDLE)0x04090409; }
HANDLE WINAPI user32_LoadKeyboardLayoutW(LPCWSTR n, UINT f) { UNREFERENCED_PARAMETER(n); UNREFERENCED_PARAMETER(f); return (HANDLE)0x04090409; }
HANDLE WINAPI user32_LoadKeyboardLayoutA(LPCSTR n, UINT f) { UNREFERENCED_PARAMETER(n); UNREFERENCED_PARAMETER(f); return (HANDLE)0x04090409; }
BOOL WINAPI user32_GetKeyboardLayoutNameW(LPWSTR n) { wcscpy(n, L"00000409"); return TRUE; }
BOOL WINAPI user32_GetKeyboardLayoutNameA(LPSTR n) { strcpy(n, "00000409"); return TRUE; }
int WINAPI user32_GetKeyboardType(int t) { return t == 0 ? 4 : t == 2 ? 12 : 0; }

/* keys the program makes up: to the active window of the program */
VOID WINAPI user32_keybd_event(BYTE vk, BYTE scan, DWORD Flags, ULONG_PTR x)
{
    UNREFERENCED_PARAMETER(x);
    PW32_THREAD t = W32CurrentThread();
    PW32_WND a = t && t->Active ? W32WndNoErr(t->Active) : NULL;
    if (!a) return;
    BOOLEAN up = (Flags & 2) != 0;
    if (!scan) scan = (BYTE)ScanFromVk(vk);
    WPARAM wp = scan | ((Flags & 1) ? 0x100 : 0) | (up ? 0x200 : 0) | 0x80000000u | ((ULONG)vk << 16);
    W32PostThreadMessage(a->Thread, a->Handle, WM_W32_SHELLKEY, wp, 0);
}
typedef struct { DWORD type; union { struct { LONG dx, dy; DWORD mouseData, dwFlags, time; ULONG_PTR extra; } mi; struct { WORD wVk, wScan; DWORD dwFlags, time; ULONG_PTR extra; } ki; }; } W32INPUT;
UINT WINAPI user32_SendInput(UINT n, W32INPUT *in, int size)
{
    UNREFERENCED_PARAMETER(size);
    for (UINT i = 0; i < n; i++) if (in[i].type == 1) user32_keybd_event((BYTE)in[i].ki.wVk, (BYTE)in[i].ki.wScan, in[i].ki.dwFlags, 0);
    return n;
}
VOID WINAPI user32_mouse_event(DWORD f, DWORD x, DWORD y, DWORD d, ULONG_PTR e) { UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(d); UNREFERENCED_PARAMETER(e); }

/* the desktop thread saw a key or a button: the async state */
VOID W32AsyncKey(UINT vk, BOOLEAN Down)
{
    if (Down && !(AsyncKeys[vk] & 0x80)) AsyncKeys[vk] |= 0x40;
    if (Down) AsyncKeys[vk] |= 0x80; else AsyncKeys[vk] &= ~0x80;
    UINT g = (vk == VK_LSHIFT || vk == VK_RSHIFT) ? VK_SHIFT : (vk == VK_LCONTROL || vk == VK_RCONTROL) ? VK_CONTROL : (vk == VK_LMENU || vk == VK_RMENU) ? VK_MENU : 0;
    if (g) { if (Down) AsyncKeys[g] |= 0xC0; else AsyncKeys[g] &= ~0x80; }
}

/* ------------------------------------------------------------ the mouse */
static HWND Hover;                  /* the window the pointer was last over */
static HWND TrackLeave;             /* TrackMouseEvent(TME_LEAVE) */

BOOL WINAPI user32_TrackMouseEvent(TRACKMOUSEEVENT *t)
{
    if (!t) return FALSE;
    if (t->dwFlags & 0x40000000) { if (TrackLeave == t->hwndTrack) TrackLeave = NULL; return TRUE; }   /* TME_CANCEL */
    if (t->dwFlags & 2) TrackLeave = t->hwndTrack;      /* TME_LEAVE */
    return TRUE;
}
BOOL WINAPI comctl32__TrackMouseEvent(TRACKMOUSEEVENT *t) { return user32_TrackMouseEvent(t); }

static WPARAM MouseKeys(VOID)
{
    WPARAM k = 0;
    if (W32KeyState[VK_LBUTTON] & 0x80) k |= MK_LBUTTON;
    if (W32KeyState[VK_RBUTTON] & 0x80) k |= MK_RBUTTON;
    if (W32KeyState[VK_MBUTTON] & 0x80) k |= MK_MBUTTON;
    if (W32KeyState[VK_SHIFT] & 0x80) k |= MK_SHIFT;
    if (W32KeyState[VK_CONTROL] & 0x80) k |= MK_CONTROL;
    return k;
}

BOOL WINAPI user32_GetCursorPos(LPPOINT p) { if (!p) return FALSE; p->x = ShMouseX; p->y = ShMouseY; return TRUE; }
BOOL WINAPI user32_GetPhysicalCursorPos(LPPOINT p) { return user32_GetCursorPos(p); }
BOOL WINAPI user32_SetCursorPos(int x, int y) { UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); return TRUE; }
static int CursorCount;
int WINAPI user32_ShowCursor(BOOL Show) { CursorCount += Show ? 1 : -1; return CursorCount; }
static HCURSOR CurCursor;
HCURSOR WINAPI user32_SetCursor(HCURSOR c) { HCURSOR o = CurCursor; CurCursor = c; return o; }
HCURSOR WINAPI user32_GetCursor(VOID) { return CurCursor; }
static RECT ClipCur;
BOOL WINAPI user32_ClipCursor(const RECT *r) { if (r) ClipCur = *r; else ClipCur = (RECT){ 0, 0, 0, 0 }; return TRUE; }
BOOL WINAPI user32_GetClipCursor(LPRECT r) { if (!r) return FALSE; *r = RectEmpty(&ClipCur) ? (RECT){ 0, 0, Apxw.Width, Apxw.Height } : ClipCur; return TRUE; }
typedef struct { DWORD cbSize, flags; HCURSOR hCursor; POINT ptScreenPos; } CURSORINFO;
BOOL WINAPI user32_GetCursorInfo(CURSORINFO *ci) { if (!ci) return FALSE; ci->flags = CursorCount >= 0 ? 1 : 0; ci->hCursor = CurCursor; ci->ptScreenPos = (POINT){ ShMouseX, ShMouseY }; return TRUE; }
UINT WINAPI user32_GetDoubleClickTime(VOID) { return 500; }
BOOL WINAPI user32_SetDoubleClickTime(UINT t) { UNREFERENCED_PARAMETER(t); return TRUE; }
BOOL WINAPI user32_SwapMouseButton(BOOL s) { UNREFERENCED_PARAMETER(s); return FALSE; }
BOOL WINAPI user32_DragDetect(HWND h, POINT p) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(p); return FALSE; }

/* ------------------------------------------------------------ turning raw input into messages */
static BOOLEAN CookMouse(PW32_THREAD t, MSG *m)
{
    PW32_WND top = W32WndNoErr(m->hwnd);
    if (!top || top->Destroyed) return FALSE;
    POINT pt = m->pt;
    WPARAM what = m->wParam;
    int button = -1;
    BOOLEAN down = FALSE, wheel = what == 0x400;
    for (int b = 0; b < 3; b++) {
        if (what == (0x10u << b)) { button = b; down = TRUE; }
        if (what == (0x100u << b)) { button = b; down = FALSE; }
    }
    static const UINT vks[3] = { VK_LBUTTON, VK_RBUTTON, VK_MBUTTON };
    if (button >= 0) SetKey(W32KeyState, vks[button], down);
    t->LastMessagePos = pt;
    if (wheel) {
        PW32_WND f = t->Focus ? W32WndNoErr(t->Focus) : NULL;
        if (!f) f = top;
        if (!pt.x && !pt.y) pt = (POINT){ ShMouseX, ShMouseY };
        *m = (MSG){ f->Handle, WM_MOUSEWHEEL, MAKEWPARAM(MouseKeys(), (SHORT)m->lParam), MAKELPARAM(pt.x, pt.y), m->time, pt };
        return TRUE;
    }
    /* who gets it: the capture, or the window under the pointer */
    PW32_WND w = t->Capture ? W32WndNoErr(t->Capture) : NULL;
    LRESULT hit = HTCLIENT;
    if (!w) {
        if (top->Style & WS_DISABLED) {
            /* a modal window is open: a click here only brings that forward */
            return FALSE;
        }
        w = W32WindowAt(top, pt, TRUE);
        for (int guard = 0; w && guard < 16; guard++) {
            hit = W32SendMessage(w, WM_NCHITTEST, 0, MAKELPARAM(pt.x, pt.y), TRUE);
            if (hit != (LRESULT)HTTRANSPARENT || w == top) break;
            w = w->Parent;
        }
        if (!w) return FALSE;
    }
    /* leaving a window */
    if (Hover != w->Handle) {
        HWND old = Hover;
        Hover = w->Handle;
        if (old && old == TrackLeave) {
            PW32_WND o = W32WndNoErr(old);
            TrackLeave = NULL;
            if (o) W32PostMessage(o, old, WM_MOUSELEAVE, 0, 0);
        }
    }
    POINT cp = pt;
    W32ScreenToClient(w, &cp);
    UINT msg;
    BOOLEAN client = hit == HTCLIENT || t->Capture;
    if (button < 0) msg = client ? WM_MOUSEMOVE : WM_NCMOUSEMOVE;
    else {
        static const UINT downs[3] = { WM_LBUTTONDOWN, WM_RBUTTONDOWN, WM_MBUTTONDOWN }, ups[3] = { WM_LBUTTONUP, WM_RBUTTONUP, WM_MBUTTONUP };
        msg = down ? downs[button] : ups[button];
        if (down) {
            /* a double click: the same window, soon, close by */
            W32_TOPWIN *tw = top->Top;
            ULONGLONG now = KeQueryTickCount();
            BOOLEAN dbl = tw && tw->LastClickWnd[button] == w->Handle && now - tw->LastClick[button] < 500 &&
                          ABS(tw->LastClickPt[button].x - pt.x) <= 4 && ABS(tw->LastClickPt[button].y - pt.y) <= 4;
            if (tw) {
                tw->LastClick[button] = dbl ? 0 : now;
                tw->LastClickPt[button] = pt;
                tw->LastClickWnd[button] = w->Handle;
            }
            if (dbl && ((w->Class->Style & CS_DBLCLKS) || !client)) msg += 2;   /* WM_xBUTTONDBLCLK */
        }
        if (!client) msg += WM_NCLBUTTONDOWN - WM_LBUTTONDOWN;
        /* a click activates and focuses: the window's own procedure decides about the focus */
        if (down && t->Active != top->Handle) W32Activate(top, TRUE);
    }
    if (client) *m = (MSG){ w->Handle, msg, MouseKeys(), MAKELPARAM(cp.x, cp.y), m->time, pt };
    else *m = (MSG){ w->Handle, msg, (WPARAM)hit, MAKELPARAM(pt.x, pt.y), m->time, pt };
    return TRUE;
}

static BOOLEAN CookKey(PW32_THREAD t, MSG *m)
{
    USHORT scan = m->wParam & 0xFF;
    BOOLEAN e0 = (m->wParam & 0x100) != 0, up = (m->wParam & 0x200) != 0;
    UINT vk = (m->wParam & 0x80000000u) ? (UINT)((m->wParam >> 16) & 0xFF) : W32VkFromScan(scan, e0, (W32KeyState[VK_NUMLOCK] & 1) != 0);
    if (!vk) return FALSE;
    BOOLEAN was = (W32KeyState[vk] & 0x80) != 0;
    SetKey(W32KeyState, vk, !up);
    /* the program sees the generic keys */
    UINT pvk = vk;
    if (vk == VK_LSHIFT || vk == VK_RSHIFT) pvk = VK_SHIFT;
    if (vk == VK_LCONTROL || vk == VK_RCONTROL) pvk = VK_CONTROL;
    if (vk == VK_LMENU || vk == VK_RMENU) pvk = VK_MENU;
    BOOLEAN alt = (W32KeyState[VK_MENU] & 0x80) != 0, ctrl = (W32KeyState[VK_CONTROL] & 0x80) != 0;
    LPARAM lp = 1 | ((LPARAM)scan << 16) | (e0 ? 1 << 24 : 0) | (alt ? 1 << 29 : 0) | ((was || up) ? 1 << 30 : 0) | (up ? 0x80000000u : 0);
    BOOLEAN sys = (alt && !ctrl) || pvk == VK_F1 + 9 || (pvk == VK_MENU);
    UINT msg = up ? (sys ? WM_SYSKEYUP : WM_KEYUP) : (sys ? WM_SYSKEYDOWN : WM_KEYDOWN);
    PW32_WND f = t->Focus ? W32WndNoErr(t->Focus) : NULL;
    if (!f) {
        f = t->Active ? W32WndNoErr(t->Active) : W32WndNoErr(m->hwnd);
        /* no focus: the active window gets system keys only */
        if (f && !sys) msg = up ? WM_SYSKEYUP : WM_SYSKEYDOWN;
    }
    if (!f) return FALSE;
    *m = (MSG){ f->Handle, msg, pvk, lp, m->time, { ShMouseX, ShMouseY } };
    return TRUE;
}

/* a raw entry into a message (FALSE: nothing for the program) */
static BOOLEAN Cook(PW32_THREAD t, MSG *m)
{
    switch (m->message) {
    case WM_W32_MOUSE: return CookMouse(t, m);
    case WM_W32_SHELLKEY: return CookKey(t, m);
    case WM_W32_SHELLCLOSE: {
        PW32_WND w = W32WndNoErr(m->hwnd);
        if (!w) return FALSE;
        if (w->Style & WS_DISABLED) return FALSE;
        *m = (MSG){ m->hwnd, WM_SYSCOMMAND, SC_CLOSE, 0, m->time, m->pt };
        return TRUE;
    }
    case WM_W32_SHELLSIZED: { PW32_WND w = W32WndNoErr(m->hwnd); if (w) W32ShellSized(w, m->wParam); return FALSE; }
    case WM_W32_ACTIVATE: {
        /* only if it's still so: a stale one would fight the window that took over since */
        PW32_WND w = W32WndNoErr(m->hwnd);
        if (w && (!w->Top || (ShIsActive(&w->Top->Win) && !w->Top->Win.Minimized) == (m->wParam != 0))) W32ShellActivate(w, m->wParam != 0);
        return FALSE;
    }
    case WM_W32_MENUCOMMAND: *m = (MSG){ m->hwnd, WM_COMMAND, m->wParam, 0, m->time, m->pt }; return TRUE;
    case WM_W32_WAKE: return FALSE;
    }
    return TRUE;
}

static BOOLEAN IsRaw(UINT msg) { return msg >= WM_W32_MENUCOMMAND && msg <= WM_W32_MOUSE; }

static BOOLEAN Matches(const MSG *m, HWND h, UINT Min, UINT Max)
{
    if (h && h != (HWND)-1 && m->hwnd != h) {
        /* a window filter takes its children's messages too */
        PW32_WND w = W32WndNoErr(m->hwnd);
        BOOLEAN child = FALSE;
        for (; w; w = (w->Style & WS_CHILD) ? w->Parent : NULL) if (w->Handle == h) child = TRUE;
        if (!child) return FALSE;
    }
    if (h == (HWND)-1 && m->hwnd) return FALSE;
    if (Min || Max) {
        if (Max < Min) return TRUE;
        if (m->message < Min || m->message > Max) return FALSE;
    }
    return TRUE;
}

/* a window of this thread that needs painting, parents before children */
static PW32_WND FindPaint(PW32_WND w, PW32_THREAD t, HWND Filter)
{
    if (!w || w->Destroyed || !(w->Style & WS_VISIBLE)) return NULL;
    if (w->Thread == t && !RectEmpty(&w->Update) && !w->NoRedraw && (!Filter || Filter == (HWND)-1 || w->Handle == Filter)) return w;
    for (PW32_WND c = w->FirstChild; c; c = c->Next) {
        PW32_WND p = FindPaint(c, t, Filter);
        if (p) return p;
    }
    return NULL;
}

static PW32_WND PaintTarget(PW32_THREAD t, HWND Filter)
{
    extern PW32_WND W32ThreadTop(PW32_THREAD t, ULONG Index);
    for (ULONG i = 0;; i++) {
        PW32_WND top = W32ThreadTop(t, i);
        if (!top) break;
        if (top->Top && top->Top->Win.Minimized) continue;
        PW32_WND p = FindPaint(top, t, Filter);
        if (p) return p;
    }
    return NULL;
}

/* one look at the queue; TRUE with a message */
static BOOLEAN LookOnce(PW32_THREAD t, LPMSG Out, HWND h, UINT Min, UINT Max, UINT Remove)
{
    ProcessSent(t);
    /* posted messages and input, oldest first */
    for (ULONG k = 0; ; k++) {
        ULONG f = KiDisableInterrupts();
        if (k >= QCount(t)) { KiRestoreInterrupts(f); break; }
        ULONG i = (t->PHead + k) % W32_QUEUE;
        MSG m = t->Posted[i];
        KiRestoreInterrupts(f);
        if (IsRaw(m.message)) {
            /* raw input is cooked in order, whatever the filter */
            QRemove(t, i);
            if (!Cook(t, &m)) { k--; continue; }
            /* put the cooked message back in its place */
            f = KiDisableInterrupts();
            ULONG n = QCount(t);
            if (n < W32_QUEUE - 1) {
                for (ULONG j = n; j > k; j--) t->Posted[(t->PHead + j) % W32_QUEUE] = t->Posted[(t->PHead + j - 1) % W32_QUEUE];
                t->Posted[i] = m;
                t->PTail = (t->PTail + 1) % W32_QUEUE;
            }
            KiRestoreInterrupts(f);
        }
        if (!Matches(&m, h, Min, Max)) continue;
        if (Remove & PM_REMOVE) QRemove(t, i);
        *Out = m;
        t->LastMessageTime = m.time;
        t->LastMessagePos = m.pt;
        return TRUE;
    }
    if (t->QuitPosted && Matches(&(MSG){ NULL, WM_QUIT }, h == (HWND)-1 ? NULL : NULL, Min, Max)) {
        if (Remove & PM_REMOVE) t->QuitPosted = FALSE;
        *Out = (MSG){ NULL, WM_QUIT, (WPARAM)t->QuitCode, 0, (DWORD)KeQueryTickCount(), { ShMouseX, ShMouseY } };
        return TRUE;
    }
    /* paint */
    if (!Min || (Min <= WM_PAINT && Max >= WM_PAINT) || Max < Min) {
        PW32_WND p = PaintTarget(t, h);
        if (p) {
            *Out = (MSG){ p->Handle, WM_PAINT, 0, 0, (DWORD)KeQueryTickCount(), { ShMouseX, ShMouseY } };
            return TRUE;
        }
    }
    /* timers */
    if (!Min || (Min <= WM_TIMER && Max >= WM_TIMER) || Max < Min) {
        ULONGLONG now = KeQueryTickCount();
        for (int i = 0; i < 32; i++) {
            W32_TIMER *tm = &t->Timers[i];
            if (!tm->Used || now < tm->Due) continue;
            if (h && h != (HWND)-1 && tm->Hwnd != h) continue;
            if (Remove & PM_REMOVE) tm->Due = now + tm->Elapse;
            *Out = (MSG){ tm->Hwnd, WM_TIMER, tm->Id, (LPARAM)tm->Proc, (DWORD)now, { ShMouseX, ShMouseY } };
            return TRUE;
        }
    }
    return FALSE;
}

static ULONG NextTimerMs(PW32_THREAD t)
{
    ULONGLONG now = KeQueryTickCount(), best = ~0ULL;
    for (int i = 0; i < 32; i++) if (t->Timers[i].Used && t->Timers[i].Due < best) best = t->Timers[i].Due;
    if (Caret.Wnd && Caret.Hidden <= 0) best = MIN(best, Caret.Next);
    if (best == ~0ULL) return INFINITE;
    return best <= now ? 0 : (ULONG)MIN(best - now, 0x7FFFFFFFULL);
}

BOOL W32GetMessage(LPMSG m, HWND h, UINT Min, UINT Max, UINT Remove, BOOLEAN Wait, BOOLEAN Unicode)
{
    PW32_THREAD t = W32CurrentThread();
    UNREFERENCED_PARAMETER(Unicode);
    if (!t || !m) return FALSE;
    for (;;) {
        W32CheckExit();
        KeClearEvent(&t->QueueEvent);
        CaretTick(t);
        if (LookOnce(t, m, h, Min, Max, Remove)) return TRUE;
        if (!Wait) return FALSE;
        ULONG which;
        W32WaitObjects(0, NULL, FALSE, MIN(NextTimerMs(t), 1000u), FALSE, &t->QueueEvent, &which);
    }
}

BOOL WINAPI user32_GetMessageW(LPMSG m, HWND h, UINT Min, UINT Max)
{
    if (!W32GetMessage(m, h, Min, Max, PM_REMOVE, TRUE, TRUE)) return -1;
    return m->message != WM_QUIT;
}
BOOL WINAPI user32_GetMessageA(LPMSG m, HWND h, UINT Min, UINT Max)
{
    if (!W32GetMessage(m, h, Min, Max, PM_REMOVE, TRUE, FALSE)) return -1;
    return m->message != WM_QUIT;
}
BOOL WINAPI user32_PeekMessageW(LPMSG m, HWND h, UINT Min, UINT Max, UINT Remove)
{
    BOOL r = W32GetMessage(m, h, Min, Max, Remove, FALSE, TRUE);
    if (!r) KeYieldExecution();
    return r;
}
BOOL WINAPI user32_PeekMessageA(LPMSG m, HWND h, UINT Min, UINT Max, UINT Remove) { return user32_PeekMessageW(m, h, Min, Max, Remove); }
BOOL WINAPI user32_WaitMessage(VOID)
{
    PW32_THREAD t = W32CurrentThread();
    if (!t) return FALSE;
    MSG m;
    if (W32GetMessage(&m, NULL, 0, 0, PM_NOREMOVE, FALSE, TRUE)) return TRUE;
    ULONG which;
    W32WaitObjects(0, NULL, FALSE, MIN(NextTimerMs(t), 1000u), FALSE, &t->QueueEvent, &which);
    return TRUE;
}
DWORD WINAPI user32_GetQueueStatus(UINT Flags)
{
    PW32_THREAD t = W32CurrentThread();
    if (!t) return 0;
    DWORD s = QCount(t) ? 0x0008 | 0x0007 : 0;          /* QS_POSTMESSAGE, QS_KEY|QS_MOUSE */
    if (PaintTarget(t, NULL)) s |= 0x0020;              /* QS_PAINT */
    if (NextTimerMs(t) == 0) s |= 0x0010;               /* QS_TIMER */
    if (t->Sent) s |= 0x0040;                           /* QS_SENDMESSAGE */
    return (s << 16) | (s & Flags);
}
BOOL WINAPI user32_GetInputState(VOID) { PW32_THREAD t = W32CurrentThread(); return t && QCount(t) > 0; }
DWORD WINAPI user32_GetMessagePos(VOID) { PW32_THREAD t = W32CurrentThread(); return t ? MAKELONG(t->LastMessagePos.x, t->LastMessagePos.y) : 0; }
LONG WINAPI user32_GetMessageTime(VOID) { PW32_THREAD t = W32CurrentThread(); return t ? (LONG)t->LastMessageTime : 0; }
LPARAM WINAPI user32_GetMessageExtraInfo(VOID) { return 0; }
LPARAM WINAPI user32_SetMessageExtraInfo(LPARAM l) { UNREFERENCED_PARAMETER(l); return 0; }

DWORD WINAPI user32_MsgWaitForMultipleObjectsEx(DWORD n, const HANDLE *hs, DWORD Ms, DWORD Wake, DWORD Flags)
{
    PW32_THREAD t = W32CurrentThread();
    UNREFERENCED_PARAMETER(Wake);
    if (!t) return 0xFFFFFFFF;
    PW32_OBJECT objs[64];
    ULONG k = 0;
    for (DWORD i = 0; i < n && i < 64; i++) {
        objs[k] = W32Ref(hs[i], W32H_FREE);
        if (!objs[k]) { for (ULONG j = 0; j < k; j++) W32DerefObject(objs[j]); return 0xFFFFFFFF; }
        k++;
    }
    /* something already in the queue counts */
    MSG m;
    ULONG which;
    NTSTATUS st;
    if (W32GetMessage(&m, NULL, 0, 0, PM_NOREMOVE, FALSE, TRUE)) { which = n; st = STATUS_SUCCESS; }
    else {
        KeClearEvent(&t->QueueEvent);
        st = W32WaitObjects(k, objs, (Flags & 1) != 0 /* MWMO_WAITALL */, Ms, (Flags & 2) != 0, &t->QueueEvent, &which);
    }
    for (ULONG j = 0; j < k; j++) W32DerefObject(objs[j]);
    if (st == STATUS_TIMEOUT) return 0x102;
    return which;
}
DWORD WINAPI user32_MsgWaitForMultipleObjects(DWORD n, const HANDLE *hs, BOOL All, DWORD Ms, DWORD Wake)
{
    return user32_MsgWaitForMultipleObjectsEx(n, hs, Ms, Wake, All ? 1 : 0);
}
DWORD WINAPI user32_WaitForInputIdle(HANDLE p, DWORD ms) { UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(ms); return 0; }

/* ------------------------------------------------------------ translating and dispatching */
BOOL WINAPI user32_TranslateMessage(const MSG *m)
{
    if (!m || (m->message != WM_KEYDOWN && m->message != WM_SYSKEYDOWN)) return FALSE;
    BOOLEAN shift = (W32KeyState[VK_SHIFT] & 0x80) != 0, caps = (W32KeyState[VK_CAPITAL] & 1) != 0;
    BOOLEAN ctrl = (W32KeyState[VK_CONTROL] & 0x80) != 0, alt = (W32KeyState[VK_MENU] & 0x80) != 0;
    WCHAR c = CharOfVk((UINT)m->wParam, shift, caps, ctrl && !alt);
    if (!c) return FALSE;
    PW32_WND w = W32WndNoErr(m->hwnd);
    if (!w) return FALSE;
    UINT msg = m->message == WM_SYSKEYDOWN ? WM_SYSCHAR : WM_CHAR;
    /* the receiver gets the character in its own set */
    WPARAM wp = w->Unicode ? c : CharWtoA(c);
    /* ahead of anything else waiting */
    PW32_THREAD t = w->Thread;
    ULONG f = KiDisableInterrupts();
    if (QCount(t) < W32_QUEUE - 1) {
        t->PHead = (t->PHead + W32_QUEUE - 1) % W32_QUEUE;
        t->Posted[t->PHead] = (MSG){ m->hwnd, msg, wp, m->lParam, m->time, m->pt };
    }
    KiRestoreInterrupts(f);
    return TRUE;
}

static LRESULT DispatchI(const MSG *m, BOOLEAN Unicode)
{
    if (!m) return 0;
    if (m->message == WM_TIMER && m->lParam) {
        /* a timer with its own procedure */
        TIMERPROC p = (TIMERPROC)m->lParam;
        p(m->hwnd, WM_TIMER, m->wParam, (DWORD)KeQueryTickCount());
        return 0;
    }
    if (!m->hwnd) return 0;
    PW32_WND w = W32WndNoErr(m->hwnd);
    if (!w || w->Destroyed) return 0;
    if (m->message == WM_PAINT) {
        /* a window that doesn't paint stops asking */
        LRESULT r = W32CallProc(w->Proc, w->Unicode, w->Handle, WM_PAINT, m->wParam, m->lParam, Unicode);
        w = W32WndNoErr(m->hwnd);
        if (w && !RectEmpty(&w->Update) && !w->InPaint) {
            static ULONG warned;
            if (warned++ < 4) W32LOG("W32: %p did not validate on WM_PAINT\n", m->hwnd);
            w->Update = (RECT){ 0, 0, 0, 0 };
            w->UpdateErase = FALSE;
        }
        return r;
    }
    return W32CallProc(w->Proc, w->Unicode, w->Handle, m->message, m->wParam, m->lParam, Unicode);
}
LRESULT WINAPI user32_DispatchMessageW(const MSG *m) { return DispatchI(m, TRUE); }
LRESULT WINAPI user32_DispatchMessageA(const MSG *m) { return DispatchI(m, FALSE); }

LRESULT WINAPI user32_CallWindowProcW(WNDPROC p, HWND h, UINT Msg, WPARAM wp, LPARAM lp)
{
    /* our own procedures are all Unicode; a program's is what the caller says */
    BOOLEAN pu = (ULONG_PTR)p >= MM_USER_LIMIT ? TRUE : TRUE;
    return W32CallProc(p, pu, h, Msg, wp, lp, TRUE);
}
LRESULT WINAPI user32_CallWindowProcA(WNDPROC p, HWND h, UINT Msg, WPARAM wp, LPARAM lp)
{
    BOOLEAN pu = (ULONG_PTR)p >= MM_USER_LIMIT;
    return W32CallProc(p, pu, h, Msg, wp, lp, FALSE);
}

/* hooks: accepted, never called */
HANDLE WINAPI user32_SetWindowsHookExW(int id, PVOID fn, HINSTANCE m, DWORD t) { UNREFERENCED_PARAMETER(id); UNREFERENCED_PARAMETER(fn); UNREFERENCED_PARAMETER(m); UNREFERENCED_PARAMETER(t); return (HANDLE)0x484B; }
HANDLE WINAPI user32_SetWindowsHookExA(int id, PVOID fn, HINSTANCE m, DWORD t) { return user32_SetWindowsHookExW(id, fn, m, t); }
HANDLE WINAPI user32_SetWindowsHookW(int id, PVOID fn) { UNREFERENCED_PARAMETER(id); UNREFERENCED_PARAMETER(fn); return (HANDLE)0x484B; }
HANDLE WINAPI user32_SetWindowsHookA(int id, PVOID fn) { UNREFERENCED_PARAMETER(id); UNREFERENCED_PARAMETER(fn); return (HANDLE)0x484B; }
BOOL WINAPI user32_UnhookWindowsHookEx(HANDLE h) { UNREFERENCED_PARAMETER(h); return TRUE; }
BOOL WINAPI user32_UnhookWindowsHook(int id, PVOID fn) { UNREFERENCED_PARAMETER(id); UNREFERENCED_PARAMETER(fn); return TRUE; }
LRESULT WINAPI user32_CallNextHookEx(HANDLE h, int c, WPARAM w, LPARAM l) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(w); UNREFERENCED_PARAMETER(l); return 0; }
HANDLE WINAPI user32_SetWinEventHook(DWORD a, DWORD b, HMODULE m, PVOID f, DWORD p, DWORD t, DWORD fl) { UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(b); UNREFERENCED_PARAMETER(m); UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(t); UNREFERENCED_PARAMETER(fl); return (HANDLE)0x4857; }
BOOL WINAPI user32_UnhookWinEvent(HANDLE h) { UNREFERENCED_PARAMETER(h); return TRUE; }
VOID WINAPI user32_NotifyWinEvent(DWORD e, HWND h, LONG o, LONG c) { UNREFERENCED_PARAMETER(e); UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(o); UNREFERENCED_PARAMETER(c); }

/* ------------------------------------------------------------ the non-client area of child windows */
VOID W32NcPaint(PW32_WND w)
{
    if (!w || !(w->Style & WS_CHILD) || !W32IsVisible(w)) return;
    BOOLEAN border = (w->Style & (WS_BORDER | WS_DLGFRAME | WS_THICKFRAME)) || (w->ExStyle & (WS_EX_CLIENTEDGE | WS_EX_STATICEDGE | WS_EX_DLGMODALFRAME));
    BOOLEAN bars = (w->Style & (WS_VSCROLL | WS_HSCROLL)) != 0;
    if (!border && !bars) return;
    HDC dc = WindowDc(w, FALSE, NULL, FALSE);
    if (!dc) return;
    RECT r = { 0, 0, w->Rect.right - w->Rect.left, w->Rect.bottom - w->Rect.top };
    if (w->ExStyle & WS_EX_DLGMODALFRAME) { W32DrawFrameEdge(dc, r, EDGE_RAISED, BF_RECT | BF_ADJUST); r = (RECT){ r.left + 2, r.top + 2, r.right - 2, r.bottom - 2 }; }
    if (w->Style & WS_THICKFRAME) { W32DrawFrameEdge(dc, r, EDGE_RAISED, BF_RECT); r = (RECT){ r.left + 4, r.top + 4, r.right - 4, r.bottom - 4 }; }
    else if (w->Style & WS_DLGFRAME) { W32DrawFrameEdge(dc, r, EDGE_RAISED, BF_RECT); r = (RECT){ r.left + 3, r.top + 3, r.right - 3, r.bottom - 3 }; }
    else if (w->Style & WS_BORDER) {
        HBRUSH b = gdi32_CreateSolidBrush(W32SysColor(COLOR_WINDOWFRAME));
        user32_FrameRect(dc, &r, b);
        gdi32_DeleteObject(b);
        r = (RECT){ r.left + 1, r.top + 1, r.right - 1, r.bottom - 1 };
    }
    if (w->ExStyle & WS_EX_CLIENTEDGE) { W32DrawFrameEdge(dc, r, EDGE_SUNKEN, BF_RECT); r = (RECT){ r.left + 2, r.top + 2, r.right - 2, r.bottom - 2 }; }
    if (w->ExStyle & WS_EX_STATICEDGE) { W32DrawFrameEdge(dc, r, BDR_SUNKENOUTER, BF_RECT); }
    if (bars) W32ScrollBarPaint(w, dc);
    user32_ReleaseDC(w->Handle, dc);
}

/* ------------------------------------------------------------ DefWindowProc */
static LRESULT NcHitTest(PW32_WND w, POINT pt)
{
    PW32_WND top = W32TopOf(w);
    if (w == top) {
        POINT c = pt;
        W32ScreenToClient(w, &c);
        if (c.y < 0 && c.y >= -W32MenuBarHeight(w) && w->Menu) return HTMENU;
        RECT cr = { 0, 0, w->Client.right - w->Client.left, w->Client.bottom - w->Client.top };
        if (PtInRect(&cr, c.x, c.y)) return HTCLIENT;
        /* scroll bars on a top-level window */
        if (w->Style & (WS_VSCROLL | WS_HSCROLL)) {
            RECT vb, hb;
            W32ScrollBarRect(w, 1, &vb);
            W32ScrollBarRect(w, 0, &hb);
            POINT wp = { c.x + (w->Client.left - w->Rect.left), c.y + (w->Client.top - w->Rect.top) };
            if ((w->Style & WS_VSCROLL) && PtInRect(&vb, wp.x, wp.y)) return HTVSCROLL;
            if ((w->Style & WS_HSCROLL) && PtInRect(&hb, wp.x, wp.y)) return HTHSCROLL;
        }
        return HTCLIENT;
    }
    POINT c = pt;
    W32ScreenToClient(w, &c);
    RECT cr = { 0, 0, w->Client.right - w->Client.left, w->Client.bottom - w->Client.top };
    if (PtInRect(&cr, c.x, c.y)) return HTCLIENT;
    POINT wp = { c.x + (w->Client.left - w->Rect.left), c.y + (w->Client.top - w->Rect.top) };
    if (w->Style & (WS_VSCROLL | WS_HSCROLL)) {
        RECT vb, hb;
        W32ScrollBarRect(w, 1, &vb);
        W32ScrollBarRect(w, 0, &hb);
        if ((w->Style & WS_VSCROLL) && PtInRect(&vb, wp.x, wp.y)) return HTVSCROLL;
        if ((w->Style & WS_HSCROLL) && PtInRect(&hb, wp.x, wp.y)) return HTHSCROLL;
    }
    RECT wr = { 0, 0, w->Rect.right - w->Rect.left, w->Rect.bottom - w->Rect.top };
    return PtInRect(&wr, wp.x, wp.y) ? 18 /* HTBORDER */ : HTNOWHERE;
}

LRESULT W32DefWindowProc(PW32_WND w, UINT Msg, WPARAM wp, LPARAM lp, BOOLEAN Unicode)
{
    if (!w) return 0;
    PW32_WND top = W32TopOf(w);
    switch (Msg) {
    case WM_NCCREATE: {
        CREATESTRUCTW *cs = (CREATESTRUCTW *)lp;
        if (cs && cs->lpszName && (ULONG_PTR)cs->lpszName >= 0x10000) {
            if (Unicode) W32SetText(w, cs->lpszName);
            else { PWCHAR t = W32DupAtoW((LPCSTR)cs->lpszName); W32SetText(w, t); W32Free(t); }
        } else W32SetText(w, L"");
        return TRUE;
    }
    case WM_NCCALCSIZE: {
        /* the client area: the window less its frame (and menu bar) */
        RECT *r = (RECT *)lp;
        if (!r) return 0;
        RECT in;
        W32FrameMetrics(w->Style, w->ExStyle, FALSE, &in);
        if (w->NoFrame && !(w->Style & WS_CHILD)) in = (RECT){ 0, 0, 0, 0 };
        r->left += in.left; r->top += in.top; r->right -= in.right; r->bottom -= in.bottom;
        if (r->right < r->left) r->right = r->left;
        if (r->bottom < r->top) r->bottom = r->top;
        return 0;
    }
    case WM_NCHITTEST: return NcHitTest(w, (POINT){ (SHORT)LOWORD(lp), (SHORT)HIWORD(lp) });
    case WM_NCPAINT: W32NcPaint(w); return 0;
    case WM_NCACTIVATE: return TRUE;
    case WM_NCLBUTTONDOWN: case WM_NCLBUTTONDBLCLK:
        if (wp == HTMENU && w == top) {
            POINT c = { (SHORT)LOWORD(lp), (SHORT)HIWORD(lp) };
            W32ScreenToClient(w, &c);
            W32MenuBarClick(w, c.x, c.y + W32MenuBarHeight(w));
            return 0;
        }
        if (wp == HTVSCROLL || wp == HTHSCROLL) {
            POINT c = { (SHORT)LOWORD(lp), (SHORT)HIWORD(lp) };
            W32ScreenToClient(w, &c);
            c.x += w->Client.left - w->Rect.left;
            c.y += w->Client.top - w->Rect.top;
            W32ScrollBarMouse(w, WM_LBUTTONDOWN, c);
            return 0;
        }
        return 0;
    case WM_NCDESTROY: return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        user32_BeginPaint(w->Handle, &ps);
        user32_EndPaint(w->Handle, &ps);
        return 0;
    }
    case WM_ERASEBKGND: {
        HBRUSH b = w->Class->Background;
        if (!b) return 0;
        RECT r = { 0, 0, w->Client.right - w->Client.left, w->Client.bottom - w->Client.top };
        user32_FillRect((HDC)wp, &r, b);
        return 1;
    }
    case WM_ICONERASEBKGND: return 1;
    case WM_SETTEXT:
        if (Unicode) W32SetText(w, (LPCWSTR)lp);
        else { PWCHAR t = W32DupAtoW((LPCSTR)lp); W32SetText(w, t); if (t) W32Free(t); }
        if (w->Style & WS_CHILD) W32InvalidateRect(w, NULL, TRUE);
        return TRUE;
    case WM_GETTEXT: {
        ULONG n = (ULONG)wp;
        if (!n || !lp) return 0;
        if (Unicode) {
            ULONG k = MIN(w->TextLen, n - 1);
            if (w->Text) memcpy((PWCHAR)lp, w->Text, k * sizeof(WCHAR));
            ((PWCHAR)lp)[k] = 0;
            return k;
        }
        W32WtoA((PCHAR)lp, n, w->Text ? w->Text : L"", -1);
        return (LRESULT)strlen((PCHAR)lp);
    }
    case WM_GETTEXTLENGTH: return w->TextLen;
    case WM_CLOSE: W32DestroyWindow(w); return 0;
    case WM_QUERYENDSESSION: case 0x0013 /* WM_QUERYOPEN */: return TRUE;
    case WM_SYSCOMMAND:
        switch (wp & 0xFFF0) {
        case SC_CLOSE: if (top && !(top->Class->Style & CS_NOCLOSE)) W32SendMessage(top, WM_CLOSE, 0, 0, Unicode); return 0;
        case SC_MINIMIZE: if (top) W32ShowWindow(top, SW_MINIMIZE); return 0;
        case SC_MAXIMIZE: if (top) W32ShowWindow(top, SW_SHOWMAXIMIZED); return 0;
        case SC_RESTORE: if (top) W32ShowWindow(top, SW_RESTORE); return 0;
        case SC_KEYMENU: if (top) W32MenuKey(top, (WCHAR)lp); return 0;
        }
        return 0;
    case WM_SYSKEYDOWN:
        if (wp == VK_F1 + 3 && (lp & (1 << 29))) { if (top) W32PostMessage(top, top->Handle, WM_SYSCOMMAND, SC_CLOSE, 0); return 0; }   /* Alt+F4 */
        if (wp == VK_F1 + 9 && top && top->Menu) { W32MenuKey(top, 0); return 0; }     /* F10 */
        return 0;
    case WM_SYSKEYUP:
        return 0;
    case WM_SYSCHAR:
        if (top && wp != VK_SPACE && top->Menu) W32SendMessage(top, WM_SYSCOMMAND, SC_KEYMENU, (LPARAM)(Unicode ? (WCHAR)wp : CharAtoW((UCHAR)wp)), TRUE);
        else if (wp != VK_SPACE) { /* Windows beeps */ }
        return 0;
    case WM_ACTIVATE:
        if (LOWORD(wp) != WA_INACTIVE && !(w->Style & WS_MINIMIZE)) {
            PW32_WND f = W32GetFocus();
            if (!f || W32TopOf(f) != w) W32SetFocus(w);
        }
        return 0;
    case WM_MOUSEACTIVATE:
        if ((w->Style & WS_CHILD) && w->Parent) { LRESULT r = W32SendMessage(w->Parent, Msg, wp, lp, Unicode); if (r) return r; }
        return MA_ACTIVATE;
    case WM_SETCURSOR:
        if ((w->Style & WS_CHILD) && w->Parent && W32SendMessage(w->Parent, Msg, wp, lp, Unicode)) return TRUE;
        return FALSE;
    case WM_MOUSEWHEEL: case WM_CONTEXTMENU: case WM_HELP:
        if ((w->Style & WS_CHILD) && w->Parent) return W32SendMessage(w->Parent, Msg, wp, lp, Unicode);
        if (Msg == WM_CONTEXTMENU) return 0;
        return 0;
    case WM_WINDOWPOSCHANGED: {
        WINDOWPOS *p = (WINDOWPOS *)lp;
        if (!p) return 0;
        if (!(p->flags & SWP_NOMOVE)) W32SendMessage(w, WM_MOVE, 0, MAKELPARAM(w->Client.left, w->Client.top), Unicode);
        if (!(p->flags & SWP_NOSIZE) || (p->flags & SWP_FRAMECHANGED)) {
            WPARAM k = (w->Style & WS_MINIMIZE) ? SIZE_MINIMIZED : (w->Style & WS_MAXIMIZE) ? SIZE_MAXIMIZED : SIZE_RESTORED;
            W32SendMessage(w, WM_SIZE, k, MAKELPARAM(w->Client.right - w->Client.left, w->Client.bottom - w->Client.top), Unicode);
        }
        return 0;
    }
    case WM_WINDOWPOSCHANGING: case WM_GETMINMAXINFO: case WM_SHOWWINDOW: case WM_CHILDACTIVATE: return 0;
    case WM_CTLCOLORMSGBOX: case WM_CTLCOLOREDIT: case WM_CTLCOLORLISTBOX: case WM_CTLCOLORBTN: case WM_CTLCOLORDLG:
    case WM_CTLCOLORSCROLLBAR: case WM_CTLCOLORSTATIC: {
        HBRUSH WINAPI user32_GetSysColorBrush(int);
        HDC dc = (HDC)wp;
        if (Msg == WM_CTLCOLOREDIT || Msg == WM_CTLCOLORLISTBOX) {
            gdi32_SetTextColor(dc, W32SysColor(COLOR_WINDOWTEXT));
            gdi32_SetBkColor(dc, W32SysColor(COLOR_WINDOW));
            return (LRESULT)user32_GetSysColorBrush(COLOR_WINDOW);
        }
        if (Msg == WM_CTLCOLORSCROLLBAR) { gdi32_SetBkColor(dc, W32SysColor(COLOR_BTNFACE)); return (LRESULT)user32_GetSysColorBrush(COLOR_SCROLLBAR); }
        gdi32_SetTextColor(dc, W32SysColor(COLOR_WINDOWTEXT));
        gdi32_SetBkColor(dc, W32SysColor(COLOR_BTNFACE));
        return (LRESULT)user32_GetSysColorBrush(COLOR_BTNFACE);
    }
    case WM_SETREDRAW:
        w->NoRedraw = !wp;
        if (wp) W32InvalidateRect(w, NULL, TRUE);
        return 0;
    case WM_SETICON: {
        HICON old = wp ? w->Icon : w->IconSm;
        if (wp) w->Icon = (HICON)lp; else w->IconSm = (HICON)lp;
        if (w->Top) W32SetTopIcon(w, (HICON)lp);
        return (LRESULT)old;
    }
    case WM_GETICON: return (LRESULT)(wp == 1 ? w->Icon : w->IconSm ? w->IconSm : w->Icon);
    case WM_QUERYDRAGICON: return (LRESULT)w->Class->Icon;
    case WM_GETFONT: return 0;
    case WM_NOTIFYFORMAT: return w->Unicode ? 2 : 1;
    case WM_VKEYTOITEM: case WM_CHARTOITEM: return -1;
    case WM_PRINT: case WM_PRINTCLIENT: return 0;
    case WM_CANCELMODE: if (W32GetCaptureWnd() == w) W32SetCapture(NULL); return 0;
    case WM_DROPFILES: return 0;
    case WM_KEYDOWN:
        if (wp == VK_F1 + 9) return W32DefWindowProc(w, WM_SYSKEYDOWN, wp, lp, Unicode);
        return 0;
    case WM_QUERYUISTATE: return 0;
    case WM_CHANGEUISTATE: case WM_UPDATEUISTATE: return 0;
    case WM_ENTERIDLE: return 0;
    case 0x0319: /* WM_APPCOMMAND */
        if ((w->Style & WS_CHILD) && w->Parent) return W32SendMessage(w->Parent, Msg, wp, lp, Unicode);
        return 0;
    }
    return 0;
}

LRESULT WINAPI user32_DefWindowProcW(HWND h, UINT Msg, WPARAM wp, LPARAM lp) { return W32DefWindowProc(W32WndNoErr(h), Msg, wp, lp, TRUE); }
LRESULT WINAPI user32_DefWindowProcA(HWND h, UINT Msg, WPARAM wp, LPARAM lp) { return W32DefWindowProc(W32WndNoErr(h), Msg, wp, lp, FALSE); }

VOID W32MsgInitialize(VOID)
{
    ExInitializeFastMutex(&RegLock);
    W32KeyState[VK_NUMLOCK] = 1;
}

VOID W32ProcessSentMessages(VOID)
{
    PW32_THREAD t = W32CurrentThread();
    if (t) ProcessSent(t);
}
