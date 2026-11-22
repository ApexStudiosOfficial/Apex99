/* speechdll.h - what SPEECH.DLL (speechdll.c) gives the speech service (narrator.c) */
#pragma once
#define SPEECH_ENGINE_VERSION 1
typedef struct _SPEECH_ENGINE {
    ULONG Size, Version;
    int (*Start)(void);                                     /* Flite and Kal: nonzero when ready */
    int (*Load)(int Slot, const char *Path);                /* a .flitevox voice into a slot (1..7) */
    short *(*Speak)(int Slot, int Speed, int Pitch, const char *Text, int *Samples, int *SampleRate);
    void (*Free)(short *Samples);
} SPEECH_ENGINE, *PSPEECH_ENGINE;
