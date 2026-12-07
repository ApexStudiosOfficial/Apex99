/*
 * narrator.c - ApexOS's speech service (Milestone 38) and Narrator (Milestone 37)
 *
 * The voices: Kal (in the engine, \SystemRoot\SYSTEM32\SPEECH.DLL: Flite, loaded the first time
 * something speaks) and the clustergen voices in \SystemRoot\SPEECH (*.VOX, Flite's .flitevox), which
 * load the first time they speak. Everything that talks goes through one queue
 * and one speaking thread: Narrator, and Windows programs through SAPI 5 and SAPI 4 (w32/sapi.c),
 * each speaker an "owner" whose waiting speech can be thrown away (purged) without touching
 * anyone else's. The default voice and speed are Control Panel -> Speech (C:\ApexOS\SPEECH.INI).
 *
 * Microsoft Sam, Mike and Mary (the SAPI 4 engine in msttsl.exe, which the user brings; running
 * msttsl.exe on ApexOS installs them in C:\ApexOS\SPEECH\MSTTS) speak through SAMHOST.EXE, a 32-bit
 * Windows program that hosts the engine: each piece of text goes to it in a file, and its sound
 * comes back in another (apexwin/samhost).
 *
 * Narrator (Win+Ctrl+Enter) reads out the window that comes to the front, menus, the taskbar,
 * message boxes and notifications, and echoes typing. Ctrl stops it.
 */
#include "../shell.h"

#include "speechdll.h"

static SPEECH_ENGINE Engine;
static BOOLEAN EngineTried;

/* SPEECH.DLL, once (with SynthLock held) */
static BOOLEAN LoadEngine(VOID)
{
    if (EngineTried) return Engine.Start != NULL;
    EngineTried = TRUE;
    PVOID base;
    PAPEX_PROGRAM_ENTRY entry;
    BOOLEAN first;
    CHAR err[160];
    NTSTATUS st = LdrLoadProgram(L"\\SystemRoot\\SYSTEM32\\SPEECH.DLL", &base, &entry, &first, err, sizeof(err));
    if (NT_SUCCESS(st)) {
        Engine.Size = sizeof(Engine);
        Engine.Version = SPEECH_ENGINE_VERSION;
        st = ((NTSTATUS (*)(PSPEECH_ENGINE))entry)(&Engine);
    }
    if (!NT_SUCCESS(st)) {
        DbgPrint("Speech: the voices (SPEECH.DLL) didn't load: %s (%08x)\n", err, st);
        memset(&Engine, 0, sizeof(Engine));
        return FALSE;
    }
    return TRUE;
}
static int NfStart(void) { return LoadEngine() ? Engine.Start() : 0; }
static int NfLoad(int Slot, const char *Path) { return Engine.Load ? Engine.Load(Slot, Path) : 0; }
static short *NfSpeak(int Slot, int Speed, int Pitch, const char *Text, int *Samples, int *SampleRate)
{
    return Engine.Speak ? Engine.Speak(Slot, Speed, Pitch, Text, Samples, SampleRate) : NULL;
}
/* the Microsoft voices' sound (from SAMHOST.EXE) is the pool's, not SPEECH.DLL's */
static short *MsBufs[8];
static void NfFree(short *P)
{
    for (int i = 0; i < 8; i++) if (P && MsBufs[i] == P) { MsBufs[i] = NULL; ExFreePool(P); return; }
    if (Engine.Free && P) Engine.Free(P);
}

/* ------------------------------------------------------------ the voices */
typedef struct { PCSTR Name, Gender, Age, Language, Vendor, Id, File; } VOICE_DEF;
static const VOICE_DEF Defs[] = {
    { "Apex99 Kal",   "Male",   "Adult", "409", "Apex99 (Flite, CMU)", "Kal",   NULL },
    { "Apex99 Rick",  "Male",   "Adult", "409", "Apex99 (Flite, CMU)", "Rick",  "RMS.VOX" },
    { "Apex99 Sally", "Female", "Adult", "409", "Apex99 (Flite, CMU)", "Sally", "SLT.VOX" },
    { "Apex99 Alan",  "Male",   "Adult", "809", "Apex99 (Flite, CMU)", "Alan",  "AWB.VOX" },
    /* the Microsoft voices, when msttsl.exe has been installed (File: the mode SAMHOST.EXE picks) */
    { "Microsoft Sam",  "Male",   "Adult", "409", "Microsoft (msttsl.exe)", "MSSam",  "*Sam" },
    { "Microsoft Mike", "Male",   "Adult", "409", "Microsoft (msttsl.exe)", "MSMike", "*Mike" },
    { "Microsoft Mary", "Female", "Adult", "409", "Microsoft (msttsl.exe)", "MSMary", "*Mary" },
};
#define MSTTS_DIR L"C:\\ApexOS\\SPEECH\\MSTTS"
static BOOLEAN IsMs(int Def) { return Defs[Def].File && Defs[Def].File[0] == '*'; }
static int Present[ARRAYSIZE(Defs)];        /* the def of each listed voice */
static ULONG PresentCount;
static BOOLEAN Listed;
static ULONG ListedTick;
static ULONG DefaultVoice;
static LONG DefaultRate;                    /* SAPI's -10..10 */

static VOID LoadSettings(VOID)
{
    PCHAR d;
    ULONG size;
    if (!NT_SUCCESS(IoReadWholeFile(L"C:\\ApexOS\\SPEECH.INI", (PVOID *)&d, &size))) return;
    CHAR line[96];
    for (ULONG i = 0; i < size;) {
        ULONG n = 0;
        while (i < size && d[i] != '\r' && d[i] != '\n') { if (n + 1 < sizeof(line)) line[n++] = d[i]; i++; }
        while (i < size && (d[i] == '\r' || d[i] == '\n')) i++;
        line[n] = 0;
        if (!_strnicmp(line, "Voice=", 6)) { for (ULONG v = 0; v < PresentCount; v++) if (!_stricmp(Defs[Present[v]].Name, line + 6)) DefaultVoice = v; }
        else if (!_strnicmp(line, "Rate=", 5)) { LONG r = 0, sg = 1; PCSTR q = line + 5; if (*q == '-') { sg = -1; q++; } while (*q >= '0' && *q <= '9') r = r * 10 + (*q++ - '0'); r *= sg; DefaultRate = CLAMP(r, -10, 10); }
    }
    ExFreePool(d);
}

static VOID ListVoices(VOID)
{
    /* looked at again now and then: the Microsoft voices come when msttsl.exe is installed */
    ULONG now = (ULONG)KeQueryTickCount();
    if (Listed && now - ListedTick < 5000) return;
    ListedTick = now;
    if (Listed) {
        HANDLE h;
        BOOLEAN ms = NT_SUCCESS(ZwOpenFile(&h, MSTTS_DIR L"\\msttssyn.dll", 0));
        if (ms) ZwClose(h);
        if (!ms || IsMs(Present[PresentCount - 1])) return;   /* nothing new (they never go away while running) */
        for (ULONG i = 0; i < ARRAYSIZE(Defs); i++) if (IsMs((int)i) && PresentCount < ARRAYSIZE(Present)) Present[PresentCount++] = (int)i;
        return;
    }
    Listed = TRUE;
    for (ULONG i = 0; i < ARRAYSIZE(Defs); i++) {
        if (IsMs((int)i)) {
            HANDLE h;
            if (!NT_SUCCESS(ZwOpenFile(&h, MSTTS_DIR L"\\msttssyn.dll", 0))) continue;
            ZwClose(h);
        } else if (Defs[i].File) {
            WCHAR p[96];
            HANDLE h;
            CHAR a[96];
            _snprintf(a, sizeof(a), "\\SystemRoot\\SPEECH\\%s", Defs[i].File);
            ULONG k = 0;
            for (; a[k] && k < 95; k++) p[k] = (UCHAR)a[k];
            p[k] = 0;
            if (!NT_SUCCESS(ZwOpenFile(&h, p, 0))) continue;
            ZwClose(h);
        }
        Present[PresentCount++] = (int)i;
    }
    LoadSettings();
}

ULONG SpkVoiceCount(VOID) { ListVoices(); return PresentCount; }
BOOLEAN SpkVoiceInfo(ULONG Voice, PSPK_VOICE_INFO Out)
{
    ListVoices();
    if (Voice >= PresentCount || !Out) return FALSE;
    const VOICE_DEF *d = &Defs[Present[Voice]];
    memset(Out, 0, sizeof(*Out));
    strncpy(Out->Name, d->Name, sizeof(Out->Name) - 1);
    strncpy(Out->Gender, d->Gender, sizeof(Out->Gender) - 1);
    strncpy(Out->Age, d->Age, sizeof(Out->Age) - 1);
    strncpy(Out->Language, d->Language, sizeof(Out->Language) - 1);
    strncpy(Out->Vendor, d->Vendor, sizeof(Out->Vendor) - 1);
    strncpy(Out->Id, d->Id, sizeof(Out->Id) - 1);
    return TRUE;
}
ULONG SpkDefaultVoice(VOID) { ListVoices(); return DefaultVoice; }
LONG SpkDefaultRate(VOID) { ListVoices(); return DefaultRate; }

VOID SpkSetDefaults(ULONG Voice, LONG Rate)
{
    ListVoices();
    if (Voice < PresentCount) DefaultVoice = Voice;
    DefaultRate = CLAMP(Rate, -10, 10);
    CHAR t[160];
    int n = _snprintf(t, sizeof(t), "[Speech]\r\nVoice=%s\r\nRate=%d\r\n", Defs[Present[DefaultVoice]].Name, DefaultRate);
    IoWriteWholeFile(L"C:\\ApexOS\\SPEECH.INI", t, (ULONG)n);
}

/* SAPI's rate (-10..10, each 10 three times faster or slower) as a percent of normal speed */
static int SpeedOf(LONG Rate)
{
    static const USHORT pct[21] = { 33, 37, 41, 46, 52, 58, 64, 72, 80, 90, 100, 112, 125, 139, 155, 173, 193, 216, 241, 269, 300 };
    return pct[CLAMP(Rate, -10, 10) + 10];
}

/* ------------------------------------------------------------ synthesis (one at a time) */
static FAST_MUTEX SynthLock;
static BOOLEAN SynthReady, VoiceOk;

NTSTATUS W32StartProcess(PCWSTR Path, PCWSTR CommandLine, PCWSTR Directory, BOOLEAN Elevated, PULONG Pid, BOOLEAN ShowErrors);
static volatile BOOLEAN StopCurrent;

/* a Microsoft voice: the text to SAMHOST.EXE in a file, the sound back in another (SynthLock held) */
static short *MsSpeak(int Def, int Speed, int Pitch, PCSTR Text, int *N, int *Rate)
{
    static ULONG serial;
    WCHAR in[96], out[96], cmd[300];
    CHAR a[300];
    ULONG k = ++serial % 1000;
    _snprintf(a, sizeof(a), "C:\\ApexOS\\SPEECH\\MSTTS\\SAY%u.TXT", k);
    for (ULONG i = 0; (in[i] = (UCHAR)a[i]) != 0; i++) { }
    _snprintf(a, sizeof(a), "C:\\ApexOS\\SPEECH\\MSTTS\\SAY%u.PCM", k);
    for (ULONG i = 0; (out[i] = (UCHAR)a[i]) != 0; i++) { }
    ZwDeleteFile(out);
    if (!NT_SUCCESS(IoWriteWholeFile(in, (PVOID)Text, (ULONG)strlen(Text)))) return NULL;
    _snprintf(a, sizeof(a), "\"C:\\ApexOS\\SYSTEM32\\SAMHOST.EXE\" /speak %s %d %d C:\\ApexOS\\SPEECH\\MSTTS\\SAY%u.TXT C:\\ApexOS\\SPEECH\\MSTTS\\SAY%u.PCM",
              Defs[Def].File + 1, Speed, Pitch, k, k);
    for (ULONG i = 0; (cmd[i] = (UCHAR)a[i]) != 0; i++) { }
    ULONG pid = 0;
    NTSTATUS st = W32StartProcess(L"C:\\ApexOS\\SYSTEM32\\SAMHOST.EXE", cmd, MSTTS_DIR, FALSE, &pid, FALSE);
    if (!NT_SUCCESS(st)) { DbgPrint("Speech: SAMHOST.EXE didn't start (%08x)\n", st); ZwDeleteFile(in); return NULL; }
    /* the sound appears all at once (renamed into place); a long text can take a while */
    PUCHAR d = NULL;
    ULONG size = 0, waited = 0, limit = 20000 + (ULONG)strlen(Text) * 100;
    for (; waited < limit && !StopCurrent; waited += 25) {
        HANDLE h;
        if (NT_SUCCESS(ZwOpenFile(&h, out, 0))) {
            ZwClose(h);
            if (NT_SUCCESS(IoReadWholeFile(out, (PVOID *)&d, &size))) break;
        }
        KeSleepMs(25);
    }
    ZwDeleteFile(in);
    ZwDeleteFile(out);
    if (!d) { if (!StopCurrent) DbgPrint("Speech: %s didn't answer\n", Defs[Def].Name); return NULL; }
    short *s = NULL;
    if (size >= 6) {
        int i;
        for (i = 0; i < 8 && MsBufs[i]; i++) { }
        if (i < 8 && (s = ExAllocatePoolZero(NonPagedPool, size - 4, 'tsSM')) != NULL) {
            memcpy(s, d + 4, size - 4);
            MsBufs[i] = s;
            *N = (int)((size - 4) / 2);
            *Rate = (int)*(PULONG)d;
        }
    }
    ExFreePool(d);
    return s;
}

static short *Synth(ULONG Voice, int Speed, int Pitch, PCSTR Text, int *N, int *Rate)
{
    ListVoices();
    if (Voice >= PresentCount) Voice = DefaultVoice;
    if (!SynthReady) { ExInitializeFastMutex(&SynthLock); SynthReady = TRUE; }
    ExAcquireFastMutex(&SynthLock);
    VoiceOk = NfStart() != 0;
    int def = Present[Voice];
    if (IsMs(def)) {
        short *s = MsSpeak(def, Speed, Pitch, Text, N, Rate);
        if (s) { ExReleaseFastMutex(&SynthLock); return s; }
        def = 0;                                    /* Kal speaks instead */
    }
    if (def && Defs[def].File) {
        CHAR p[96];
        _snprintf(p, sizeof(p), "\\SystemRoot\\SPEECH\\%s", Defs[def].File);
        if (!NfLoad(def, p)) { DbgPrint("Speech: %s didn't load; Kal speaks instead\n", p); def = 0; }
    }
    short *s = VoiceOk ? NfSpeak(def, Speed, Pitch, Text, N, Rate) : NULL;
    ExReleaseFastMutex(&SynthLock);
    return s;
}

/* into a buffer of the caller's (SAPI's SpFileStream, SAPI 4's file destination): the number of samples */
ULONG SpkRender(ULONG Voice, LONG Rate, PCSTR Text, PSHORT Out, ULONG Max, PULONG SampleRate)
{
    int n = 0, sr = 0;
    short *s = Synth(Voice, SpeedOf(Rate), 100, Text, &n, &sr);
    if (!s) { if (SampleRate) *SampleRate = 16000; return 0; }
    ULONG k = MIN((ULONG)n, Max);
    if (Out) memcpy(Out, s, k * 2);
    if (SampleRate) *SampleRate = (ULONG)sr;
    NfFree(s);
    return Out ? k : (ULONG)n;
}

/* ------------------------------------------------------------ the queue and the speaking thread */
#define JOBS 64
typedef struct { ULONG Id, Owner, Voice, Volume; LONG Rate; int Pitch; PCHAR Text; volatile ULONG State; } JOB;
static JOB Jobs[JOBS];
static ULONG NextId = 1, NextOwner = 16;
static KEVENT Wake;
static FAST_MUTEX QLock;
static BOOLEAN Started;
static volatile ULONG CurrentJob;           /* being spoken */

static BOOLEAN Start(VOID)
{
    if (Started) return TRUE;
    ExInitializeFastMutex(&QLock);
    KeInitializeEvent(&Wake, SynchronizationEvent, FALSE);
    extern VOID SpeakThread(PVOID);
    if (!NT_SUCCESS(PsCreateSystemThread(NULL, SpeakThread, NULL, 10, "Speech"))) return FALSE;
    Started = TRUE;
    return TRUE;
}

ULONG SpkNewOwner(VOID) { return __atomic_add_fetch(&NextOwner, 1, __ATOMIC_RELAXED); }

/* queue Text (copied); the job's number, 0 if it couldn't be queued */
ULONG SpkSpeakEx(ULONG Owner, ULONG Voice, LONG Rate, ULONG Volume, int Pitch, PCSTR Text)
{
    if (!Text || !*Text || !Start()) return 0;
    SIZE_T n = strlen(Text);
    PCHAR copy = ExAllocatePoolWithTag(NonPagedPool, n + 1, 'kpsS');
    if (!copy) return 0;
    memcpy(copy, Text, n + 1);
    ExAcquireFastMutex(&QLock);
    ULONG id = 0;
    for (int i = 0; i < JOBS; i++)
        if (!Jobs[i].Id) {
            id = NextId++;
            if (!NextId) NextId = 1;
            Jobs[i] = (JOB){ id, Owner, Voice, MIN(Volume, 100u), CLAMP(Rate, -10, 10), Pitch ? Pitch : 100, copy, SPK_QUEUED };
            break;
        }
    ExReleaseFastMutex(&QLock);
    if (!id) { ExFreePool(copy); return 0; }
    KeSetEvent(&Wake, 0, FALSE);
    return id;
}
ULONG SpkSpeak(ULONG Owner, ULONG Voice, LONG Rate, ULONG Volume, PCSTR Text) { return SpkSpeakEx(Owner, Voice, Rate, Volume, 100, Text); }

/* SPK_QUEUED, SPK_SPEAKING, or SPK_DONE (also for a job that's gone) */
ULONG SpkState(ULONG Job)
{
    for (int i = 0; i < JOBS; i++) if (Jobs[i].Id == Job) return Jobs[i].State;
    return SPK_DONE;
}

/* everything Owner has waiting, and what it's saying now, goes */
VOID SpkPurge(ULONG Owner)
{
    if (!Started) return;
    ExAcquireFastMutex(&QLock);
    for (int i = 0; i < JOBS; i++)
        if (Jobs[i].Id && Jobs[i].Owner == Owner) {
            if (Jobs[i].State == SPK_SPEAKING) StopCurrent = TRUE;
            else if (Jobs[i].State == SPK_QUEUED) { ExFreePool(Jobs[i].Text); Jobs[i].Text = NULL; Jobs[i].State = SPK_DONE; }
        }
    ExReleaseFastMutex(&QLock);
}

static volatile BOOLEAN Paused[256];
VOID SpkPause(ULONG Owner, BOOLEAN Pause) { Paused[Owner & 255] = Pause; }

/* the oldest waiting job (done ones are forgotten after a while: their state stays readable) */
static JOB *NextJob(VOID)
{
    JOB *best = NULL;
    for (int i = 0; i < JOBS; i++)
        if (Jobs[i].Id && Jobs[i].State == SPK_QUEUED && !Paused[Jobs[i].Owner & 255] && (!best || Jobs[i].Id - best->Id > 0x80000000u))
            best = &Jobs[i];
    return best;
}

static VOID Forget(VOID)
{
    /* keep the newest 32 finished ones, so a program asking about its job still gets an answer */
    ULONG done = 0;
    for (int i = 0; i < JOBS; i++) if (Jobs[i].Id && Jobs[i].State == SPK_DONE) done++;
    while (done > 32) {
        JOB *old = NULL;
        for (int i = 0; i < JOBS; i++) if (Jobs[i].Id && Jobs[i].State == SPK_DONE && (!old || old->Id - Jobs[i].Id < 0x80000000u)) old = &Jobs[i];
        if (!old) break;
        old->Id = 0;
        done--;
    }
}

VOID SpeakThread(PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    DbgPrint("Speech: %u voice%s\n", SpkVoiceCount(), SpkVoiceCount() == 1 ? "" : "s");
    for (;;) {
        ExAcquireFastMutex(&QLock);
        JOB *j = NextJob();
        PCHAR text = NULL;
        ULONG id = 0, voice = 0, vol = 100;
        LONG rate = 0;
        int pitch = 100;
        if (j) { j->State = SPK_SPEAKING; text = j->Text; j->Text = NULL; id = j->Id; voice = j->Voice; vol = j->Volume; rate = j->Rate; pitch = j->Pitch; StopCurrent = FALSE; CurrentJob = id; }
        Forget();
        ExReleaseFastMutex(&QLock);
        if (!j) { KeWaitForSingleObject(&Wake, Executive, KernelMode, FALSE, NULL); continue; }

        int n = 0, sr = 0;
        short *s = StopCurrent ? NULL : Synth(voice, SpeedOf(rate), pitch, text, &n, &sr);
        ExFreePool(text);
        if (s && !StopCurrent && AudStreamOutputRate()) {
            LONG st = AudStreamOpen((ULONG)sr, 1);
            if (st >= 0) {
                AudStreamSetVolume(st, vol * 256 / 100);
                for (int off = 0; off < n && !StopCurrent;) {
                    int part = MIN(n - off, sr / 10);
                    AudStreamWrite(st, s + off, (ULONG)part, 1, FALSE);
                    off += part;
                }
                while (!StopCurrent && AudStreamQueued(st)) KeSleepMs(20);
                AudStreamClose(st);
            }
        }
        if (s) NfFree(s);
        ExAcquireFastMutex(&QLock);
        for (int i = 0; i < JOBS; i++) if (Jobs[i].Id == id) Jobs[i].State = SPK_DONE;
        CurrentJob = 0;
        ExReleaseFastMutex(&QLock);
    }
}

/* ------------------------------------------------------------ Narrator */
#define NARRATOR_OWNER 1
BOOLEAN ShNarratorOn;
ULONG ShNarratorRate = 100;              /* percent: 50 slow .. 200 fast */
static CHAR Typed[64];                    /* the word being typed */
static ULONG TypedLen;


/* say this, instead of anything Narrator still had to say */
VOID ShSpeak(PCSTR Text)
{
    if (!ShNarratorOn || !Text || !*Text) return;
    SpkPurge(NARRATOR_OWNER);
    /* Narrator's speed is a percent; the queue takes SAPI's rate: the nearest one */
    LONG rate = 0;
    for (LONG r = -10; r <= 10; r++) { int a = SpeedOf(r) - (int)ShNarratorRate, b = SpeedOf(rate) - (int)ShNarratorRate; if ((a < 0 ? -a : a) < (b < 0 ? -b : b)) rate = r; }
    SpkSpeak(NARRATOR_OWNER, SpkDefaultVoice(), rate, 100, Text);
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

VOID ShSpeakStop(VOID) { SpkPurge(NARRATOR_OWNER); }

VOID ShSetNarrator(BOOLEAN On)
{
    if (On == ShNarratorOn) return;
    if (!On) { ShSpeakStop(); ShNarratorOn = FALSE; ShShowOsd("Narrator off"); ShSaveSettings(); return; }
    ShNarratorOn = TRUE;
    ShShowOsd("Narrator on");
    ShSpeak("Narrator is on. Press Windows, Control and Enter to turn it off.");
    ShSaveSettings();
}

/* the keyboard: letters as they're typed, and the word when it ends */
VOID ShNarratorKey(PKEY_EVENT k)
{
    if (!ShNarratorOn) return;
    if (k->Code == 0x1D && !k->Alt) { ShSpeakStop(); return; }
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
