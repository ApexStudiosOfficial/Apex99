/*
 * hostwin.h - host windows: top-level windows on the ApexOS desktop for 64-bit Linux programs
 * (px64, Milestone 39), drawn and positioned by the program itself. Wine's display driver for
 * ApexOS (ports/wine/winapex.drv) puts every Windows top-level window (application windows,
 * menus, tooltips) in one. See hostwin.c.
 */
#pragma once

typedef struct _HW_EVENT {
    LONG Type;                  /* HW_EV_* */
    LONG Win;                   /* the window it's for */
    LONG Key;                   /* keys: the PC scan code (set 1), | 0x100 for E0 keys */
    LONG Ch;                    /* keys: the character, or 0 */
    LONG Mods;                  /* 1 Shift, 2 Ctrl, 4 Alt */
    LONG X, Y;                  /* the mouse: on the screen */
    LONG Button;                /* 1 left, 2 right, 3 middle */
    LONG Wheel;                 /* +120 = one notch away from you */
    LONG W, H;
    LONG Time;                  /* milliseconds since start */
} HW_EVENT;

enum { HW_EV_NONE, HW_EV_KEYDOWN, HW_EV_KEYUP, HW_EV_MOUSEMOVE, HW_EV_BUTTONDOWN, HW_EV_BUTTONUP, HW_EV_WHEEL,
       HW_EV_FOCUS, HW_EV_BLUR, HW_EV_CLOSE, HW_EV_MINIMIZED, HW_EV_RESTORED };

#define HWF_TASKBAR     0x1     /* an application window: a taskbar button, the open sound and animation */
#define HWF_TOPMOST     0x2

#define HWP_SHOW        0x1
#define HWP_HIDE        0x2
#define HWP_RAISE       0x4     /* to the front (and active, for a taskbar window) */
#define HWP_MOVE        0x8     /* X, Y, W, H are the new place */

typedef struct _HW_INFO { LONG ScreenW, ScreenH, WorkLeft, WorkTop, WorkRight, WorkBottom, Dpi, Reserved; } HW_INFO;

LONG HwCreate(ULONG Owner, LONG X, LONG Y, LONG W, LONG H, ULONG Flags, PCSTR Title);   /* an id, or 0 */
VOID HwDestroy(ULONG Owner, LONG Id);
VOID HwSetPos(ULONG Owner, LONG Id, LONG X, LONG Y, LONG W, LONG H, ULONG Ops);
VOID HwSetTitle(ULONG Owner, LONG Id, PCSTR Title);
VOID HwActivate(ULONG Owner, LONG Id);
/* Bits: the window's picture, Pitch bytes a row, 0x00RRGGBB pixels; the rectangle (X, Y, W, H) of
   it changed. The caller has checked the memory can be read. */
VOID HwPresent(ULONG Owner, LONG Id, const ULONG *Bits, LONG Pitch, LONG X, LONG Y, LONG W, LONG H);
LONG HwPoll(ULONG Owner, HW_EVENT *Out, LONG Max);      /* events waiting (none: 0) */
VOID HwSetWaiter(ULONG Owner, PKEVENT Wake);            /* set when an event comes (NULL: none) */
VOID HwOwnerEnded(ULONG Owner);                         /* the program is gone: its windows go */
VOID HwGetInfo(HW_INFO *Out);
