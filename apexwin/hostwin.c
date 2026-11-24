/*
 * hostwin.c - host windows for 64-bit Linux programs (px64, Milestone 39): plain rectangles on the
 * desktop that the program places and draws itself, the way an X server or a Wayland compositor
 * gives them. Wine's ApexOS display driver (ports/wine/winapex.drv) makes one for every Windows
 * top-level window - application windows, and menus, tooltips and drop-down lists too - and
 * draws the whole window, its title bar included, into it.
 *
 * Like the other ported-program windows (gamewin.c), a program's threads never touch the shell:
 * they set what they want (place, show, hide, raise, title) and the desktop thread applies it on
 * its next pass. The pictures go into each window's own copy, which the shell paints from.
 * Input goes the other way, into one queue per program: keys (PC scan codes), the mouse in
 * screen coordinates (held by the window a button went down in until the buttons are up), and
 * focus, minimize and close requests from the taskbar.
 */
#include "shell.h"
#include "hostwin.h"

#define HW_MAX      96
#define HQ_MAX      24
#define HQ_LEN      512

enum { HP_REGISTER = 1, HP_PLACE = 2, HP_SHOW = 4, HP_HIDE = 8, HP_RAISE = 16, HP_TITLE = 32, HP_DESTROY = 64, HP_PAINT = 128 };

typedef struct _HOSTWIN {
    SHWINDOW Win;
    BOOLEAN Registered, Used, LockReady;
    LONG Id;
    ULONG Owner, Flags;
    CHAR Title[128];
    FAST_MUTEX Lock;                    /* the picture */
    PULONG Bits;
    LONG BitsW, BitsH;
    RECT Dirty;                         /* window coordinates, not shown yet */
    volatile LONG Pending;              /* HP_*: for the desktop thread */
    RECT Want;
    BOOLEAN WasActive, WasMin;
} HOSTWIN;

typedef struct { BOOLEAN Used; ULONG Owner; HW_EVENT Q[HQ_LEN]; ULONG Head, Tail; PKEVENT Waiter; } HOSTQ;

static HOSTWIN Hosts[HW_MAX];
static HOSTQ Queues[HQ_MAX];
static BOOLEAN HwReady;
static HOSTWIN *CaptureWin, *LastMoveWin;
static ULONG CaptureButtons;
static LONG LastX = -1, LastY = -1;

/* ------------------------------------------------------------ the queues */
static HOSTQ *QueueFor(ULONG Owner, BOOLEAN Create)
{
    HOSTQ *free = NULL;
    for (int i = 0; i < HQ_MAX; i++) {
        if (Queues[i].Used && Queues[i].Owner == Owner) return &Queues[i];
        if (!Queues[i].Used && !free) free = &Queues[i];
    }
    if (!Create || !free) return NULL;
    ULONG f = KiDisableInterrupts();
    free->Head = free->Tail = 0;
    free->Waiter = NULL;
    free->Owner = Owner;
    free->Used = TRUE;
    KiRestoreInterrupts(f);
    return free;
}

static VOID Post(HOSTWIN *g, HW_EVENT *e)
{
    HOSTQ *q = QueueFor(g->Owner, TRUE);
    if (!q) return;
    e->Win = g->Id;
    e->Time = (LONG)KeQueryTickCount();
    PKEVENT wake;
    ULONG f = KiDisableInterrupts();
    ULONG next = (q->Head + 1) % HQ_LEN;
    if (next != q->Tail) { q->Q[q->Head] = *e; q->Head = next; }
    else if (e->Type == HW_EV_MOUSEMOVE) {                 /* full: the newest place wins */
        HW_EVENT *last = &q->Q[(q->Head + HQ_LEN - 1) % HQ_LEN];
        if (last->Type == HW_EV_MOUSEMOVE) { last->X = e->X; last->Y = e->Y; last->Win = e->Win; }
    }
    wake = q->Waiter;
    KiRestoreInterrupts(f);
    if (wake) KeSetEvent(wake, 0, FALSE);
}

static VOID PostSimple(HOSTWIN *g, LONG Type)
{
    HW_EVENT e;
    memset(&e, 0, sizeof(e));
    e.Type = Type;
    Post(g, &e);
}

/* ------------------------------------------------------------ the desktop side */
static HOSTWIN *FromShell(PSHWINDOW w)
{
    for (int i = 0; i < HW_MAX; i++) if (&Hosts[i].Win == w && Hosts[i].Used) return &Hosts[i];
    return NULL;
}

static VOID HostPaint(PSHWINDOW w, PSURFACE s, RECT c)
{
    HOSTWIN *g = (HOSTWIN *)w;
    RECT r;
    if (!IntersectRect(&r, &s->Clip, &c)) return;
    ExAcquireFastMutex(&g->Lock);
    for (LONG y = r.top; y < r.bottom; y++) {
        LONG sy = y - c.top;
        PULONG out = s->Bits + y * s->Stride;
        if (!g->Bits || sy >= g->BitsH) { for (LONG x = r.left; x < r.right; x++) out[x] = 0xFF000000u; continue; }
        PULONG row = g->Bits + sy * g->BitsW;
        LONG x = r.left, xe = MIN(r.right, c.left + g->BitsW);
        for (; x < xe; x++) out[x] = row[x - c.left] | 0xFF000000u;
        for (; x < r.right; x++) out[x] = 0xFF000000u;
    }
    ExReleaseFastMutex(&g->Lock);
}

static int HostHit(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w); UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(c);
    return 1;
}

static VOID HostKey(PSHWINDOW w, PKEY_EVENT k)
{
    HOSTWIN *g = FromShell(w);
    if (!g) return;
    HW_EVENT e;
    memset(&e, 0, sizeof(e));
    e.Type = k->Up ? HW_EV_KEYUP : HW_EV_KEYDOWN;
    e.Key = k->Code | (k->E0 ? 0x100 : 0);
    e.Ch = (UCHAR)k->Ch;
    e.Mods = (k->Shift ? 1 : 0) | (k->Ctrl ? 2 : 0) | (k->Alt ? 4 : 0);
    Post(g, &e);
}

static VOID HostTick(PSHWINDOW w)
{
    HOSTWIN *g = FromShell(w);
    if (!g || !(g->Flags & HWF_TASKBAR) || !w->Open) return;
    BOOLEAN active = ShIsActive(w) && !w->Minimized;
    if (active != g->WasActive) { g->WasActive = active; PostSimple(g, active ? HW_EV_FOCUS : HW_EV_BLUR); }
    if (w->Minimized != g->WasMin) { g->WasMin = w->Minimized; PostSimple(g, w->Minimized ? HW_EV_MINIMIZED : HW_EV_RESTORED); }
}

static BOOLEAN HostQueryClose(PSHWINDOW w)
{
    HOSTWIN *g = FromShell(w);
    if (!g) return TRUE;                                    /* its program is gone */
    PostSimple(g, HW_EV_CLOSE);                             /* the program decides */
    return FALSE;
}

/* every pass of the desktop loop: what the programs asked for */
VOID HostDesktopTick(VOID)
{
    if (!HwReady) return;
    for (int i = 0; i < HW_MAX; i++) {
        HOSTWIN *g = &Hosts[i];
        if (!g->Pending) continue;
        LONG p = __sync_lock_test_and_set(&g->Pending, 0);
        PSHWINDOW w = &g->Win;
        if (p & HP_DESTROY) {
            if (CaptureWin == g) { CaptureWin = NULL; CaptureButtons = 0; }
            if (LastMoveWin == g) LastMoveWin = NULL;
            if (g->Registered && w->Open) ShCloseWindow(w);
            ExAcquireFastMutex(&g->Lock);
            if (g->Bits) ExFreePool(g->Bits);
            g->Bits = NULL;
            g->BitsW = g->BitsH = 0;
            ExReleaseFastMutex(&g->Lock);
            g->Used = FALSE;
            continue;
        }
        if (!g->Used) continue;
        if ((p & HP_REGISTER) && !g->Registered) {
            w->Paint = HostPaint;
            w->HitTest = HostHit;
            w->Key = HostKey;
            w->Tick = HostTick;
            w->QueryClose = HostQueryClose;
            w->WantKeyUp = TRUE;
            w->NoDarkFilter = TRUE;
            w->MinW = w->MinH = 1;
            ShRegisterWindow(w);
            w->MinW = w->MinH = 1;
            g->Registered = TRUE;
        }
        if (p & HP_REGISTER) {
            w->Frameless = TRUE;
            w->Dialog = !(g->Flags & HWF_TASKBAR);
            w->Quiet = !(g->Flags & HWF_TASKBAR);
            w->Icon = ShIcons.Setup;
            w->Title = g->Title;
            w->Rect = g->Want;
            g->WasActive = g->WasMin = FALSE;
        }
        if (p & HP_PLACE) {
            RECT r = g->Want;
            if (w->Open) ShInvalidateWindow(w);
            w->Rect = r;
            if (w->Open) ShInvalidateWindow(w);
        }
        if ((p & HP_SHOW) && !w->Open) ShOpenWindow(w);
        if ((p & HP_HIDE) && w->Open) {
            if (CaptureWin == g) { CaptureWin = NULL; CaptureButtons = 0; }
            ShCloseWindow(w);
        }
        if ((p & HP_RAISE) && w->Open) ShBringToFront(w);
        if (p & HP_TITLE) { w->Title = g->Title; ShInvalidateTaskbar(); }
        if ((p & HP_PAINT) && w->Open) {
            ExAcquireFastMutex(&g->Lock);
            RECT d = g->Dirty;
            g->Dirty = (RECT){ 0, 0, 0, 0 };
            ExReleaseFastMutex(&g->Lock);
            if (d.right > d.left && d.bottom > d.top)
                ShInvalidate(MakeRect(w->Rect.left + d.left, w->Rect.top + d.top, d.right - d.left, d.bottom - d.top));
        }
    }
}

/* the shell's mouse hook: TRUE when it went to a host window */
BOOLEAN HwShellMouse(PMOUSE_INPUT_DATA m, LONG X, LONG Y, BOOLEAN Free)
{
    if (!HwReady) return FALSE;
    HOSTWIN *g = NULL;
    if (CaptureWin && (!CaptureWin->Used || !CaptureWin->Win.Open)) { CaptureWin = NULL; CaptureButtons = 0; }
    if (CaptureWin) g = CaptureWin;
    else {
        if (!Free) return FALSE;
        BOOLEAN in = FALSE;
        PSHWINDOW sw = ShWindowAtPoint(X, Y, &in);
        g = sw ? FromShell(sw) : NULL;
        if (!g || !in || ShWindowBlocked(sw)) {
            if (LastMoveWin && LastMoveWin->Used) {
                /* it left: one last move outside, so the program sees where the mouse went */
                HW_EVENT e;
                memset(&e, 0, sizeof(e));
                e.Type = HW_EV_MOUSEMOVE;
                e.X = X; e.Y = Y;
                Post(LastMoveWin, &e);
            }
            LastMoveWin = NULL;
            return FALSE;
        }
    }
    HW_EVENT e;
    memset(&e, 0, sizeof(e));
    e.X = X;
    e.Y = Y;
    if (X != LastX || Y != LastY || LastMoveWin != g) {
        e.Type = HW_EV_MOUSEMOVE;
        Post(g, &e);
        LastX = X; LastY = Y;
        LastMoveWin = g;
    }
    static const struct { USHORT Down, Up; } b[3] = {
        { MOUSE_LEFT_BUTTON_DOWN, MOUSE_LEFT_BUTTON_UP }, { MOUSE_RIGHT_BUTTON_DOWN, MOUSE_RIGHT_BUTTON_UP },
        { MOUSE_MIDDLE_BUTTON_DOWN, MOUSE_MIDDLE_BUTTON_UP } };
    if ((m->ButtonFlags & (MOUSE_LEFT_BUTTON_DOWN | MOUSE_RIGHT_BUTTON_DOWN | MOUSE_MIDDLE_BUTTON_DOWN)) && !CaptureButtons) {
        if ((g->Flags & HWF_TASKBAR) && !ShIsActive(&g->Win)) ShBringToFront(&g->Win);
        ShClosePopupMenu();
    }
    for (int i = 0; i < 3; i++) {
        if (m->ButtonFlags & b[i].Down) { e.Type = HW_EV_BUTTONDOWN; e.Button = i + 1; Post(g, &e); CaptureButtons |= 1u << i; CaptureWin = g; }
        if (m->ButtonFlags & b[i].Up) { e.Type = HW_EV_BUTTONUP; e.Button = i + 1; Post(g, &e); CaptureButtons &= ~(1u << i); }
    }
    if (!CaptureButtons) CaptureWin = NULL;
    if (m->ButtonFlags & MOUSE_WHEEL) { e.Type = HW_EV_WHEEL; e.Button = 0; e.Wheel = (SHORT)m->ButtonData; Post(g, &e); }
    return TRUE;
}

VOID HostInitialize(VOID) { HwReady = TRUE; }

/* ------------------------------------------------------------ the program side (any thread) */
static HOSTWIN *FromId(ULONG Owner, LONG Id)
{
    if (Id < 1 || Id > HW_MAX) return NULL;
    HOSTWIN *g = &Hosts[Id - 1];
    return g->Used && g->Owner == Owner && !(g->Pending & HP_DESTROY) ? g : NULL;
}

static VOID Want(HOSTWIN *g, LONG Bits)
{
    __sync_fetch_and_or(&g->Pending, Bits);
    ShWakeDesktop();
}

/* the picture's size follows the window's; what was there stays */
static BOOLEAN Resize(HOSTWIN *g, LONG W, LONG H)
{
    if (W == g->BitsW && H == g->BitsH && g->Bits) return TRUE;
    PULONG n = ExAllocatePoolZero(NonPagedPool, (SIZE_T)MAX(W, 1) * MAX(H, 1) * 4, 'wHxA');
    if (!n) return FALSE;
    ExAcquireFastMutex(&g->Lock);
    if (g->Bits) {
        LONG cw = MIN(W, g->BitsW), ch = MIN(H, g->BitsH);
        for (LONG y = 0; y < ch; y++) memcpy(n + y * W, g->Bits + y * g->BitsW, (SIZE_T)cw * 4);
        ExFreePool(g->Bits);
    }
    g->Bits = n;
    g->BitsW = W;
    g->BitsH = H;
    ExReleaseFastMutex(&g->Lock);
    return TRUE;
}

LONG HwCreate(ULONG Owner, LONG X, LONG Y, LONG W, LONG H, ULONG Flags, PCSTR Title)
{
    if (!HwReady) return 0;
    W = MAX(W, 1); H = MAX(H, 1);
    if (W > 8192 || H > 8192) return 0;
    HOSTWIN *g = NULL;
    ULONG f = KiDisableInterrupts();
    for (int i = 0; i < HW_MAX && !g; i++)
        if (!Hosts[i].Used && !Hosts[i].Win.Open && !Hosts[i].Pending) { g = &Hosts[i]; g->Used = TRUE; g->Id = i + 1; }
    KiRestoreInterrupts(f);
    if (!g) return 0;
    if (!g->LockReady) { ExInitializeFastMutex(&g->Lock); g->LockReady = TRUE; }
    g->Owner = Owner;
    g->Flags = Flags;
    memset(g->Title, 0, sizeof(g->Title));
    strncpy(g->Title, Title && *Title ? Title : "Windows program", sizeof(g->Title) - 1);
    g->Dirty = (RECT){ 0, 0, 0, 0 };
    g->Want = MakeRect(X, Y, W, H);
    if (!Resize(g, W, H)) { g->Used = FALSE; return 0; }
    QueueFor(Owner, TRUE);
    Want(g, HP_REGISTER | HP_PLACE);
    return g->Id;
}

VOID HwDestroy(ULONG Owner, LONG Id)
{
    HOSTWIN *g = FromId(Owner, Id);
    if (g) Want(g, HP_DESTROY);
}

VOID HwSetPos(ULONG Owner, LONG Id, LONG X, LONG Y, LONG W, LONG H, ULONG Ops)
{
    HOSTWIN *g = FromId(Owner, Id);
    if (!g) return;
    LONG bits = 0;
    if (Ops & HWP_MOVE) {
        W = MAX(W, 1); H = MAX(H, 1);
        if (W <= 8192 && H <= 8192) { Resize(g, W, H); g->Want = MakeRect(X, Y, W, H); bits |= HP_PLACE; }
    }
    if (Ops & HWP_SHOW) { __sync_fetch_and_and(&g->Pending, ~HP_HIDE); bits |= HP_SHOW; }
    if (Ops & HWP_HIDE) { __sync_fetch_and_and(&g->Pending, ~HP_SHOW); bits |= HP_HIDE; }
    if (Ops & HWP_RAISE) bits |= HP_RAISE;
    if (bits) Want(g, bits);
}

VOID HwSetTitle(ULONG Owner, LONG Id, PCSTR Title)
{
    HOSTWIN *g = FromId(Owner, Id);
    if (!g || !Title) return;
    CHAR t[128];
    memset(t, 0, sizeof(t));
    strncpy(t, Title, sizeof(t) - 1);
    if (!strcmp(t, g->Title)) return;
    memcpy(g->Title, t, sizeof(t));
    Want(g, HP_TITLE);
}

VOID HwActivate(ULONG Owner, LONG Id)
{
    HOSTWIN *g = FromId(Owner, Id);
    if (g) Want(g, HP_RAISE);
}

VOID HwPresent(ULONG Owner, LONG Id, const ULONG *Bits, LONG Pitch, LONG X, LONG Y, LONG W, LONG H)
{
    HOSTWIN *g = FromId(Owner, Id);
    if (!g || !Bits || W <= 0 || H <= 0) return;
    ExAcquireFastMutex(&g->Lock);
    LONG x0 = MAX(X, 0), y0 = MAX(Y, 0), x1 = MIN(X + W, g->BitsW), y1 = MIN(Y + H, g->BitsH);
    for (LONG y = y0; y < y1; y++)
        memcpy(g->Bits + y * g->BitsW + x0, (const UCHAR *)Bits + (SIZE_T)y * Pitch + (SIZE_T)x0 * 4, (SIZE_T)(x1 - x0) * 4);
    if (x1 > x0 && y1 > y0) {
        RECT d = { x0, y0, x1, y1 };
        if (g->Dirty.right <= g->Dirty.left) g->Dirty = d;
        else UnionRect(&g->Dirty, &d);
    }
    ExReleaseFastMutex(&g->Lock);
    Want(g, HP_PAINT);
}

LONG HwPoll(ULONG Owner, HW_EVENT *Out, LONG Max)
{
    HOSTQ *q = QueueFor(Owner, FALSE);
    if (!q) return 0;
    LONG n = 0;
    ULONG f = KiDisableInterrupts();
    while (n < Max && q->Tail != q->Head) { Out[n++] = q->Q[q->Tail]; q->Tail = (q->Tail + 1) % HQ_LEN; }
    KiRestoreInterrupts(f);
    return n;
}

VOID HwSetWaiter(ULONG Owner, PKEVENT Wake)
{
    HOSTQ *q = QueueFor(Owner, Wake != NULL);
    if (!q) return;
    ULONG f = KiDisableInterrupts();
    q->Waiter = Wake;
    BOOLEAN ready = Wake && q->Tail != q->Head;
    KiRestoreInterrupts(f);
    if (ready) KeSetEvent(Wake, 0, FALSE);
}

VOID HwOwnerEnded(ULONG Owner)
{
    if (!HwReady) return;
    BOOLEAN any = FALSE;
    for (int i = 0; i < HW_MAX; i++)
        if (Hosts[i].Used && Hosts[i].Owner == Owner) { __sync_fetch_and_or(&Hosts[i].Pending, HP_DESTROY); any = TRUE; }
    HOSTQ *q = QueueFor(Owner, FALSE);
    if (q) { ULONG f = KiDisableInterrupts(); q->Used = FALSE; q->Waiter = NULL; KiRestoreInterrupts(f); }
    if (any) ShWakeDesktop();
}

VOID HwGetInfo(HW_INFO *Out)
{
    memset(Out, 0, sizeof(*Out));
    Out->ScreenW = (LONG)Apxw.Width;
    Out->ScreenH = (LONG)Apxw.Height;
    RECT wa = ShWorkArea();
    Out->WorkLeft = wa.left; Out->WorkTop = wa.top; Out->WorkRight = wa.right; Out->WorkBottom = wa.bottom;
    Out->Dpi = 96;
}
