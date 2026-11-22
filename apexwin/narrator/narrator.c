/*
 * narrator.c - Narrator (Milestone 37): ApexOS reads out what's happening. Win+Ctrl+Enter turns it
 * on and off (or Ease of Access). It says the window that comes to the front, menu items and Start
 * menu items as you move through them, the buttons on the taskbar, message boxes and notifications,
 * and echoes what you type. Ctrl stops it talking.
 *
 * Speaking is done on a thread of its own (Flite, in nfsynth.c): the newest thing to say replaces
 * anything still waiting, and stops what's being said.
 */
#include "../shell.h"

int NfStart(void);
short *NfSpeak(const char *Text, int Rate100, int *Samples, int *SampleRate);
void NfFree(short *P);

BOOLEAN ShNarratorOn;
ULONG ShNarratorRate = 100;              /* percent: 50 slow .. 200 fast */
static KEVENT Wake;
static BOOLEAN Started, VoiceOk;
static CHAR Pending[1024];
static volatile BOOLEAN HavePending, Stop;
static PUCHAR Playing[2];                 /* the WAV images the sound card may still be reading */
static ULONGLONG PlayingUntil[2];
static CHAR Typed[64];                    /* the word being typed */
static ULONG TypedLen;

void NarratorFliteFailed(void)
{
    DbgPrint("Narrator: the voice failed\n");
    VoiceOk = FALSE;
    PsTerminateSystemThread(STATUS_UNSUCCESSFUL);
}

static VOID StopSound(VOID)
{
    if (Apxw.WaveDevice) IoSyncDeviceControl(Apxw.WaveDevice, IOCTL_AUD_STOP_ALL, NULL, 0, NULL, 0, NULL);
}

static VOID Play(short *S, int N, int Rate)
{
    ULONG bytes = (ULONG)N * 2, size = 44 + bytes;
    PUCHAR w = ExAllocatePoolWithTag(NonPagedPool, size, 'rraN');
    if (!w) return;
    ULONG *d = (ULONG *)w;
    memcpy(w, "RIFF", 4); d[1] = size - 8; memcpy(w + 8, "WAVEfmt ", 8); d[4] = 16;
    *(USHORT *)(w + 20) = 1; *(USHORT *)(w + 22) = 1; d[6] = (ULONG)Rate; d[7] = (ULONG)Rate * 2;
    *(USHORT *)(w + 32) = 2; *(USHORT *)(w + 34) = 16; memcpy(w + 36, "data", 4); d[10] = bytes;
    memcpy(w + 44, S, bytes);
    /* the older of the two goes, once it's surely finished (or was stopped) */
    ULONGLONG now = KeQueryTickCount();
    int slot = Playing[0] && (!Playing[1] || PlayingUntil[1] < PlayingUntil[0]) ? 1 : 0;
    if (Playing[slot]) { StopSound(); ExFreePool(Playing[slot]); }
    else if (Playing[!slot] && PlayingUntil[!slot] > now) StopSound();
    Playing[slot] = w;
    PlayingUntil[slot] = now + (ULONGLONG)N * 1000 / (ULONG)Rate + 500;
    ApxwPlaySound(w, size, 256);
}

static VOID SpeakThread(PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    VoiceOk = NfStart() != 0;
    DbgPrint("Narrator: voice %s\n", VoiceOk ? "ready (Flite, kal)" : "didn't start");
    for (;;) {
        KeWaitForSingleObject(&Wake, Executive, KernelMode, FALSE, NULL);
        if (Stop) { Stop = FALSE; StopSound(); }
        if (!HavePending || !VoiceOk) continue;
        CHAR text[1024];
        strcpy(text, Pending);
        HavePending = FALSE;
        int n = 0, rate = 0;
        short *s = NfSpeak(text, (int)ShNarratorRate, &n, &rate);
        if (s && !HavePending && ShNarratorOn) Play(s, n, rate);
        if (s) NfFree(s);
        if (HavePending) KeSetEvent(&Wake, 0, FALSE);
    }
}

static BOOLEAN Start(VOID)
{
    if (Started) return TRUE;
    KeInitializeEvent(&Wake, SynchronizationEvent, FALSE);
    if (!NT_SUCCESS(PsCreateSystemThread(NULL, SpeakThread, NULL, 10, "Narrator"))) return FALSE;
    Started = TRUE;
    return TRUE;
}

/* say this, instead of anything still waiting */
VOID ShSpeak(PCSTR Text)
{
    if (!ShNarratorOn || !Text || !*Text || !Start()) return;
    strncpy(Pending, Text, sizeof(Pending) - 1);
    Pending[sizeof(Pending) - 1] = 0;
    HavePending = TRUE;
    KeSetEvent(&Wake, 0, FALSE);
}

VOID ShSpeakf(PCSTR Fmt, ...)
{
    if (!ShNarratorOn) return;
    CHAR t[512];
    va_list a;
    va_start(a, Fmt);
    _vsnprintf(t, sizeof(t), Fmt, a);
    va_end(a);
    ShSpeak(t);
}

VOID ShSpeakStop(VOID)
{
    if (!Started || !ShNarratorOn) return;
    HavePending = FALSE;
    Stop = TRUE;
    KeSetEvent(&Wake, 0, FALSE);
}

VOID ShSetNarrator(BOOLEAN On)
{
    if (On == ShNarratorOn) return;
    if (!On) { ShSpeakStop(); ShNarratorOn = FALSE; ShShowOsd("Narrator off"); return; }
    ShNarratorOn = TRUE;
    ShShowOsd("Narrator on");
    ShSpeak("Narrator is on. Press Windows, Control and Enter to turn it off.");
}

/* the keyboard: letters as they're typed, and the word when it ends */
VOID ShNarratorKey(PKEY_EVENT k)
{
    if (!ShNarratorOn) return;
    if (k->Ctrl && !k->Alt && (k->Code == 0x1D)) { ShSpeakStop(); return; }
    CHAR c = k->Ch;
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '\'') {
        if (TypedLen + 1 < sizeof(Typed)) Typed[TypedLen++] = c;
        CHAR one[2] = { c, 0 };
        ShSpeak(one);
        return;
    }
    if (c == ' ' || c == '.' || c == ',' || k->Code == 0x1C) {
        Typed[TypedLen] = 0;
        if (TypedLen > 1) ShSpeak(Typed);
        TypedLen = 0;
        return;
    }
    if (k->Code == 0x0E) { if (TypedLen) TypedLen--; ShSpeak("back space"); }
}
