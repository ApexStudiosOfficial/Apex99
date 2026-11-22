/*
 * gamewin.c - windows for ported programs (games, emulators).
 *
 * A ported program runs its own loop on its own threads, so it can't use the
 * shell's callbacks, which run on the desktop thread. Instead it gets a window it
 * draws into and reads events from, from any thread:
 *
 *   - ApexWinPresent hands over a finished frame (32-bit pixels). Frames are triple
 *     buffered: the program writes one, the desktop shows another, and the newest
 *     finished one waits in between, so neither side ever waits for the other.
 *   - Keys, mouse and window changes queue up for ApexWinPollEvent/WaitEvent.
 *   - With the mouse captured, the pointer disappears and the program gets
 *     movements instead of positions (mouse look). In VirtualBox the host is asked
 *     to stop mouse integration meanwhile, so the movements aren't stopped at the
 *     edge of the screen.
 *
 * Requests that change the desktop (create, close, title, full screen) are
 * queued for the desktop thread, which the program's thread wakes up.
 */
#include "shell.h"

#define MAX_GAMEWIN  8
#define EVQ          256

typedef struct _GAMEWIN {
    SHWINDOW Win;
    BOOLEAN Registered, Used;
    LONG Id;                            /* handle given to the program: slot + 1 */
    ULONG Pid;
    CHAR Title[128];
    /* frames */
    PULONG Buf[3];
    LONG BufW[3], BufH[3], BufCap[3];
    LONG Display, Ready, Free;
    BOOLEAN HasReady, AnyFrame;
    /* events */
    APEX_EVENT Q[EVQ];
    ULONG QHead, QTail;
    KEVENT QEvent;
    /* state the program reads */
    LONG ClientW, ClientH;
    BOOLEAN Focused, Captured, WantCapture, FullScreen, WantFullScreen, CursorHidden;
    BOOLEAN ButtonsDown;                /* a button went down inside: moves follow it out */
    BOOLEAN CloseRequested;
    ULONGLONG CloseAskedAt, LastPresent;     /* Milestone 33 */
    /* Ctrl+Shift+F: frames per second, as made by the program and as shown */
    BOOLEAN ShowFps;
    ULONG Made, Shown, MadeFps, ShownFps;
    ULONGLONG FpsSince;
} GAMEWIN;

static GAMEWIN Games[MAX_GAMEWIN];
static KEVENT DesktopWake;
static BOOLEAN GwReady;
static VOID SetCapture(GAMEWIN *g, BOOLEAN On);

/* requests for the desktop thread */
enum { RQ_CREATE = 1, RQ_DESTROY, RQ_TITLE, RQ_FULLSCREEN, RQ_CAPTURE, RQ_SIZE, RQ_MSGBOX, RQ_CLIPGET, RQ_CLIPSET, RQ_OPENURL };
typedef struct { int Kind; GAMEWIN *G; LONG A, B; PCSTR S1, S2; PCHAR Out; KEVENT Done; BOOLEAN Busy; } GAMERQ;
#define MAX_RQ 16
static GAMERQ *Rq[MAX_RQ];
static ULONG RqCount;

PKEVENT ShGameWakeEvent(VOID) { return GwReady ? &DesktopWake : NULL; }
VOID ShWakeDesktop(VOID) { if (GwReady) KeSetEvent(&DesktopWake, 0, FALSE); }
VOID W32DesktopTick(VOID);
#ifdef __x86_64__
VOID WowDesktopTick(VOID);
#else
#define WowDesktopTick()
#endif

static GAMEWIN *FromHandle(LONG h) { return h >= 1 && h <= MAX_GAMEWIN && Games[h - 1].Used ? &Games[h - 1] : NULL; }

static VOID Push(GAMEWIN *g, const APEX_EVENT *e)
{
    ULONG f = KiDisableInterrupts();
    ULONG next = (g->QHead + 1) % EVQ;
    if (next != g->QTail) { g->Q[g->QHead] = *e; g->QHead = next; }
    else if (e->Type == APEX_EV_MOUSEMOVE) {
        /* full: merge movements into the newest one rather than lose them */
        APEX_EVENT *last = &g->Q[(g->QHead + EVQ - 1) % EVQ];
        if (last->Type == APEX_EV_MOUSEMOVE) { last->X = e->X; last->Y = e->Y; last->DX += e->DX; last->DY += e->DY; }
    }
    KiRestoreInterrupts(f);
    KeSetEvent(&g->QEvent, 0, FALSE);
}

static VOID PushSimple(GAMEWIN *g, int Type, LONG a, LONG b)
{
    APEX_EVENT e;
    memset(&e, 0, sizeof(e));
    e.Type = Type;
    e.X = a; e.Y = b;
    e.W = a; e.H = b;
    Push(g, &e);
}

/* ------------------------------------------------------------ the desktop side */
static GAMEWIN *FromWindow(PSHWINDOW w) { return (GAMEWIN *)w; }

static VOID TakeNewest(GAMEWIN *g)
{
    ULONG f = KiDisableInterrupts();
    if (g->HasReady) {
        LONG t = g->Display; g->Display = g->Ready; g->Ready = t;
        g->HasReady = FALSE;
    }
    KiRestoreInterrupts(f);
}

static VOID DrawFps(GAMEWIN *g, PSURFACE s, RECT c)
{
    ULONGLONG now = KeQueryTickCount();
    if (now - g->FpsSince >= 1000) {
        ULONG ms = (ULONG)(now - g->FpsSince);
        g->MadeFps = g->Made * 10000 / ms;            /* tenths */
        g->ShownFps = g->Shown * 10000 / ms;
        g->Made = g->Shown = 0;
        g->FpsSince = now;
    }
    if (!g->ShowFps) return;
    CHAR b[64];
    _snprintf(b, sizeof(b), "%u.%u fps (drawn %u.%u)", g->ShownFps / 10, g->ShownFps % 10, g->MadeFps / 10, g->MadeFps % 10);
    RECT r = MakeRect(c.left + 6, c.top + 6, FontMeasure(Apxw.FontUiBold, b) + 12, 22);
    GdiFillRect(s, r, ARGB(160, 0, 0, 0));
    FontDraw(s, Apxw.FontUiBold, r.left + 6, r.top + 16, b, g->ShownFps >= 500 ? RGB(120, 255, 120) : g->ShownFps >= 250 ? RGB(255, 220, 80) : RGB(255, 110, 90));
}

static VOID GamePaint(PSHWINDOW w, PSURFACE s, RECT c)
{
    GAMEWIN *g = FromWindow(w);
    TakeNewest(g);
    LONG d = g->Display, sw = g->BufW[d], sh = g->BufH[d];
    PULONG src = g->Buf[d];
    LONG cw = c.right - c.left, ch = c.bottom - c.top;
    if (!src || !g->AnyFrame || sw <= 0 || sh <= 0) { GdiFillRect(s, c, RGB(0, 0, 0)); return; }
    RECT clip = s->Clip, r;
    if (!IntersectRect(&r, &clip, &c)) return;
    g->Shown++;
    if (sw == cw && sh == ch) {
        for (LONG y = r.top; y < r.bottom; y++)
            memcpy(s->Bits + y * s->Stride + r.left, src + (y - c.top) * sw + (r.left - c.left), (SIZE_T)(r.right - r.left) * 4);
        DrawFps(g, s, c);
        return;
    }
    /* a frame of another size (the window was just resized): stretch it */
    static LONG xs[4096];
    LONG n = MIN(r.right - r.left, 4096);
    for (LONG i = 0; i < n; i++) xs[i] = (r.left + i - c.left) * sw / MAX(cw, 1);
    for (LONG y = r.top; y < r.bottom; y++) {
        PULONG row = src + ((y - c.top) * sh / MAX(ch, 1)) * sw;
        PULONG out = s->Bits + y * s->Stride + r.left;
        for (LONG i = 0; i < n; i++) out[i] = row[xs[i]] | 0xFF000000u;
    }
    DrawFps(g, s, c);
}

/* the shell, about to draw the whole screen while a game is full screen: show its newest frame
   straight on the screen instead (ApxwPresentScaled), when nothing else needs drawing over it */
BOOLEAN ShGamePresentFull(PSHWINDOW w)
{
    GAMEWIN *g = NULL;
    for (int i = 0; i < MAX_GAMEWIN; i++) if (Games[i].Used && &Games[i].Win == w) g = &Games[i];
    if (!g || !g->FullScreen || g->ShowFps || !g->AnyFrame) return FALSE;
    TakeNewest(g);
    LONG d = g->Display;
    if (!g->Buf[d] || g->BufW[d] <= 0 || g->BufH[d] <= 0) return FALSE;
    if (!ApxwPresentScaled(g->Buf[d], g->BufW[d], g->BufH[d])) return FALSE;
    g->Shown++;
    return TRUE;
}

static int GameHit(PSHWINDOW w, LONG x, LONG y, RECT c) { UNREFERENCED_PARAMETER(w); UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(c); return 1; }

static VOID GameKey(PSHWINDOW w, PKEY_EVENT k)
{
    GAMEWIN *g = FromWindow(w);
    if (!k->Up && k->Ctrl && k->Shift && k->Code == 0x21 && !k->E0) {   /* Ctrl+Shift+F: the frame rate */
        g->ShowFps = !g->ShowFps;
        ShInvalidate(ShClientRect(w));
        return;
    }
    APEX_EVENT e;
    memset(&e, 0, sizeof(e));
    e.Type = k->Up ? APEX_EV_KEYUP : APEX_EV_KEYDOWN;
    e.Key = k->Code | (k->E0 ? 0x100 : 0);
    e.Ch = (UCHAR)k->Ch;
    e.Mods = (k->Shift ? APEX_MOD_SHIFT : 0) | (k->Ctrl ? APEX_MOD_CTRL : 0) | (k->Alt ? APEX_MOD_ALT : 0);
    Push(g, &e);
}

static BOOLEAN GameQueryClose(PSHWINDOW w)
{
    GAMEWIN *g = FromWindow(w);
    /* the program decides; asking twice (or the program being gone) closes it for good */
    if (!g->Used || (g->CloseRequested && !PxIsProcessRunning(g->Pid))) return TRUE;
    if (g->CloseRequested && ShTicks() - g->CloseAskedAt > 1500) {
        /* Milestone 33: asked to close again and still there - it isn't answering: end it, and the
           window goes now even if one of its threads is stuck (like Windows' "End Now") */
        DbgPrint("GameWin: \"%s\" didn't close: ending it\n", g->Title);
        if (g->Pid) PxTerminateProcess(g->Pid, 1);
        SetCapture(g, FALSE);
        if (g->FullScreen) { ShSetFullScreen(w, FALSE); g->FullScreen = FALSE; }
        g->Used = FALSE;
        return TRUE;
    }
    if (!g->CloseRequested) g->CloseAskedAt = ShTicks();
    g->CloseRequested = TRUE;
    PushSimple(g, APEX_EV_CLOSE, 0, 0);
    return FALSE;
}

static VOID SetCapture(GAMEWIN *g, BOOLEAN On)
{
    if (g->Captured == On) return;
    g->Captured = On;
    ShSetPointerHidden(On);
    VBoxSetMouseRelative(On);
    DbgPrint("GameWin: mouse %s for \"%s\"\n", On ? "captured" : "released", g->Title);
}

static VOID GameTick(PSHWINDOW w)
{
    GAMEWIN *g = FromWindow(w);
    if (!g->Used) return;
    RECT c = ShClientRect(w);
    LONG cw = c.right - c.left, ch = c.bottom - c.top;
    if (cw != g->ClientW || ch != g->ClientH) {
        g->ClientW = cw;
        g->ClientH = ch;
        PushSimple(g, APEX_EV_RESIZE, cw, ch);
    }
    BOOLEAN focus = ShIsActive(w) && !w->Minimized;
    if (focus != g->Focused) {
        g->Focused = focus;
        PushSimple(g, focus ? APEX_EV_FOCUS : APEX_EV_BLUR, 0, 0);
    }
    /* the mouse stays captured only while the window is in front */
    BOOLEAN cap = g->WantCapture && focus;
    if (cap != g->Captured) SetCapture(g, cap);
    if (g->HasReady) ShInvalidate(c);
    if (g->Pid && !PxIsProcessRunning(g->Pid)) {
        DbgPrint("GameWin: \"%s\" ended, closing its window\n", g->Title);
        SetCapture(g, FALSE);
        if (g->FullScreen) ShSetFullScreen(w, FALSE);
        g->Used = FALSE;
        ShCloseWindow(w);
    }
}

/* the shell's mouse hook: TRUE when a game window took the event */
BOOLEAN ShGameMouse(PMOUSE_INPUT_DATA m, LONG X, LONG Y, LONG DX, LONG DY, PSHWINDOW Top, BOOLEAN Free)
{
    GAMEWIN *g = NULL;
    for (int i = 0; i < MAX_GAMEWIN; i++) if (Games[i].Used && &Games[i].Win == Top) g = &Games[i];
    if (!g) return FALSE;
    RECT c = ShClientRect(Top);
    BOOLEAN inside = X >= c.left && X < c.right && Y >= c.top && Y < c.bottom;
    if (!g->Captured && !(Free && (inside || g->ButtonsDown))) return FALSE;
    APEX_EVENT e;
    memset(&e, 0, sizeof(e));
    e.X = X - c.left;
    e.Y = Y - c.top;
    if (DX || DY || !g->Captured) {
        e.Type = APEX_EV_MOUSEMOVE;
        e.DX = DX;
        e.DY = DY;
        if (DX || DY) Push(g, &e);
    }
    static const struct { USHORT Down, Up; int Button; } b[] = {
        { MOUSE_LEFT_BUTTON_DOWN, MOUSE_LEFT_BUTTON_UP, 1 }, { MOUSE_RIGHT_BUTTON_DOWN, MOUSE_RIGHT_BUTTON_UP, 2 },
        { MOUSE_MIDDLE_BUTTON_DOWN, MOUSE_MIDDLE_BUTTON_UP, 3 } };
    for (int i = 0; i < 3; i++) {
        if (m->ButtonFlags & b[i].Down) { e.Type = APEX_EV_BUTTONDOWN; e.Button = b[i].Button; Push(g, &e); g->ButtonsDown = TRUE; }
        if (m->ButtonFlags & b[i].Up) { e.Type = APEX_EV_BUTTONUP; e.Button = b[i].Button; Push(g, &e); g->ButtonsDown = FALSE; }
    }
    if (m->ButtonFlags & MOUSE_WHEEL) { e.Type = APEX_EV_WHEEL; e.Wheel = m->ButtonData; Push(g, &e); }
    return TRUE;
}

BOOLEAN ShGameIsCaptured(PSHWINDOW Top)
{
    for (int i = 0; i < MAX_GAMEWIN; i++) if (Games[i].Used && &Games[i].Win == Top) return Games[i].Captured;
    return FALSE;
}

/* the desktop's escape hatch: Ctrl+Alt (or the Windows key) lets the mouse go */
VOID ShGameReleaseMouse(VOID)
{
    for (int i = 0; i < MAX_GAMEWIN; i++)
        if (Games[i].Used && Games[i].Captured) { Games[i].WantCapture = FALSE; SetCapture(&Games[i], FALSE); PushSimple(&Games[i], APEX_EV_MOUSELOST, 0, 0); }
}

static VOID MsgDone(PVOID Ctx, int Button)
{
    UNREFERENCED_PARAMETER(Button);
    KeSetEvent(&((GAMERQ *)Ctx)->Done, 0, FALSE);
}

/* FALSE: the request finishes later (a message box being answered) */
static BOOLEAN DoRequest(GAMERQ *r)
{
    GAMEWIN *g = r->G;
    switch (r->Kind) {
    case RQ_CREATE: {
        PSHWINDOW w = &g->Win;
        if (!g->Registered) {
            w->Paint = GamePaint;
            w->NoDarkFilter = TRUE;
            w->HitTest = GameHit;
            w->Key = GameKey;
            w->Tick = GameTick;
            w->QueryClose = GameQueryClose;
            w->WantKeyUp = TRUE;
            w->MinW = 200;
            w->MinH = 150;
            ShRegisterWindow(w);
            g->Registered = TRUE;
        }
        w->Title = g->Title;
        w->Icon = ShIcons.Setup;
        RECT wa = ShWorkArea();
        LONG cw = MIN(r->A, wa.right - wa.left - 2 * FRAME), ch = MIN(r->B, wa.bottom - wa.top - TITLE_H - FRAME);
        /* the client area gets the size asked for; the frame goes around it */
        RECT probe = MakeRect(0, 0, 400, 300);
        w->Rect = probe;
        RECT pc = ShClientRect(w);
        LONG fw = 400 - (pc.right - pc.left), fh = 300 - (pc.bottom - pc.top);
        LONG ww = cw + fw, wh = ch + fh;
        w->Rect = MakeRect(wa.left + (wa.right - wa.left - ww) / 2, wa.top + MAX(0, (wa.bottom - wa.top - wh) / 2), ww, wh);
        w->Minimized = w->Maximized = FALSE;
        RECT c = ShClientRect(w);
        g->ClientW = c.right - c.left;
        g->ClientH = c.bottom - c.top;
        ShOpenWindow(w);
        ShBringToFront(w);
        break;
    }
    case RQ_DESTROY:
        SetCapture(g, FALSE);
        if (g->FullScreen) { ShSetFullScreen(&g->Win, FALSE); g->FullScreen = FALSE; }
        g->Used = FALSE;
        ShCloseWindow(&g->Win);
        break;
    case RQ_TITLE:
        g->Win.Title = g->Title;
        ShInvalidateWindow(&g->Win);
        ShInvalidateTaskbar();
        break;
    case RQ_FULLSCREEN:
        g->FullScreen = r->A != 0;
        ShSetFullScreen(&g->Win, g->FullScreen);
        break;
    case RQ_CAPTURE:
        g->WantCapture = r->A != 0;
        GameTick(&g->Win);
        break;
    case RQ_SIZE: {
        RECT c = ShClientRect(&g->Win);
        g->Win.Rect.right += r->A - (c.right - c.left);
        g->Win.Rect.bottom += r->B - (c.bottom - c.top);
        ShInvalidate(MakeRect(0, 0, Apxw.Width, Apxw.Height));
        break;
    }
    case RQ_MSGBOX: {
        static PCSTR const ok[1] = { "OK" };
        ShMessageBox(g && g->Used ? &g->Win : NULL, r->S1, r->S2, MB_ICON_INFO, ok, 1, 0, 0, MsgDone, r);
        return FALSE;
    }
    case RQ_CLIPGET: {
        ULONG n = 0;
        PCSTR t = ShGetClipboardText(&n);
        n = t ? MIN(n, (ULONG)r->A - 1) : 0;
        if (n) memcpy(r->Out, t, n);
        r->Out[n] = 0;
        r->B = (LONG)n;
        break;
    }
    case RQ_CLIPSET:
        ShSetClipboardText(r->S1, (ULONG)r->A);
        break;
    case RQ_OPENURL:
        if (r->S1[0] && r->S1[1] == ':') {          /* a file or folder: open it as the shell would */
            WCHAR w[260];
            RtlAnsiToUnicode(w, ARRAYSIZE(w), r->S1);
            ShOpenPath(NULL, w);
        } else BrowserOpenUrl(r->S1);
        break;
    }
    return TRUE;
}

/* called by the desktop loop every pass */
VOID ShGameDesktopTick(VOID)
{
    if (!GwReady) return;
    W32DesktopTick();
    WowDesktopTick();
    for (;;) {
        GAMERQ *r = NULL;
        ULONG f = KiDisableInterrupts();
        if (RqCount) { r = Rq[0]; memmove(&Rq[0], &Rq[1], sizeof(PVOID) * (--RqCount)); }
        KiRestoreInterrupts(f);
        if (!r) break;
        if (DoRequest(r)) KeSetEvent(&r->Done, 0, FALSE);
    }
}

static VOID ProcessEnded(PVOID Ctx, ULONG Pid)
{
    UNREFERENCED_PARAMETER(Ctx);
    for (int i = 0; i < MAX_GAMEWIN; i++) if (Games[i].Used && Games[i].Pid == Pid) KeSetEvent(&DesktopWake, 0, FALSE);
}

VOID ShGameInitialize(VOID)
{
    KeInitializeEvent(&DesktopWake, SynchronizationEvent, FALSE);
    for (int i = 0; i < MAX_GAMEWIN; i++) KeInitializeEvent(&Games[i].QEvent, SynchronizationEvent, FALSE);
    PxRegisterExitCallback(ProcessEnded, NULL);
    GwReady = TRUE;
}

/* ------------------------------------------------------------ the program side (any thread) */
static LONG AskEx(int Kind, GAMEWIN *g, LONG A, LONG B, PCSTR S1, PCSTR S2, PCHAR Out)
{
    GAMERQ r;
    memset(&r, 0, sizeof(r));
    r.Kind = Kind; r.G = g; r.A = A; r.B = B; r.S1 = S1; r.S2 = S2; r.Out = Out;
    KeInitializeEvent(&r.Done, NotificationEvent, FALSE);
    for (;;) {
        ULONG f = KiDisableInterrupts();
        BOOLEAN ok = RqCount < MAX_RQ;
        if (ok) Rq[RqCount++] = &r;
        KiRestoreInterrupts(f);
        if (ok) break;
        KeSleepMs(5);
    }
    KeSetEvent(&DesktopWake, 0, FALSE);
    KeWaitForSingleObject(&r.Done, Executive, KernelMode, FALSE, NULL);
    return r.B;
}

static VOID Ask(int Kind, GAMEWIN *g, LONG A, LONG B) { AskEx(Kind, g, A, B, NULL, NULL, NULL); }

/* Path: "/c/Program Files/Game/ICON16.AIM" (a POSIX path) or "C:\\...", an .AIM picture */
void ApexWinSetIcon(int h, const char *Path)
{
    GAMEWIN *g = FromHandle(h);
    if (!g || !Path) return;
    WCHAR w[260];
    ULONG n = 0;
    if (Path[0] == '/' && Path[1] && Path[2] == '/') { w[n++] = (WCHAR)(Path[1] & ~0x20); w[n++] = L':'; Path += 2; }
    for (; *Path && n < 259; Path++) w[n++] = *Path == '/' ? L'\\' : (WCHAR)(UCHAR)*Path;
    w[n] = 0;
    PAPXIMAGE ic = ShLoadImageFile(w);
    if (!ic) return;
    g->Win.Icon = ic;
    Ask(RQ_TITLE, g, 0, 0);
}

void ApexScreenGetSize(int *Width, int *Height)
{
    if (Width) *Width = (int)Apxw.Width;
    if (Height) *Height = (int)Apxw.Height;
}

void ApexMessageBox(int h, const char *Title, const char *Text)
{
    if (!GwReady) return;
    AskEx(RQ_MSGBOX, FromHandle(h), 0, 0, Title ? Title : "Program", Text ? Text : "", NULL);
}

int ApexClipboardGetText(char *Out, int Size)
{
    if (!GwReady || !Out || Size <= 0) return 0;
    return (int)AskEx(RQ_CLIPGET, NULL, Size, 0, NULL, NULL, Out);
}

void ApexClipboardSetText(const char *Text, int Length)
{
    if (!GwReady || !Text) return;
    AskEx(RQ_CLIPSET, NULL, Length < 0 ? (LONG)strlen(Text) : Length, 0, Text, NULL, NULL);
}

void ApexOpenUrl(const char *Url)
{
    if (!GwReady || !Url) return;
    AskEx(RQ_OPENURL, NULL, 0, 0, Url, NULL, NULL);
}

int ApexWinCreate(const char *Title, int Width, int Height, unsigned Flags)
{
    UNREFERENCED_PARAMETER(Flags);
    if (!GwReady) return 0;
    GAMEWIN *g = NULL;
    ULONG f = KiDisableInterrupts();
    for (int i = 0; i < MAX_GAMEWIN && !g; i++)
        if (!Games[i].Used && !Games[i].Win.Open) { g = &Games[i]; g->Used = TRUE; g->Id = i + 1; }
    KiRestoreInterrupts(f);
    if (!g) return 0;
    g->Pid = PxCurrentProcessId();
    strncpy(g->Title, Title ? Title : "Program", sizeof(g->Title) - 1);
    g->QHead = g->QTail = 0;
    g->Display = 0; g->Ready = 1; g->Free = 2;
    g->HasReady = g->AnyFrame = FALSE;
    g->Focused = g->Captured = g->WantCapture = g->FullScreen = g->CloseRequested = g->ButtonsDown = FALSE;
    g->ClientW = g->ClientH = 0;
    KeClearEvent(&g->QEvent);
    Ask(RQ_CREATE, g, MAX(Width, 160), MAX(Height, 120));
    DbgPrint("GameWin: \"%s\" %dx%d (pid %u)\n", g->Title, g->ClientW, g->ClientH, g->Pid);
    return g->Id;
}

void ApexWinDestroy(int h)
{
    GAMEWIN *g = FromHandle(h);
    if (!g) return;
    Ask(RQ_DESTROY, g, 0, 0);
    for (int i = 0; i < 3; i++) if (g->Buf[i]) { ExFreePool(g->Buf[i]); g->Buf[i] = NULL; g->BufCap[i] = 0; }
}

void ApexWinGetSize(int h, int *Width, int *Height)
{
    GAMEWIN *g = FromHandle(h);
    if (Width) *Width = g ? g->ClientW : 0;
    if (Height) *Height = g ? g->ClientH : 0;
}

void ApexWinSetSize(int h, int Width, int Height)
{
    GAMEWIN *g = FromHandle(h);
    if (g && !g->FullScreen) Ask(RQ_SIZE, g, MAX(Width, 160), MAX(Height, 120));
}

void ApexWinSetTitle(int h, const char *Title)
{
    GAMEWIN *g = FromHandle(h);
    if (!g || !Title || !strcmp(g->Title, Title)) return;
    strncpy(g->Title, Title, sizeof(g->Title) - 1);
    Ask(RQ_TITLE, g, 0, 0);
}

void ApexWinSetFullscreen(int h, int On)
{
    GAMEWIN *g = FromHandle(h);
    if (g && (On != 0) != g->FullScreen) Ask(RQ_FULLSCREEN, g, On != 0, 0);
}

int ApexWinIsFullscreen(int h) { GAMEWIN *g = FromHandle(h); return g ? g->FullScreen : 0; }

void ApexWinCaptureMouse(int h, int On)
{
    GAMEWIN *g = FromHandle(h);
    if (g && (On != 0) != g->WantCapture) Ask(RQ_CAPTURE, g, On != 0, 0);
}

int ApexWinHasFocus(int h) { GAMEWIN *g = FromHandle(h); return g ? g->Focused : 0; }

int ApexWinPollEvent(int h, APEX_EVENT *Out)
{
    GAMEWIN *g = FromHandle(h);
    if (!g) return 0;
    int got = 0;
    ULONG f = KiDisableInterrupts();
    if (g->QTail != g->QHead) { *Out = g->Q[g->QTail]; g->QTail = (g->QTail + 1) % EVQ; got = 1; }
    KiRestoreInterrupts(f);
    return got;
}

int ApexWinWaitEvent(int h, APEX_EVENT *Out, int TimeoutMs)
{
    GAMEWIN *g = FromHandle(h);
    if (!g) return 0;
    for (;;) {
        if (ApexWinPollEvent(h, Out)) return 1;
        if (!TimeoutMs) return 0;
        if (!g->Used || (g->Pid && !PxIsProcessRunning(g->Pid))) return 0;   /* ending: don't wait forever (Milestone 33) */
        LARGE_INTEGER t;
        t.QuadPart = KE_MS_TO_RELATIVE(TimeoutMs < 0 ? 1000 : TimeoutMs);
        NTSTATUS st = KeWaitForSingleObject(&g->QEvent, UserRequest, KernelMode, FALSE, &t);
        if (st == STATUS_TIMEOUT && TimeoutMs > 0) return ApexWinPollEvent(h, Out);
    }
}

/* Pixels: 0x00RRGGBB (the top byte is ignored), Pitch in pixels */
void ApexWinPresent(int h, const uint32_t *Pixels, int Width, int Height, int Pitch)
{
    GAMEWIN *g = FromHandle(h);
    if (!g || !Pixels || Width <= 0 || Height <= 0) return;
    LONG fi = g->Free;
    LONG need = Width * Height;
    if (need > g->BufCap[fi]) {
        PULONG nb = ExAllocatePoolWithTag(NonPagedPool, (SIZE_T)need * 4, 'nWmG');
        if (!nb) return;
        if (g->Buf[fi]) ExFreePool(g->Buf[fi]);
        g->Buf[fi] = nb;
        g->BufCap[fi] = need;
    }
    PULONG dst = g->Buf[fi];
    for (int y = 0; y < Height; y++) {
        const uint32_t *s = Pixels + (SIZE_T)y * Pitch;
        PULONG d = dst + y * Width;
        for (int x = 0; x < Width; x++) d[x] = s[x] | 0xFF000000u;
    }
    g->BufW[fi] = Width;
    g->BufH[fi] = Height;
    g->Made++;
    /* Milestone 33: no more than about 60 pictures a second. A game that draws faster than the
       screen shows them only makes the desktop copy and scale frames nobody sees, and the whole
       system slows down (ClassiCube with its frame limit off). */
    ULONGLONG now = KeQueryTickCount();
    if (g->LastPresent && now - g->LastPresent < 16) KeSleepMs((ULONG)(16 - (now - g->LastPresent)));
    g->LastPresent = KeQueryTickCount();
    ULONG f = KiDisableInterrupts();
    LONG t = g->Ready; g->Ready = g->Free; g->Free = t;
    g->HasReady = TRUE;
    g->AnyFrame = TRUE;
    KiRestoreInterrupts(f);
    KeSetEvent(&DesktopWake, 0, FALSE);
}
