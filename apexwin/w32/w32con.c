/*
 * w32con.c - consoles for Windows console programs, and kernel32's console API.
 *
 * A console is a window of character cells (a screen buffer with scrollback) drawn with
 * the ApexOS monospaced font. Keys go into an input queue of INPUT_RECORDs; ReadConsole in
 * line mode edits a line with echo (Backspace, Esc, Left/Right, Home/End, Up/Down history).
 * When the program ends the window stays, saying so, until a key or the close button.
 */
#include "w32.h"

typedef struct { SHORT X, Y; } COORD;
typedef struct { SHORT Left, Top, Right, Bottom; } SMALL_RECT;
typedef struct { COORD dwSize, dwCursorPosition; WORD wAttributes; SMALL_RECT srWindow; COORD dwMaximumWindowSize; } CONSOLE_SCREEN_BUFFER_INFO;
typedef struct { DWORD dwSize; BOOL bVisible; } CONSOLE_CURSOR_INFO;
typedef struct { union { WCHAR UnicodeChar; CHAR AsciiChar; } Char; WORD Attributes; } CHAR_INFO;
typedef struct {
    WORD EventType;
    union {
        struct { BOOL bKeyDown; WORD wRepeatCount, wVirtualKeyCode, wVirtualScanCode; union { WCHAR UnicodeChar; CHAR AsciiChar; } uChar; DWORD dwControlKeyState; } Key;
        struct { COORD dwMousePosition; DWORD dwButtonState, dwControlKeyState, dwEventFlags; } Mouse;
        struct { COORD dwSize; } Size;
        BYTE Pad[16];
    };
} INPUT_RECORD;

#define ENABLE_PROCESSED_INPUT 1
#define ENABLE_LINE_INPUT 2
#define ENABLE_ECHO_INPUT 4
#define ENABLE_PROCESSED_OUTPUT 1
#define ENABLE_WRAP_AT_EOL_OUTPUT 2

#define CON_MAX 8
#define INQ 256
#define MAXW 200
#define MAXH 2000

typedef struct { WCHAR Ch; USHORT Attr; } CELL;

typedef struct _W32_CONSOLE {
    SHWINDOW Win;
    BOOLEAN Used, Registered, Finished, Closing, Opened;
    PW32_PROCESS P;
    ULONG Pid;
    SHORT W, H;                 /* the buffer */
    SHORT ViewW, ViewH, Top;    /* the window shows rows Top..Top+ViewH */
    LONG Back;                  /* rows scrolled back by the user */
    CELL *Cells;
    SHORT X, Y;
    USHORT Attr;
    BOOLEAN CursorOn, CursorVisible;
    ULONG CursorSize;
    DWORD InMode, OutMode;
    UINT InCp, OutCp;
    FAST_MUTEX Lock;
    volatile BOOLEAN Dirty, NeedTitle, NeedSize;
    CHAR TitleUtf8[160];
    WCHAR Title[128];
    /* input */
    INPUT_RECORD Q[INQ];
    ULONG QHead, QTail;
    KEVENT InEvent;
    WCHAR Pending[2048];        /* finished lines not yet read */
    ULONG PendLen, PendPos;
    WCHAR History[16][256];
    ULONG HistCount;
    ULONGLONG Blink;
    LONG CellW, CellH, Ascent;
    BOOLEAN CtrlC;
} W32_CONSOLE;

static W32_CONSOLE Cons[CON_MAX];

static const ULONG Pal[16] = {
    0xFF0C0C0C, 0xFF0037DA, 0xFF13A10E, 0xFF3A96DD, 0xFFC50F1F, 0xFF881798, 0xFFC19C00, 0xFFCCCCCC,
    0xFF767676, 0xFF3B78FF, 0xFF16C60C, 0xFF61D6D6, 0xFFE74856, 0xFFB4009E, 0xFFF9F1A5, 0xFFF2F2F2 };

/* code page 437 for 0x80..0xFF */
static const WCHAR Cp437[128] = {
    0xC7,0xFC,0xE9,0xE2,0xE4,0xE0,0xE5,0xE7,0xEA,0xEB,0xE8,0xEF,0xEE,0xEC,0xC4,0xC5,0xC9,0xE6,0xC6,0xF4,0xF6,0xF2,0xFB,0xF9,0xFF,0xD6,0xDC,0xA2,0xA3,0xA5,0x20A7,0x192,
    0xE1,0xED,0xF3,0xFA,0xF1,0xD1,0xAA,0xBA,0xBF,0x2310,0xAC,0xBD,0xBC,0xA1,0xAB,0xBB,0x2591,0x2592,0x2593,0x2502,0x2524,0x2561,0x2562,0x2556,0x2555,0x2563,0x2551,0x2557,0x255D,0x255C,0x255B,0x2510,
    0x2514,0x2534,0x252C,0x251C,0x2500,0x253C,0x255E,0x255F,0x255A,0x2554,0x2569,0x2566,0x2560,0x2550,0x256C,0x2567,0x2568,0x2564,0x2565,0x2559,0x2558,0x2552,0x2553,0x256B,0x256A,0x2518,0x250C,0x2588,0x2584,0x258C,0x2590,0x2580,
    0x3B1,0xDF,0x393,0x3C0,0x3A3,0x3C3,0xB5,0x3C4,0x3A6,0x398,0x3A9,0x3B4,0x221E,0x3C6,0x3B5,0x2229,0x2261,0xB1,0x2265,0x2264,0x2320,0x2321,0xF7,0x2248,0xB0,0x2219,0xB7,0x221A,0x207F,0xB2,0x25A0,0xA0 };

static WCHAR FromOem(W32_CONSOLE *c, UCHAR ch)
{
    if (ch < 0x80) return ch;
    if (c->OutCp == 437 || c->OutCp == 850) return Cp437[ch - 0x80];
    if (c->OutCp == 65001) return ch;
    CHAR a = (CHAR)ch;
    WCHAR w = ch;
    W32AtoW(&w, 1, &a, 1);
    return w;
}
static CHAR ToOem(W32_CONSOLE *c, WCHAR w)
{
    if (w < 0x80) return (CHAR)w;
    if (c->InCp == 437 || c->InCp == 850) { for (int i = 0; i < 128; i++) if (Cp437[i] == w) return (CHAR)(0x80 + i); return '?'; }
    CHAR a = '?';
    W32WtoA(&a, 1, &w, 1);
    return a;
}

static W32_CONSOLE *ConOf(PW32_PROCESS P) { return P ? P->ConsoleData : NULL; }
static W32_CONSOLE *MyCon(VOID) { return ConOf(W32CurrentProcess()); }

/* ------------------------------------------------------------ the screen buffer */
static CELL *Row(W32_CONSOLE *c, SHORT y) { return c->Cells + (LONG)y * c->W; }

static VOID ClearRow(W32_CONSOLE *c, SHORT y)
{
    CELL *r = Row(c, y);
    for (SHORT x = 0; x < c->W; x++) { r[x].Ch = L' '; r[x].Attr = c->Attr; }
}

static VOID ScrollUp(W32_CONSOLE *c)
{
    memmove(c->Cells, c->Cells + c->W, (LONG)(c->H - 1) * c->W * sizeof(CELL));
    ClearRow(c, c->H - 1);
}

/* the view follows the cursor */
static VOID Follow(W32_CONSOLE *c)
{
    if (c->Y < c->Top) c->Top = c->Y;
    if (c->Y >= c->Top + c->ViewH) c->Top = c->Y - c->ViewH + 1;
    if (c->Top < 0) c->Top = 0;
    c->Back = 0;
}

static VOID PutChar(W32_CONSOLE *c, WCHAR ch)
{
    BOOLEAN processed = (c->OutMode & ENABLE_PROCESSED_OUTPUT) != 0;
    if (processed) {
        switch (ch) {
        case L'\r': c->X = 0; return;
        case L'\n':
            c->X = 0;
            if (++c->Y >= c->H) { ScrollUp(c); c->Y = c->H - 1; }
            return;
        case L'\b': if (c->X > 0) c->X--; return;
        case L'\t': {
            SHORT n = 8 - (c->X % 8);
            while (n--) PutChar(c, L' ');
            return;
        }
        case 7: user32_MessageBeep(0); return;
        }
    }
    if (c->X >= c->W) {
        if (!(c->OutMode & ENABLE_WRAP_AT_EOL_OUTPUT)) { c->X = c->W - 1; }
        else { c->X = 0; if (++c->Y >= c->H) { ScrollUp(c); c->Y = c->H - 1; } }
    }
    CELL *r = Row(c, c->Y);
    r[c->X].Ch = ch;
    r[c->X].Attr = c->Attr;
    c->X++;
}

static VOID Wake(W32_CONSOLE *c) { if (!c->Dirty) { c->Dirty = TRUE; ShWakeDesktop(); } }

static VOID WriteW(W32_CONSOLE *c, LPCWSTR s, ULONG n)
{
    ExAcquireFastMutex(&c->Lock);
    for (ULONG i = 0; i < n; i++) PutChar(c, s[i]);
    Follow(c);
    c->CursorOn = TRUE;
    c->Blink = KeQueryTickCount();
    ExReleaseFastMutex(&c->Lock);
    Wake(c);
}

BOOLEAN W32ConsoleWrite(PW32_PROCESS P, LPCWSTR s, ULONG n)
{
    W32_CONSOLE *c = ConOf(P);
    if (!c) return FALSE;
    WriteW(c, s, n);
    return TRUE;
}

static BOOLEAN Resize(W32_CONSOLE *c, SHORT W, SHORT H)
{
    W = MAX(1, MIN(W, MAXW));
    H = MAX(1, MIN(H, MAXH));
    CELL *n = ExAllocatePoolWithTag(NonPagedPool, (LONG)W * H * sizeof(CELL), 'nC23');
    if (!n) return FALSE;
    for (LONG i = 0; i < (LONG)W * H; i++) { n[i].Ch = L' '; n[i].Attr = c->Attr; }
    if (c->Cells) {
        /* the bottom of the old buffer goes to the bottom of the new one, where the cursor is */
        SHORT rows = MIN(H, c->H), shift = c->Y >= H ? c->Y - H + 1 : 0;
        for (SHORT y = 0; y < rows && y + shift < c->H; y++)
            for (SHORT x = 0; x < MIN(W, c->W); x++) n[(LONG)y * W + x] = c->Cells[(LONG)(y + shift) * c->W + x];
        c->Y -= shift;
        ExFreePool(c->Cells);
    }
    c->Cells = n;
    c->W = W;
    c->H = H;
    if (c->X >= W) c->X = W - 1;
    if (c->Y >= H) c->Y = H - 1;
    if (c->ViewW > W) c->ViewW = W;
    if (c->ViewH > H) c->ViewH = H;
    Follow(c);
    return TRUE;
}

/* ------------------------------------------------------------ the window (desktop thread) */
static RECT ConClientFor(W32_CONSOLE *c, LONG x, LONG y)
{
    LONG w = c->ViewW * c->CellW + 2 * 6 + 17, h = c->ViewH * c->CellH + 2 * 4;
    return (RECT){ x, y, x + w, y + h };
}

static VOID ConPaint(PSHWINDOW sw, PSURFACE s, RECT cr)
{
    W32_CONSOLE *c = (W32_CONSOLE *)sw;
    GdiFillRect(s, cr, Pal[0]);
    if (!c->Cells) return;
    ExAcquireFastMutex(&c->Lock);
    PAPXFONT f = Apxw.FontMono ? Apxw.FontMono : Apxw.FontUi;
    LONG top = MAX(0, c->Top - c->Back);
    RECT clip = s->Clip;
    for (SHORT vy = 0; vy < c->ViewH && top + vy < c->H; vy++) {
        LONG py = cr.top + 4 + vy * c->CellH;
        if (py >= clip.bottom || py + c->CellH <= clip.top) continue;
        CELL *r = Row(c, (SHORT)(top + vy));
        for (SHORT x = 0; x < c->ViewW && x < c->W; x++) {
            LONG px = cr.left + 6 + x * c->CellW;
            USHORT a = r[x].Attr;
            BOOLEAN cur = c->CursorVisible && c->CursorOn && !c->Back && top + vy == c->Y && x == c->X && !c->Finished;
            ULONG bg = Pal[(a >> 4) & 15], fg = Pal[a & 15];
            RECT cell = { px, py, px + c->CellW, py + c->CellH };
            if (bg != Pal[0]) GdiFillRect(s, cell, bg);
            WCHAR ch = r[x].Ch;
            if (ch > L' ') {
                CHAR u[8];
                ULONG n = ShUtf16ToUtf8(u, sizeof(u), &ch, 1);
                u[n] = 0;
                FontDraw(s, f, px, py + c->Ascent, u, fg);
            }
            if (cur) {
                LONG ch2 = MAX(2, c->CellH * (LONG)c->CursorSize / 100);
                RECT cb = { px, py + c->CellH - ch2, px + c->CellW, py + c->CellH };
                GdiFillRect(s, cb, 0xFFF2F2F2);
            }
        }
    }
    /* a scroll bar, for the scrollback */
    RECT sb = { cr.right - 17, cr.top, cr.right, cr.bottom };
    GdiFillRect(s, sb, 0xFF2B2B2B);
    LONG total = MAX(c->Y + 1, c->Top + c->ViewH);
    if (total > c->ViewH) {
        LONG th = MAX(16, (sb.bottom - sb.top) * c->ViewH / total);
        LONG ty = sb.top + (LONG)((LONGLONG)(sb.bottom - sb.top - th) * top / MAX(total - c->ViewH, 1));
        RECT t = { sb.left + 4, ty, sb.right - 4, ty + th };
        GdiFillRect(s, t, 0xFF6E6E6E);
    }
    ExReleaseFastMutex(&c->Lock);
}

static VOID PushInput(W32_CONSOLE *c, const INPUT_RECORD *r)
{
    ULONG f = KiDisableInterrupts();
    ULONG next = (c->QTail + 1) % INQ;
    if (next != c->QHead) { c->Q[c->QTail] = *r; c->QTail = next; }
    KiRestoreInterrupts(f);
    KeSetEvent(&c->InEvent, 0, FALSE);
}

static VOID FinishedClose(W32_CONSOLE *c)
{
    c->Closing = TRUE;
}

static DWORD WINAPI CtrlThread(PVOID Arg);
static VOID ConKey(PSHWINDOW sw, PKEY_EVENT k)
{
    W32_CONSOLE *c = (W32_CONSOLE *)sw;
    if (c->Finished) { if (!k->Up) FinishedClose(c); return; }
    UINT vk = W32VkFromScan(k->Code, k->E0, TRUE);
    /* the window's own keys: scrolling back */
    if (!k->Up && k->Shift && (vk == VK_PRIOR || vk == VK_NEXT)) {
        LONG d = vk == VK_PRIOR ? c->ViewH - 1 : -(c->ViewH - 1);
        c->Back = MAX(0, MIN(c->Back + d, (LONG)c->Top));
        ShInvalidateWindow(sw);
        return;
    }
    if (c->Back) { c->Back = 0; ShInvalidateWindow(sw); }
    /* Ctrl+C: the program's handlers, on a thread of their own */
    if (!k->Up && k->Ctrl && !k->Alt && vk == 'C' && (c->InMode & ENABLE_PROCESSED_INPUT) && c->P && !c->CtrlC) {
        c->CtrlC = TRUE;
        PW32_THREAD t = W32CreateThread(c->P, (PVOID)CtrlThread, (PVOID)0, 0x10000, FALSE);
        if (!t) c->CtrlC = FALSE;
        return;
    }
    INPUT_RECORD r;
    memset(&r, 0, sizeof(r));
    r.EventType = 1;
    r.Key.bKeyDown = !k->Up;
    r.Key.wRepeatCount = 1;
    r.Key.wVirtualKeyCode = (WORD)(vk == VK_LSHIFT || vk == VK_RSHIFT ? VK_SHIFT : vk == VK_LCONTROL || vk == VK_RCONTROL ? VK_CONTROL : vk == VK_LMENU || vk == VK_RMENU ? VK_MENU : vk);
    r.Key.wVirtualScanCode = k->Code;
    WCHAR ch = (UCHAR)k->Ch;
    if (k->Ch == '\n') ch = L'\r';
    if (k->Ctrl && !k->Alt && vk >= 'A' && vk <= 'Z') ch = (WCHAR)(vk - 'A' + 1);
    if (k->Alt) ch = 0;
    r.Key.uChar.UnicodeChar = ch;
    r.Key.dwControlKeyState = (k->Shift ? 0x10 : 0) | (k->Ctrl ? 0x08 : 0) | (k->Alt ? 0x02 : 0) | (k->E0 ? 0x100 : 0);
    PushInput(c, &r);
}

static VOID ConWheel(PSHWINDOW sw, LONG Delta)
{
    W32_CONSOLE *c = (W32_CONSOLE *)sw;
    c->Back = MAX(0, MIN(c->Back + (Delta > 0 ? 3 : -3), (LONG)c->Top));
    ShInvalidateWindow(sw);
}

static BOOLEAN ConQueryClose(PSHWINDOW sw)
{
    W32_CONSOLE *c = (W32_CONSOLE *)sw;
    if (c->Finished || !c->P) { c->Closing = TRUE; return TRUE; }
    /* closing the console ends the program, as in Windows */
    PW32_PROCESS P = W32FindProcess(c->Pid);
    if (P && !P->Exiting) W32TerminateProcess(P, 0xC000013A);
    return FALSE;
}

static VOID ConTick(PSHWINDOW sw)
{
    W32_CONSOLE *c = (W32_CONSOLE *)sw;
    if (!c->Used) return;
    if (c->Closing) {
        c->Closing = FALSE;
        if (sw->Open) ShCloseWindow(sw);
        /* the slot is free once the program is gone too */
        if (!c->P) {
            ExAcquireFastMutex(&c->Lock);
            if (c->Cells) { ExFreePool(c->Cells); c->Cells = NULL; }
            ExReleaseFastMutex(&c->Lock);
            c->Used = FALSE;
        }
        return;
    }
    if (c->NeedTitle) { c->NeedTitle = FALSE; ShInvalidateWindow(sw); ShInvalidateTaskbar(); }
    if (c->NeedSize) {
        c->NeedSize = FALSE;
        RECT cl = ShClientRect(sw);
        RECT want = ConClientFor(c, cl.left, cl.top);
        ShInvalidateWindow(sw);
        sw->Rect = (RECT){ want.left - FRAME, want.top - TITLE_H, want.right + FRAME, want.bottom + FRAME };
        ShInvalidateWindow(sw);
    }
    ULONGLONG now = KeQueryTickCount();
    if (now - c->Blink >= 530) {
        c->Blink = now;
        c->CursorOn = !c->CursorOn;
        c->Dirty = TRUE;
    }
    if (c->Dirty) { c->Dirty = FALSE; ShInvalidate(ShClientRect(sw)); }
}

static int ConHit(PSHWINDOW w, LONG x, LONG y, RECT c) { UNREFERENCED_PARAMETER(w); UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(c); return 1; }
static VOID ConClick(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN d) { UNREFERENCED_PARAMETER(w); UNREFERENCED_PARAMETER(id); UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(d); }

static VOID OpenOnDesktop(PVOID Ctx)
{
    W32_CONSOLE *c = Ctx;
    if (!c->Registered) { ShRegisterWindow(&c->Win); c->Registered = TRUE; }
    PAPXFONT f = Apxw.FontMono ? Apxw.FontMono : Apxw.FontUi;
    c->CellW = MAX(6, FontMeasure(f, "M"));
    c->CellH = f->LineHeight > 0 ? f->LineHeight : 16;
    c->Ascent = f->Ascent;
    /* a cascade from the top left, inside the work area */
    static LONG next;
    LONG x = 80 + (next % 6) * 30, y = 50 + (next % 6) * 30;
    next++;
    RECT cl = ConClientFor(c, x, y);
    LONG maxW = Apxw.Width - 2 * FRAME, maxH = Apxw.Height - TASKBAR_H - TITLE_H - FRAME;
    while (cl.right - cl.left > maxW && c->ViewW > 40) { c->ViewW -= 4; cl = ConClientFor(c, x, y); }
    while (cl.bottom - cl.top > maxH && c->ViewH > 10) { c->ViewH -= 2; cl = ConClientFor(c, x, y); }
    if (cl.right + FRAME > Apxw.Width) { LONG d = cl.right + FRAME - Apxw.Width; cl.left -= d; cl.right -= d; }
    if (cl.bottom + FRAME > Apxw.Height - TASKBAR_H) { LONG d = cl.bottom + FRAME - (Apxw.Height - TASKBAR_H); cl.top -= d; cl.bottom -= d; }
    c->Win.Rect = (RECT){ cl.left - FRAME, cl.top - TITLE_H, cl.right + FRAME, cl.bottom + FRAME };
    ShOpenWindow(&c->Win);
}

VOID W32ConsoleOpen(PW32_PROCESS P)
{
    if (P->ConsoleData) return;
    W32_CONSOLE *c = NULL;
    for (int i = 0; i < CON_MAX; i++) if (!Cons[i].Used) { c = &Cons[i]; break; }
    if (!c) { DbgPrint("W32: no console free for %s\n", P->Name); return; }
    BOOLEAN reg = c->Registered;
    SHWINDOW keep = c->Win;
    memset(c, 0, sizeof(*c));
    c->Registered = reg;
    if (reg) { c->Win.MinW = keep.MinW; c->Win.MinH = keep.MinH; }
    c->Used = TRUE;
    c->P = P;
    c->Pid = P->Pid;
    c->Attr = 0x07;
    c->InMode = ENABLE_PROCESSED_INPUT | ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT | 0x10 /* MOUSE */ | 0x80 /* EXTENDED */;
    c->OutMode = ENABLE_PROCESSED_OUTPUT | ENABLE_WRAP_AT_EOL_OUTPUT;
    c->InCp = c->OutCp = 437;
    c->ViewW = 80;
    c->ViewH = 25;
    c->CursorVisible = TRUE;
    c->CursorSize = 25;
    ExInitializeFastMutex(&c->Lock);
    KeInitializeEvent(&c->InEvent, NotificationEvent, FALSE);
    Resize(c, 80, 300);
    c->Top = 0;
    /* the title: the program's path, as Windows shows it */
    wcsncpy(c->Title, P->ImagePath, 127);
    W32Utf8FromW(c->TitleUtf8, sizeof(c->TitleUtf8), c->Title);
    SHWINDOW *s = &c->Win;
    s->Title = c->TitleUtf8;
    s->Paint = ConPaint;
    s->NoDarkFilter = TRUE;
    s->HitTest = ConHit;
    s->Click = ConClick;
    s->Key = ConKey;
    s->Wheel = ConWheel;
    s->Tick = ConTick;
    s->QueryClose = ConQueryClose;
    s->WantKeyUp = TRUE;
    s->FixedSize = TRUE;
    s->Elevated = P->Elevated;
    s->MinW = 200;
    s->MinH = 100;
    P->ConsoleData = c;
    P->ConsoleWin = &c->Win;
    /* the standard handles */
    PW32_OBJECT in = W32NewObject(W32H_CONSOLE_IN), out = W32NewObject(W32H_CONSOLE_OUT), err = W32NewObject(W32H_CONSOLE_OUT);
    if (in) { in->Console.Con = c; wcscpy(in->Name, L"CONIN$"); }
    if (out) { out->Console.Con = c; wcscpy(out->Name, L"CONOUT$"); }
    if (err) { err->Console.Con = c; wcscpy(err->Name, L"CONOUT$"); }
    PW32_PROCESS cur = W32CurrentProcess();
    /* handles belong to the process being started: make them there */
    UNREFERENCED_PARAMETER(cur);
    P->StdIn = in ? W32NewHandleIn(P, in) : NULL;
    P->StdOut = out ? W32NewHandleIn(P, out) : NULL;
    P->StdErr = err ? W32NewHandleIn(P, err) : NULL;
    c->Opened = TRUE;
    W32OnDesktop(OpenOnDesktop, c);
}

/* the program ended: the window stays, saying so */
VOID W32ConsoleClose(PW32_PROCESS P)
{
    W32_CONSOLE *c = ConOf(P);
    if (!c) return;
    WCHAR msg[160];
    W32Swprintf(msg, 160, L"\r\n[%s ended with exit code %d. Press any key to close this window.]", P->Name[0] ? L"The program" : L"The program", (int)P->ExitCode);
    c->Attr = 0x08;
    if (c->X) WriteW(c, L"\r\n", 2);
    WriteW(c, msg + 2, (ULONG)wcslen(msg + 2));
    c->P = NULL;
    c->Finished = TRUE;
    P->ConsoleData = NULL;
    P->ConsoleWin = NULL;
    KeSetEvent(&c->InEvent, 0, FALSE);
    /* closed already by the user: the slot can go */
    if (!c->Win.Open) c->Closing = TRUE;
    ShWakeDesktop();
}

VOID W32ConsoleInitialize(VOID) {}

/* ------------------------------------------------------------ Ctrl+C */
static DWORD WINAPI CtrlThread(PVOID Arg)
{
    DWORD ev = (DWORD)(ULONG_PTR)Arg;
    PW32_PROCESS P = W32CurrentProcess();
    W32_CONSOLE *c = ConOf(P);
    BOOL handled = FALSE;
    if (P) for (int i = 7; i >= 0 && !handled; i--) {
        PVOID h = P->CtrlHandlers[i];
        if (!h) continue;
        if (h == (PVOID)1) { handled = TRUE; break; }          /* SetConsoleCtrlHandler(NULL, TRUE): ignore */
        handled = ((BOOL (WINAPI *)(DWORD))h)(ev);
    }
    if (c) c->CtrlC = FALSE;
    if (!handled) W32ExitProcess(0xC000013A);
    return 0;
}

/* ------------------------------------------------------------ input */
static BOOLEAN PopInput(W32_CONSOLE *c, INPUT_RECORD *r, BOOLEAN Remove)
{
    ULONG f = KiDisableInterrupts();
    BOOLEAN any = c->QHead != c->QTail;
    if (any) { *r = c->Q[c->QHead]; if (Remove) c->QHead = (c->QHead + 1) % INQ; }
    if (c->QHead == c->QTail) KeClearEvent(&c->InEvent);
    KiRestoreInterrupts(f);
    return any;
}

static BOOLEAN WaitInput(W32_CONSOLE *c)
{
    for (;;) {
        if (c->QHead != c->QTail) return TRUE;
        if (c->Finished) return FALSE;
        ULONG which;
        W32WaitObjects(0, NULL, FALSE, 250, FALSE, &c->InEvent, &which);
        W32CheckExit();
    }
}

/* the cursor's place, while a line is edited */
static VOID MoveBack(W32_CONSOLE *c, ULONG n)
{
    ExAcquireFastMutex(&c->Lock);
    while (n--) { if (c->X > 0) c->X--; else if (c->Y > 0) { c->Y--; c->X = c->W - 1; } }
    ExReleaseFastMutex(&c->Lock);
}

/* a line, edited with echo, into Pending */
static VOID ReadLine(W32_CONSOLE *c)
{
    WCHAR line[256];
    ULONG len = 0, pos = 0, hist = c->HistCount;
    BOOLEAN echo = (c->InMode & ENABLE_ECHO_INPUT) != 0;
    for (;;) {
        if (!WaitInput(c)) break;
        INPUT_RECORD r;
        memset(&r, 0, sizeof(r));
        if (!PopInput(c, &r, TRUE) || r.EventType != 1 || !r.Key.bKeyDown) continue;
        WCHAR ch = r.Key.uChar.UnicodeChar;
        WORD vk = r.Key.wVirtualKeyCode;
        if (ch == L'\r') {
            if (echo) { /* the cursor to the end, then a new line */ WriteW(c, line + pos, len - pos); WriteW(c, L"\r\n", 2); }
            break;
        }
        if (ch == 0x1A && (c->InMode & ENABLE_PROCESSED_INPUT) && !len) { line[len++] = 0x1A; pos = len; continue; }   /* Ctrl+Z: end of input */
        if (ch == L'\b') {
            if (!pos) continue;
            memmove(line + pos - 1, line + pos, (len - pos) * sizeof(WCHAR));
            len--; pos--;
            if (echo) { MoveBack(c, 1); WriteW(c, line + pos, len - pos); WriteW(c, L" ", 1); MoveBack(c, len - pos + 1); }
            continue;
        }
        if (vk == VK_ESCAPE) {
            if (echo) { MoveBack(c, pos); for (ULONG i = 0; i < len; i++) WriteW(c, L" ", 1); MoveBack(c, len); }
            len = pos = 0;
            continue;
        }
        if (vk == VK_LEFT) { if (pos) { pos--; if (echo) MoveBack(c, 1); } continue; }
        if (vk == VK_RIGHT) { if (pos < len) { if (echo) WriteW(c, line + pos, 1); pos++; } continue; }
        if (vk == VK_HOME) { if (echo) MoveBack(c, pos); pos = 0; continue; }
        if (vk == VK_END) { if (echo) WriteW(c, line + pos, len - pos); pos = len; continue; }
        if (vk == VK_DELETE) {
            if (pos >= len) continue;
            memmove(line + pos, line + pos + 1, (len - pos - 1) * sizeof(WCHAR));
            len--;
            if (echo) { WriteW(c, line + pos, len - pos); WriteW(c, L" ", 1); MoveBack(c, len - pos + 1); }
            continue;
        }
        if (vk == VK_UP || vk == VK_DOWN) {
            if (!c->HistCount) continue;
            if (vk == VK_UP && hist > 0) hist--;
            else if (vk == VK_DOWN && hist < c->HistCount) hist++;
            else continue;
            LPCWSTR h = hist < c->HistCount ? c->History[hist] : L"";
            if (echo) { MoveBack(c, pos); for (ULONG i = 0; i < len; i++) WriteW(c, L" ", 1); MoveBack(c, len); }
            len = pos = (ULONG)wcslen(h);
            memcpy(line, h, len * sizeof(WCHAR));
            if (echo) WriteW(c, line, len);
            continue;
        }
        if (!ch || ch < L' ' || len >= 254) continue;
        memmove(line + pos + 1, line + pos, (len - pos) * sizeof(WCHAR));
        line[pos] = ch;
        len++;
        if (echo) { WriteW(c, line + pos, len - pos); MoveBack(c, len - pos - 1); }
        pos++;
    }
    /* history */
    if (len && line[0] != 0x1A) {
        if (c->HistCount == 16) { memmove(c->History[0], c->History[1], 15 * sizeof(c->History[0])); c->HistCount--; }
        memcpy(c->History[c->HistCount], line, len * sizeof(WCHAR));
        c->History[c->HistCount][len] = 0;
        c->HistCount++;
    }
    if (c->PendLen + len + 2 <= ARRAYSIZE(c->Pending)) {
        memcpy(c->Pending + c->PendLen, line, len * sizeof(WCHAR));
        c->PendLen += len;
        if (!(len == 1 && line[0] == 0x1A)) { c->Pending[c->PendLen++] = L'\r'; c->Pending[c->PendLen++] = L'\n'; }
    }
}

BOOLEAN W32ConsoleRead(PW32_PROCESS P, PWCHAR Out, ULONG Max, PULONG Got, BOOLEAN Line)
{
    W32_CONSOLE *c = ConOf(P);
    *Got = 0;
    if (!c || !Max) return c != NULL;
    if (Line && (c->InMode & ENABLE_LINE_INPUT)) {
        if (c->PendPos >= c->PendLen) { c->PendLen = c->PendPos = 0; ReadLine(c); }
        ULONG n = MIN(Max, c->PendLen - c->PendPos);
        memcpy(Out, c->Pending + c->PendPos, n * sizeof(WCHAR));
        c->PendPos += n;
        *Got = n;
        return TRUE;
    }
    /* raw: the characters there are, at least one */
    while (*Got < Max) {
        if (!*Got) { if (!WaitInput(c)) break; }
        INPUT_RECORD r;
        if (!PopInput(c, &r, TRUE)) break;
        if (r.EventType != 1 || !r.Key.bKeyDown || !r.Key.uChar.UnicodeChar) continue;
        Out[(*Got)++] = r.Key.uChar.UnicodeChar;
        if (c->InMode & ENABLE_ECHO_INPUT) WriteW(c, &r.Key.uChar.UnicodeChar, 1);
    }
    return TRUE;
}

/* ------------------------------------------------------------ handles */
static W32_CONSOLE *ConFromHandle(HANDLE h, BOOLEAN *IsIn)
{
    PW32_OBJECT o = W32Ref(h, W32H_FREE);
    if (!o) return NULL;
    W32_CONSOLE *c = NULL;
    if (o->Type == W32H_CONSOLE_IN || o->Type == W32H_CONSOLE_OUT) { c = o->Console.Con; if (IsIn) *IsIn = o->Type == W32H_CONSOLE_IN; }
    W32DerefObject(o);
    if (c && !c->Used) c = NULL;
    if (!c) W32SetLastError(ERROR_INVALID_HANDLE);
    return c;
}

HANDLE W32ConsoleHandle(DWORD Which)
{
    PW32_PROCESS P = W32CurrentProcess();
    W32_CONSOLE *c = ConOf(P);
    if (!c) { W32SetLastError(ERROR_INVALID_HANDLE); return INVALID_HANDLE_VALUE; }
    PW32_OBJECT o = W32NewObject(Which == (DWORD)-10 ? W32H_CONSOLE_IN : W32H_CONSOLE_OUT);
    if (!o) return INVALID_HANDLE_VALUE;
    o->Console.Con = c;
    wcscpy(o->Name, Which == (DWORD)-10 ? L"CONIN$" : L"CONOUT$");
    return W32NewHandle(o);
}

BOOL W32ConsoleWriteHandle(PW32_OBJECT o, LPCVOID Buf, DWORD n, LPDWORD Written, BOOLEAN Unicode)
{
    W32_CONSOLE *c = o->Console.Con;
    if (Written) *Written = 0;
    if (!c || !c->Used) { if (Written) *Written = n; return TRUE; }
    if (Unicode) WriteW(c, Buf, n);
    else {
        WCHAR tmp[256];
        const UCHAR *p = Buf;
        for (DWORD i = 0; i < n;) {
            ULONG k = 0;
            if (c->OutCp == 65001) {
                /* UTF-8, a piece at a time on character boundaries */
                ULONG end = MIN(n, i + 200u);
                while (end < n && (p[end] & 0xC0) == 0x80) end++;
                k = 0;
                for (ULONG j = i; j < end && k < 255;) {
                    UCHAR b = p[j];
                    ULONG cp, len;
                    if (b < 0x80) { cp = b; len = 1; }
                    else if ((b & 0xE0) == 0xC0 && j + 1 < end) { cp = ((b & 0x1F) << 6) | (p[j + 1] & 0x3F); len = 2; }
                    else if ((b & 0xF0) == 0xE0 && j + 2 < end) { cp = ((b & 0x0F) << 12) | ((p[j + 1] & 0x3F) << 6) | (p[j + 2] & 0x3F); len = 3; }
                    else { cp = '?'; len = 1; }
                    tmp[k++] = (WCHAR)cp;
                    j += len;
                }
                WriteW(c, tmp, k);
                i = end;
                continue;
            }
            for (; i < n && k < 256; i++) tmp[k++] = FromOem(c, p[i]);
            WriteW(c, tmp, k);
        }
    }
    if (Written) *Written = n;
    return TRUE;
}

BOOL W32ConsoleReadHandle(PW32_OBJECT o, LPVOID Buf, DWORD n, LPDWORD Read, BOOLEAN Unicode)
{
    W32_CONSOLE *c = o->Console.Con;
    if (Read) *Read = 0;
    if (!c || !c->Used || !c->P) return TRUE;
    WCHAR tmp[512];
    ULONG got = 0;
    W32ConsoleRead(c->P, Unicode ? (PWCHAR)Buf : tmp, Unicode ? n : MIN(n, 512u), &got, TRUE);
    if (!Unicode) for (ULONG i = 0; i < got; i++) ((PCHAR)Buf)[i] = ToOem(c, tmp[i]);
    /* Ctrl+Z at the start of a line: the end of the input */
    if (got == 1 && (Unicode ? ((PWCHAR)Buf)[0] : (WCHAR)((PCHAR)Buf)[0]) == 0x1A) got = 0;
    if (Read) *Read = got;
    return TRUE;
}

/* ------------------------------------------------------------ the API */
HANDLE WINAPI kernel32_GetStdHandle(DWORD n)
{
    PW32_PROCESS P = W32CurrentProcess();
    if (!P) return INVALID_HANDLE_VALUE;
    switch (n) {
    case (DWORD)-10: return P->StdIn;
    case (DWORD)-11: return P->StdOut;
    case (DWORD)-12: return P->StdErr;
    }
    W32SetLastError(ERROR_INVALID_HANDLE);
    return INVALID_HANDLE_VALUE;
}
BOOL WINAPI kernel32_SetStdHandle(DWORD n, HANDLE h)
{
    PW32_PROCESS P = W32CurrentProcess();
    if (!P) return FALSE;
    switch (n) {
    case (DWORD)-10: P->StdIn = h; return TRUE;
    case (DWORD)-11: P->StdOut = h; return TRUE;
    case (DWORD)-12: P->StdErr = h; return TRUE;
    }
    return FALSE;
}
BOOL WINAPI kernel32_AllocConsole(VOID)
{
    PW32_PROCESS P = W32CurrentProcess();
    if (!P || P->ConsoleData) { W32SetLastError(ERROR_ACCESS_DENIED); return FALSE; }
    P->Console = TRUE;
    W32ConsoleOpen(P);
    return P->ConsoleData != NULL;
}
BOOL WINAPI kernel32_FreeConsole(VOID)
{
    PW32_PROCESS P = W32CurrentProcess();
    W32_CONSOLE *c = ConOf(P);
    if (!c) return FALSE;
    c->P = NULL;
    c->Finished = TRUE;
    c->Closing = TRUE;
    P->ConsoleData = NULL;
    P->ConsoleWin = NULL;
    ShWakeDesktop();
    return TRUE;
}
BOOL WINAPI kernel32_AttachConsole(DWORD pid) { UNREFERENCED_PARAMETER(pid); W32SetLastError(ERROR_INVALID_HANDLE); return FALSE; }
HWND WINAPI kernel32_GetConsoleWindow(VOID) { return MyCon() ? (HWND)(ULONG_PTR)0x00020010 : NULL; }

BOOL WINAPI kernel32_WriteConsoleW(HANDLE h, const VOID *Buf, DWORD n, LPDWORD Written, LPVOID r)
{
    UNREFERENCED_PARAMETER(r);
    PW32_OBJECT o = W32Ref(h, W32H_CONSOLE_OUT);
    if (!o) return FALSE;
    BOOL ok = W32ConsoleWriteHandle(o, Buf, n, Written, TRUE);
    W32DerefObject(o);
    return ok;
}
BOOL WINAPI kernel32_WriteConsoleA(HANDLE h, const VOID *Buf, DWORD n, LPDWORD Written, LPVOID r)
{
    UNREFERENCED_PARAMETER(r);
    PW32_OBJECT o = W32Ref(h, W32H_CONSOLE_OUT);
    if (!o) return FALSE;
    BOOL ok = W32ConsoleWriteHandle(o, Buf, n, Written, FALSE);
    W32DerefObject(o);
    return ok;
}
BOOL WINAPI kernel32_ReadConsoleW(HANDLE h, LPVOID Buf, DWORD n, LPDWORD Read, PVOID ctl)
{
    UNREFERENCED_PARAMETER(ctl);
    PW32_OBJECT o = W32Ref(h, W32H_CONSOLE_IN);
    if (!o) return FALSE;
    BOOL ok = W32ConsoleReadHandle(o, Buf, n, Read, TRUE);
    W32DerefObject(o);
    return ok;
}
BOOL WINAPI kernel32_ReadConsoleA(HANDLE h, LPVOID Buf, DWORD n, LPDWORD Read, PVOID ctl)
{
    UNREFERENCED_PARAMETER(ctl);
    PW32_OBJECT o = W32Ref(h, W32H_CONSOLE_IN);
    if (!o) return FALSE;
    BOOL ok = W32ConsoleReadHandle(o, Buf, n, Read, FALSE);
    W32DerefObject(o);
    return ok;
}

static BOOL ReadInputI(HANDLE h, INPUT_RECORD *r, DWORD n, LPDWORD Read, BOOLEAN Remove, BOOLEAN Unicode)
{
    W32_CONSOLE *c = ConFromHandle(h, NULL);
    if (Read) *Read = 0;
    if (!c) return FALSE;
    if (Remove && !WaitInput(c)) return TRUE;
    DWORD k = 0;
    ULONG f = KiDisableInterrupts();
    ULONG i = c->QHead;
    while (k < n && i != c->QTail) {
        r[k] = c->Q[i];
        if (!Unicode && r[k].EventType == 1) r[k].Key.uChar.AsciiChar = ToOem(c, r[k].Key.uChar.UnicodeChar), *((PCHAR)&r[k].Key.uChar + 1) = 0;
        k++;
        i = (i + 1) % INQ;
    }
    if (Remove) { c->QHead = i; if (c->QHead == c->QTail) KeClearEvent(&c->InEvent); }
    KiRestoreInterrupts(f);
    if (Read) *Read = k;
    return TRUE;
}
BOOL WINAPI kernel32_ReadConsoleInputW(HANDLE h, INPUT_RECORD *r, DWORD n, LPDWORD rd) { return ReadInputI(h, r, n, rd, TRUE, TRUE); }
BOOL WINAPI kernel32_ReadConsoleInputA(HANDLE h, INPUT_RECORD *r, DWORD n, LPDWORD rd) { return ReadInputI(h, r, n, rd, TRUE, FALSE); }
BOOL WINAPI kernel32_PeekConsoleInputW(HANDLE h, INPUT_RECORD *r, DWORD n, LPDWORD rd) { return ReadInputI(h, r, n, rd, FALSE, TRUE); }
BOOL WINAPI kernel32_PeekConsoleInputA(HANDLE h, INPUT_RECORD *r, DWORD n, LPDWORD rd) { return ReadInputI(h, r, n, rd, FALSE, FALSE); }
BOOL WINAPI kernel32_GetNumberOfConsoleInputEvents(HANDLE h, LPDWORD n)
{
    W32_CONSOLE *c = ConFromHandle(h, NULL);
    if (!c || !n) return FALSE;
    *n = (c->QTail - c->QHead + INQ) % INQ;
    return TRUE;
}
BOOL WINAPI kernel32_FlushConsoleInputBuffer(HANDLE h)
{
    W32_CONSOLE *c = ConFromHandle(h, NULL);
    if (!c) return FALSE;
    c->QHead = c->QTail;
    c->PendLen = c->PendPos = 0;
    KeClearEvent(&c->InEvent);
    return TRUE;
}
BOOL WINAPI kernel32_WriteConsoleInputW(HANDLE h, const INPUT_RECORD *r, DWORD n, LPDWORD w)
{
    W32_CONSOLE *c = ConFromHandle(h, NULL);
    if (!c) return FALSE;
    for (DWORD i = 0; i < n; i++) PushInput(c, &r[i]);
    if (w) *w = n;
    return TRUE;
}
BOOL WINAPI kernel32_WriteConsoleInputA(HANDLE h, const INPUT_RECORD *r, DWORD n, LPDWORD w) { return kernel32_WriteConsoleInputW(h, r, n, w); }

BOOL WINAPI kernel32_GetConsoleMode(HANDLE h, LPDWORD m)
{
    BOOLEAN in = FALSE;
    W32_CONSOLE *c = ConFromHandle(h, &in);
    if (!c || !m) return FALSE;
    *m = in ? c->InMode : c->OutMode;
    return TRUE;
}
BOOL WINAPI kernel32_SetConsoleMode(HANDLE h, DWORD m)
{
    BOOLEAN in = FALSE;
    W32_CONSOLE *c = ConFromHandle(h, &in);
    if (!c) return FALSE;
    if (in) c->InMode = m; else c->OutMode = m;
    return TRUE;
}

BOOL WINAPI kernel32_GetConsoleScreenBufferInfo(HANDLE h, CONSOLE_SCREEN_BUFFER_INFO *i)
{
    W32_CONSOLE *c = ConFromHandle(h, NULL);
    if (!c || !i) return FALSE;
    i->dwSize = (COORD){ c->W, c->H };
    i->dwCursorPosition = (COORD){ c->X >= c->W ? c->W - 1 : c->X, c->Y };
    i->wAttributes = c->Attr;
    i->srWindow = (SMALL_RECT){ 0, c->Top, c->ViewW - 1, c->Top + c->ViewH - 1 };
    i->dwMaximumWindowSize = (COORD){ MIN(c->W, (SHORT)MAXW), MIN(c->H, (SHORT)60) };
    return TRUE;
}
typedef struct { ULONG cbSize; COORD dwSize, dwCursorPosition; WORD wAttributes; SMALL_RECT srWindow; COORD dwMaximumWindowSize; WORD wPopupAttributes; BOOL bFullscreenSupported; COLORREF ColorTable[16]; } CONSOLE_SCREEN_BUFFER_INFOEX;
BOOL WINAPI kernel32_GetConsoleScreenBufferInfoEx(HANDLE h, CONSOLE_SCREEN_BUFFER_INFOEX *x)
{
    CONSOLE_SCREEN_BUFFER_INFO i;
    if (!x || !kernel32_GetConsoleScreenBufferInfo(h, &i)) return FALSE;
    x->dwSize = i.dwSize; x->dwCursorPosition = i.dwCursorPosition; x->wAttributes = i.wAttributes; x->srWindow = i.srWindow;
    x->dwMaximumWindowSize = i.dwMaximumWindowSize; x->wPopupAttributes = 0xF5; x->bFullscreenSupported = FALSE;
    for (int k = 0; k < 16; k++) x->ColorTable[k] = W32RGB(GetR(Pal[k]), GetG(Pal[k]), GetB(Pal[k]));
    return TRUE;
}
BOOL WINAPI kernel32_SetConsoleScreenBufferInfoEx(HANDLE h, PVOID x) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(x); return TRUE; }
BOOL WINAPI kernel32_SetConsoleCursorPosition(HANDLE h, COORD p)
{
    W32_CONSOLE *c = ConFromHandle(h, NULL);
    if (!c) return FALSE;
    if (p.X < 0 || p.Y < 0 || p.X >= c->W || p.Y >= c->H) { W32SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    ExAcquireFastMutex(&c->Lock);
    c->X = p.X;
    c->Y = p.Y;
    if (c->Y < c->Top || c->Y >= c->Top + c->ViewH) Follow(c);
    ExReleaseFastMutex(&c->Lock);
    Wake(c);
    return TRUE;
}
BOOL WINAPI kernel32_SetConsoleTextAttribute(HANDLE h, WORD a)
{
    W32_CONSOLE *c = ConFromHandle(h, NULL);
    if (!c) return FALSE;
    c->Attr = a;
    return TRUE;
}
BOOL WINAPI kernel32_GetConsoleCursorInfo(HANDLE h, CONSOLE_CURSOR_INFO *i)
{
    W32_CONSOLE *c = ConFromHandle(h, NULL);
    if (!c || !i) return FALSE;
    i->dwSize = c->CursorSize;
    i->bVisible = c->CursorVisible;
    return TRUE;
}
BOOL WINAPI kernel32_SetConsoleCursorInfo(HANDLE h, const CONSOLE_CURSOR_INFO *i)
{
    W32_CONSOLE *c = ConFromHandle(h, NULL);
    if (!c || !i) return FALSE;
    c->CursorSize = MAX(1u, MIN(i->dwSize, 100u));
    c->CursorVisible = i->bVisible != 0;
    Wake(c);
    return TRUE;
}

static BOOL FillI(HANDLE h, WCHAR Ch, BOOLEAN DoCh, WORD Attr, BOOLEAN DoAttr, DWORD n, COORD at, LPDWORD Done)
{
    W32_CONSOLE *c = ConFromHandle(h, NULL);
    if (Done) *Done = 0;
    if (!c) return FALSE;
    ExAcquireFastMutex(&c->Lock);
    LONG pos = (LONG)at.Y * c->W + at.X, end = MIN(pos + (LONG)n, (LONG)c->W * c->H);
    DWORD k = 0;
    for (LONG i = MAX(pos, 0L); i < end; i++, k++) {
        if (DoCh) c->Cells[i].Ch = Ch;
        if (DoAttr) c->Cells[i].Attr = Attr;
    }
    ExReleaseFastMutex(&c->Lock);
    if (Done) *Done = k;
    Wake(c);
    return TRUE;
}
BOOL WINAPI kernel32_FillConsoleOutputCharacterW(HANDLE h, WCHAR ch, DWORD n, COORD at, LPDWORD d) { return FillI(h, ch, TRUE, 0, FALSE, n, at, d); }
BOOL WINAPI kernel32_FillConsoleOutputCharacterA(HANDLE h, CHAR ch, DWORD n, COORD at, LPDWORD d)
{
    W32_CONSOLE *c = ConFromHandle(h, NULL);
    return FillI(h, c ? FromOem(c, (UCHAR)ch) : (WCHAR)ch, TRUE, 0, FALSE, n, at, d);
}
BOOL WINAPI kernel32_FillConsoleOutputAttribute(HANDLE h, WORD a, DWORD n, COORD at, LPDWORD d) { return FillI(h, 0, FALSE, a, TRUE, n, at, d); }

static BOOL WriteCellsI(HANDLE h, const VOID *Chars, const WORD *Attrs, DWORD n, COORD at, LPDWORD Done, int Kind)
{
    /* Kind: 0 wide chars, 1 narrow chars, 2 attributes */
    W32_CONSOLE *c = ConFromHandle(h, NULL);
    if (Done) *Done = 0;
    if (!c) return FALSE;
    ExAcquireFastMutex(&c->Lock);
    LONG pos = (LONG)at.Y * c->W + at.X, end = MIN(pos + (LONG)n, (LONG)c->W * c->H);
    DWORD k = 0;
    for (LONG i = MAX(pos, 0L); i < end; i++, k++) {
        if (Kind == 0) c->Cells[i].Ch = ((const WCHAR *)Chars)[k];
        else if (Kind == 1) c->Cells[i].Ch = FromOem(c, ((const UCHAR *)Chars)[k]);
        else c->Cells[i].Attr = Attrs[k];
    }
    ExReleaseFastMutex(&c->Lock);
    if (Done) *Done = k;
    Wake(c);
    return TRUE;
}
BOOL WINAPI kernel32_WriteConsoleOutputCharacterW(HANDLE h, LPCWSTR s, DWORD n, COORD at, LPDWORD d) { return WriteCellsI(h, s, NULL, n, at, d, 0); }
BOOL WINAPI kernel32_WriteConsoleOutputCharacterA(HANDLE h, LPCSTR s, DWORD n, COORD at, LPDWORD d) { return WriteCellsI(h, s, NULL, n, at, d, 1); }
BOOL WINAPI kernel32_WriteConsoleOutputAttribute(HANDLE h, const WORD *a, DWORD n, COORD at, LPDWORD d) { return WriteCellsI(h, NULL, a, n, at, d, 2); }

static BOOL CellsI(HANDLE h, CHAR_INFO *Buf, COORD Size, COORD From, SMALL_RECT *R, BOOLEAN Write, BOOLEAN Unicode)
{
    W32_CONSOLE *c = ConFromHandle(h, NULL);
    if (!c || !Buf || !R) return FALSE;
    ExAcquireFastMutex(&c->Lock);
    SMALL_RECT r = *R;
    r.Left = MAX(r.Left, (SHORT)0); r.Top = MAX(r.Top, (SHORT)0);
    r.Right = MIN(r.Right, (SHORT)(c->W - 1)); r.Bottom = MIN(r.Bottom, (SHORT)(c->H - 1));
    for (SHORT y = r.Top; y <= r.Bottom; y++)
        for (SHORT x = r.Left; x <= r.Right; x++) {
            LONG bx = From.X + (x - R->Left), by = From.Y + (y - R->Top);
            if (bx < 0 || by < 0 || bx >= Size.X || by >= Size.Y) continue;
            CHAR_INFO *ci = &Buf[by * Size.X + bx];
            CELL *cell = &c->Cells[(LONG)y * c->W + x];
            if (Write) {
                cell->Ch = Unicode ? ci->Char.UnicodeChar : FromOem(c, (UCHAR)ci->Char.AsciiChar);
                cell->Attr = ci->Attributes;
            } else {
                if (Unicode) ci->Char.UnicodeChar = cell->Ch;
                else { ci->Char.UnicodeChar = 0; ci->Char.AsciiChar = ToOem(c, cell->Ch); }
                ci->Attributes = cell->Attr;
            }
        }
    *R = r;
    ExReleaseFastMutex(&c->Lock);
    if (Write) Wake(c);
    return TRUE;
}
BOOL WINAPI kernel32_WriteConsoleOutputW(HANDLE h, CHAR_INFO *b, COORD s, COORD f, SMALL_RECT *r) { return CellsI(h, b, s, f, r, TRUE, TRUE); }
BOOL WINAPI kernel32_WriteConsoleOutputA(HANDLE h, CHAR_INFO *b, COORD s, COORD f, SMALL_RECT *r) { return CellsI(h, b, s, f, r, TRUE, FALSE); }
BOOL WINAPI kernel32_ReadConsoleOutputW(HANDLE h, CHAR_INFO *b, COORD s, COORD f, SMALL_RECT *r) { return CellsI(h, b, s, f, r, FALSE, TRUE); }
BOOL WINAPI kernel32_ReadConsoleOutputA(HANDLE h, CHAR_INFO *b, COORD s, COORD f, SMALL_RECT *r) { return CellsI(h, b, s, f, r, FALSE, FALSE); }
BOOL WINAPI kernel32_ReadConsoleOutputCharacterW(HANDLE h, LPWSTR s, DWORD n, COORD at, LPDWORD d)
{
    W32_CONSOLE *c = ConFromHandle(h, NULL);
    if (d) *d = 0;
    if (!c) return FALSE;
    LONG pos = (LONG)at.Y * c->W + at.X, end = MIN(pos + (LONG)n, (LONG)c->W * c->H);
    DWORD k = 0;
    for (LONG i = MAX(pos, 0L); i < end; i++) s[k++] = c->Cells[i].Ch;
    if (d) *d = k;
    return TRUE;
}
BOOL WINAPI kernel32_ReadConsoleOutputCharacterA(HANDLE h, LPSTR s, DWORD n, COORD at, LPDWORD d)
{
    W32_CONSOLE *c = ConFromHandle(h, NULL);
    if (d) *d = 0;
    if (!c) return FALSE;
    LONG pos = (LONG)at.Y * c->W + at.X, end = MIN(pos + (LONG)n, (LONG)c->W * c->H);
    DWORD k = 0;
    for (LONG i = MAX(pos, 0L); i < end; i++) s[k++] = ToOem(c, c->Cells[i].Ch);
    if (d) *d = k;
    return TRUE;
}
BOOL WINAPI kernel32_ReadConsoleOutputAttribute(HANDLE h, LPWORD a, DWORD n, COORD at, LPDWORD d)
{
    W32_CONSOLE *c = ConFromHandle(h, NULL);
    if (d) *d = 0;
    if (!c) return FALSE;
    LONG pos = (LONG)at.Y * c->W + at.X, end = MIN(pos + (LONG)n, (LONG)c->W * c->H);
    DWORD k = 0;
    for (LONG i = MAX(pos, 0L); i < end; i++) a[k++] = c->Cells[i].Attr;
    if (d) *d = k;
    return TRUE;
}

BOOL WINAPI kernel32_ScrollConsoleScreenBufferW(HANDLE h, const SMALL_RECT *Scroll, const SMALL_RECT *Clip, COORD Dest, const CHAR_INFO *Fill)
{
    W32_CONSOLE *c = ConFromHandle(h, NULL);
    if (!c || !Scroll) return FALSE;
    ExAcquireFastMutex(&c->Lock);
    SMALL_RECT s = *Scroll;
    s.Left = MAX(s.Left, (SHORT)0); s.Top = MAX(s.Top, (SHORT)0);
    s.Right = MIN(s.Right, (SHORT)(c->W - 1)); s.Bottom = MIN(s.Bottom, (SHORT)(c->H - 1));
    SMALL_RECT cl = Clip ? *Clip : (SMALL_RECT){ 0, 0, (SHORT)(c->W - 1), (SHORT)(c->H - 1) };
    LONG w = s.Right - s.Left + 1, hh = s.Bottom - s.Top + 1;
    if (w > 0 && hh > 0) {
        CELL *copy = ExAllocatePoolWithTag(NonPagedPool, w * hh * sizeof(CELL), 'nC23');
        if (copy) {
            for (LONG y = 0; y < hh; y++) memcpy(copy + y * w, Row(c, (SHORT)(s.Top + y)) + s.Left, w * sizeof(CELL));
            CELL fill = { Fill ? Fill->Char.UnicodeChar : L' ', Fill ? Fill->Attributes : c->Attr };
            for (LONG y = s.Top; y <= s.Bottom; y++)
                for (LONG x = s.Left; x <= s.Right; x++)
                    if (x >= cl.Left && x <= cl.Right && y >= cl.Top && y <= cl.Bottom) Row(c, (SHORT)y)[x] = fill;
            for (LONG y = 0; y < hh; y++)
                for (LONG x = 0; x < w; x++) {
                    LONG dx = Dest.X + x, dy = Dest.Y + y;
                    if (dx < 0 || dy < 0 || dx >= c->W || dy >= c->H) continue;
                    if (dx < cl.Left || dx > cl.Right || dy < cl.Top || dy > cl.Bottom) continue;
                    Row(c, (SHORT)dy)[dx] = copy[y * w + x];
                }
            ExFreePool(copy);
        }
    }
    ExReleaseFastMutex(&c->Lock);
    Wake(c);
    return TRUE;
}
BOOL WINAPI kernel32_ScrollConsoleScreenBufferA(HANDLE h, const SMALL_RECT *s, const SMALL_RECT *cl, COORD d, const CHAR_INFO *f)
{
    CHAR_INFO w;
    if (f) { W32_CONSOLE *c = ConFromHandle(h, NULL); w = *f; w.Char.UnicodeChar = c ? FromOem(c, (UCHAR)f->Char.AsciiChar) : (WCHAR)(UCHAR)f->Char.AsciiChar; }
    return kernel32_ScrollConsoleScreenBufferW(h, s, cl, d, f ? &w : NULL);
}

BOOL WINAPI kernel32_SetConsoleScreenBufferSize(HANDLE h, COORD s)
{
    W32_CONSOLE *c = ConFromHandle(h, NULL);
    if (!c) return FALSE;
    if (s.X < c->ViewW || s.Y < c->ViewH) { W32SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    ExAcquireFastMutex(&c->Lock);
    BOOLEAN ok = Resize(c, s.X, s.Y);
    ExReleaseFastMutex(&c->Lock);
    Wake(c);
    return ok;
}
BOOL WINAPI kernel32_SetConsoleWindowInfo(HANDLE h, BOOL Abs, const SMALL_RECT *r)
{
    W32_CONSOLE *c = ConFromHandle(h, NULL);
    if (!c || !r) return FALSE;
    SMALL_RECT n = *r;
    if (!Abs) { n.Left += 0; n.Top += c->Top; n.Right += c->ViewW - 1; n.Bottom += c->Top + c->ViewH - 1; }
    SHORT vw = n.Right - n.Left + 1, vh = n.Bottom - n.Top + 1;
    if (vw < 1 || vh < 1 || vw > c->W || vh > c->H) { W32SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    c->ViewW = MIN(vw, (SHORT)160);
    c->ViewH = MIN(vh, (SHORT)60);
    c->Top = MAX((SHORT)0, MIN(n.Top, (SHORT)(c->H - c->ViewH)));
    c->NeedSize = TRUE;
    Wake(c);
    return TRUE;
}
COORD WINAPI kernel32_GetLargestConsoleWindowSize(HANDLE h) { UNREFERENCED_PARAMETER(h); return (COORD){ 160, 60 }; }

BOOL WINAPI kernel32_SetConsoleTitleW(LPCWSTR t)
{
    W32_CONSOLE *c = MyCon();
    PW32_PROCESS P = W32CurrentProcess();
    if (P && t) wcsncpy(P->Title, t, 127);
    if (!c || !t) return c != NULL;
    wcsncpy(c->Title, t, 127);
    W32Utf8FromW(c->TitleUtf8, sizeof(c->TitleUtf8), c->Title);
    c->NeedTitle = TRUE;
    ShWakeDesktop();
    return TRUE;
}
BOOL WINAPI kernel32_SetConsoleTitleA(LPCSTR t) { WCHAR w[128]; if (!t) return FALSE; W32AtoW(w, 128, t, -1); return kernel32_SetConsoleTitleW(w); }
DWORD WINAPI kernel32_GetConsoleTitleW(LPWSTR o, DWORD n)
{
    W32_CONSOLE *c = MyCon();
    if (!c || !o || !n) return 0;
    wcsncpy(o, c->Title, n - 1);
    o[n - 1] = 0;
    return (DWORD)wcslen(o);
}
DWORD WINAPI kernel32_GetConsoleTitleA(LPSTR o, DWORD n)
{
    WCHAR w[128];
    if (!kernel32_GetConsoleTitleW(w, 128) || !o || !n) return 0;
    W32WtoA(o, n, w, -1);
    return (DWORD)strlen(o);
}
UINT WINAPI kernel32_GetConsoleCP(VOID) { W32_CONSOLE *c = MyCon(); return c ? c->InCp : 437; }
UINT WINAPI kernel32_GetConsoleOutputCP(VOID) { W32_CONSOLE *c = MyCon(); return c ? c->OutCp : 437; }
BOOL WINAPI kernel32_SetConsoleCP(UINT cp) { W32_CONSOLE *c = MyCon(); if (c) c->InCp = cp; return TRUE; }
BOOL WINAPI kernel32_SetConsoleOutputCP(UINT cp) { W32_CONSOLE *c = MyCon(); if (c) c->OutCp = cp; return TRUE; }
BOOL WINAPI kernel32_SetConsoleCtrlHandler(PVOID h, BOOL Add)
{
    PW32_PROCESS P = W32CurrentProcess();
    if (!P) return FALSE;
    if (!h) h = (PVOID)1;
    if (Add) { for (int i = 0; i < 8; i++) if (!P->CtrlHandlers[i]) { P->CtrlHandlers[i] = h; return TRUE; } return FALSE; }
    for (int i = 0; i < 8; i++) if (P->CtrlHandlers[i] == h) { P->CtrlHandlers[i] = NULL; return TRUE; }
    return FALSE;
}
BOOL WINAPI kernel32_GenerateConsoleCtrlEvent(DWORD ev, DWORD group)
{
    UNREFERENCED_PARAMETER(group);
    PW32_PROCESS P = W32CurrentProcess();
    if (!P) return FALSE;
    return W32CreateThread(P, (PVOID)CtrlThread, (PVOID)(ULONG_PTR)ev, 0x10000, FALSE) != NULL;
}
HANDLE WINAPI kernel32_CreateConsoleScreenBuffer(DWORD a, DWORD s, PVOID sa, DWORD f, PVOID d)
{
    UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(s); UNREFERENCED_PARAMETER(sa); UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(d);
    /* one screen buffer per console: a second one is the same one */
    return W32ConsoleHandle((DWORD)-11);
}
BOOL WINAPI kernel32_SetConsoleActiveScreenBuffer(HANDLE h) { return ConFromHandle(h, NULL) != NULL; }
BOOL WINAPI kernel32_GetConsoleDisplayMode(LPDWORD m) { if (m) *m = 0; return TRUE; }
BOOL WINAPI kernel32_SetConsoleDisplayMode(HANDLE h, DWORD m, COORD *s) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(m); if (s) *s = (COORD){ 80, 25 }; return TRUE; }
DWORD WINAPI kernel32_GetConsoleProcessList(LPDWORD l, DWORD n) { PW32_PROCESS P = W32CurrentProcess(); if (l && n && P) l[0] = P->Pid; return 1; }
BOOL WINAPI kernel32_GetConsoleFontSize_dummy(VOID) { return FALSE; }
BOOL WINAPI kernel32_GetCurrentConsoleFont(HANDLE h, BOOL m, PVOID f)
{
    UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(m);
    if (f) { ((DWORD *)f)[0] = 0; ((COORD *)f)[2] = (COORD){ 8, 16 }; }
    return TRUE;
}
DWORD WINAPI kernel32_GetConsoleAliasesLengthW(LPWSTR e) { UNREFERENCED_PARAMETER(e); return 0; }
BOOL WINAPI kernel32_Beep(DWORD f, DWORD d) { UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(d); user32_MessageBeep(0); return TRUE; }
