/*
 * samhost.c - SAMHOST.EXE: the Microsoft Sam, Mike and Mary voices on ApexOS.
 *
 * ApexOS doesn't come with these voices: they are Microsoft's, in msttsl.exe (the
 * "Microsoft Text-to-Speech Engine 4.0" download), which the user brings along. This
 * 32-bit Windows program does two jobs for ApexOS's speech service (narrator.c):
 *
 *   SAMHOST /install <msttsl.exe>
 *       Opens the cabinet inside msttsl.exe (with libmspack, ext/libmspack) and copies
 *       the engine (msttssyn.dll) and the voices (*.vce, *.cfg) to C:\ApexOS\SPEECH\MSTTS.
 *       ApexOS runs this instead of msttsl.exe itself (w32proc.c).
 *
 *   SAMHOST /speak <voice> <speed %> <pitch %> <text file> <out file>
 *       Loads msttssyn.dll, the SAPI 4 engine, picks the voice's mode from its ITTSEnum,
 *       and has it speak the text into an audio destination of ours (IAudio, IAudioDest),
 *       which keeps the sound; out comes <out file>: the sample rate (4 bytes) and 16-bit
 *       mono samples. Written as <out file>.tmp and then renamed, so the speech service
 *       can wait for it to appear.
 *
 * Built with clang for i386 Windows against msvcrt and the system DLLs (apexwin/samhost/*.def),
 * so it runs on 32-bit ApexOS directly and on 64-bit ApexOS under WoW64.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <mspack.h>

typedef unsigned long DWORD, ULONG;
typedef unsigned short WORD, WCHAR, LANGID;
typedef unsigned char BYTE;
typedef int BOOL;
typedef long HRESULT, LONG;
typedef void *PVOID, *HANDLE, *HMODULE, *HWND;
typedef unsigned long long QWORD;
typedef struct { DWORD Data1; WORD Data2, Data3; BYTE Data4[8]; } GUID, IID, CLSID;
typedef const GUID *REFGUID;
#define WINAPI __stdcall
#define S_OK 0
#define FALSE 0
#define TRUE 1
#define S_FALSE 1
#define E_NOINTERFACE ((HRESULT)0x80004002L)
#define E_NOTIMPL ((HRESULT)0x80004001L)
#define E_FAIL ((HRESULT)0x80004005L)

typedef struct { HWND hwnd; unsigned message; unsigned wParam; long lParam; DWORD time; long x, y; } MSG;
__declspec(dllimport) HMODULE WINAPI LoadLibraryA(const char *);
__declspec(dllimport) PVOID WINAPI GetProcAddress(HMODULE, const char *);
__declspec(dllimport) void WINAPI Sleep(DWORD);
__declspec(dllimport) DWORD WINAPI GetTickCount(void);
__declspec(dllimport) BOOL WINAPI MoveFileA(const char *, const char *);
__declspec(dllimport) BOOL WINAPI DeleteFileA(const char *);
__declspec(dllimport) BOOL WINAPI CreateDirectoryA(const char *, PVOID);
__declspec(dllimport) char *WINAPI GetCommandLineA(void);
__declspec(dllimport) void WINAPI ExitProcess(unsigned);
__declspec(dllimport) int WINAPI MultiByteToWideChar(unsigned, DWORD, const char *, int, WCHAR *, int);
__declspec(dllimport) void WINAPI OutputDebugStringA(const char *);
__declspec(dllimport) BOOL WINAPI PeekMessageA(MSG *, HWND, unsigned, unsigned, unsigned);
__declspec(dllimport) BOOL WINAPI TranslateMessage(const MSG *);
__declspec(dllimport) long WINAPI DispatchMessageA(const MSG *);
__declspec(dllimport) int WINAPI MessageBoxA(HWND, const char *, const char *, unsigned);
__declspec(dllimport) HRESULT WINAPI CoInitialize(PVOID);
__declspec(dllimport) PVOID WINAPI CoTaskMemAlloc(DWORD);
__declspec(dllimport) void WINAPI CoUninitialize(void);
__declspec(dllimport) long WINAPI RegCreateKeyExA(HANDLE, const char *, DWORD, char *, DWORD, DWORD, PVOID, HANDLE *, DWORD *);
__declspec(dllimport) long WINAPI RegSetValueExA(HANDLE, const char *, DWORD, DWORD, const BYTE *, DWORD);
__declspec(dllimport) long WINAPI RegCloseKey(HANDLE);
#define HKEY_LOCAL_MACHINE ((HANDLE)(unsigned long)0x80000002)

#define MSTTS_DIR "C:\\ApexOS\\SPEECH\\MSTTS"
#define snprintf _snprintf
#define vsnprintf _vsnprintf
int _snprintf(char *, size_t, const char *, ...);
int _vsnprintf(char *, size_t, const char *, __builtin_va_list);
int _stricmp(const char *, const char *);

static void Log(const char *fmt, ...)
{
    char b[400];
    __builtin_va_list a;
    __builtin_va_start(a, fmt);
    strcpy(b, "SamHost: ");
    vsnprintf(b + 9, sizeof(b) - 11, fmt, a);
    __builtin_va_end(a);
    strcat(b, "\n");
    OutputDebugStringA(b);
}

/* libmspack's messages (system.c is built with these for its stdio) */
void *mspack_stderr;
int mspack_fprintf(void *f, const char *fmt, ...) { return 0; }
int mspack_vfprintf(void *f, const char *fmt, __builtin_va_list a)
{
    char b[300];
    _vsnprintf(b, sizeof(b) - 1, fmt, a);
    b[sizeof(b) - 1] = 0;
    Log("libmspack: %s", b);
    return 0;
}
int mspack_fputc(int c, void *f) { return c; }
int mspack_fflush(void *f) { return 0; }

static int SameGuid(REFGUID a, REFGUID b) { return !memcmp(a, b, sizeof(GUID)); }
static void GuidText(REFGUID g, char *o)
{
    sprintf(o, "%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X", g->Data1, g->Data2, g->Data3, g->Data4[0], g->Data4[1],
            g->Data4[2], g->Data4[3], g->Data4[4], g->Data4[5], g->Data4[6], g->Data4[7]);
}

/* ------------------------------------------------------------ /install */
/* the files of msttsl.exe the voices need */
static const char *const Wanted[] = {
    "msttssyn.dll", "sam.vce", "sam.cfg", "male.vce", "male.cfg", "female.vce", "female.cfg",
    "male8.vce", "male8.cfg", "female8.vce", "female8.cfg",
};

static int Install(const char *Exe)
{
    struct mscab_decompressor *d = mspack_create_cab_decompressor(NULL);
    if (!d) return 2;
    struct mscabd_cabinet *cab = d->search(d, (char *)Exe);
    struct mscabd_cabinet *best = NULL;
    for (struct mscabd_cabinet *c = cab; c; c = c->next)
        for (struct mscabd_file *f = c->files; f; f = f->next)
            if (!_stricmp(f->filename, "msttssyn.dll")) best = c;
    if (!best) {
        if (cab) d->close(d, cab);
        mspack_destroy_cab_decompressor(d);
        MessageBoxA(NULL, "This file doesn't have the Microsoft text-to-speech voices in it.\n\n"
                    "ApexOS can install the voices from msttsl.exe, the Microsoft Text-to-Speech Engine 4.0 (Sam, Mike and Mary).",
                    "Microsoft Speech Voices", 0x30);
        return 1;
    }
    CreateDirectoryA("C:\\ApexOS\\SPEECH", NULL);
    CreateDirectoryA(MSTTS_DIR, NULL);
    int copied = 0, failed = 0;
    for (struct mscabd_file *f = best->files; f; f = f->next) {
        int want = 0;
        for (unsigned i = 0; i < sizeof(Wanted) / sizeof(Wanted[0]); i++) if (!_stricmp(f->filename, Wanted[i])) want = 1;
        if (!want) continue;
        char out[300];
        snprintf(out, sizeof(out), MSTTS_DIR "\\%s", f->filename);
        int r = d->extract(d, f, out);
        Log("%s (%u bytes): %d", f->filename, f->length, r);
        if (r) failed++; else copied++;
    }
    d->close(d, cab);
    mspack_destroy_cab_decompressor(d);
    if (failed || copied < 3) {
        MessageBoxA(NULL, "The voices couldn't be copied from this file. It may be damaged; try downloading msttsl.exe again.",
                    "Microsoft Speech Voices", 0x10);
        return 1;
    }
    /* where the engine looks for its voices, as msttsl.exe's own Setup would say */
    HANDLE k;
    DWORD disp;
    if (!RegCreateKeyExA(HKEY_LOCAL_MACHINE, "Software\\Microsoft\\MSTTS", 0, NULL, 0, 0xF003F, NULL, &k, &disp)) {
        RegSetValueExA(k, "InstallDir", 0, 1, (const BYTE *)MSTTS_DIR, sizeof(MSTTS_DIR));
        RegCloseKey(k);
    }
    MessageBoxA(NULL, "Microsoft Sam, Mike and Mary are installed.\n\n"
                "Choose one in Control Panel > Speech. Narrator and programs that speak can use them too.",
                "Microsoft Speech Voices", 0x40);
    return 0;
}

/* ------------------------------------------------------------ SAPI 4 */
#define G(n, d1, d2, d3, a, b, c, d, e, f, g, h) static const GUID n = { d1, d2, d3, { a, b, c, d, e, f, g, h } }
G(IID_IUnknown,             0x00000000, 0x0000, 0x0000, 0xC0, 0, 0, 0, 0, 0, 0, 0x46);
G(IID_IClassFactory,        0x00000001, 0x0000, 0x0000, 0xC0, 0, 0, 0, 0, 0, 0, 0x46);
G(CLSID_MSTTSEngine,        0xE0725551, 0x286F, 0x11D0, 0x8E, 0x73, 0x00, 0xA0, 0xC9, 0x08, 0x33, 0x63);
G(IID_ITTSEnumW,            0x6B837B20, 0x4A47, 0x101B, 0x93, 0x1A, 0x00, 0xAA, 0x00, 0x47, 0xBA, 0x4F);
G(IID_ITTSCentralW,         0x28016060, 0x4A47, 0x101B, 0x93, 0x1A, 0x00, 0xAA, 0x00, 0x47, 0xBA, 0x4F);
G(IID_ITTSAttributesW,      0x1287A280, 0x4A47, 0x101B, 0x93, 0x1A, 0x00, 0xAA, 0x00, 0x47, 0xBA, 0x4F);
G(IID_ITTSBufNotifySink,    0xE4963D40, 0xC743, 0x11CD, 0x80, 0xE5, 0x00, 0xAA, 0x00, 0x3E, 0x4B, 0x50);
G(IID_IAudio,               0xF546B340, 0xC743, 0x11CD, 0x80, 0xE5, 0x00, 0xAA, 0x00, 0x3E, 0x4B, 0x50);
G(IID_IAudioDest,           0x2EC34DA0, 0xC743, 0x11CD, 0x80, 0xE5, 0x00, 0xAA, 0x00, 0x3E, 0x4B, 0x50);

typedef struct { PVOID pData; DWORD dwSize; } SDATA;
#pragma pack(push, 4)
typedef struct {
    GUID gEngineID;
    WCHAR szMfgName[262], szProductName[262];
    GUID gModeID;
    WCHAR szModeName[262];
    LANGID LanguageID; WCHAR szDialect[64];
    WCHAR szSpeaker[262], szStyle[262];
    WORD wGender, wAge;
    DWORD dwFeatures, dwInterfaces, dwEngineFeatures;
} TTSMODEINFOW;
#pragma pack(pop)

typedef struct UNK UNK;
typedef struct { HRESULT (WINAPI *QueryInterface)(UNK *, REFGUID, PVOID *); ULONG (WINAPI *AddRef)(UNK *); ULONG (WINAPI *Release)(UNK *); } UNK_VT;
struct UNK { const UNK_VT *vt; };

typedef struct {
    UNK_VT u;
    HRESULT (WINAPI *CreateInstance)(PVOID, PVOID, REFGUID, PVOID *);
    HRESULT (WINAPI *LockServer)(PVOID, BOOL);
} CF_VT;
typedef struct {
    UNK_VT u;
    HRESULT (WINAPI *Next)(PVOID, ULONG, TTSMODEINFOW *, ULONG *);
    HRESULT (WINAPI *Skip)(PVOID, ULONG);
    HRESULT (WINAPI *Reset)(PVOID);
    HRESULT (WINAPI *Clone)(PVOID, PVOID *);
    HRESULT (WINAPI *Select)(PVOID, GUID, PVOID *, PVOID);
} ENUM_VT;
typedef struct {
    UNK_VT u;
    HRESULT (WINAPI *Inject)(PVOID, const WCHAR *);
    HRESULT (WINAPI *ModeGet)(PVOID, TTSMODEINFOW *);
    HRESULT (WINAPI *Phoneme)(PVOID, int, DWORD, SDATA, PVOID);
    HRESULT (WINAPI *PosnGet)(PVOID, QWORD *);
    HRESULT (WINAPI *TextData)(PVOID, int, DWORD, SDATA, PVOID, GUID);
    HRESULT (WINAPI *ToFileTime)(PVOID, QWORD *, PVOID);
    HRESULT (WINAPI *AudioPause)(PVOID);
    HRESULT (WINAPI *AudioResume)(PVOID);
    HRESULT (WINAPI *AudioReset)(PVOID);
    HRESULT (WINAPI *Register)(PVOID, PVOID, GUID, DWORD *);
    HRESULT (WINAPI *UnRegister)(PVOID, DWORD);
} CENTRAL_VT;
typedef struct {
    UNK_VT u;
    HRESULT (WINAPI *PitchGet)(PVOID, WORD *);
    HRESULT (WINAPI *PitchSet)(PVOID, WORD);
    HRESULT (WINAPI *RealTimeGet)(PVOID, DWORD *);
    HRESULT (WINAPI *RealTimeSet)(PVOID, DWORD);
    HRESULT (WINAPI *SpeedGet)(PVOID, DWORD *);
    HRESULT (WINAPI *SpeedSet)(PVOID, DWORD);
    HRESULT (WINAPI *VolumeGet)(PVOID, DWORD *);
    HRESULT (WINAPI *VolumeSet)(PVOID, DWORD);
} ATTR_VT;
#define VT(p, T) (*(const T **)(p))

/* the engine's notify sink on our audio (IAudioDestNotifySink) */
typedef struct {
    UNK_VT u;
    HRESULT (WINAPI *AudioStop)(PVOID, WORD);
    HRESULT (WINAPI *AudioStart)(PVOID);
    HRESULT (WINAPI *FreeSpace)(PVOID, DWORD, BOOL);
    HRESULT (WINAPI *BookMark)(PVOID, DWORD, BOOL);
} ADNS_VT;

/* ------------------------------------------------------------ our audio destination */
typedef struct {
    const void *AudioVt;            /* IAudio */
    const void *DestVt;             /* IAudioDest */
    LONG Ref;
    PVOID Sink;                     /* the engine's IAudioDestNotifySink */
    BYTE Format[64];
    DWORD FormatSize;
    BYTE *Data;
    DWORD Size, Cap;
    int Started;
} AUDIO;
static AUDIO Audio;

/* notifications for the engine, delivered from the main loop rather than inside its own calls */
enum { N_START = 1, N_STOP, N_BOOKMARK, N_SPACE };
static struct { int Kind; DWORD Arg; } Notes[256];
static volatile int NoteHead, NoteTail;
static void Note(int Kind, DWORD Arg)
{
    int n = (NoteTail + 1) & 255;
    if (n == NoteHead) return;
    Notes[NoteTail].Kind = Kind;
    Notes[NoteTail].Arg = Arg;
    NoteTail = n;
}
static void DeliverNotes(void)
{
    while (NoteHead != NoteTail) {
        int k = Notes[NoteHead].Kind;
        DWORD a = Notes[NoteHead].Arg;
        NoteHead = (NoteHead + 1) & 255;
        if (!Audio.Sink) continue;
        const ADNS_VT *v = VT(Audio.Sink, ADNS_VT);
        if (k == N_START) v->AudioStart(Audio.Sink);
        else if (k == N_STOP) v->AudioStop(Audio.Sink, 0);
        else if (k == N_BOOKMARK) v->BookMark(Audio.Sink, a, FALSE);
        else if (k == N_SPACE) v->FreeSpace(Audio.Sink, 0x100000, FALSE);
    }
}

#define AU(p) ((AUDIO *)(p))
#define AD(p) ((AUDIO *)((BYTE *)(p) - sizeof(void *)))
static HRESULT AuQi(AUDIO *a, REFGUID g, PVOID *o)
{
    if (SameGuid(g, &IID_IUnknown) || SameGuid(g, &IID_IAudio)) { *o = &a->AudioVt; a->Ref++; return S_OK; }
    if (SameGuid(g, &IID_IAudioDest)) { *o = &a->DestVt; a->Ref++; return S_OK; }
    char t[48];
    GuidText(g, t);
    Log("audio: no interface %s", t);
    *o = NULL;
    return E_NOINTERFACE;
}
static HRESULT WINAPI AQi(PVOID p, REFGUID g, PVOID *o) { return AuQi(AU(p), g, o); }
static ULONG WINAPI AAdd(PVOID p) { return ++AU(p)->Ref; }
static ULONG WINAPI ARel(PVOID p) { return --AU(p)->Ref; }
static HRESULT WINAPI AFlush(PVOID p) { Log("audio: Flush"); return S_OK; }
static HRESULT WINAPI ALevelGet(PVOID p, DWORD *l) { if (l) *l = 0xFFFF; return S_OK; }
static HRESULT WINAPI ALevelSet(PVOID p, DWORD l) { return S_OK; }
static HRESULT WINAPI APassNotify(PVOID p, PVOID Sink, GUID Iid)
{
    AUDIO *a = AU(p);
    if (a->Sink) ((UNK *)a->Sink)->vt->Release(a->Sink);
    a->Sink = Sink;
    if (Sink) ((UNK *)Sink)->vt->AddRef(Sink);
    return S_OK;
}
static HRESULT WINAPI APosnGet(PVOID p, QWORD *q) { if (q) *q = AU(p)->Size; return S_OK; }
static HRESULT WINAPI AClaim(PVOID p) { return S_OK; }
static HRESULT WINAPI AUnClaim(PVOID p) { return S_OK; }
static HRESULT WINAPI AStart(PVOID p) { AU(p)->Started = 1; Note(N_START, 0); return S_OK; }
static HRESULT WINAPI AStop(PVOID p) { if (AU(p)->Started) { AU(p)->Started = 0; Note(N_STOP, 0); } return S_OK; }
static HRESULT WINAPI ATotalGet(PVOID p, QWORD *q) { if (q) *q = AU(p)->Size; return S_OK; }
static HRESULT WINAPI AToFileTime(PVOID p, QWORD *q, PVOID ft) { if (ft) memset(ft, 0, 8); return S_OK; }
static HRESULT WINAPI AWaveFormatGet(PVOID p, SDATA *s)
{
    AUDIO *a = AU(p);
    if (!s) return E_FAIL;
    /* the caller frees it with CoTaskMemFree */
    s->pData = CoTaskMemAlloc(a->FormatSize);
    if (!s->pData) return E_FAIL;
    memcpy(s->pData, a->Format, a->FormatSize);
    s->dwSize = a->FormatSize;
    return S_OK;
}
static HRESULT WINAPI AWaveFormatSet(PVOID p, SDATA s)
{
    AUDIO *a = AU(p);
    if (!s.pData || s.dwSize < 16 || s.dwSize > sizeof(a->Format)) return E_FAIL;
    WORD tag = ((WORD *)s.pData)[0];
    if (tag != 1) return E_FAIL;                /* PCM only */
    memcpy(a->Format, s.pData, s.dwSize);
    a->FormatSize = s.dwSize;
    Log("audio: format %u Hz, %u channels, %u bits", ((DWORD *)s.pData)[1], ((WORD *)s.pData)[1], ((WORD *)s.pData)[7]);
    return S_OK;
}
static const void *const AudioVt[] = { AQi, AAdd, ARel, AFlush, ALevelGet, ALevelSet, APassNotify, APosnGet, AClaim, AUnClaim,
                                       AStart, AStop, ATotalGet, AToFileTime, AWaveFormatGet, AWaveFormatSet };

static HRESULT WINAPI DQi(PVOID p, REFGUID g, PVOID *o) { return AuQi(AD(p), g, o); }
static ULONG WINAPI DAdd(PVOID p) { return ++AD(p)->Ref; }
static ULONG WINAPI DRel(PVOID p) { return --AD(p)->Ref; }
static HRESULT WINAPI DFreeSpace(PVOID p, DWORD *Free, BOOL *Eof) { if (Free) *Free = 0x100000; if (Eof) *Eof = FALSE; return S_OK; }
static HRESULT WINAPI DDataSet(PVOID p, PVOID Data, DWORD Size)
{
    AUDIO *a = AD(p);
    if (a->Size + Size > a->Cap) {
        DWORD c = a->Cap ? a->Cap * 2 : 0x40000;
        while (c < a->Size + Size) c *= 2;
        BYTE *n = realloc(a->Data, c);
        if (!n) return E_FAIL;
        a->Data = n;
        a->Cap = c;
    }
    memcpy(a->Data + a->Size, Data, Size);
    a->Size += Size;
    Note(N_SPACE, 0);
    return S_OK;
}
static HRESULT WINAPI DBookMark(PVOID p, DWORD Mark) { Note(N_BOOKMARK, Mark); return S_OK; }
static const void *const DestVt[] = { DQi, DAdd, DRel, DFreeSpace, DDataSet, DBookMark };

/* ------------------------------------------------------------ the text's notify sink (ITTSBufNotifySink) */
static volatile int TextDone, TextStarted;
static PVOID BufSinkVt[7];
static PVOID BufSink = BufSinkVt;
static HRESULT WINAPI BQi(PVOID p, REFGUID g, PVOID *o)
{
    if (SameGuid(g, &IID_IUnknown) || SameGuid(g, &IID_ITTSBufNotifySink)) { *o = p; return S_OK; }
    *o = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI BAdd(PVOID p) { return 2; }
static ULONG WINAPI BRel(PVOID p) { return 1; }
static HRESULT WINAPI BDone(PVOID p, QWORD t, DWORD f) { TextDone = 1; return S_OK; }
static HRESULT WINAPI BStarted(PVOID p, QWORD t) { TextStarted = 1; return S_OK; }
static HRESULT WINAPI BMark(PVOID p, QWORD t, DWORD m) { return S_OK; }
static HRESULT WINAPI BWord(PVOID p, QWORD t, DWORD w) { return S_OK; }

/* ------------------------------------------------------------ /speak */
static void Pump(void)
{
    MSG m;
    while (PeekMessageA(&m, NULL, 0, 0, 1)) { TranslateMessage(&m); DispatchMessageA(&m); }
    DeliverNotes();
}

static int WideHas(const WCHAR *w, const char *a)
{
    size_t n = strlen(a);
    for (; *w; w++) {
        size_t i = 0;
        while (i < n && w[i] && (w[i] | 32) == (WCHAR)(a[i] | 32)) i++;
        if (i == n) return 1;
    }
    return 0;
}

static int Speak(const char *Voice, int Speed, int Pitch, const char *In, const char *Out)
{
    FILE *f = fopen(In, "rb");
    if (!f) { Log("can't read %s", In); return 2; }
    char *text = malloc(65536);
    size_t n = fread(text, 1, 65535, f);
    fclose(f);
    text[n] = 0;
    WCHAR *wtext = malloc((n + 1) * 2 + 2);
    int wn = MultiByteToWideChar(65001, 0, text, -1, wtext, (int)n + 1);
    if (wn <= 0) { for (size_t i = 0; i <= n; i++) wtext[i] = (BYTE)text[i]; wn = (int)n + 1; }

    CoInitialize(NULL);
    HMODULE dll = LoadLibraryA(MSTTS_DIR "\\msttssyn.dll");
    if (!dll) { Log("msttssyn.dll didn't load"); return 3; }
    HRESULT (WINAPI *getClass)(REFGUID, REFGUID, PVOID *) = (HRESULT (WINAPI *)(REFGUID, REFGUID, PVOID *))GetProcAddress(dll, "DllGetClassObject");
    PVOID cf = NULL, en = NULL, central = NULL, attr = NULL;
    HRESULT hr = getClass ? getClass(&CLSID_MSTTSEngine, &IID_IClassFactory, &cf) : E_FAIL;
    if (hr || !cf) { Log("DllGetClassObject: %08lx", hr); return 3; }
    hr = VT(cf, CF_VT)->CreateInstance(cf, NULL, &IID_ITTSEnumW, &en);
    if (hr || !en) { Log("the engine's ITTSEnum: %08lx", hr); return 3; }

    /* the mode: the first whose name has the voice's name in it; 16-bit ones before 8 kHz ones */
    static TTSMODEINFOW mi;
    GUID mode;
    int found = 0;
    ULONG got;
    for (;;) {
        got = 0;
        hr = VT(en, ENUM_VT)->Next(en, 1, &mi, &got);
        if (hr != S_OK || got != 1) break;
        char name[128];
        int k = 0;
        for (; mi.szModeName[k] && k < 127; k++) name[k] = (char)mi.szModeName[k];
        name[k] = 0;
        if (!found && WideHas(mi.szModeName, Voice)) { mode = mi.gModeID; found = 1; }
        else if (!found) Log("mode \"%s\"", name);
    }
    if (!found) { Log("no mode for %s", Voice); return 4; }

    Audio.AudioVt = AudioVt;
    Audio.DestVt = DestVt;
    Audio.Ref = 1;
    static const BYTE pcm[18] = { 1, 0, 1, 0, 0x11, 0x2B, 0, 0, 0x22, 0x56, 0, 0, 2, 0, 16, 0, 0, 0 };   /* 11025 Hz, mono, 16-bit */
    memcpy(Audio.Format, pcm, 18);
    Audio.FormatSize = 18;
    hr = VT(en, ENUM_VT)->Select(en, mode, &central, (PVOID)&Audio.AudioVt);
    if (hr || !central) { Log("Select: %08lx", hr); return 5; }

    if (!VT(central, UNK_VT)->QueryInterface(central, &IID_ITTSAttributesW, &attr) && attr) {
        DWORD s = 0;
        WORD p = 0;
        if (!VT(attr, ATTR_VT)->SpeedGet(attr, &s) && s) VT(attr, ATTR_VT)->SpeedSet(attr, (DWORD)(s * (DWORD)Speed / 100));
        if (Pitch != 100 && !VT(attr, ATTR_VT)->PitchGet(attr, &p) && p) VT(attr, ATTR_VT)->PitchSet(attr, (WORD)(p * Pitch / 100));
    }

    BufSinkVt[0] = BQi; BufSinkVt[1] = BAdd; BufSinkVt[2] = BRel;
    BufSinkVt[3] = BDone; BufSinkVt[4] = BStarted; BufSinkVt[5] = BMark; BufSinkVt[6] = BWord;
    SDATA sd = { wtext, (DWORD)wn * 2 };
    hr = VT(central, CENTRAL_VT)->TextData(central, 0, 0, sd, &BufSink, IID_ITTSBufNotifySink);
    if (hr) { Log("TextData: %08lx", hr); return 6; }

    /* until the text is done and the sound stops coming (or a minute) */
    DWORD t0 = GetTickCount(), last = t0, size = 0;
    for (;;) {
        Pump();
        DWORD now = GetTickCount();
        if (Audio.Size != size) { size = Audio.Size; last = now; }
        if (TextDone && !Audio.Started && now - last > 100) break;
        if (TextDone && now - last > 1500) break;
        if (now - t0 > 60000) { Log("timed out"); break; }
        Sleep(5);
    }
    Log("%lu bytes of sound", Audio.Size);

    /* 16-bit mono at the format's rate */
    DWORD rate = *(DWORD *)(Audio.Format + 4);
    WORD ch = *(WORD *)(Audio.Format + 2), bits = *(WORD *)(Audio.Format + 14);
    DWORD frames = Audio.Size / (ch * (bits / 8));
    short *o = malloc(frames * 2 + 2);
    for (DWORD i = 0; i < frames; i++) {
        int v = 0;
        for (WORD c = 0; c < ch; c++) {
            BYTE *s = Audio.Data + (i * ch + c) * (bits / 8);
            v += bits == 8 ? ((int)*s - 128) << 8 : *(short *)s;
        }
        o[i] = (short)(v / ch);
    }
    char tmp[300];
    snprintf(tmp, sizeof(tmp), "%s.tmp", Out);
    f = fopen(tmp, "wb");
    if (!f) return 7;
    fwrite(&rate, 4, 1, f);
    fwrite(o, 2, frames, f);
    fclose(f);
    DeleteFileA(Out);
    MoveFileA(tmp, Out);
    VT(central, UNK_VT)->Release(central);
    VT(en, UNK_VT)->Release(en);
    return 0;
}

/* ------------------------------------------------------------ the command line */
static char *Arg(char **p)
{
    char *s = *p, *r;
    while (*s == ' ' || *s == '\t') s++;
    if (!*s) { *p = s; return NULL; }
    if (*s == '"') { r = ++s; while (*s && *s != '"') s++; }
    else { r = s; while (*s && *s != ' ' && *s != '\t') s++; }
    if (*s) *s++ = 0;
    *p = s;
    return r;
}

void Start(void)
{
    char *cl = GetCommandLineA(), *p = cl;
    char *a[8] = { 0 };
    int n = 0;
    Arg(&p);                                        /* the program's own name */
    while (n < 8 && (a[n] = Arg(&p))) n++;
    int r = 1;
    if (n >= 2 && !_stricmp(a[0], "/install")) r = Install(a[1]);
    else if (n >= 6 && !_stricmp(a[0], "/speak")) r = Speak(a[1], atoi(a[2]) ? atoi(a[2]) : 100, atoi(a[3]) ? atoi(a[3]) : 100, a[4], a[5]);
    else MessageBoxA(NULL, "SAMHOST /install <msttsl.exe>\nSAMHOST /speak <voice> <speed %> <pitch %> <text file> <out file>", "SamHost", 0);
    ExitProcess((unsigned)r);
}
