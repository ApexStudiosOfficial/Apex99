/*
 * winmm.c - winmm for Windows programs: waveOut on ApexOS's audio streams, mmio files,
 * the multimedia timers, PlaySound, and honest "no device" answers for MIDI, mixers,
 * wave input, joysticks and MCI.
 *
 * waveOut: each open device has a feeder thread of the program's own (callbacks run on
 * it, as Windows runs them on a thread of the process). It converts queued buffers to
 * 16-bit, keeps about a fifth of a second in the mixer's ring, and returns a buffer
 * (WOM_DONE) once the mixer has played past its end.
 */
#include "w32.h"
BOOL WINAPI user32_PostThreadMessageW(DWORD Tid, UINT Msg, WPARAM wp, LPARAM lp);
BOOL WINAPI kernel32_SetEvent(HANDLE h);
#ifndef GENERIC_READ
#define GENERIC_READ  0x80000000
#define GENERIC_WRITE 0x40000000
#define CREATE_ALWAYS 2
#define OPEN_EXISTING 3
#endif

#define MMSYSERR_NOERROR        0
#define MMSYSERR_ERROR          1
#define MMSYSERR_BADDEVICEID    2
#define MMSYSERR_NOTENABLED     3
#define MMSYSERR_ALLOCATED      4
#define MMSYSERR_INVALHANDLE    5
#define MMSYSERR_NODRIVER       6
#define MMSYSERR_NOMEM          7
#define MMSYSERR_NOTSUPPORTED   8
#define MMSYSERR_INVALFLAG      10
#define MMSYSERR_INVALPARAM     11
#define WAVERR_BADFORMAT        32
#define WAVERR_STILLPLAYING     33
#define WAVERR_UNPREPARED       34
#define WHDR_DONE       0x01
#define WHDR_PREPARED   0x02
#define WHDR_BEGINLOOP  0x04
#define WHDR_ENDLOOP    0x08
#define WHDR_INQUEUE    0x10
#define WAVE_FORMAT_QUERY 0x0001
#define WAVE_MAPPER     ((UINT)-1)
#define CALLBACK_TYPEMASK 0x00070000
#define CALLBACK_NULL     0x00000000
#define CALLBACK_WINDOW   0x00010000
#define CALLBACK_TASK     0x00020000
#define CALLBACK_FUNCTION 0x00030000
#define CALLBACK_EVENT    0x00050000
#define MM_WOM_OPEN     0x3BB
#define MM_WOM_CLOSE    0x3BC
#define MM_WOM_DONE     0x3BD
#define TIME_MS         0x0001
#define TIME_SAMPLES    0x0002
#define TIME_BYTES      0x0004

#pragma pack(push, 1)
typedef struct { WORD wFormatTag, nChannels; DWORD nSamplesPerSec, nAvgBytesPerSec; WORD nBlockAlign, wBitsPerSample, cbSize; } WAVEFORMATEX;
#pragma pack(pop)
typedef struct _WAVEHDR {
    LPSTR lpData;
    DWORD dwBufferLength, dwBytesRecorded;
    DWORD_PTR dwUser;
    DWORD dwFlags, dwLoops;
    struct _WAVEHDR *lpNext;
    DWORD_PTR reserved;
} WAVEHDR, *LPWAVEHDR;
typedef struct { UINT wType; union { DWORD ms, sample, cb, ticks; struct { BYTE hour, min, sec, frame, fps, dummy, pad[2]; } smpte; } u; } MMTIME;
typedef struct { WORD wMid, wPid; UINT vDriverVersion; CHAR szPname[32]; DWORD dwFormats; WORD wChannels, wReserved1; DWORD dwSupport; } WAVEOUTCAPSA;
typedef struct { WORD wMid, wPid; UINT vDriverVersion; WCHAR szPname[32]; DWORD dwFormats; WORD wChannels, wReserved1; DWORD dwSupport; } WAVEOUTCAPSW;

typedef VOID (WINAPI *WAVECB)(HANDLE, UINT, DWORD_PTR, DWORD_PTR, DWORD_PTR);

/* ================================================================ waveOut */
#define WO_MAGIC 0x574F5554
#define WO_QUEUE 256
typedef struct _WAVEOUT {
    ULONG Magic;
    PW32_PROCESS P;
    WAVEFORMATEX Fmt;
    DWORD Callback, Flags;
    DWORD_PTR Instance;
    LONG Stream;
    KEVENT Wake;
    FAST_MUTEX Lock;
    LPWAVEHDR Queue[WO_QUEUE];          /* waiting to be fed, in order */
    ULONG QHead, QCount;
    ULONG FedOffset;                    /* bytes of Queue[QHead] fed so far */
    struct { LPWAVEHDR H; ULONGLONG End; } Fed[WO_QUEUE];   /* fed, waiting to be heard */
    ULONG FedCount;
    ULONGLONG Written;                  /* frames written to the stream */
    ULONGLONG Played;                   /* frames heard (for waveOutGetPosition) */
    BOOLEAN Paused, Closing, Resetting;
    ULONG Volume;                       /* 0xRRRRLLLL */
    PW32_THREAD Feeder;
    KEVENT Done;
} WAVEOUT;

static WAVEOUT *Devices[16];
static FAST_MUTEX DevLock;
static BOOLEAN DevReady;

static WAVEOUT *WO(HANDLE h)
{
    WAVEOUT *w = (WAVEOUT *)h;
    for (int i = 0; i < 16; i++) if (Devices[i] && Devices[i] == w && w->Magic == WO_MAGIC) return w;
    return NULL;
}

static VOID Notify(WAVEOUT *w, UINT Msg, DWORD_PTR P1)
{
    switch (w->Flags & CALLBACK_TYPEMASK) {
    case CALLBACK_FUNCTION:
        if (w->Callback) ((WAVECB)w->Callback)((HANDLE)w, Msg, w->Instance, P1, 0);
        break;
    case CALLBACK_WINDOW:
        if (w->Callback) user32_PostMessageW((HWND)w->Callback, Msg, (WPARAM)w, (LPARAM)P1);
        break;
    case CALLBACK_TASK:
        if (w->Callback) user32_PostThreadMessageW(w->Callback, Msg, (WPARAM)w, (LPARAM)P1);
        break;
    case CALLBACK_EVENT:
        if (w->Callback) kernel32_SetEvent((HANDLE)w->Callback);
        break;
    }
}

/* a buffer's sound as 16-bit frames for the stream */
static ULONG Convert(WAVEOUT *w, const UCHAR *Src, ULONG Bytes, SHORT *Out, ULONG MaxFrames)
{
    ULONG bpf = w->Fmt.nBlockAlign ? w->Fmt.nBlockAlign : 1;
    ULONG frames = MIN(Bytes / bpf, MaxFrames);
    ULONG ch = w->Fmt.nChannels;
    for (ULONG f = 0; f < frames; f++) {
        const UCHAR *s = Src + f * bpf;
        for (ULONG c = 0; c < ch && c < 2; c++) {
            SHORT v;
            if (w->Fmt.wBitsPerSample == 8) v = (SHORT)(((LONG)s[c] - 128) << 8);
            else if (w->Fmt.wBitsPerSample == 24) v = (SHORT)(s[c * 3 + 1] | (s[c * 3 + 2] << 8));
            else if (w->Fmt.wBitsPerSample == 32) v = (SHORT)(s[c * 4 + 2] | (s[c * 4 + 3] << 8));
            else v = (SHORT)(s[c * 2] | (s[c * 2 + 1] << 8));
            Out[f * ch + c] = v;
        }
    }
    return frames;
}

static DWORD WINAPI Feeder(PVOID Arg)
{
    WAVEOUT *w = Arg;
    SHORT *tmp = ExAllocatePoolWithTag(NonPagedPool, 4096 * 2 * sizeof(SHORT), 'oW23');
    ULONG rate = w->Fmt.nSamplesPerSec;
    ULONG target = rate / 5;                /* about 200 ms in the ring */
    ULONG ch = MIN((ULONG)w->Fmt.nChannels, 2u);
    while (!w->Closing && tmp) {
        LARGE_INTEGER to;
        to.QuadPart = KE_MS_TO_RELATIVE(15);
        KeWaitForSingleObject(&w->Wake, Executive, KernelMode, FALSE, &to);
        ExAcquireFastMutex(&w->Lock);
        /* feed */
        while (!w->Paused && w->QCount && w->Stream >= 0 && AudStreamQueued(w->Stream) < target) {
            LPWAVEHDR h = w->Queue[w->QHead];
            ULONG left = h->dwBufferLength - w->FedOffset;
            ULONG frames = Convert(w, (const UCHAR *)h->lpData + w->FedOffset, left, tmp, 4096);
            if (frames) {
                AudStreamWrite(w->Stream, tmp, frames, ch, TRUE);
                w->Written += frames;
                w->FedOffset += frames * (w->Fmt.nBlockAlign ? w->Fmt.nBlockAlign : 1);
            }
            if (!frames || w->FedOffset >= h->dwBufferLength - (h->dwBufferLength % MAX((ULONG)w->Fmt.nBlockAlign, 1u))) {
                w->QHead = (w->QHead + 1) % WO_QUEUE;
                w->QCount--;
                w->FedOffset = 0;
                if (w->FedCount < WO_QUEUE) { w->Fed[w->FedCount].H = h; w->Fed[w->FedCount].End = w->Written; w->FedCount++; }
            }
        }
        /* what has been heard */
        ULONGLONG played = w->Written - (w->Stream >= 0 ? AudStreamQueued(w->Stream) : 0);
        if (played > w->Played) w->Played = played;
        LPWAVEHDR done[WO_QUEUE];
        ULONG nd = 0;
        while (w->FedCount && (w->Fed[0].End <= w->Played || w->Stream < 0)) {
            done[nd++] = w->Fed[0].H;
            memmove(&w->Fed[0], &w->Fed[1], (w->FedCount - 1) * sizeof(w->Fed[0]));
            w->FedCount--;
        }
        ExReleaseFastMutex(&w->Lock);
        for (ULONG i = 0; i < nd; i++) {
            done[i]->dwFlags = (done[i]->dwFlags & ~WHDR_INQUEUE) | WHDR_DONE;
            Notify(w, MM_WOM_DONE, (DWORD_PTR)done[i]);
        }
    }
    if (tmp) ExFreePool(tmp);
    KeSetEvent(&w->Done, 0, FALSE);
    return 0;
}

UINT WINAPI winmm_waveOutGetNumDevs(VOID) { return AudStreamOutputRate() ? 1 : 0; }

UINT WINAPI winmm_waveOutGetDevCapsW(UINT_PTR Id, WAVEOUTCAPSW *c, UINT n)
{
    if (!AudStreamOutputRate()) return MMSYSERR_NODRIVER;
    if (Id != 0 && Id != (UINT_PTR)WAVE_MAPPER && !WO((HANDLE)Id)) return MMSYSERR_BADDEVICEID;
    if (!c || n < sizeof(*c)) return MMSYSERR_INVALPARAM;
    memset(c, 0, sizeof(*c));
    c->wMid = 1; c->wPid = 1; c->vDriverVersion = 0x0500;
    wcscpy(c->szPname, L"ApexOS Audio");
    c->dwFormats = 0xFFF;
    c->wChannels = 2;
    c->dwSupport = 0x000C;          /* volume, left/right volume */
    return MMSYSERR_NOERROR;
}
UINT WINAPI winmm_waveOutGetDevCapsA(UINT_PTR Id, WAVEOUTCAPSA *c, UINT n)
{
    WAVEOUTCAPSW w;
    UINT r = winmm_waveOutGetDevCapsW(Id, &w, sizeof(w));
    if (r) return r;
    if (!c || n < sizeof(*c)) return MMSYSERR_INVALPARAM;
    memset(c, 0, sizeof(*c));
    c->wMid = w.wMid; c->wPid = w.wPid; c->vDriverVersion = w.vDriverVersion;
    strcpy(c->szPname, "ApexOS Audio");
    c->dwFormats = w.dwFormats; c->wChannels = w.wChannels; c->dwSupport = w.dwSupport;
    return MMSYSERR_NOERROR;
}

UINT WINAPI winmm_waveOutOpen(HANDLE *Out, UINT Id, const WAVEFORMATEX *f, DWORD_PTR Callback, DWORD_PTR Instance, DWORD Flags)
{
    if (!AudStreamOutputRate()) return MMSYSERR_NODRIVER;
    if (Id != 0 && Id != WAVE_MAPPER) return MMSYSERR_BADDEVICEID;
    if (!f) return MMSYSERR_INVALPARAM;
    BOOLEAN pcm = f->wFormatTag == 1 || f->wFormatTag == 0xFFFE;
    if (!pcm || f->nChannels < 1 || f->nChannels > 8 || !f->nSamplesPerSec || f->nSamplesPerSec > 192000 ||
        (f->wBitsPerSample != 8 && f->wBitsPerSample != 16 && f->wBitsPerSample != 24 && f->wBitsPerSample != 32))
        return WAVERR_BADFORMAT;
    if (Flags & WAVE_FORMAT_QUERY) return MMSYSERR_NOERROR;
    if (!Out) return MMSYSERR_INVALPARAM;
    if (!DevReady) { ExInitializeFastMutex(&DevLock); DevReady = TRUE; }
    WAVEOUT *w = ExAllocatePoolZero(NonPagedPool, sizeof(WAVEOUT), 'oW23');
    if (!w) return MMSYSERR_NOMEM;
    w->Magic = WO_MAGIC;
    w->P = W32CurrentProcess();
    w->Fmt = *f;
    w->Fmt.wFormatTag = 1;
    if (!w->Fmt.nBlockAlign) w->Fmt.nBlockAlign = (WORD)(f->nChannels * f->wBitsPerSample / 8);
    w->Callback = (DWORD)Callback;
    w->Instance = Instance;
    w->Flags = Flags;
    w->Volume = 0xFFFFFFFF;
    ExInitializeFastMutex(&w->Lock);
    KeInitializeEvent(&w->Wake, SynchronizationEvent, FALSE);
    KeInitializeEvent(&w->Done, NotificationEvent, FALSE);
    w->Stream = AudStreamOpen(f->nSamplesPerSec, MIN(f->nChannels, 2));
    if (w->Stream < 0) { ExFreePool(w); return MMSYSERR_ALLOCATED; }
    ExAcquireFastMutex(&DevLock);
    int slot = -1;
    for (int i = 0; i < 16; i++) if (!Devices[i]) { slot = i; break; }
    if (slot >= 0) Devices[slot] = w;
    ExReleaseFastMutex(&DevLock);
    if (slot < 0) { AudStreamClose(w->Stream); ExFreePool(w); return MMSYSERR_ALLOCATED; }
    w->Feeder = W32CreateThread(w->P, (PVOID)Feeder, w, 0x40000, FALSE);
    if (!w->Feeder) { Devices[slot] = NULL; AudStreamClose(w->Stream); ExFreePool(w); return MMSYSERR_NOMEM; }
    *Out = (HANDLE)w;
    Notify(w, MM_WOM_OPEN, 0);
    return MMSYSERR_NOERROR;
}

UINT WINAPI winmm_waveOutPrepareHeader(HANDLE h, LPWAVEHDR hdr, UINT n)
{
    if (!WO(h)) return MMSYSERR_INVALHANDLE;
    if (!hdr || n < sizeof(WAVEHDR)) return MMSYSERR_INVALPARAM;
    hdr->dwFlags |= WHDR_PREPARED;
    hdr->dwFlags &= ~WHDR_DONE;
    return MMSYSERR_NOERROR;
}
UINT WINAPI winmm_waveOutUnprepareHeader(HANDLE h, LPWAVEHDR hdr, UINT n)
{
    UNREFERENCED_PARAMETER(n);
    if (!WO(h)) return MMSYSERR_INVALHANDLE;
    if (!hdr) return MMSYSERR_INVALPARAM;
    if (hdr->dwFlags & WHDR_INQUEUE) return WAVERR_STILLPLAYING;
    hdr->dwFlags &= ~WHDR_PREPARED;
    return MMSYSERR_NOERROR;
}

UINT WINAPI winmm_waveOutWrite(HANDLE h, LPWAVEHDR hdr, UINT n)
{
    WAVEOUT *w = WO(h);
    if (!w) return MMSYSERR_INVALHANDLE;
    if (!hdr || n < sizeof(WAVEHDR)) return MMSYSERR_INVALPARAM;
    if (!(hdr->dwFlags & WHDR_PREPARED)) return WAVERR_UNPREPARED;
    ExAcquireFastMutex(&w->Lock);
    if (w->QCount >= WO_QUEUE) { ExReleaseFastMutex(&w->Lock); return MMSYSERR_NOMEM; }
    hdr->dwFlags = (hdr->dwFlags & ~WHDR_DONE) | WHDR_INQUEUE;
    w->Queue[(w->QHead + w->QCount) % WO_QUEUE] = hdr;
    w->QCount++;
    ExReleaseFastMutex(&w->Lock);
    KeSetEvent(&w->Wake, 0, FALSE);
    return MMSYSERR_NOERROR;
}

UINT WINAPI winmm_waveOutPause(HANDLE h) { WAVEOUT *w = WO(h); if (!w) return MMSYSERR_INVALHANDLE; w->Paused = TRUE; if (w->Stream >= 0) AudStreamSetVolume(w->Stream, 0); return 0; }
static VOID ApplyVolume(WAVEOUT *w)
{
    if (w->Stream < 0) return;
    ULONG l = w->Volume & 0xFFFF, r = w->Volume >> 16;
    AudStreamSetVolume(w->Stream, ((l + r) / 2) >> 8);
}
UINT WINAPI winmm_waveOutRestart(HANDLE h) { WAVEOUT *w = WO(h); if (!w) return MMSYSERR_INVALHANDLE; w->Paused = FALSE; ApplyVolume(w); KeSetEvent(&w->Wake, 0, FALSE); return 0; }

/* everything queued comes back now; what's in the ring is dropped (a fresh stream) */
UINT WINAPI winmm_waveOutReset(HANDLE h)
{
    WAVEOUT *w = WO(h);
    if (!w) return MMSYSERR_INVALHANDLE;
    LPWAVEHDR back[WO_QUEUE * 2];
    ULONG nb = 0;
    ExAcquireFastMutex(&w->Lock);
    for (ULONG i = 0; i < w->FedCount; i++) back[nb++] = w->Fed[i].H;
    w->FedCount = 0;
    while (w->QCount) { back[nb++] = w->Queue[w->QHead]; w->QHead = (w->QHead + 1) % WO_QUEUE; w->QCount--; }
    w->FedOffset = 0;
    if (w->Stream >= 0) AudStreamClose(w->Stream);
    w->Stream = AudStreamOpen(w->Fmt.nSamplesPerSec, MIN(w->Fmt.nChannels, 2));
    ApplyVolume(w);
    w->Written = w->Played = 0;
    w->Paused = FALSE;
    ExReleaseFastMutex(&w->Lock);
    for (ULONG i = 0; i < nb; i++) {
        back[i]->dwFlags = (back[i]->dwFlags & ~WHDR_INQUEUE) | WHDR_DONE;
        Notify(w, MM_WOM_DONE, (DWORD_PTR)back[i]);
    }
    return MMSYSERR_NOERROR;
}

UINT WINAPI winmm_waveOutClose(HANDLE h)
{
    WAVEOUT *w = WO(h);
    if (!w) return MMSYSERR_INVALHANDLE;
    if (w->QCount || w->FedCount) return WAVERR_STILLPLAYING;
    w->Closing = TRUE;
    KeSetEvent(&w->Wake, 0, FALSE);
    if (w->Feeder && w->Feeder != W32CurrentThread()) {
        LARGE_INTEGER to;
        to.QuadPart = KE_MS_TO_RELATIVE(2000);
        KeWaitForSingleObject(&w->Done, Executive, KernelMode, FALSE, &to);
    }
    ExAcquireFastMutex(&DevLock);
    for (int i = 0; i < 16; i++) if (Devices[i] == w) Devices[i] = NULL;
    ExReleaseFastMutex(&DevLock);
    if (w->Stream >= 0) AudStreamClose(w->Stream);
    Notify(w, MM_WOM_CLOSE, 0);
    w->Magic = 0;
    /* the feeder thread may still be leaving: the block stays (a few KB per device ever opened) */
    return MMSYSERR_NOERROR;
}

UINT WINAPI winmm_waveOutGetPosition(HANDLE h, MMTIME *t, UINT n)
{
    WAVEOUT *w = WO(h);
    if (!w) return MMSYSERR_INVALHANDLE;
    if (!t || n < 8) return MMSYSERR_INVALPARAM;
    ULONGLONG played = w->Written - (w->Stream >= 0 ? AudStreamQueued(w->Stream) : 0);
    if (played < w->Played) played = w->Played;
    switch (t->wType) {
    case TIME_SAMPLES: t->u.sample = (DWORD)played; break;
    case TIME_MS: t->u.ms = (DWORD)(played * 1000 / w->Fmt.nSamplesPerSec); break;
    default: t->wType = TIME_BYTES; t->u.cb = (DWORD)(played * w->Fmt.nBlockAlign); break;
    }
    return MMSYSERR_NOERROR;
}

UINT WINAPI winmm_waveOutSetVolume(HANDLE h, DWORD v)
{
    WAVEOUT *w = WO(h);
    if (w) { w->Volume = v; ApplyVolume(w); return 0; }
    /* the device itself: every stream of this program */
    for (int i = 0; i < 16; i++) if (Devices[i] && Devices[i]->P == W32CurrentProcess()) { Devices[i]->Volume = v; ApplyVolume(Devices[i]); }
    return MMSYSERR_NOERROR;
}
UINT WINAPI winmm_waveOutGetVolume(HANDLE h, LPDWORD v)
{
    WAVEOUT *w = WO(h);
    if (v) *v = w ? w->Volume : 0xFFFFFFFF;
    return MMSYSERR_NOERROR;
}
UINT WINAPI winmm_waveOutGetID(HANDLE h, UINT *id) { if (!WO(h)) return MMSYSERR_INVALHANDLE; if (id) *id = 0; return 0; }
UINT WINAPI winmm_waveOutBreakLoop(HANDLE h) { return WO(h) ? 0 : MMSYSERR_INVALHANDLE; }
UINT WINAPI winmm_waveOutGetPitch(HANDLE h, LPDWORD p) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(p); return MMSYSERR_NOTSUPPORTED; }
UINT WINAPI winmm_waveOutSetPitch(HANDLE h, DWORD p) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(p); return MMSYSERR_NOTSUPPORTED; }
UINT WINAPI winmm_waveOutGetPlaybackRate(HANDLE h, LPDWORD p) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(p); return MMSYSERR_NOTSUPPORTED; }
UINT WINAPI winmm_waveOutSetPlaybackRate(HANDLE h, DWORD p) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(p); return MMSYSERR_NOTSUPPORTED; }
DWORD WINAPI winmm_waveOutMessage(HANDLE h, UINT m, DWORD_PTR a, DWORD_PTR b) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(m); UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(b); return MMSYSERR_NOTSUPPORTED; }

static PCSTR ErrText(UINT e)
{
    switch (e) {
    case MMSYSERR_NOERROR: return "The command completed successfully.";
    case MMSYSERR_BADDEVICEID: return "The device ID is out of range.";
    case MMSYSERR_ALLOCATED: return "The device is already in use.";
    case MMSYSERR_INVALHANDLE: return "The handle is invalid.";
    case MMSYSERR_NODRIVER: return "There is no driver installed for this device.";
    case MMSYSERR_NOMEM: return "There isn't enough memory.";
    case WAVERR_BADFORMAT: return "This sound format isn't supported.";
    case WAVERR_STILLPLAYING: return "The sound is still playing.";
    default: return "An unknown error occurred.";
    }
}
UINT WINAPI winmm_waveOutGetErrorTextA(UINT e, LPSTR t, UINT n) { if (t && n) { strncpy(t, ErrText(e), n - 1); t[n - 1] = 0; } return 0; }
UINT WINAPI winmm_waveOutGetErrorTextW(UINT e, LPWSTR t, UINT n) { if (t && n) W32AtoW(t, n, ErrText(e), -1); return 0; }
UINT WINAPI winmm_waveInGetErrorTextA(UINT e, LPSTR t, UINT n) { return winmm_waveOutGetErrorTextA(e, t, n); }

/* the program ended: its devices go */
VOID W32WaveStop(ULONG Pid)
{
    for (int i = 0; i < 16; i++) {
        WAVEOUT *w = Devices[i];
        if (!w || !w->P || w->P->Pid != Pid) continue;
        Devices[i] = NULL;
        w->Closing = TRUE;
        if (w->Stream >= 0) AudStreamClose(w->Stream);
        w->Stream = -1;
        w->Magic = 0;
    }
}

/* ================================================================ no such devices */
UINT WINAPI winmm_waveInGetNumDevs(VOID) { return 0; }
UINT WINAPI winmm_waveInGetDevCapsA(UINT_PTR i, PVOID c, UINT n) { UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(n); return MMSYSERR_BADDEVICEID; }
UINT WINAPI winmm_waveInGetDevCapsW(UINT_PTR i, PVOID c, UINT n) { UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(n); return MMSYSERR_BADDEVICEID; }
UINT WINAPI winmm_waveInOpen(HANDLE *h, UINT i, PVOID f, DWORD_PTR c, DWORD_PTR x, DWORD fl) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(fl); return MMSYSERR_BADDEVICEID; }
UINT WINAPI winmm_waveInClose(HANDLE h) { UNREFERENCED_PARAMETER(h); return MMSYSERR_INVALHANDLE; }
UINT WINAPI winmm_waveInStart(HANDLE h) { UNREFERENCED_PARAMETER(h); return MMSYSERR_INVALHANDLE; }
UINT WINAPI winmm_waveInStop(HANDLE h) { UNREFERENCED_PARAMETER(h); return MMSYSERR_INVALHANDLE; }
UINT WINAPI winmm_waveInReset(HANDLE h) { UNREFERENCED_PARAMETER(h); return MMSYSERR_INVALHANDLE; }
UINT WINAPI winmm_waveInAddBuffer(HANDLE h, PVOID p, UINT n) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(n); return MMSYSERR_INVALHANDLE; }
UINT WINAPI winmm_waveInPrepareHeader(HANDLE h, PVOID p, UINT n) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(n); return MMSYSERR_INVALHANDLE; }
UINT WINAPI winmm_waveInUnprepareHeader(HANDLE h, PVOID p, UINT n) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(n); return MMSYSERR_INVALHANDLE; }
UINT WINAPI winmm_midiOutGetNumDevs(VOID) { return 0; }
UINT WINAPI winmm_midiInGetNumDevs(VOID) { return 0; }
UINT WINAPI winmm_midiOutGetDevCapsA(UINT_PTR i, PVOID c, UINT n) { UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(n); return MMSYSERR_BADDEVICEID; }
UINT WINAPI winmm_midiOutGetDevCapsW(UINT_PTR i, PVOID c, UINT n) { UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(n); return MMSYSERR_BADDEVICEID; }
UINT WINAPI winmm_midiOutOpen(HANDLE *h, UINT i, DWORD_PTR c, DWORD_PTR x, DWORD f) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(f); return MMSYSERR_NODRIVER; }
UINT WINAPI winmm_midiStreamOpen(HANDLE *h, LPUINT i, DWORD n, DWORD_PTR c, DWORD_PTR x, DWORD f) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(n); UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(f); return MMSYSERR_NODRIVER; }
UINT WINAPI winmm_midiOutClose(HANDLE h) { UNREFERENCED_PARAMETER(h); return MMSYSERR_INVALHANDLE; }
UINT WINAPI winmm_midiOutReset(HANDLE h) { UNREFERENCED_PARAMETER(h); return MMSYSERR_INVALHANDLE; }
UINT WINAPI winmm_midiStreamClose(HANDLE h) { UNREFERENCED_PARAMETER(h); return MMSYSERR_INVALHANDLE; }
UINT WINAPI winmm_midiStreamPause(HANDLE h) { UNREFERENCED_PARAMETER(h); return MMSYSERR_INVALHANDLE; }
UINT WINAPI winmm_midiStreamRestart(HANDLE h) { UNREFERENCED_PARAMETER(h); return MMSYSERR_INVALHANDLE; }
UINT WINAPI winmm_midiStreamStop(HANDLE h) { UNREFERENCED_PARAMETER(h); return MMSYSERR_INVALHANDLE; }
UINT WINAPI winmm_midiOutLongMsg(HANDLE h, PVOID p, UINT n) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(n); return MMSYSERR_INVALHANDLE; }
UINT WINAPI winmm_midiOutPrepareHeader(HANDLE h, PVOID p, UINT n) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(n); return MMSYSERR_INVALHANDLE; }
UINT WINAPI winmm_midiOutUnprepareHeader(HANDLE h, PVOID p, UINT n) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(n); return MMSYSERR_INVALHANDLE; }
UINT WINAPI winmm_midiStreamOut(HANDLE h, PVOID p, UINT n) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(n); return MMSYSERR_INVALHANDLE; }
UINT WINAPI winmm_midiStreamProperty(HANDLE h, PVOID p, UINT n) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(n); return MMSYSERR_INVALHANDLE; }
UINT WINAPI winmm_midiOutShortMsg(HANDLE h, DWORD m) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(m); return MMSYSERR_INVALHANDLE; }
UINT WINAPI winmm_midiOutSetVolume(HANDLE h, DWORD v) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(v); return MMSYSERR_INVALHANDLE; }
UINT WINAPI winmm_midiOutGetVolume(HANDLE h, LPDWORD v) { UNREFERENCED_PARAMETER(h); if (v) *v = 0; return MMSYSERR_INVALHANDLE; }
UINT WINAPI winmm_mixerGetNumDevs(VOID) { return 0; }
UINT WINAPI winmm_mixerOpen(HANDLE *h, UINT i, DWORD_PTR c, DWORD_PTR x, DWORD f) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(f); return MMSYSERR_BADDEVICEID; }
UINT WINAPI winmm_mixerClose(HANDLE h) { UNREFERENCED_PARAMETER(h); return MMSYSERR_INVALHANDLE; }
UINT WINAPI winmm_mixerGetDevCapsA(UINT_PTR i, PVOID c, UINT n) { UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(n); return MMSYSERR_BADDEVICEID; }
UINT WINAPI winmm_mixerGetID(HANDLE h, LPUINT id, DWORD f) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(id); UNREFERENCED_PARAMETER(f); return MMSYSERR_NODRIVER; }
UINT WINAPI winmm_mixerGetLineInfoA(HANDLE h, PVOID l, DWORD f) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(l); UNREFERENCED_PARAMETER(f); return MMSYSERR_INVALHANDLE; }
UINT WINAPI winmm_mixerGetLineControlsA(HANDLE h, PVOID l, DWORD f) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(l); UNREFERENCED_PARAMETER(f); return MMSYSERR_INVALHANDLE; }
UINT WINAPI winmm_mixerGetControlDetailsA(HANDLE h, PVOID l, DWORD f) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(l); UNREFERENCED_PARAMETER(f); return MMSYSERR_INVALHANDLE; }
UINT WINAPI winmm_mixerSetControlDetails(HANDLE h, PVOID l, DWORD f) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(l); UNREFERENCED_PARAMETER(f); return MMSYSERR_INVALHANDLE; }
UINT WINAPI winmm_auxGetNumDevs(VOID) { return 0; }
UINT WINAPI winmm_joyGetNumDevs(VOID) { return 0; }
UINT WINAPI winmm_joyGetPos(UINT j, PVOID p) { UNREFERENCED_PARAMETER(j); UNREFERENCED_PARAMETER(p); return 167; /* JOYERR_UNPLUGGED */ }
UINT WINAPI winmm_joyGetPosEx(UINT j, PVOID p) { UNREFERENCED_PARAMETER(j); UNREFERENCED_PARAMETER(p); return 167; }
UINT WINAPI winmm_joyGetDevCapsA(UINT_PTR j, PVOID p, UINT n) { UNREFERENCED_PARAMETER(j); UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(n); return 167; }

/* MCI: no devices, and it says so */
DWORD WINAPI winmm_mciSendCommandA(UINT id, UINT m, DWORD_PTR f, DWORD_PTR p) { UNREFERENCED_PARAMETER(id); UNREFERENCED_PARAMETER(m); UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(p); return 263; /* MCIERR_INVALID_DEVICE_NAME */ }
DWORD WINAPI winmm_mciSendCommandW(UINT id, UINT m, DWORD_PTR f, DWORD_PTR p) { return winmm_mciSendCommandA(id, m, f, p); }
DWORD WINAPI winmm_mciSendStringA(LPCSTR c, LPSTR r, UINT n, HWND w) { UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(w); if (r && n) r[0] = 0; return 263; }
DWORD WINAPI winmm_mciSendStringW(LPCWSTR c, LPWSTR r, UINT n, HWND w) { UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(w); if (r && n) r[0] = 0; return 263; }
BOOL WINAPI winmm_mciGetErrorStringA(DWORD e, LPSTR t, UINT n) { UNREFERENCED_PARAMETER(e); if (t && n) { strncpy(t, "The device isn't available on ApexOS.", n - 1); t[n - 1] = 0; } return TRUE; }
BOOL WINAPI winmm_mciGetErrorStringW(DWORD e, LPWSTR t, UINT n) { UNREFERENCED_PARAMETER(e); if (t && n) W32AtoW(t, n, "The device isn't available on ApexOS.", -1); return TRUE; }

/* ================================================================ time */
DWORD WINAPI winmm_timeGetTime(VOID) { return (DWORD)KeQueryTickCount(); }
UINT WINAPI winmm_timeBeginPeriod(UINT p) { UNREFERENCED_PARAMETER(p); return 0; }
UINT WINAPI winmm_timeEndPeriod(UINT p) { UNREFERENCED_PARAMETER(p); return 0; }
UINT WINAPI winmm_timeGetDevCaps(PULONG c, UINT n) { if (c && n >= 8) { c[0] = 1; c[1] = 1000000; } return 0; }
UINT WINAPI winmm_timeGetSystemTime(MMTIME *t, UINT n) { if (t && n >= 8) { t->wType = TIME_MS; t->u.ms = (DWORD)KeQueryTickCount(); } return 0; }

typedef VOID (WINAPI *TIMECB)(UINT, UINT, DWORD_PTR, DWORD_PTR, DWORD_PTR);
typedef struct { UINT Id, Delay, Flags; TIMECB Cb; DWORD_PTR User; volatile BOOLEAN Kill; } MMTIMER;
static MMTIMER *Timers[32];
static DWORD WINAPI TimerThread(PVOID a)
{
    MMTIMER *t = a;
    ULONGLONG next = KeQueryTickCount() + t->Delay;
    while (!t->Kill) {
        LONGLONG wait = (LONGLONG)(next - KeQueryTickCount());
        if (wait > 0) KeSleepMs((ULONG)MIN(wait, 50LL));
        if (t->Kill) break;
        if (KeQueryTickCount() < next) continue;
        if (t->Flags & 0x10 /* TIME_CALLBACK_EVENT_SET */) kernel32_SetEvent((HANDLE)t->Cb);
        else if (t->Flags & 0x20 /* PULSE */) kernel32_SetEvent((HANDLE)t->Cb);
        else t->Cb(t->Id, 0, t->User, 0, 0);
        if (!(t->Flags & 1 /* TIME_PERIODIC */)) break;
        next += MAX(t->Delay, 1u);
        if (KeQueryTickCount() > next + 1000) next = KeQueryTickCount() + t->Delay;
    }
    for (int i = 0; i < 32; i++) if (Timers[i] == t) Timers[i] = NULL;
    ExFreePool(t);
    return 0;
}
UINT WINAPI winmm_timeSetEvent(UINT Delay, UINT Res, TIMECB Cb, DWORD_PTR User, UINT Flags)
{
    UNREFERENCED_PARAMETER(Res);
    static UINT nextId = 1;
    int slot = -1;
    for (int i = 0; i < 32; i++) if (!Timers[i]) { slot = i; break; }
    if (slot < 0 || !Cb) return 0;
    MMTIMER *t = ExAllocatePoolZero(NonPagedPool, sizeof(MMTIMER), 'mT23');
    if (!t) return 0;
    t->Id = nextId++;
    t->Delay = Delay;
    t->Flags = Flags;
    t->Cb = Cb;
    t->User = User;
    Timers[slot] = t;
    if (!W32CreateThread(W32CurrentProcess(), (PVOID)TimerThread, t, 0x40000, FALSE)) { Timers[slot] = NULL; ExFreePool(t); return 0; }
    return t->Id;
}
UINT WINAPI winmm_timeKillEvent(UINT Id)
{
    for (int i = 0; i < 32; i++) if (Timers[i] && Timers[i]->Id == Id) { Timers[i]->Kill = TRUE; return 0; }
    return 97;      /* TIMERR_NOCANDO */
}

/* ================================================================ PlaySound */
#define SND_ASYNC       0x0001
#define SND_NODEFAULT   0x0002
#define SND_MEMORY      0x0004
#define SND_LOOP        0x0008
#define SND_PURGE       0x0040
#define SND_ALIAS       0x00010000
#define SND_FILENAME    0x00020000
#define SND_RESOURCE    0x00040004
static PVOID LastSound;

static BOOL PlayData(PVOID Data, ULONG Size, BOOLEAN Copy)
{
    PDEVICE_OBJECT dev;
    if (!NT_SUCCESS(IoGetDeviceObjectPointer(L"\\Device\\Wave0", &dev))) return FALSE;
    PVOID d = Data;
    if (Copy) {
        d = ExAllocatePoolWithTag(NonPagedPool, Size, 'dS23');
        if (!d) return FALSE;
        memcpy(d, Data, Size);
    }
    IoSyncDeviceControl(dev, IOCTL_AUD_STOP_ALL, NULL, 0, NULL, 0, NULL);
    AUD_PLAY_REQUEST rq = { d, Size, 256 };
    NTSTATUS st = IoSyncDeviceControl(dev, IOCTL_AUD_PLAY_WAVE, &rq, sizeof(rq), NULL, 0, NULL);
    /* the previous one is done with (the mixer was just stopped) */
    if (LastSound) ExFreePool(LastSound);
    LastSound = Copy ? d : NULL;
    return NT_SUCCESS(st);
}

BOOL WINAPI winmm_PlaySoundW(LPCWSTR Sound, HMODULE Mod, DWORD Flags)
{
    if (!Sound || (Flags & SND_PURGE)) {
        PDEVICE_OBJECT dev;
        if (NT_SUCCESS(IoGetDeviceObjectPointer(L"\\Device\\Wave0", &dev))) IoSyncDeviceControl(dev, IOCTL_AUD_STOP_ALL, NULL, 0, NULL, 0, NULL);
        return TRUE;
    }
    if (Flags & SND_MEMORY && !(Flags & 0x00040000)) return PlayData((PVOID)Sound, *(PULONG)((PUCHAR)Sound + 4) + 8, TRUE);
    if ((Flags & SND_RESOURCE) == SND_RESOURCE) {
        HRSRC WINAPI kernel32_FindResourceW(HMODULE, LPCWSTR, LPCWSTR);
        HGLOBAL WINAPI kernel32_LoadResource(HMODULE, HRSRC);
        DWORD WINAPI kernel32_SizeofResource(HMODULE, HRSRC);
        HRSRC r = kernel32_FindResourceW(Mod, Sound, L"WAVE");
        if (!r) return FALSE;
        return PlayData(kernel32_LoadResource(Mod, r), kernel32_SizeofResource(Mod, r), TRUE);
    }
    if (!(Flags & SND_FILENAME)) {
        /* an alias: the system sounds */
        static const struct { PCWSTR Name; SH_SOUND S; } aliases[] = {
            { L"SystemAsterisk", SND_ASTERISK }, { L"SystemExclamation", SND_EXCLAIM }, { L"SystemHand", SND_CRITICAL },
            { L"SystemQuestion", SND_QUESTION }, { L"SystemDefault", SND_DING }, { L".Default", SND_DING },
            { L"SystemStart", SND_STARTUP }, { L"SystemExit", SND_SHUTDOWN }, { L"MailBeep", SND_NOTIFY },
            { L"WindowsLogon", SND_LOGON }, { L"WindowsLogoff", SND_LOGOFF },
        };
        for (ULONG i = 0; i < ARRAYSIZE(aliases); i++) if (!_wcsicmp(Sound, aliases[i].Name)) { ShPlaySound(aliases[i].S); return TRUE; }
        if (Flags & SND_ALIAS) { if (!(Flags & SND_NODEFAULT)) ShPlaySound(SND_DING); return !(Flags & SND_NODEFAULT); }
    }
    WCHAR full[MAX_PATH];
    if (!W32FullPath(W32CurrentProcess(), Sound, full, MAX_PATH)) return FALSE;
    PVOID d;
    ULONG n;
    if (!NT_SUCCESS(IoReadWholeFile(full, &d, &n))) { if (!(Flags & SND_NODEFAULT)) ShPlaySound(SND_DING); return FALSE; }
    BOOL ok = PlayData(d, n, FALSE);
    if (ok) LastSound = d; else ExFreePool(d);
    return ok;
}
BOOL WINAPI winmm_PlaySoundA(LPCSTR Sound, HMODULE Mod, DWORD Flags)
{
    if (!Sound || IS_INTRESOURCE(Sound) || (Flags & SND_MEMORY && (Flags & SND_RESOURCE) != SND_RESOURCE)) return winmm_PlaySoundW((LPCWSTR)Sound, Mod, Flags);
    PWCHAR w = W32DupAtoW(Sound);
    BOOL r = winmm_PlaySoundW(w, Mod, Flags);
    W32Free(w);
    return r;
}
BOOL WINAPI winmm_sndPlaySoundA(LPCSTR s, UINT f) { return winmm_PlaySoundA(s, NULL, f | (f & SND_MEMORY ? 0 : SND_FILENAME | SND_ALIAS)); }
BOOL WINAPI winmm_sndPlaySoundW(LPCWSTR s, UINT f) { return winmm_PlaySoundW(s, NULL, f | (f & SND_MEMORY ? 0 : SND_FILENAME | SND_ALIAS)); }

/* ================================================================ mmio: RIFF files */
#define MMIO_READ       0x0000
#define MMIO_WRITE      0x0001
#define MMIO_READWRITE  0x0002
#define MMIO_CREATE     0x1000
#define MMIO_EXIST      0x4000
#define MMIO_FINDCHUNK  0x0010
#define MMIO_FINDRIFF   0x0020
#define MMIO_FINDLIST   0x0040
#define MMIO_CREATERIFF 0x0020
#define MMIO_CREATELIST 0x0040
#define MMIOERR_CHUNKNOTFOUND 265
#define MMIOERR_CANNOTSEEK 263
#define MMIOERR_CANNOTWRITE 262
#define MMIO_DIRTY      0x10000000
#define FOURCC(a, b, c, d) ((DWORD)(a) | ((DWORD)(b) << 8) | ((DWORD)(c) << 16) | ((DWORD)(d) << 24))
typedef struct { DWORD ckid, cksize, fccType, dwDataOffset, dwFlags; } MMCKINFO;
typedef struct { DWORD dwFlags, fccIOProc; PVOID pIOProc; UINT wErrorRet; HANDLE htask; LONG cchBuffer; LPSTR pchBuffer, pchNext, pchEndRead, pchEndWrite; LONG lBufOffset, lDiskOffset; DWORD adwInfo[3], dwReserved1, dwReserved2; HANDLE hmmio; } MMIOINFO;
typedef struct { ULONG Magic; HANDLE File; PUCHAR Mem; ULONG MemSize, Pos; BOOLEAN Write; } MMIOF;
#define MMIO_MAGIC 0x4D4D494F

HANDLE WINAPI kernel32_CreateFileW(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
BOOL WINAPI kernel32_ReadFile(HANDLE, LPVOID, DWORD, LPDWORD, PVOID);
BOOL WINAPI kernel32_WriteFile(HANDLE, LPCVOID, DWORD, LPDWORD, PVOID);
BOOL WINAPI kernel32_CloseHandle(HANDLE);
DWORD WINAPI kernel32_SetFilePointer(HANDLE, LONG, PLONG, DWORD);

static MMIOF *MF(HANDLE h) { MMIOF *m = h; return m && m->Magic == MMIO_MAGIC ? m : NULL; }

HANDLE WINAPI winmm_mmioOpenW(LPWSTR Name, MMIOINFO *Info, DWORD Flags)
{
    MMIOF *m = ExAllocatePoolZero(NonPagedPool, sizeof(MMIOF), 'iM23');
    if (!m) return NULL;
    m->Magic = MMIO_MAGIC;
    if (Info && Info->fccIOProc == FOURCC('M', 'E', 'M', ' ') && Info->pchBuffer) {
        m->Mem = (PUCHAR)Info->pchBuffer;
        m->MemSize = (ULONG)Info->cchBuffer;
        return m;
    }
    if (!Name) { ExFreePool(m); return NULL; }
    DWORD access = (Flags & 3) == MMIO_WRITE ? GENERIC_WRITE : (Flags & 3) == MMIO_READWRITE ? GENERIC_READ | GENERIC_WRITE : GENERIC_READ;
    DWORD disp = (Flags & MMIO_CREATE) ? CREATE_ALWAYS : OPEN_EXISTING;
    m->File = kernel32_CreateFileW(Name, access, 1, NULL, disp, 0, NULL);
    m->Write = (Flags & 3) != MMIO_READ;
    if (m->File == INVALID_HANDLE_VALUE) { if (Info) Info->wErrorRet = 257; ExFreePool(m); return NULL; }
    if (Flags & MMIO_EXIST) { kernel32_CloseHandle(m->File); ExFreePool(m); return (HANDLE)1; }
    return m;
}
HANDLE WINAPI winmm_mmioOpenA(LPSTR Name, MMIOINFO *Info, DWORD Flags)
{
    PWCHAR w = Name ? W32DupAtoW(Name) : NULL;
    HANDLE h = winmm_mmioOpenW(w, Info, Flags);
    if (w) W32Free(w);
    return h;
}
UINT WINAPI winmm_mmioClose(HANDLE h, UINT f)
{
    UNREFERENCED_PARAMETER(f);
    MMIOF *m = MF(h);
    if (!m) return MMSYSERR_INVALHANDLE;
    if (m->File) kernel32_CloseHandle(m->File);
    m->Magic = 0;
    ExFreePool(m);
    return 0;
}
LONG WINAPI winmm_mmioRead(HANDLE h, PCHAR Buf, LONG n)
{
    MMIOF *m = MF(h);
    if (!m || n < 0) return -1;
    if (m->Mem) {
        ULONG k = MIN((ULONG)n, m->MemSize > m->Pos ? m->MemSize - m->Pos : 0);
        memcpy(Buf, m->Mem + m->Pos, k);
        m->Pos += k;
        return (LONG)k;
    }
    DWORD got = 0;
    if (!kernel32_ReadFile(m->File, Buf, (DWORD)n, &got, NULL)) return -1;
    return (LONG)got;
}
LONG WINAPI winmm_mmioWrite(HANDLE h, const CHAR *Buf, LONG n)
{
    MMIOF *m = MF(h);
    if (!m || n < 0) return -1;
    if (m->Mem) {
        ULONG k = MIN((ULONG)n, m->MemSize > m->Pos ? m->MemSize - m->Pos : 0);
        memcpy(m->Mem + m->Pos, Buf, k);
        m->Pos += k;
        return (LONG)k;
    }
    DWORD put = 0;
    if (!kernel32_WriteFile(m->File, Buf, (DWORD)n, &put, NULL)) return -1;
    return (LONG)put;
}
LONG WINAPI winmm_mmioSeek(HANDLE h, LONG Off, int Origin)
{
    MMIOF *m = MF(h);
    if (!m) return -1;
    if (m->Mem) {
        LONG base = Origin == 1 ? (LONG)m->Pos : Origin == 2 ? (LONG)m->MemSize : 0;
        LONG p = base + Off;
        if (p < 0) return -1;
        m->Pos = (ULONG)p;
        return p;
    }
    DWORD r = kernel32_SetFilePointer(m->File, Off, NULL, (DWORD)Origin);
    return r == 0xFFFFFFFF ? -1 : (LONG)r;
}
UINT WINAPI winmm_mmioDescend(HANDLE h, MMCKINFO *ck, const MMCKINFO *Parent, UINT Flags)
{
    MMIOF *m = MF(h);
    if (!m || !ck) return MMSYSERR_INVALHANDLE;
    LONG end = Parent ? (LONG)(Parent->dwDataOffset + Parent->cksize) : 0x7FFFFFFF;
    DWORD want = ck->ckid, wantType = ck->fccType;
    for (;;) {
        LONG at = winmm_mmioSeek(h, 0, 1);
        if (at < 0 || at + 8 > end) return MMIOERR_CHUNKNOTFOUND;
        DWORD hdr[2];
        if (winmm_mmioRead(h, (PCHAR)hdr, 8) != 8) return MMIOERR_CHUNKNOTFOUND;
        ck->ckid = hdr[0];
        ck->cksize = hdr[1];
        ck->dwFlags = 0;
        ck->dwDataOffset = (DWORD)(at + 8);
        ck->fccType = 0;
        BOOLEAN list = hdr[0] == FOURCC('R', 'I', 'F', 'F') || hdr[0] == FOURCC('L', 'I', 'S', 'T');
        if (list) {
            DWORD t;
            if (winmm_mmioRead(h, (PCHAR)&t, 4) != 4) return MMIOERR_CHUNKNOTFOUND;
            ck->fccType = t;
        }
        BOOLEAN match = TRUE;
        if (Flags & MMIO_FINDCHUNK) match = hdr[0] == want;
        else if (Flags & MMIO_FINDRIFF) match = hdr[0] == FOURCC('R', 'I', 'F', 'F') && (!wantType || ck->fccType == wantType);
        else if (Flags & MMIO_FINDLIST) match = hdr[0] == FOURCC('L', 'I', 'S', 'T') && (!wantType || ck->fccType == wantType);
        if (match) return 0;
        winmm_mmioSeek(h, (LONG)(ck->dwDataOffset + ck->cksize + (ck->cksize & 1)), 0);
    }
}
UINT WINAPI winmm_mmioAscend(HANDLE h, MMCKINFO *ck, UINT Flags)
{
    UNREFERENCED_PARAMETER(Flags);
    MMIOF *m = MF(h);
    if (!m || !ck) return MMSYSERR_INVALHANDLE;
    if (ck->dwFlags & MMIO_DIRTY) {
        LONG end = winmm_mmioSeek(h, 0, 1);
        DWORD size = (DWORD)(end - (LONG)ck->dwDataOffset);
        if (size != ck->cksize) {
            ck->cksize = size;
            winmm_mmioSeek(h, (LONG)ck->dwDataOffset - 4, 0);
            winmm_mmioWrite(h, (const CHAR *)&size, 4);
        }
        winmm_mmioSeek(h, end, 0);
        if (size & 1) winmm_mmioWrite(h, "", 1);
        ck->dwFlags &= ~MMIO_DIRTY;
        return 0;
    }
    winmm_mmioSeek(h, (LONG)(ck->dwDataOffset + ck->cksize + (ck->cksize & 1)), 0);
    return 0;
}
UINT WINAPI winmm_mmioCreateChunk(HANDLE h, MMCKINFO *ck, UINT Flags)
{
    MMIOF *m = MF(h);
    if (!m || !ck) return MMSYSERR_INVALHANDLE;
    LONG at = winmm_mmioSeek(h, 0, 1);
    if (Flags & MMIO_CREATERIFF) ck->ckid = FOURCC('R', 'I', 'F', 'F');
    if (Flags & MMIO_CREATELIST) ck->ckid = FOURCC('L', 'I', 'S', 'T');
    DWORD hdr[3] = { ck->ckid, ck->cksize, ck->fccType };
    ULONG n = (Flags & (MMIO_CREATERIFF | MMIO_CREATELIST)) ? 12 : 8;
    if (winmm_mmioWrite(h, (const CHAR *)hdr, (LONG)n) != (LONG)n) return MMIOERR_CANNOTWRITE;
    ck->dwDataOffset = (DWORD)(at + 8);
    ck->dwFlags = MMIO_DIRTY;
    return 0;
}
DWORD WINAPI winmm_mmioStringToFOURCCA(LPCSTR s, UINT f)
{
    CHAR c[4] = { ' ', ' ', ' ', ' ' };
    for (int i = 0; i < 4 && s && s[i]; i++) c[i] = (f & 0x10) && s[i] >= 'a' && s[i] <= 'z' ? s[i] - 32 : s[i];
    return FOURCC(c[0], c[1], c[2], c[3]);
}
UINT WINAPI winmm_mmioGetInfo(HANDLE h, MMIOINFO *i, UINT f) { UNREFERENCED_PARAMETER(f); if (!MF(h) || !i) return MMSYSERR_INVALHANDLE; memset(i, 0, sizeof(*i)); i->hmmio = h; return 0; }
UINT WINAPI winmm_mmioSetInfo(HANDLE h, const MMIOINFO *i, UINT f) { UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(f); return MF(h) ? 0 : MMSYSERR_INVALHANDLE; }
UINT WINAPI winmm_mmioAdvance(HANDLE h, MMIOINFO *i, UINT f) { UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(f); return MF(h) ? 0 : MMSYSERR_INVALHANDLE; }
UINT WINAPI winmm_mmioFlush(HANDLE h, UINT f) { UNREFERENCED_PARAMETER(f); return MF(h) ? 0 : MMSYSERR_INVALHANDLE; }
