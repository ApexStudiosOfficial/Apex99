/*
 * wowlocal.c - the 32-bit side of WoW64 (in W32WOW.DLL, built with -m32 -DAPEX_WOW64): its entry
 * point, what it keeps of its own (Apxw, the fault hooks), debug output, and checks that the
 * structures it shares with the 64-bit kernel have the layouts apexwin/wow/wowabi.h says.
 */
#include "../w32/w32.h"
#include "wowabi.h"
#include <stdarg.h>

/* the parts of Apxw the Win32 subsystem uses, kept in step by the kernel (WowSetDisplay) */
APXW_GLOBALS WowApxw;
BOOLEAN (*WowFaultHook)(PKTRAP_FRAME Frame, ULONG Code, ULONG Address, BOOLEAN KernelCode);
VOID (*WowClockHook)(PKTRAP_FRAME Frame);

VOID WowDebugString(PCSTR Text);                 /* the kernel's DbgPrint (apexwin/wow64.c) */
int _vsnprintf(char *buf, SIZE_T size, const char *fmt, va_list ap);

ULONG WowDbgPrint(PCSTR Format, ...)
{
    CHAR b[512];
    va_list ap;
    va_start(ap, Format);
    int n = _vsnprintf(b, sizeof(b), Format, ap);
    va_end(ap);
    b[sizeof(b) - 1] = 0;
    WowDebugString(b);
    return n < 0 ? 0 : (ULONG)n;
}

static VOID WowSetDisplay(LONG Width, LONG Height, PAPXFONT FontUi, PAPXFONT FontMono, PAPXFONT FontUiBold)
{
    WowApxw.Width = Width;
    WowApxw.Height = Height;
    WowApxw.FontUi = FontUi;
    WowApxw.FontMono = FontMono;
    WowApxw.FontUiBold = FontUiBold;
}

static BOOLEAN WowFault(PKTRAP_FRAME Frame, ULONG Code, ULONG Address, BOOLEAN KernelCode)
{
    return WowFaultHook ? WowFaultHook(Frame, Code, Address, KernelCode) : FALSE;
}

static VOID WowClock(PKTRAP_FRAME Frame)
{
    if (WowClockHook) WowClockHook(Frame);
}

NTSTATUS W32StartProcess(PCWSTR Path, PCWSTR CommandLine, PCWSTR Directory, BOOLEAN Elevated, PULONG Pid, BOOLEAN ShowErrors);
VOID W32DesktopTick(VOID);
BOOLEAN W32ShellMouse(PMOUSE_INPUT_DATA m, LONG X, LONG Y, BOOLEAN Free);
int W32TrayCount(VOID);
VOID W32TrayDraw(PSURFACE s, int n, RECT r);
VOID W32TrayMouse(int n, UINT Msg);
VOID W32KillStub(VOID);
static WOW_INFO Info;

/* the kernel calls this once, right after loading the DLL */
WOW_INFO *WowEntry(ULONG ImageBase, ULONG ImageSize)
{
    Info.Magic = WOW_MAGIC;
    Info.Size = sizeof(Info);
    Info.ImageBase = ImageBase;
    Info.ImageSize = ImageSize;
    Info.SetDisplay = (PTR32)WowSetDisplay;
    Info.Fault = (PTR32)WowFault;
    Info.Clock = (PTR32)WowClock;
    Info.StartProcess = (PTR32)W32StartProcess;
    Info.DesktopTick = (PTR32)W32DesktopTick;
    Info.ShellMouse = (PTR32)W32ShellMouse;
    Info.TrayCount = (PTR32)W32TrayCount;
    Info.TrayDraw = (PTR32)W32TrayDraw;
    Info.TrayMouse = (PTR32)W32TrayMouse;
    Info.Ready = (PTR32)&W32Ready;
    Info.KillStub = (PTR32)W32KillStub;
    Info.KthreadSize = sizeof(KTHREAD);
    return &Info;
}

/* ------------------------------------------------------------ the layouts the kernel relies on */
#define SAME(a, b, f) _Static_assert(__builtin_offsetof(a, f) == __builtin_offsetof(b, f), #a "." #f)
SAME(SHWINDOW, SHWINDOW32, Title); SAME(SHWINDOW, SHWINDOW32, Icon); SAME(SHWINDOW, SHWINDOW32, Rect);
SAME(SHWINDOW, SHWINDOW32, MinW); SAME(SHWINDOW, SHWINDOW32, Open); SAME(SHWINDOW, SHWINDOW32, Frameless);
SAME(SHWINDOW, SHWINDOW32, Owner); SAME(SHWINDOW, SHWINDOW32, ModalChild); SAME(SHWINDOW, SHWINDOW32, Restore);
SAME(SHWINDOW, SHWINDOW32, Hot); SAME(SHWINDOW, SHWINDOW32, Pressed); SAME(SHWINDOW, SHWINDOW32, Paint);
SAME(SHWINDOW, SHWINDOW32, QueryClose); SAME(SHWINDOW, SHWINDOW32, Elevated); SAME(SHWINDOW, SHWINDOW32, WantKeyUp);
SAME(SHWINDOW, SHWINDOW32, ElevTitle); SAME(SHWINDOW, SHWINDOW32, WowShadow);
_Static_assert(sizeof(SHWINDOW) == sizeof(SHWINDOW32), "SHWINDOW32");
SAME(SURFACE, SURFACE32, Bits); SAME(SURFACE, SURFACE32, Clip); _Static_assert(sizeof(SURFACE) == sizeof(SURFACE32), "SURFACE32");
SAME(APXIMAGE, APXIMAGE32, Bits); _Static_assert(sizeof(APXIMAGE) == sizeof(APXIMAGE32), "APXIMAGE32");
SAME(SH_MENU_ITEM, SH_MENU_ITEM32, Sub); SAME(SH_MENU_ITEM, SH_MENU_ITEM32, SubCount); SAME(SH_MENU_ITEM, SH_MENU_ITEM32, Bold);
_Static_assert(sizeof(SH_MENU_ITEM) == sizeof(SH_MENU_ITEM32), "SH_MENU_ITEM32");
SAME(KTRAP_FRAME, KTRAP_FRAME32, Eip); SAME(KTRAP_FRAME, KTRAP_FRAME32, HardwareEsp); _Static_assert(sizeof(KTRAP_FRAME) == sizeof(KTRAP_FRAME32), "KTRAP_FRAME32");
SAME(KTHREAD, WOW_KTHREAD, ThreadId); SAME(KTHREAD, WOW_KTHREAD, W32Thread); SAME(KTHREAD, WOW_KTHREAD, AddressSpace);
_Static_assert(sizeof(KTHREAD) == sizeof(WOW_KTHREAD), "WOW_KTHREAD");
/* kernel objects 32-bit code keeps in its memory: the 64-bit kernel's layouts */
_Static_assert(sizeof(KEVENT) == 24 && sizeof(KSEMAPHORE) == 32 && sizeof(KTIMER) == 64 && sizeof(FAST_MUTEX) == 48, "kernel objects");
_Static_assert(__builtin_offsetof(KTIMER, Dpc) == 48 && __builtin_offsetof(FAST_MUTEX, Event) == 16, "kernel objects");
