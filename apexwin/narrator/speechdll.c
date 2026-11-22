/*
 * speechdll.c - SPEECH.DLL (Milestone 38): ApexOS's voices as a module of their own. Flite (ext/flite),
 * its US English words and the Kal voice are ~2 MB, too much to carry in the kernel (the boot manager's
 * area in front of the first partition has room for 4 MB of boot files in all), so they live in
 * \SystemRoot\SYSTEM32\SPEECH.DLL, loaded by the speech service (narrator.c) the first time
 * something speaks. It's an Apex program image: its imports come from the kernel ("apexos.dll").
 *
 * The entry point hands back the engine's four calls (nfsynth.c); this file is the little C library
 * Flite needs on top of what the kernel exports.
 */
#include "../../kernel/inc/apex.h"
#include "speechdll.h"

int NfStart(void);
int NfLoad(int Slot, const char *Path);
short *NfSpeak(int Slot, int Speed, int Pitch, const char *Text, int *Samples, int *SampleRate);
void NfFree(short *P);

/* ------------------------------------------------------------ memory: the kernel's pool, the size in front */
typedef struct { SIZE_T Size; SIZE_T Pad; } BLK;
void *ApexJsMalloc(SIZE_T n)
{
    BLK *b = ExAllocatePoolWithTag(NonPagedPool, sizeof(BLK) + (n ? n : 1), 'hcpS');
    if (!b) return NULL;
    b->Size = n;
    return b + 1;
}
void ApexJsFree(void *p) { if (p) ExFreePoolWithTag((BLK *)p - 1, 0); }
void *ApexJsRealloc(void *p, SIZE_T n)
{
    if (!p) return ApexJsMalloc(n);
    if (!n) { ApexJsFree(p); return NULL; }
    BLK *b = (BLK *)p - 1;
    if (n <= b->Size) return p;
    void *q = ApexJsMalloc(n);
    if (!q) return NULL;
    memcpy(q, p, b->Size);
    ApexJsFree(p);
    return q;
}

/* ------------------------------------------------------------ files: the voices, read whole */
int NfReadFile(const char *Path, void **Data, unsigned long *Size)
{
    WCHAR w[260];
    ULONG n = 0, sz;
    for (; Path[n] && n < 259; n++) w[n] = (UCHAR)Path[n];
    w[n] = 0;
    if (!NT_SUCCESS(IoReadWholeFile(w, Data, &sz))) return 0;
    *Size = sz;
    return 1;
}
void NfFreeFile(void *Data) { if (Data) ExFreePoolWithTag(Data, 0); }

/* Flite gave up (out of memory, a broken voice file): this thread stops here, as exit() would */
void NarratorFliteFailed(void) { DbgPrint("Speech: the voice failed\n"); }

/* ------------------------------------------------------------ odds and ends of the C library */
typedef struct _APXFILE FILE;
FILE *stdout, *stderr;
static ULONG RandState = 1;
int rand(void) { RandState = RandState * 1103515245u + 12345u; return (RandState >> 16) & 0x7FFF; }

int atoi(const char *s)
{
    while (*s == ' ' || *s == '\t') s++;
    int sign = 1, v = 0;
    if (*s == '-' || *s == '+') sign = *s++ == '-' ? -1 : 1;
    while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
    return v * sign;
}

double pow(double, double);
/* enough for the numbers in voice files and Flite's own features: [-]digits[.digits][e[-]digits] */
double strtod(const char *s, char **end)
{
    const char *p = s;
    while (*p == ' ' || *p == '\t' || *p == '\n') p++;
    int sign = 1;
    if (*p == '-' || *p == '+') sign = *p++ == '-' ? -1 : 1;
    double v = 0;
    int digits = 0;
    while (*p >= '0' && *p <= '9') { v = v * 10 + (*p++ - '0'); digits++; }
    if (*p == '.') {
        p++;
        double f = 0.1;
        while (*p >= '0' && *p <= '9') { v += (*p++ - '0') * f; f /= 10; digits++; }
    }
    if (!digits) { if (end) *end = (char *)s; return 0; }
    if (*p == 'e' || *p == 'E') {
        const char *q = p + 1;
        int es = 1, e = 0;
        if (*q == '-' || *q == '+') es = *q++ == '-' ? -1 : 1;
        if (*q >= '0' && *q <= '9') {
            while (*q >= '0' && *q <= '9') e = e * 10 + (*q++ - '0');
            v *= pow(10.0, es * e);
            p = q;
        }
    }
    if (end) *end = (char *)p;
    return sign * v;
}

/* ------------------------------------------------------------ the way in */
NTSTATUS SpeechMain(PSPEECH_ENGINE Engine)
{
    if (!Engine || Engine->Size != sizeof(SPEECH_ENGINE) || Engine->Version != SPEECH_ENGINE_VERSION) return STATUS_INVALID_PARAMETER;
    Engine->Start = NfStart;
    Engine->Load = NfLoad;
    Engine->Speak = NfSpeak;
    Engine->Free = NfFree;
    return STATUS_SUCCESS;
}
