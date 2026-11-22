/*
 * u32tray.c - notification area icons for Windows programs (Shell_NotifyIcon).
 *
 * The icons sit in the taskbar's notification area, left of the network and speaker; the shell
 * draws them (W32TrayDraw) and hands clicks back (W32TrayMouse), which go to the owning window
 * as its callback message, the way Explorer does it. Balloon tips show as shell notifications.
 */
#include "w32.h"

#define NIM_ADD 0
#define NIM_MODIFY 1
#define NIM_DELETE 2
#define NIM_SETFOCUS 3
#define NIM_SETVERSION 4
#define NIF_MESSAGE 1
#define NIF_ICON 2
#define NIF_TIP 4
#define NIF_STATE 8
#define NIF_INFO 0x10

#define TRAY_MAX 24

typedef struct {
    BOOLEAN Used;
    HWND Wnd;
    UINT Id, Callback;
    PAPXIMAGE Image;
    CHAR Tip[128];
} TRAYICON;

static TRAYICON Tray[TRAY_MAX];
static ULONG TrayCount;                      /* in use, in the order added */

static VOID Changed(PVOID Ctx) { UNREFERENCED_PARAMETER(Ctx); ShInvalidateTaskbar(); }

static TRAYICON *Find(HWND h, UINT Id)
{
    for (int i = 0; i < TRAY_MAX; i++) if (Tray[i].Used && Tray[i].Wnd == h && Tray[i].Id == Id) return &Tray[i];
    return NULL;
}

typedef struct { CHAR Title[64]; CHAR Text[256]; } BALLOON;
static VOID ShowBalloon(PVOID Ctx)
{
    BALLOON *b = Ctx;
    ShNotify(b->Title[0] ? b->Title : "Notification", b->Text);
    ExFreePool(b);
}

BOOL W32TrayIcon(DWORD Msg, HWND h, UINT Id, UINT Flags, UINT Callback, HICON Icon, LPCWSTR Tip, LPCWSTR InfoTitle, LPCWSTR Info)
{
    if (Msg == NIM_SETVERSION || Msg == NIM_SETFOCUS) return TRUE;
    if (!W32WndNoErr(h)) return FALSE;
    PAPXIMAGE img = (Flags & NIF_ICON) && Icon ? W32IconImage(Icon, 20) : NULL;
    PAPXIMAGE old = NULL;
    BOOL ok = TRUE;
    ULONG f = KiDisableInterrupts();
    TRAYICON *t = Find(h, Id);
    if (Msg == NIM_ADD) {
        if (t) ok = FALSE;
        else {
            for (int i = 0; i < TRAY_MAX && !t; i++) if (!Tray[i].Used) t = &Tray[i];
            if (t) { memset(t, 0, sizeof(*t)); t->Used = TRUE; t->Wnd = h; t->Id = Id; TrayCount++; }
            else ok = FALSE;
        }
    } else if (!t) ok = FALSE;
    if (ok && Msg == NIM_DELETE) {
        old = t->Image;
        t->Used = FALSE;
        t->Image = NULL;
        TrayCount--;
    } else if (ok) {
        if (Flags & NIF_MESSAGE) t->Callback = Callback;
        if (img) { old = t->Image; t->Image = img; img = NULL; }
        if ((Flags & NIF_TIP) && Tip) W32Utf8FromW(t->Tip, sizeof(t->Tip), Tip);
    }
    KiRestoreInterrupts(f);
    if (old) ExFreePool(old);
    if (img) ExFreePool(img);
    if (ok && (Flags & NIF_INFO) && Info && *Info && Msg != NIM_DELETE) {
        BALLOON *b = ExAllocatePoolZero(NonPagedPool, sizeof(BALLOON), 'bT23');
        if (b) {
            if (InfoTitle) W32Utf8FromW(b->Title, sizeof(b->Title), InfoTitle);
            W32Utf8FromW(b->Text, sizeof(b->Text), Info);
            W32OnDesktopAsync(ShowBalloon, b);
        }
    }
    W32OnDesktopAsync(Changed, NULL);
    return ok;
}

/* a program ending takes its icons with it (the window's gone) */
VOID W32TrayWindowGone(HWND h)
{
    BOOLEAN any = FALSE;
    for (int i = 0; i < TRAY_MAX; i++) {
        if (!Tray[i].Used || Tray[i].Wnd != h) continue;
        ULONG f = KiDisableInterrupts();
        PAPXIMAGE old = Tray[i].Image;
        Tray[i].Used = FALSE;
        Tray[i].Image = NULL;
        TrayCount--;
        KiRestoreInterrupts(f);
        if (old) ExFreePool(old);
        any = TRUE;
    }
    if (any) W32OnDesktopAsync(Changed, NULL);
}

/* ------------------------------------------------------------ for the shell (desktop thread) */
static TRAYICON *Nth(int n)
{
    for (int i = 0; i < TRAY_MAX; i++) if (Tray[i].Used && !n--) return &Tray[i];
    return NULL;
}

int W32TrayCount(VOID) { return (int)TrayCount; }

VOID W32TrayDraw(PSURFACE s, int n, RECT r)
{
    TRAYICON *t = Nth(n);
    if (!t) return;
    if (t->Image) GdiDrawImageScaled(s, t->Image, MakeRect(r.left + (r.right - r.left - 20) / 2, r.top + (r.bottom - r.top - 20) / 2, 20, 20), 255);
    else GdiRoundRect(s, MakeRect(r.left + 6, r.top + 6, r.right - r.left - 12, r.bottom - r.top - 12), 2, 0xFF5080C0u, 0xFF5080C0u);
}

PCSTR W32TrayTip(int n)
{
    TRAYICON *t = Nth(n);
    return t ? t->Tip : NULL;
}

VOID W32TrayMouse(int n, UINT Msg)
{
    TRAYICON *t = Nth(n);
    if (!t || !t->Callback) return;
    PW32_WND w = W32WndNoErr(t->Wnd);
    if (!w) return;
    /* the program may show a menu: it's allowed to come to the front */
    W32PostMessage(w, t->Wnd, t->Callback, t->Id, Msg);
}
