/*
 * wowabi.h - what the 64-bit kernel (apexwin/wow64.c) and W32WOW.DLL (the Win32 subsystem built
 * for x86, running 32-bit Windows programs) agree on: the 32-bit layouts the kernel reads and
 * writes. Only fixed-size types here; on the 32-bit side wowlocal.c checks them against the real
 * structures.
 */
#ifndef _WOWABI_H_
#define _WOWABI_H_

typedef ULONG PTR32;

#define WOW_CS32    0x18            /* the 32-bit code segment (kernel/ke/ki.h KGDT_R0_CODE32) */
#define WOW_MAGIC   0x34365757      /* 'WW64' */

/* what 32-bit code sees of a thread (kernel/inc/ke.h, KTHREAD under APEX_WOW64) */
typedef struct { ULONG Real, ThreadId, W32Thread, AddressSpace, StackBase, StackSize; ULONGLONG CycleTicks; } WOW_KTHREAD;

typedef struct { LONG Width, Height, Stride; PTR32 Bits; RECT Clip; } SURFACE32;
typedef struct { LONG Width, Height, HotX, HotY; PTR32 Bits; } APXIMAGE32;
typedef struct { int Width, Height, Frames; PTR32 Pixels, Delays; } APXIMAGEINFO32;
typedef struct { PTR32 Text; int Command; BOOLEAN Disabled, Checked; UCHAR Pad[2]; PTR32 Sub; ULONG SubCount; BOOLEAN Radio, Bold; UCHAR Pad2[2]; } SH_MENU_ITEM32;

/* apexwin/shell.h SHWINDOW, as x86 code lays it out */
typedef struct {
    PTR32 Title;
    PTR32 Icon;
    RECT Rect;
    LONG MinW, MinH;
    BOOLEAN Open, Minimized, Maximized, Snapped, FixedSize, Dialog, Frameless;
    UCHAR Pad1;
    PTR32 Owner, ModalChild;
    RECT Restore;
    int Hot, Pressed;
    PTR32 Paint, HitTest, Click, Drag, Key, Wheel, Tick, Opened, ContextMenu, MenuCommand, QueryClose;
    BOOLEAN Elevated, WantKeyUp;
    CHAR ElevTitle[96];
    UCHAR SnapL, SnapT, SnapR, SnapB;
    BOOLEAN NoDarkFilter;
    UCHAR Pad2[1];
    ULONG WowShadow;
} SHWINDOW32;

/* the x86 KTRAP_FRAME */
typedef struct {
    ULONG Gs, Fs, Es, Ds;
    ULONG Edi, Esi, Ebp, TempEsp, Ebx, Edx, Ecx, Eax;
    ULONG Vector, ErrorCode;
    ULONG Eip, SegCs, EFlags;
    ULONG HardwareEsp, HardwareSegSs;
} KTRAP_FRAME32;

/* what WowEntry (wowlocal.c) hands the kernel: 32-bit entry points (cdecl) */
typedef struct {
    ULONG Magic, Size;
    ULONG ImageBase, ImageSize;
    PTR32 SetDisplay;           /* VOID (LONG W, LONG H, PTR32 FontUi, PTR32 FontMono, PTR32 FontUiBold) */
    PTR32 Fault;                /* BOOLEAN (KTRAP_FRAME32 *, ULONG Code, ULONG Address, BOOLEAN KernelCode) */
    PTR32 Clock;                /* VOID (KTRAP_FRAME32 *) */
    PTR32 StartProcess;         /* NTSTATUS (PCWSTR Path, PCWSTR Cmd, PCWSTR Dir, BOOLEAN Elevated, PULONG Pid, BOOLEAN ShowErrors) */
    PTR32 DesktopTick;          /* VOID (VOID) */
    PTR32 ShellMouse;           /* BOOLEAN (PMOUSE_INPUT_DATA, LONG X, LONG Y, BOOLEAN Free) */
    PTR32 TrayCount;            /* int (VOID) */
    PTR32 TrayDraw;             /* VOID (SURFACE32 *, int, RECT) */
    PTR32 TrayMouse;            /* VOID (int, UINT) */
    PTR32 Ready;                /* BOOLEAN *: W32Ready */
    PTR32 KillStub;             /* where an ending program's threads are sent */
    ULONG KthreadSize;          /* sizeof(KTHREAD) on the 32-bit side */
} WOW_INFO;

/* the table tools/mkwow.py writes (build64/gen/wowthunks.c) */
typedef ULONGLONG (*WOW_THUNK)(PULONG Args, PULONG Pop);
typedef struct { const char *Name; WOW_THUNK Thunk; PVOID Data; } WOW_IMPORT;
extern const WOW_IMPORT WowImports[];
extern const ULONG WowImportCount;

#endif
