/*
 * apexpx.h - what a POSIX program (built against musl, see sdk/px/README) can call
 * besides the C library: ApexOS's own interface, imported from apexos.dll.
 *
 * Everything else (files, threads, time, sockets) is plain POSIX: the C library
 * turns it into system calls that ApexOS's POSIX subsystem (kernel/px) carries out.
 */
#ifndef APEXPX_H
#define APEXPX_H
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------- threads (crt0.c) */
long PxCloneThread(void *func, void *stack, void *arg, long *ptid, void *tls, long *ctid, unsigned long flags);


/* ---------------------------------------------------------------- windows
   A window to draw into and read input from, usable from any thread. Present
   finished frames of 0x00RRGGBB pixels; the window shows the newest. */
typedef struct APEX_EVENT {
    int Type;                   /* APEX_EV_* */
    int Key;                    /* keys: the PC scan code (set 1), | 0x100 for E0 keys */
    int Ch;                     /* keys: the character typed, or 0 */
    int Mods;                   /* APEX_MOD_* */
    int X, Y;                   /* mouse: position in the window's client area */
    int DX, DY;                 /* mouse: movement (a captured mouse sends only these) */
    int Button;                 /* 1 left, 2 right, 3 middle */
    int Wheel;                  /* +120 = one notch away from you */
    int W, H;                   /* resize: the new client size */
} APEX_EVENT;
enum { APEX_EV_NONE, APEX_EV_KEYDOWN, APEX_EV_KEYUP, APEX_EV_MOUSEMOVE, APEX_EV_BUTTONDOWN, APEX_EV_BUTTONUP,
       APEX_EV_WHEEL, APEX_EV_RESIZE, APEX_EV_FOCUS, APEX_EV_BLUR, APEX_EV_CLOSE, APEX_EV_MOUSELOST };
#define APEX_MOD_SHIFT 1
#define APEX_MOD_CTRL  2
#define APEX_MOD_ALT   4
int  ApexWinCreate(const char *Title, int Width, int Height, unsigned Flags);   /* a handle, or 0 */
void ApexWinDestroy(int h);
void ApexWinGetSize(int h, int *Width, int *Height);
void ApexWinSetSize(int h, int Width, int Height);
void ApexWinSetTitle(int h, const char *Title);
void ApexWinSetFullscreen(int h, int On);
int  ApexWinIsFullscreen(int h);
void ApexWinCaptureMouse(int h, int On);       /* the user can always free it with Ctrl+Alt */
int  ApexWinHasFocus(int h);
int  ApexWinPollEvent(int h, APEX_EVENT *Out);
int  ApexWinWaitEvent(int h, APEX_EVENT *Out, int TimeoutMs);   /* -1 = until one comes */
void ApexWinPresent(int h, const uint32_t *Pixels, int Width, int Height, int Pitch);  /* Pitch in pixels */
void ApexWinSetIcon(int h, const char *Path);                                 /* an .AIM picture */
void ApexScreenGetSize(int *Width, int *Height);
void ApexMessageBox(int h, const char *Title, const char *Text);              /* waits for OK */
int  ApexClipboardGetText(char *Out, int Size);                               /* its length */
void ApexClipboardSetText(const char *Text, int Length);
void ApexOpenUrl(const char *Url);   /* a web address in Apex Browser; a file or folder (X:\...) as the shell opens it */

/* ---------------------------------------------------------------- sound
   16-bit PCM at any rate; ApexOS mixes it with everything else. */
long          AudStreamOpen(unsigned long Rate, unsigned long Channels);        /* a stream, or -1 */
unsigned long AudStreamWrite(long Stream, const short *Data, unsigned long Frames, unsigned long Channels, unsigned char NoWait);
unsigned long AudStreamQueued(long Stream);                                     /* frames not played yet */
unsigned long AudStreamOutputRate(void);                                        /* 0: no sound card */
void          AudStreamSetVolume(long Stream, unsigned long Volume);            /* 0..256 */
void          AudStreamClose(long Stream);

#ifdef __cplusplus
}
#endif
#endif
