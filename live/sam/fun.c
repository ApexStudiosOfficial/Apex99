/*
 * fun.c - what Sam does without Claude, or around him: easter eggs (eggs.txt), reminders and
 * timers, the memory notebook (memory.txt), hangman, trivia night, story time, singing, the diary,
 * the startup hello, achievements, the screensaver and the sounds (made here, not from files).
 * Everything Sam keeps is in Documents\Apex Live\Sam Assistant.
 */
#include "sam.h"

/* ================================================================ little helpers */
static BOOLEAN Folder(PCWSTR Sub, PWCHAR Out, ULONG Chars)
{
    WCHAR base[260];
    if (!LvDataFolder(L"Sam Assistant", base, ARRAYSIZE(base))) return FALSE;
    if (!Sub) { wcsncpy(Out, base, Chars - 1); Out[Chars - 1] = 0; return TRUE; }
    ShJoinPath(Out, Chars, base, Sub);
    return OfcMakeFolder(Out);
}

static VOID PathIn(PCWSTR Name, PWCHAR Out, ULONG Chars)
{
    WCHAR d[260];
    Out[0] = 0;
    if (Folder(NULL, d, ARRAYSIZE(d))) ShJoinPath(Out, Chars, d, Name);
}

/* lower case, letters and digits only, so spacing and punctuation don't matter */
static VOID Normalize(PCSTR In, PCHAR Out, ULONG Size)
{
    ULONG n = 0;
    for (; *In && n + 1 < Size; In++) {
        CHAR c = *In;
        if (c >= 'A' && c <= 'Z') c += 32;
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) Out[n++] = c;
    }
    Out[n] = 0;
}

static PCHAR ReadText(PCWSTR Path, PULONG Len)
{
    PCHAR d;
    ULONG n;
    if (!NT_SUCCESS(IoReadWholeFile(Path, (PVOID *)&d, &n))) return NULL;
    PCHAR t = OfcStrDupN(d, n);
    ExFreePool(d);
    if (Len) *Len = n;
    return t;
}

static VOID AppendText(PCWSTR Path, PCSTR Text)
{
    ULONG n = 0;
    PCHAR old = ReadText(Path, &n);
    OFC_BUF b = { 0 };
    if (old) { OfcPuts(&b, old); ExFreePool(old); }
    OfcPuts(&b, Text);
    LvWriteFile(Path, &b);
    OfcBufFree(&b);
}

static VOID Today(PCHAR Out, ULONG Size)
{
    TIME_FIELDS t;
    if (HalQueryRealTimeClock(&t)) _snprintf(Out, Size, "%04u-%02u-%02u", t.Year, t.Month, t.Day);
    else strcpy(Out, "today");
}

/* the line, said and remembered (an exchange handled here) */
static VOID Answer(PCSTR You, PCSTR Line)
{
    if (You) Say(WHO_YOU, You);
    Say(WHO_SAM, Line);
    if (You) ChatRemember(You, Line);
    Speak(Line);
}

/* ================================================================ sounds */
#define SR 22050
static PUCHAR Sounds[6];
static ULONG SoundSize[6];

static PUCHAR Wave(ULONG Frames, PULONG Size)
{
    ULONG bytes = Frames * 2;
    PUCHAR w = OfcAlloc(44 + bytes);
    if (!w) return NULL;
    memcpy(w, "RIFF", 4); *(PULONG)(w + 4) = 36 + bytes; memcpy(w + 8, "WAVEfmt ", 8);
    *(PULONG)(w + 16) = 16; *(PUSHORT)(w + 20) = 1; *(PUSHORT)(w + 22) = 1; *(PULONG)(w + 24) = SR;
    *(PULONG)(w + 28) = SR * 2; *(PUSHORT)(w + 32) = 2; *(PUSHORT)(w + 34) = 16;
    memcpy(w + 36, "data", 4); *(PULONG)(w + 40) = bytes;
    *Size = 44 + bytes;
    return w;
}

/* a little tune: (frequency in Hz, length in ms) pairs, soft square-ish tones with a fade */
static VOID Tune(int Which, const USHORT *Notes, ULONG Count)
{
    ULONG frames = 0;
    for (ULONG i = 0; i < Count; i++) frames += Notes[i * 2 + 1] * SR / 1000;
    PUCHAR w = Wave(frames, &SoundSize[Which]);
    if (!w) return;
    PSHORT o = (PSHORT)(w + 44);
    ULONG at = 0;
    for (ULONG i = 0; i < Count; i++) {
        ULONG len = Notes[i * 2 + 1] * SR / 1000, f = Notes[i * 2];
        for (ULONG k = 0; k < len; k++, at++) {
            if (!f) { o[at] = 0; continue; }
            LONG ph = (LONG)((ULONGLONG)k * f * 1024 / SR) & 1023;
            LONG v = (GdiSin(ph) + GdiSin(ph * 2 & 1023) / 4 + GdiSin(ph * 3 & 1023) / 8) * 2;   /* about +-11000 */
            LONG env = k < 200 ? (LONG)k * 256 / 200 : (LONG)((len - k) * 256 / MAX(len, 1u)) + 40;
            o[at] = (SHORT)CLAMP(v * MIN(env, 256) / 256, -32000, 32000);
        }
    }
    Sounds[Which] = w;
}

static VOID MakeSounds(VOID)
{
    static const USHORT start[] = { 523, 110, 659, 110, 784, 110, 1047, 260 };
    static const USHORT bye[] = { 784, 120, 659, 120, 523, 260 };
    static const USHORT ach[] = { 784, 90, 988, 90, 1175, 90, 1568, 280 };
    static const USHORT rem[] = { 1319, 140, 0, 60, 1319, 140, 0, 60, 1319, 220 };
    static const USHORT err[] = { 330, 160, 262, 260 };
    Tune(SND_START, start, 4);
    Tune(SND_BYE, bye, 3);
    Tune(SND_ACHIEVE, ach, 4);
    Tune(SND_REMIND, rem, 5);
    Tune(SND_ERROR, err, 2);
    /* the boom: noise falling away, with a low rumble */
    ULONG frames = SR * 2;
    PUCHAR w = Wave(frames, &SoundSize[SND_BOOM]);
    if (!w) return;
    PSHORT o = (PSHORT)(w + 44);
    ULONG seed = 12345;
    LONG lp = 0;
    for (ULONG k = 0; k < frames; k++) {
        seed = seed * 1103515245 + 12345;
        LONG n = (LONG)((seed >> 16) & 0x7FFF) - 0x4000;
        lp += (n - lp) / 6;                                         /* darker */
        LONG env = (LONG)(frames - k) * 256 / (LONG)frames;
        env = env * env / 256;
        LONG rumble = GdiSin((LONG)((ULONGLONG)k * 45 * 1024 / SR) & 1023) * 2;
        o[k] = (SHORT)CLAMP((lp * 2 + rumble) * env / 256, -32000, 32000);
    }
    Sounds[SND_BOOM] = w;
}

VOID SamSound(int Which)
{
    if (!Set.Sounds && Which != SND_REMIND && Which != SND_BOOM) return;
    if (Which >= 0 && Which < 6 && Sounds[Which]) ApxwPlaySound(Sounds[Which], SoundSize[Which], 220);
}

/* ================================================================ achievements */
const SAM_ACHIEVEMENT Achievements[] = {
    { "first_words", "Hello, World", "Send your first message." },
    { "night_owl", "Night Owl", "Chat with Sam between 2 and 5 in the morning." },
    { "show_and_tell", "Show and Tell", "Show Sam a picture." },
    { "chatterbox", "Chatterbox", "Keep one conversation going for 50 messages." },
    { "egg_hunter", "Egg Hunter", "Find 5 easter eggs." },
    { "egg_master", "Egg Master", "Find every easter egg." },
    { "fashionista", "Fashionista", "Try 10 different skins." },
    { "wardrobe", "Full Wardrobe", "Try every skin." },
    { "duet", "Two's Company", "Have Sam talk in duet mode." },
    { "dont_forget", "Don't Forget", "Set a reminder or a timer." },
    { "dressed_up", "Dressed Up", "See Sam in a holiday costume." },
    { "game_night", "Game Night", "Start a game." },
    { "hangman", "Off the Hook", "Win a game of hangman." },
    { "still_there", "Are You Still There?", "Leave Sam alone long enough for the screensaver." },
    { "corner", "It Hit the Corner!", "Watch the screensaver hit a corner exactly." },
    { "dear_diary", "Dear Diary", "Hear one of Sam's diary entries." },
    { "trivia_ace", "Know-It-All", "Get every question right in Trivia Night." },
    { "storyteller", "Once Upon a Time", "Finish a story with Sam." },
    { "karaoke", "Karaoke Night", "Make Sam sing." },
    { "birthday", "Many Happy Returns", "Hear Sam sing on your birthday." },
    { "surprise", "Surprise!", "Ask Sam to surprise you with an easter egg." },
    { "read_aloud", "Story Hour", "Have Sam read something aloud." },
    { "custom_voice", "Voice Actor", "Have Sam speak in a Microsoft voice." },
    { "dark_side", "Lights Out", "Switch on dark mode." },
    { "completionist", "Completionist", "Unlock every other achievement." },
};
const ULONG AchievementCount = ARRAYSIZE(Achievements);
ULONG ToastUntil;
int ToastWhich = -1;

VOID Unlock(PCSTR Id)
{
    for (ULONG i = 0; i < AchievementCount; i++) {
        if (strcmp(Achievements[i].Id, Id)) continue;
        if (Set.Achievements & (1u << i)) return;
        Set.Achievements |= 1u << i;
        SettingsSave();
        ToastWhich = (int)i;
        ToastUntil = (ULONG)KeQueryTickCount() + 4500;
        SamSound(SND_ACHIEVE);
        CHAR m[120];
        _snprintf(m, sizeof(m), "Achievement unlocked: %s", Achievements[i].Title);
        Status(m);
        ULONG all = (1u << (AchievementCount - 1)) - 1;     /* every one but the last (completionist) */
        if ((Set.Achievements & all) == all) Unlock("completionist");
        return;
    }
}

/* ================================================================ easter eggs */
typedef struct {
    CHAR Trigger[8][64];                    /* as written */
    CHAR Key[8][64];                        /* normalized */
    ULONG Triggers;
    BOOLEAN Whole;
    PCHAR Say;
    LONG Rate, Pitch;
    BOOLEAN HasRate, HasPitch;
    CHAR Effect[16], Face[16], BoxTitle[64], BoxText[128];
    PCHAR Note;
    BOOLEAN HasFace;
} EGG;
#define MAX_EGGS 64
static EGG Eggs[MAX_EGGS];
static ULONG EggCount;
static CHAR FoundKeys[MAX_EGGS][64];
static ULONG FoundCount;

static const CHAR DefaultEggs[] =
"# ============================================================\r\n"
"#  Sam Assistant easter eggs\r\n"
"# ============================================================\r\n"
"#  Edit this file in Notepad (Settings > Easter eggs opens it).\r\n"
"#  Changes take effect on your next message; no restart needed.\r\n"
"#\r\n"
"#  Each egg starts with its trigger phrase in [square brackets], followed\r\n"
"#  by settings, one per line:\r\n"
"#\r\n"
"#    say      = what Sam says (required)\r\n"
"#    also     = another phrase that triggers the same egg (repeat as needed)\r\n"
"#    match    = anywhere   the phrase can appear anywhere in your message (default)\r\n"
"#               whole      the phrase must be your entire message\r\n"
"#    rate     = -10 to 10  speed for this line only (0 = normal)\r\n"
"#    pitch    = -2 to 2    pitch for this line only (0 = normal)\r\n"
"#    effect   = roflcopter | shake | errorbox | explosion\r\n"
"#    face     = crazy | angry | confused | pilot | wink | trippy | happy | nostalgic\r\n"
"#               | halloween | thanksgiving | christmas | newyears | america | none\r\n"
"#    boxtitle / boxtext = the title and message for the errorbox effect\r\n"
"#    note     = background for Sam, so he can talk about the egg if asked\r\n"
"#\r\n"
"#  Capitals, spaces and punctuation in trigger phrases are ignored.\r\n"
"#  Lines starting with # are comments. Delete this file to get the\r\n"
"#  standard eggs back.\r\n"
"# ============================================================\r\n"
"\r\n"
"[ROFLCopter inbound]\r\nalso = ROFLCopter\r\nalso = copter inbound\r\nsay = My ROFLCopter goes soi soi soi soi soi soi.\r\neffect = roflcopter\r\n\r\n"
"[Double rainbow]\r\nsay = Woah, man. Double rainbow. Double rainbow all the way across the screen. Grooooooooooooooooooovay.\r\nrate = -6\r\n\r\n"
"[Self destruct]\r\nsay = Self destruct sequence initiated. Five. Four. Three. Two. One. Just kidding.\r\neffect = shake\r\n\r\n"
"[WTF Train]\r\nsay = My WTF Train goes WTF WTF WTF WTF chugga chugga WTF WTF WTF WTF chugga chugga WTF WTF WTF WTF chugga chugga WTF WTF WTF WTF WTF.\r\n\r\n"
"# Fill in the blanks (____) in the next line yourself.\r\n"
"[DARO Capsule]\r\nsay = Holy ____ ______ Capsules nujifcsdhjfhuiosddhfioidsfjijijwecjisdfhjisiouhdhoipdsiofidsIjifdshfgdspioigfijgijefrijipoejopvifihjhiavodsjioiwerufuwiutquriteqophifvcnvngfdsagpoeapoiigojifdguioahdfoshjpoadf soi soi soi soi soi soi dgasgifdihoipgdsfaog soi iaouoihdfsghuaohgoiuhoiaseoiugre soi fidsahugaioehuasoiufuiiafhufiodshgfreaoighuiroeauhgodiusluhfdsIfdsfhioawifgdwhvfoidfvgd 3 2 1 boom!\r\nrate = 10\r\npitch = 2\r\neffect = explosion\r\n\r\n"
"[First TB101 Error]\r\nsay = Your computer hates Internet Explorer. It will now be promptly deleted. Go ahead, it's a piece of dump anyway. Firefox for the win.\r\n"
"note = That one is a reference to the YouTube videos by Thunderbirds101, where Microsoft Sam reads funny Windows error messages, so acknowledge those videos if the user asks about it.\r\n\r\n"
"[Task failed successfully]\r\nsay = Error. Success. Wait, what?\r\neffect = errorbox\r\nboxtitle = Error\r\nboxtext = Success.\r\n\r\n"
"[Fail]\r\nmatch = whole\r\nsay = Ah yes, looks like Windows failed to fail while a shipment of fail delivered fail bombs for the fail train. Fail fail fail fail fail.\r\n\r\n"
"[Windows XP]\r\nmatch = whole\r\nsay = Fat but sex-e.\r\n\r\n"
"# Fill in the blank (____) in the next line yourself.\r\n"
"[Windows Vista]\r\nmatch = whole\r\nsay = Ah yes, Windows Vista... That piece of ____.\r\n\r\n"
"[Modern Warfare 2]\r\nmatch = whole\r\nsay = 4 20 No Scope Get Rekt Noobs!\r\n\r\n"
"[Canada]\r\nmatch = whole\r\nsay = Ah yes, the home of the king of T T S, eh?\r\n\r\n"
"[Buffalo]\r\nmatch = whole\r\nsay = Go Bills!\r\n";

static const struct { PCSTR Key, Face; } StandardFaces[] = {
    { "roflcopterinbound", "pilot" }, { "darocapsule", "crazy" }, { "windowsvista", "angry" },
    { "wtftrain", "confused" }, { "windowsxp", "wink" }, { "doublerainbow", "trippy" },
};

PCSTR EggsPath(VOID)
{
    static CHAR p[300];
    WCHAR w[260];
    PathIn(L"eggs.txt", w, ARRAYSIZE(w));
    ShUtf16ToUtf8(p, sizeof(p), w, (ULONG)wcslen(w));
    return p;
}

static VOID FreeEggs(VOID)
{
    for (ULONG i = 0; i < EggCount; i++) { if (Eggs[i].Say) ExFreePool(Eggs[i].Say); if (Eggs[i].Note) ExFreePool(Eggs[i].Note); }
    memset(Eggs, 0, sizeof(Eggs));
    EggCount = 0;
}

static VOID AddTrigger(EGG *e, PCSTR t)
{
    if (e->Triggers >= 8) return;
    CHAR k[64];
    Normalize(t, k, sizeof(k));
    if (!k[0]) return;
    while (*t == ' ') t++;
    strncpy(e->Trigger[e->Triggers], t, 63);
    strcpy(e->Key[e->Triggers], k);
    e->Triggers++;
}

static ULONG EggsStamp;                     /* the file's size, to notice edits in Notepad */

VOID EggsLoad(VOID)
{
    WCHAR p[260];
    PathIn(L"eggs.txt", p, ARRAYSIZE(p));
    ULONG n = 0;
    PCHAR t = ReadText(p, &n);
    if (!t) {
        IoWriteWholeFile(p, (PVOID)DefaultEggs, sizeof(DefaultEggs) - 1);
        t = OfcStrDup(DefaultEggs);
        n = sizeof(DefaultEggs) - 1;
    }
    EggsStamp = n;
    FreeEggs();
    EGG *e = NULL;
    for (PCHAR line = t; line && *line; ) {
        PCHAR next = strchr(line, '\n');
        if (next) *next++ = 0;
        while (*line == ' ' || *line == '\t') line++;
        ULONG len = (ULONG)strlen(line);
        while (len && (line[len - 1] == '\r' || line[len - 1] == ' ' || line[len - 1] == '\t')) line[--len] = 0;
        if (!len || line[0] == '#') { line = next; continue; }
        if (line[0] == '[' && line[len - 1] == ']') {
            if (EggCount < MAX_EGGS) { e = &Eggs[EggCount++]; strcpy(e->BoxTitle, "Error"); strcpy(e->BoxText, "Success."); line[len - 1] = 0; AddTrigger(e, line + 1); }
            else e = NULL;
            line = next;
            continue;
        }
        PCHAR eq = strchr(line, '=');
        if (!e || !eq) { line = next; continue; }
        *eq = 0;
        PCHAR key = line, val = eq + 1;
        ULONG kl = (ULONG)strlen(key);
        while (kl && key[kl - 1] == ' ') key[--kl] = 0;
        while (*val == ' ') val++;
        if (!_stricmp(key, "say")) { if (e->Say) ExFreePool(e->Say); e->Say = OfcStrDup(val); }
        else if (!_stricmp(key, "also")) AddTrigger(e, val);
        else if (!_stricmp(key, "match")) e->Whole = !_strnicmp(val, "whole", 5) || !_strnicmp(val, "exact", 5);
        else if (!_stricmp(key, "rate")) { e->Rate = CLAMP(atoi(val), -10, 10); e->HasRate = TRUE; }
        else if (!_stricmp(key, "pitch")) { e->Pitch = CLAMP(atoi(val), -2, 2); e->HasPitch = TRUE; }
        else if (!_stricmp(key, "effect")) { strncpy(e->Effect, val, 15); _strlwr(e->Effect); }
        else if (!_stricmp(key, "face")) { strncpy(e->Face, val, 15); _strlwr(e->Face); e->HasFace = TRUE; }
        else if (!_stricmp(key, "boxtitle")) strncpy(e->BoxTitle, val, 63);
        else if (!_stricmp(key, "boxtext")) strncpy(e->BoxText, val, 127);
        else if (!_stricmp(key, "note")) { if (e->Note) ExFreePool(e->Note); e->Note = OfcStrDup(val); }
        line = next;
    }
    ExFreePool(t);
    /* nothing to say, or no usable trigger: ignored */
    ULONG k = 0;
    for (ULONG i = 0; i < EggCount; i++) {
        if (!Eggs[i].Say || !Eggs[i].Say[0] || !Eggs[i].Triggers) { if (Eggs[i].Say) ExFreePool(Eggs[i].Say); if (Eggs[i].Note) ExFreePool(Eggs[i].Note); continue; }
        if (!Eggs[i].HasFace)
            for (ULONG f = 0; f < ARRAYSIZE(StandardFaces); f++) if (!strcmp(Eggs[i].Key[0], StandardFaces[f].Key)) strcpy(Eggs[i].Face, StandardFaces[f].Face);
        if (k != i) Eggs[k] = Eggs[i];
        k++;
    }
    for (ULONG i = k; i < EggCount; i++) memset(&Eggs[i], 0, sizeof(EGG));
    EggCount = k;

    /* what Sam is told about them */
    OFC_BUF b = { 0 };
    if (EggCount) OfcPuts(&b, " This app has built-in easter eggs that it performs for you when the user says certain phrases, and they show up in the conversation "
                              "as lines you said. Treat them as things you really did, remember them, and play along if the user brings them up. They are:");
    for (ULONG i = 0; i < EggCount; i++) {
        EGG *g = &Eggs[i];
        CHAR line[110];
        strncpy(line, g->Say, 100);
        line[100] = 0;
        OfcPrintf(&b, " When the user says \"%s\", you say \"%s%s\"", g->Trigger[0], line, strlen(g->Say) > 100 ? " and so on" : "");
        if (g->HasRate && g->Rate <= -4) OfcPuts(&b, " very slowly");
        if (g->HasRate && g->Rate >= 6) OfcPuts(&b, " very fast");
        if (!strcmp(g->Effect, "roflcopter")) OfcPuts(&b, " while a spinning ASCII art ROFLCopter pops up");
        else if (!strcmp(g->Effect, "shake")) OfcPuts(&b, " while the window shakes");
        else if (!strcmp(g->Effect, "errorbox")) OfcPrintf(&b, " while an error box titled %s pops up saying %s", g->BoxTitle, g->BoxText);
        else if (!strcmp(g->Effect, "explosion")) OfcPuts(&b, " and then an explosion sound plays with an ASCII art explosion");
        OfcPuts(&b, ".");
        if (g->Note) OfcPrintf(&b, " %s", g->Note);
    }
    OfcPut(&b, "", 1);
    strncpy(EggNotes, b.Data ? b.Data : "", sizeof(EggNotes) - 1);
    EggNotes[sizeof(EggNotes) - 1] = 0;
    OfcBufFree(&b);
}

static VOID EggsReloadIfChanged(VOID)
{
    WCHAR p[260];
    PathIn(L"eggs.txt", p, ARRAYSIZE(p));
    ULONG n = 0;
    PCHAR t = ReadText(p, &n);
    if (t) ExFreePool(t);
    if (!t || n != EggsStamp) EggsLoad();
}

static VOID FoundLoad(VOID)
{
    WCHAR p[260];
    PathIn(L"found.txt", p, ARRAYSIZE(p));
    PCHAR t = ReadText(p, NULL);
    FoundCount = 0;
    for (PCHAR l = t; l && *l && FoundCount < MAX_EGGS; ) {
        PCHAR e = strchr(l, '\n');
        if (e) *e++ = 0;
        Normalize(l, FoundKeys[FoundCount], 64);
        if (FoundKeys[FoundCount][0]) FoundCount++;
        l = e;
    }
    if (t) ExFreePool(t);
}

static BOOLEAN Found(PCSTR Key) { for (ULONG i = 0; i < FoundCount; i++) if (!strcmp(FoundKeys[i], Key)) return TRUE; return FALSE; }

ULONG EggsFoundCount(VOID) { ULONG n = 0; for (ULONG i = 0; i < EggCount; i++) if (Found(Eggs[i].Key[0])) n++; return n; }
ULONG EggsTotal(VOID) { return EggCount; }

static EGG *EggMatch(PCSTR Text)
{
    CHAR k[2048];
    Normalize(Text, k, sizeof(k));
    if (!k[0]) return NULL;
    for (ULONG i = 0; i < EggCount; i++)
        for (ULONG t = 0; t < Eggs[i].Triggers; t++)
            if (Eggs[i].Whole ? !strcmp(k, Eggs[i].Key[t]) : strstr(k, Eggs[i].Key[t]) != NULL) return &Eggs[i];
    return NULL;
}

/* ---- effects */
static ULONG EffectKind, EffectStart, EffectLen, ShakeUntil, BoomAt;
enum { EF_NONE, EF_COPTER, EF_BOOM };
static PCSTR const CopterA[] = { "ROFL:ROFL:LOL:", "              ^", " L   /------------", "LOL===         []\\", " L    \\           \\", "       \\___________]", "          I     I", "       -------------/" };
static PCSTR const CopterB[] = { "              :LOL:ROFL:ROFL", "              ^", "     /------------", " O ===         []\\", "      \\           \\", "       \\___________]", "          I     I", "       -------------/" };
static PCSTR const BoomS[] = { "", "", "         -*-", "", "" };
static PCSTR const BoomM[] = { "", "       \\  |  /", "     --  BOOM  --", "       /  |  \\", "" };
static PCSTR const BoomL[] = { "    .  \\   |   /  .", "   *  \\   \\|/   /  *", "  --==   BOOM!   ==--", "   *  /   /|\\   \\  *", "    '  /   |   \\  '" };

VOID Effect(PCSTR Name, PCSTR BoxTitle, PCSTR BoxText)
{
    ULONG now = (ULONG)KeQueryTickCount();
    if (!strcmp(Name, "roflcopter")) { EffectKind = EF_COPTER; EffectStart = now; EffectLen = 120 * 65; }
    else if (!strcmp(Name, "shake")) ShakeUntil = now + 1200;
    else if (!strcmp(Name, "explosion")) BoomAt = 1;          /* when he has finished talking */
    else if (!strcmp(Name, "errorbox")) {
        static PCSTR const ok[] = { "OK" };
        ShMessageBox(&SamWin, BoxTitle, BoxText, MB_ICON_ERROR, ok, 1, 0, 0, NULL, NULL);
    }
}

LONG ShakeOffset(VOID)
{
    ULONG now = (ULONG)KeQueryTickCount();
    if ((LONG)(ShakeUntil - now) <= 0) return 0;
    return (now / 40) % 2 ? 7 : -7;
}

VOID EffectsPaint(PSURFACE s, RECT c)
{
    if (EffectKind == EF_NONE) return;
    ULONG now = (ULONG)KeQueryTickCount(), el = now - EffectStart;
    if (el > EffectLen) { EffectKind = EF_NONE; return; }
    PCSTR const *lines;
    ULONG n;
    if (EffectKind == EF_COPTER) { BOOLEAN a = (el / 120) % 2 == 0; lines = a ? CopterA : CopterB; n = 8; }
    else { ULONG f = el / 140; lines = f == 0 ? BoomS : f == 1 ? BoomM : BoomL; n = 5; }
    PAPXFONT F = Apxw.FontMono;
    LONG lh = F->LineHeight + 2, w = 0;
    for (ULONG i = 0; i < 8 && i < n; i++) w = MAX(w, FontMeasure(F, "------------------------------"));
    RECT box = MakeRect((c.left + c.right - w - 48) / 2, (c.top + c.bottom - (LONG)n * lh - 48) / 2, w + 48, (LONG)n * lh + 48);
    GdiFillRect(s, MakeRect(box.left + 4, box.top + 4, box.right - box.left, box.bottom - box.top), 0x60000000);
    GdiFillRect(s, box, 0xFF0A1A5C);
    GdiRoundFrame(s, box, 0, 0xFFA6F000);
    FontDraw(s, Apxw.FontSmall, box.left + 6, box.top + 14, EffectKind == EF_COPTER ? "ROFLCopter" : "BOOM", 0xFFFFFFFF);
    for (ULONG i = 0; i < n; i++) FontDraw(s, F, box.left + 24, box.top + 30 + (LONG)i * lh + F->Ascent, lines[i], 0xFFA6F000);
}

static BOOLEAN TryEgg(PCSTR Text)
{
    EggsReloadIfChanged();
    EGG *e = EggMatch(Text);
    if (!e) return FALSE;
    if (!Found(e->Key[0]) && FoundCount < MAX_EGGS) {
        strcpy(FoundKeys[FoundCount++], e->Key[0]);
        WCHAR p[260];
        PathIn(L"found.txt", p, ARRAYSIZE(p));
        CHAR l[80];
        _snprintf(l, sizeof(l), "%s\r\n", e->Key[0]);
        AppendText(p, l);
    }
    ULONG found = EggsFoundCount();
    if (found >= 5) Unlock("egg_hunter");
    if (found >= EggCount) Unlock("egg_master");
    DiaryLog(Text, e->Say);
    if (strcmp(e->Effect, "explosion")) Effect(e->Effect, e->BoxTitle, e->BoxText);
    else Effect("explosion", NULL, NULL);
    Say(WHO_YOU, Text);
    Say(WHO_SAM, e->Say);
    ChatRemember(Text, e->Say);
    SpeakEx(e->Say, e->HasRate ? e->Rate : Set.Rate, e->HasPitch ? e->Pitch : (int)Set.Pitch - 2, TRUE);
    FaceSet(e->Face[0] ? e->Face : NULL);
    return TRUE;
}

VOID Surprise(VOID)
{
    EggsReloadIfChanged();
    EGG *found[MAX_EGGS];
    ULONG n = 0;
    for (ULONG i = 0; i < EggCount; i++) if (Found(Eggs[i].Key[0])) found[n++] = &Eggs[i];
    if (!n) { Answer(NULL, "You haven't found any easter eggs yet, so I've got nothing to surprise you with. Try saying something silly."); return; }
    Unlock("surprise");
    TryEgg(found[SamRandom(n)]->Trigger[0]);
}

/* ================================================================ reminders and timers */
typedef struct { ULONGLONG Due; CHAR What[160]; BOOLEAN Timer; CHAR Length[48]; } REMINDER;
static REMINDER Reminders[16];
static ULONG ReminderCount;

static const struct { PCSTR W; LONG V10; } NumberWords[] = {
    { "zero", 0 }, { "a", 0 }, { "an", 0 }, { "half", 5 }, { "one", 10 }, { "two", 20 }, { "three", 30 }, { "four", 40 }, { "five", 50 },
    { "six", 60 }, { "seven", 70 }, { "eight", 80 }, { "nine", 90 }, { "ten", 100 }, { "eleven", 110 }, { "twelve", 120 },
    { "thirteen", 130 }, { "fourteen", 140 }, { "fifteen", 150 }, { "sixteen", 160 }, { "seventeen", 170 }, { "eighteen", 180 },
    { "nineteen", 190 }, { "twenty", 200 }, { "thirty", 300 }, { "forty", 400 }, { "fifty", 500 }, { "sixty", 600 }, { "ninety", 900 },
};

/* "10", "1.5", "ten", "twenty five", "a", "half an", "one and a half": tenths, or -1 */
static LONG Amount(PCSTR s, ULONG n)
{
    CHAR t[64];
    if (n >= sizeof(t)) return -1;
    memcpy(t, s, n);
    t[n] = 0;
    for (PCHAR p = t; *p; p++) if (*p == '-') *p = ' ';
    PCHAR p = t;
    while (*p == ' ') p++;
    if (*p >= '0' && *p <= '9') {
        LONG v = 0, frac = -1;
        for (; *p; p++) {
            if (*p >= '0' && *p <= '9') { if (frac < 0) v = v * 10 + (*p - '0'); else if (frac == 0) { v = v * 10 + (*p - '0'); frac = 1; } }
            else if (*p == '.' && frac < 0) frac = 0;
            else if (*p != ' ') return -1;
        }
        return frac > 0 ? v : v * 10;
    }
    if (!strcmp(p, "a") || !strcmp(p, "an")) return 10;
    if (!strcmp(p, "a couple of") || !strcmp(p, "a couple") || !strcmp(p, "couple of")) return 20;
    if (!strcmp(p, "a few")) return 30;
    LONG total = 0;
    BOOLEAN any = FALSE;
    while (*p) {
        PCHAR w = p;
        while (*p && *p != ' ') p++;
        CHAR save = *p;
        *p = 0;
        if (strcmp(w, "and")) {
            ULONG i;
            for (i = 0; i < ARRAYSIZE(NumberWords) && strcmp(NumberWords[i].W, w); i++) { }
            if (i == ARRAYSIZE(NumberWords)) return -1;
            total += NumberWords[i].V10;
            any = TRUE;
        }
        *p = save;
        while (*p == ' ') p++;
    }
    return any && total > 0 ? total : -1;
}

/* a unit word at s: its seconds, and its length */
static LONG Unit(PCSTR s, ULONG *Len)
{
    static const struct { PCSTR W; LONG S; } u[] = {
        { "seconds", 1 }, { "second", 1 }, { "secs", 1 }, { "sec", 1 }, { "minutes", 60 }, { "minute", 60 }, { "mins", 60 }, { "min", 60 },
        { "hours", 3600 }, { "hour", 3600 }, { "hrs", 3600 }, { "hr", 3600 },
    };
    for (ULONG i = 0; i < ARRAYSIZE(u); i++) {
        ULONG n = (ULONG)strlen(u[i].W);
        if (!strncmp(s, u[i].W, n) && (s[n] == 0 || s[n] == ' ')) { *Len = n; return u[i].S; }
    }
    return 0;
}

/* "<amount> <unit>" starting at s (lower case) and running to End: the seconds, and where it ends */
static LONG Duration(PCSTR s, PCSTR *After)
{
    for (PCSTR p = s; *p; p++) {
        if (p != s && p[-1] != ' ' && p[-1] != '-') continue;
        ULONG ul;
        LONG unit = Unit(p, &ul);
        if (!unit || p == s) continue;
        PCSTR e = p - 1;
        LONG a = Amount(s, (ULONG)(e - s));
        if (a < 0) continue;
        LONG secs = (LONG)((LONGLONG)a * unit / 10);
        if (secs < 1 || secs > 86400) return -1;
        *After = p + ul;
        return secs;
    }
    return -1;
}

static VOID Describe(LONG Secs, PCHAR Out, ULONG Size)
{
    LONG h = Secs / 3600, m = Secs % 3600 / 60, s = Secs % 60;
    CHAR a[24] = "", b[24] = "", c[24] = "";
    if (h) _snprintf(a, sizeof(a), h == 1 ? "1 hour" : "%d hours", h);
    if (m) _snprintf(b, sizeof(b), m == 1 ? "1 minute" : "%d minutes", m);
    if (s && !h) _snprintf(c, sizeof(c), s == 1 ? "1 second" : "%d seconds", s);
    _snprintf(Out, Size, "%s%s%s%s%s", a, a[0] && (b[0] || c[0]) ? " and " : "", b, b[0] && c[0] ? " and " : "", c);
    if (!Out[0]) strcpy(Out, "a moment");
}

static PCSTR Skip(PCSTR s, PCSTR Word) { ULONG n = (ULONG)strlen(Word); return !strncmp(s, Word, n) ? s + n : NULL; }

/* "to/that/about <what>" at s: the what */
static PCSTR WhatAfter(PCSTR s)
{
    PCSTR p;
    if ((p = Skip(s, "to ")) || (p = Skip(s, "that ")) || (p = Skip(s, "about "))) return p;
    return NULL;
}

/* "H[:MM][ am/pm]" at s to the end (or to a word boundary): the seconds from now until then */
static LONG ClockTime(PCSTR s, PCSTR *After)
{
    LONG h = 0, m = 0;
    PCSTR p = s;
    if (*p < '0' || *p > '9') return -1;
    while (*p >= '0' && *p <= '9') h = h * 10 + (*p++ - '0');
    if (*p == ':') { p++; if (p[0] < '0' || p[0] > '9' || p[1] < '0' || p[1] > '9') return -1; m = (p[0] - '0') * 10 + (p[1] - '0'); p += 2; }
    if (h > 23 || m > 59) return -1;
    while (*p == ' ') p++;
    int half = 0;
    if (p[0] == 'a' && (p[1] == 'm' || (p[1] == '.' && p[2] == 'm'))) { half = 1; p += p[1] == '.' ? 3 : 2; if (*p == '.') p++; }
    else if (p[0] == 'p' && (p[1] == 'm' || (p[1] == '.' && p[2] == 'm'))) { half = 2; p += p[1] == '.' ? 3 : 2; if (*p == '.') p++; }
    TIME_FIELDS t;
    if (!HalQueryRealTimeClock(&t)) return -1;
    LONG now = t.Hour * 3600 + t.Minute * 60 + t.Second, target;
    if (half) {
        if (h < 1 || h > 12) return -1;
        target = (h % 12 + (half == 2 ? 12 : 0)) * 3600 + m * 60;
        if (target <= now) target += 86400;
    } else {
        target = h * 3600 + m * 60;
        while (target <= now) target += h <= 12 ? 43200 : 86400;
    }
    *After = p;
    return target - now;
}

static BOOLEAN TryReminder(PCSTR Text)
{
    CHAR orig[400], low[400];
    strncpy(orig, Text, sizeof(orig) - 1);
    orig[sizeof(orig) - 1] = 0;
    ULONG n = (ULONG)strlen(orig);
    while (n && (orig[n - 1] == '.' || orig[n - 1] == '!' || orig[n - 1] == '?' || orig[n - 1] == ' ')) orig[--n] = 0;
    PCHAR o = orig;
    while (*o == ' ') o++;
    strcpy(low, o);
    _strlwr(low);
    PCSTR s = low, p;
    if ((p = Skip(s, "please "))) s = p;
    else if ((p = Skip(s, "hey "))) { PCSTR sp = strchr(p, ' '); if (sp) s = sp + 1; }
    #define ORIG(ptr) (o + ((ptr) - low))

    /* cancel */
    {
        PCSTR q = s;
        if ((p = Skip(q, "cancel ")) || (p = Skip(q, "clear ")) || (p = Skip(q, "stop ")) || (p = Skip(q, "delete "))) {
            q = p;
            if ((p = Skip(q, "all "))) q = p;
            if ((p = Skip(q, "of "))) q = p;
            if ((p = Skip(q, "my ")) || (p = Skip(q, "the "))) q = p;
            if (Skip(q, "reminder") || Skip(q, "timer") || Skip(q, "alarm")) {
                RemindersCancel();
                Answer(Text, "Done. All your reminders and timers are cancelled.");
                return TRUE;
            }
        }
    }
    LONG secs = -1;
    BOOLEAN timer = FALSE;
    CHAR what[160] = "";
    if ((p = Skip(s, "remind me "))) {
        PCSTR r = p, after, w;
        if ((w = Skip(r, "in "))) {
            secs = Duration(w, &after);
            if (secs > 0) {
                if (!*after) timer = TRUE;
                else if (*after == ' ' && (w = WhatAfter(after + 1))) strncpy(what, ORIG(w), sizeof(what) - 1);
                else secs = -1;
            }
        } else if ((w = Skip(r, "at "))) {
            secs = ClockTime(w, &after);
            if (secs > 0 && *after == ' ' && (w = WhatAfter(after + 1))) strncpy(what, ORIG(w), sizeof(what) - 1);
            else if (secs > 0 && *after) secs = -1;
        } else if ((w = WhatAfter(r))) {
            /* "to <what> in <duration>" or "to <what> at <time>": the last " in " / " at " that parses */
            for (PCSTR q = low + strlen(low); q > w && secs < 0; q--) {
                if (!strncmp(q, " in ", 4) && (secs = Duration(q + 4, &after)) > 0 && !*after) { strncpy(what, ORIG(w), MIN((ULONG)(q - w), sizeof(what) - 1)); what[MIN((ULONG)(q - w), sizeof(what) - 1)] = 0; break; }
                secs = -1;
                if (!strncmp(q, " at ", 4) && (secs = ClockTime(q + 4, &after)) > 0 && !*after) { strncpy(what, ORIG(w), MIN((ULONG)(q - w), sizeof(what) - 1)); what[MIN((ULONG)(q - w), sizeof(what) - 1)] = 0; break; }
                secs = -1;
            }
        }
    } else if (strstr(s, "timer") || strstr(s, "alarm")) {
        PCSTR q = s, after;
        if ((p = Skip(q, "set ")) || (p = Skip(q, "start ")) || (p = Skip(q, "make "))) {
            q = p;
            if ((p = Skip(q, "a ")) || (p = Skip(q, "an "))) q = p;
            if (((p = Skip(q, "timer ")) || (p = Skip(q, "alarm "))) && ((q = Skip(p, "for ")) || (q = Skip(p, "of ")))) {
                secs = Duration(q, &after);
                if (secs > 0 && *after) secs = -1;
            } else {
                secs = Duration(q, &after);
                if (secs <= 0 || strcmp(after, " timer")) secs = -1;
            }
        } else {
            secs = Duration(q, &after);
            if (secs <= 0 || strcmp(after, " timer")) secs = -1;
        }
        timer = secs > 0;
    }
    #undef ORIG
    if (secs <= 0) return FALSE;
    if (ReminderCount == ARRAYSIZE(Reminders)) { Answer(Text, "I can only keep sixteen reminders at once. Cancel some first."); return TRUE; }
    REMINDER *r = &Reminders[ReminderCount++];
    r->Due = KeQueryTickCount() + (ULONGLONG)secs * 1000;
    r->Timer = timer || !what[0];
    strncpy(r->What, what, sizeof(r->What) - 1);
    Describe(secs, r->Length, sizeof(r->Length));
    CHAR line[300];
    if (r->Timer) _snprintf(line, sizeof(line), "Okay, a %s timer, starting now.", r->Length);
    else _snprintf(line, sizeof(line), "Okay, I'll remind you in %s to %s.", r->Length, r->What);
    Unlock("dont_forget");
    Answer(Text, line);
    return TRUE;
}

VOID RemindersCancel(VOID) { ReminderCount = 0; }

static VOID RemindersTick(VOID)
{
    ULONGLONG now = KeQueryTickCount();
    for (ULONG i = 0; i < ReminderCount; ) {
        REMINDER *r = &Reminders[i];
        if (now < r->Due) { i++; continue; }
        CHAR line[300];
        if (r->Timer) _snprintf(line, sizeof(line), "Time's up! Your %s timer is done.", r->Length);
        else _snprintf(line, sizeof(line), "Reminder: it's time to %s.", r->What);
        SamSound(SND_REMIND);
        Say(WHO_SAM, line);
        Speak(line);
        memmove(r, r + 1, sizeof(REMINDER) * (ReminderCount - i - 1));
        ReminderCount--;
    }
}

/* ================================================================ the memory notebook */
static const CHAR NotebookHeader[] =
    "# Sam's memory notebook. One thing per line; lines starting with # are ignored.\r\n"
    "# Sam is told everything here with every message, so keep it short and sweet.\r\n"
    "# Write from your point of view, e.g.:  My dog is called Biscuit\r\n";

PCWSTR NotebookPath(VOID)
{
    static WCHAR p[260];
    PathIn(L"memory.txt", p, ARRAYSIZE(p));
    return p;
}

VOID NotebookRefresh(VOID)
{
    OFC_BUF b = { 0 };
    if (Set.UserName[0]) OfcPrintf(&b, " The user's name is %s.", Set.UserName);
    if (Set.Birthday[0]) {
        static PCSTR const months[] = { "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December" };
        int m = atoi(Set.Birthday), d = atoi(Set.Birthday + 3);
        if (m >= 1 && m <= 12) OfcPrintf(&b, " Their birthday is %s %d.", months[m - 1], d);
        if (!strcmp(FaceHoliday, "birthday")) OfcPuts(&b, " Today is their birthday!");
    }
    OfcPuts(&b, " The app keeps a memory notebook for you: when the user says \"remember that ...\" it is written down, and \"forget ...\" crosses it out. "
                "They can also edit it in Settings, Memory notebook.");
    PCHAR t = ReadText(NotebookPath(), NULL);
    BOOLEAN any = FALSE;
    for (PCHAR l = t; l && *l; ) {
        PCHAR e = strchr(l, '\n');
        if (e) *e++ = 0;
        while (*l == ' ') l++;
        ULONG n = (ULONG)strlen(l);
        while (n && (l[n - 1] == '\r' || l[n - 1] == ' ')) l[--n] = 0;
        if (n && l[0] != '#') {
            if (!any) OfcPuts(&b, " The user asked you to remember these things (written in their words, so I and my mean the user). Use them naturally when they're relevant, and don't recite the list:");
            any = TRUE;
            OfcPrintf(&b, "\n- %s", l);
        }
        l = e;
    }
    if (any) OfcPuts(&b, "\n");
    if (t) ExFreePool(t);
    OfcPut(&b, "", 1);
    strncpy(Notebook, b.Data ? b.Data : "", sizeof(Notebook) - 1);
    Notebook[sizeof(Notebook) - 1] = 0;
    OfcBufFree(&b);
}

static BOOLEAN TryNotebook(PCSTR Text)
{
    CHAR low[600];
    strncpy(low, Text, sizeof(low) - 1);
    low[sizeof(low) - 1] = 0;
    _strlwr(low);
    PCSTR s = low, p;
    while (*s == ' ') s++;
    if ((p = Skip(s, "please "))) s = p;
    if ((p = Skip(s, "can you "))) s = p;
    PCSTR fact = NULL;
    BOOLEAN remember = FALSE;
    if ((p = Skip(s, "remember that "))) { fact = p; remember = TRUE; }
    else if ((p = Skip(s, "forget "))) { fact = p; if ((p = Skip(fact, "that "))) fact = p; else if ((p = Skip(fact, "about "))) fact = p; }
    if (!fact || strchr(fact, '?')) return FALSE;
    CHAR f[600];
    strcpy(f, Text + (fact - low));
    ULONG n = (ULONG)strlen(f);
    while (n && (f[n - 1] == '.' || f[n - 1] == '!' || f[n - 1] == ' ')) f[--n] = 0;
    if (!n) return FALSE;
    CHAR reply[200];
    if (remember) {
        if (f[0] >= 'a' && f[0] <= 'z') f[0] -= 32;
        PCHAR old = ReadText(NotebookPath(), NULL);
        OFC_BUF b = { 0 };
        OfcPuts(&b, old ? old : NotebookHeader);
        if (old) ExFreePool(old);
        OfcPrintf(&b, "%s\r\n", f);
        strcpy(reply, LvWriteFile(NotebookPath(), &b) ? "Got it. I'll remember that." : "I tried to write that down, but my notebook wouldn't open.");
        OfcBufFree(&b);
    } else {
        CHAR what[600];
        Normalize(f, what, sizeof(what));
        if (strlen(what) < 3 || n < 4) return FALSE;      /* "forget it": a figure of speech */
        PCHAR old = ReadText(NotebookPath(), NULL);
        if (!old) return FALSE;
        OFC_BUF b = { 0 };
        ULONG removed = 0;
        for (PCHAR l = old; *l; ) {
            PCHAR e = strchr(l, '\n');
            if (e) *e++ = 0;
            CHAR key[600];
            Normalize(l, key, sizeof(key));
            PCSTR t = l;
            while (*t == ' ') t++;
            if (*t != '#' && key[0] && (strstr(key, what) || (strlen(key) >= 4 && strstr(what, key)))) removed++;
            else if (*l || e) { OfcPuts(&b, l); OfcPuts(&b, "\n"); }
            if (!e) break;
            l = e;
        }
        ExFreePool(old);
        if (!removed) { OfcBufFree(&b); return FALSE; }
        LvWriteFile(NotebookPath(), &b);
        OfcBufFree(&b);
        if (removed == 1) strcpy(reply, "Done. I've forgotten that.");
        else _snprintf(reply, sizeof(reply), "Done. I've crossed out %u things about that.", removed);
    }
    NotebookRefresh();
    Answer(Text, reply);
    return TRUE;
}

/* ================================================================ hangman */
static PCSTR const HangWords[] = {
    "computer", "keyboard", "modem", "floppy", "pixel", "joystick", "dialup", "internet", "browser", "download", "screensaver",
    "wallpaper", "desktop", "printer", "scanner", "speaker", "microphone", "cartridge", "console", "arcade", "cassette", "pager",
    "chatroom", "username", "password", "firewall", "hardware", "software", "gigabyte", "megahertz", "processor", "monitor",
    "trackball", "calculator", "robot", "satellite", "rocket", "helicopter", "rainbow", "capsule", "pumpkin", "turkey", "snowman",
    "fireworks", "sandwich", "pancake", "penguin", "giraffe", "octopus", "volcano", "tornado", "lighthouse", "umbrella",
    "skateboard", "saxophone", "telescope",
};
BOOLEAN HangmanOn, TriviaOn, StoryOn;
static CHAR HangWord[16];
static BOOLEAN Guessed[26];
static int Lives;

static VOID HangStatus(PCHAR Out, ULONG Size)
{
    ULONG n = 0;
    for (PCSTR p = HangWord; *p && n + 3 < Size; p++) { Out[n++] = Guessed[*p - 'A'] ? *p : '_'; Out[n++] = ' '; }
    n += _snprintf(Out + n, Size - n, "     Lives: %d      Tried: ", Lives);
    BOOLEAN any = FALSE;
    for (int i = 0; i < 26 && n + 3 < Size; i++) if (Guessed[i]) { Out[n++] = (CHAR)('A' + i); Out[n++] = ' '; any = TRUE; }
    if (!any) n += _snprintf(Out + n, Size - n, "nothing yet");
    Out[MIN(n, Size - 1)] = 0;
}

static BOOLEAN HangWon(VOID) { for (PCSTR p = HangWord; *p; p++) if (!Guessed[*p - 'A']) return FALSE; return TRUE; }

VOID Hangman(VOID)
{
    PCSTR w = HangWords[SamRandom(ARRAYSIZE(HangWords))];
    ULONG i;
    for (i = 0; w[i] && i + 1 < sizeof(HangWord); i++) HangWord[i] = (CHAR)(w[i] - 32);
    HangWord[i] = 0;
    memset(Guessed, 0, sizeof(Guessed));
    Lives = 6;
    HangmanOn = TRUE;
    TriviaOn = FALSE;
    Unlock("game_night");
    CHAR intro[300], st[120], all[440];
    _snprintf(intro, sizeof(intro), "Let's play hangman. I'm thinking of a word with %u letters. Guess a letter by typing it, or by saying letter, then the letter. "
              "You can also guess the whole word. You have 6 lives.", (ULONG)strlen(HangWord));
    HangStatus(st, sizeof(st));
    _snprintf(all, sizeof(all), "%s\n%s", intro, st);
    Say(WHO_SAM, all);
    Speak(intro);
}

VOID HangmanQuit(VOID)
{
    if (!HangmanOn) return;
    CHAR l[80];
    _snprintf(l, sizeof(l), "Giving up? The word was %s.", HangWord);
    HangmanOn = FALSE;
    Say(WHO_SAM, l);
    Speak(l);
}

static BOOLEAN TryHangman(PCSTR Text)
{
    if (!HangmanOn) return FALSE;
    CHAR k[64], reply[160];
    Normalize(Text, k, sizeof(k));
    if (!strcmp(k, "quit") || !strcmp(k, "stop") || !strcmp(k, "giveup") || !strcmp(k, "iquit") || !strcmp(k, "igiveup") || !strcmp(k, "quitgame") || !strcmp(k, "stopthegame")) {
        _snprintf(reply, sizeof(reply), "Okay. The word was %s.", HangWord);
        HangmanOn = FALSE;
        Say(WHO_YOU, Text);
        Say(WHO_SAM, reply);
        Speak(reply);
        return TRUE;
    }
    CHAR letter = 0;
    ULONG n = (ULONG)strlen(k);
    if (n == 1 && k[0] >= 'a' && k[0] <= 'z') letter = k[0];
    else if (n == 7 && !strncmp(k, "letter", 6) && k[6] >= 'a') letter = k[6];
    else if (n == 10 && !strncmp(k, "theletter", 9) && k[9] >= 'a') letter = k[9];
    if (letter) {
        letter -= 32;
        if (Guessed[letter - 'A']) _snprintf(reply, sizeof(reply), "You already tried %c.", letter);
        else {
            Guessed[letter - 'A'] = TRUE;
            int count = 0;
            for (PCSTR p = HangWord; *p; p++) if (*p == letter) count++;
            if (!count) {
                Lives--;
                if (Lives <= 0) _snprintf(reply, sizeof(reply), "No %c. That was your last life. The word was %s.", letter, HangWord);
                else _snprintf(reply, sizeof(reply), "No %c. %d %s left.", letter, Lives, Lives == 1 ? "life" : "lives");
            } else if (HangWon()) _snprintf(reply, sizeof(reply), "Yes! You got it. The word was %s.", HangWord);
            else if (count == 1) _snprintf(reply, sizeof(reply), "Yes, there is one %c.", letter);
            else _snprintf(reply, sizeof(reply), "Yes, there are %d %c's.", count, letter);
        }
    } else if (n == strlen(HangWord)) {
        BOOLEAN letters = TRUE;
        for (ULONG i = 0; i < n; i++) if (k[i] < 'a' || k[i] > 'z') letters = FALSE;
        if (!letters) return FALSE;
        if (!_stricmp(k, HangWord)) { for (PCSTR p = HangWord; *p; p++) Guessed[*p - 'A'] = TRUE; _snprintf(reply, sizeof(reply), "Yes! The word was %s. Well done.", HangWord); }
        else {
            Lives--;
            if (Lives <= 0) _snprintf(reply, sizeof(reply), "No, it isn't %s. That was your last life. The word was %s.", Text, HangWord);
            else _snprintf(reply, sizeof(reply), "No, it isn't %s. %d %s left.", Text, Lives, Lives == 1 ? "life" : "lives");
        }
    } else return FALSE;
    CHAR st[120], all[320];
    HangStatus(st, sizeof(st));
    _snprintf(all, sizeof(all), "%s\n%s", reply, st);
    Say(WHO_YOU, Text);
    Say(WHO_SAM, all);
    Speak(reply);
    if (HangWon()) { Unlock("hangman"); HangmanOn = FALSE; }
    else if (Lives <= 0) HangmanOn = FALSE;
    return TRUE;
}

/* ================================================================ trivia night */
typedef struct { PCHAR Q; PCHAR O[4]; int Answer; } TRIVIA_Q;
static TRIVIA_Q Quiz[8];
static ULONG QuizCount, QuizAt, QuizScore;
static int QuizTries;
static CHAR QuizRequest[900];
static PCSTR const TriviaTopics[] = { "science", "history", "geography", "animals", "food and drink", "music", "movies", "video games", "space",
    "sport", "language and words", "inventions", "art", "the human body", "famous landmarks", "computers and the internet", "mythology",
    "television", "weather", "oceans" };
#define TRIVIA_SYSTEM "You write trivia quizzes for a quiz game. Reply with JSON only."

static VOID QuizFree(VOID)
{
    for (ULONG i = 0; i < QuizCount; i++) { ExFreePool(Quiz[i].Q); for (int k = 0; k < 4; k++) ExFreePool(Quiz[i].O[k]); }
    QuizCount = 0;
}

VOID Trivia(VOID)
{
    if (ChatBusy()) return;
    Unlock("game_night");
    HangmanOn = FALSE;
    TriviaOn = FALSE;
    QuizFree();
    ULONG a = SamRandom(20), b = (a + 1 + SamRandom(19)) % 20, c = (b + 1 + SamRandom(18)) % 20;
    if (c == a) c = (c + 1) % 20;
    _snprintf(QuizRequest, sizeof(QuizRequest),
              "Write 5 multiple-choice trivia questions of medium difficulty, drawn from a mix of these topics: %s, %s, %s. Each has exactly four options "
              "and one correct answer. Keep the questions and options short, since they are read aloud, and make sure every answer is accurate and "
              "unambiguous. Don't put double quotation marks inside the questions or options; use single quotes if you need any. Reply with only a "
              "JSON array in this form, and nothing before or after it: [{\"q\": \"the question\", \"options\": [\"first\", \"second\", \"third\", \"fourth\"], \"answer\": \"A\"}]",
              TriviaTopics[a], TriviaTopics[b], TriviaTopics[c]);
    QuizTries = 0;
    CHAR st[80];
    _snprintf(st, sizeof(st), "%s is writing the questions...", SamName());
    Status(st);
    ChatOneOff(ASK_TRIVIA, TRIVIA_SYSTEM, QuizRequest, 3000, FALSE);
}

static VOID QuizShow(PCSTR Before)
{
    TRIVIA_Q *q = &Quiz[QuizAt];
    CHAR shown[1200], spoken[1200];
    _snprintf(shown, sizeof(shown), "%s%sQuestion %u of %u: %s\n    A)  %s\n    B)  %s\n    C)  %s\n    D)  %s", Before, Before[0] ? "\n\n" : "",
              QuizAt + 1, QuizCount, q->Q, q->O[0], q->O[1], q->O[2], q->O[3]);
    _snprintf(spoken, sizeof(spoken), "%s%sQuestion %u. %s A: %s. B: %s. C: %s. D: %s.", Before, Before[0] ? " " : "", QuizAt + 1, q->Q, q->O[0], q->O[1], q->O[2], q->O[3]);
    Say(WHO_SAM, shown);
    Speak(spoken);
}

BOOLEAN TriviaAnswer(PCSTR Reply)
{
    QuizFree();
    for (PCSTR p = Reply, e = Reply + strlen(Reply), end; p && QuizCount < 5 && (p = JsonNextObject(p, e, &end)); p = end) {
        JVAL *v = JsonParse(p, (ULONG)(end - p));
        JVAL *opts = JsonGet(v, "options");
        PCSTR q = JsonStr(JsonGet(v, "q")), ans = JsonStr(JsonGet(v, "answer"));
        if (q[0] && opts && opts->Type == J_ARR && opts->Count == 4) {
            int right = -1;
            if (strlen(ans) == 1) right = (ans[0] | 32) - 'a';
            for (int k = 0; k < 4 && right < 0; k++) if (!_stricmp(JsonStr(opts->Items[k]), ans)) right = k;
            BOOLEAN ok = right >= 0 && right < 4;
            for (int k = 0; k < 4; k++) if (!JsonStr(opts->Items[k])[0]) ok = FALSE;
            if (ok) {
                /* shuffled, so the right one isn't always in the same place */
                int order[4] = { 0, 1, 2, 3 };
                for (int k = 3; k > 0; k--) { int j = (int)SamRandom((ULONG)k + 1), t = order[k]; order[k] = order[j]; order[j] = t; }
                TRIVIA_Q *t = &Quiz[QuizCount++];
                t->Q = OfcStrDup(q);
                for (int k = 0; k < 4; k++) { t->O[k] = OfcStrDup(JsonStr(opts->Items[order[k]])); if (order[k] == right) t->Answer = k; }
            }
        }
        JsonFree(v);
    }
    if (QuizCount < 3) {
        QuizFree();
        if (++QuizTries < 2) { ChatOneOff(ASK_TRIVIA, TRIVIA_SYSTEM, QuizRequest, 3000, FALSE); return FALSE; }
        Say(WHO_ERROR, "Couldn't set up trivia night: Sam's questions came out garbled twice. Try again in a moment.");
        return FALSE;
    }
    QuizAt = QuizScore = 0;
    TriviaOn = TRUE;
    Status("Ready.");
    CHAR intro[120];
    _snprintf(intro, sizeof(intro), "Welcome to trivia night! %u questions. Answer with A, B, C or D.", QuizCount);
    QuizShow(intro);
    return TRUE;
}

static VOID TriviaEnd(BOOLEAN Early, PCSTR Verdict)
{
    if (!TriviaOn) return;
    TriviaOn = FALSE;
    CHAR l[400];
    ULONG n = _snprintf(l, sizeof(l), "%s%s", Verdict, Verdict[0] ? " " : "");
    if (Early) n += _snprintf(l + n, sizeof(l) - n, "Okay, trivia's over. You got %u right.", QuizScore);
    else {
        n += _snprintf(l + n, sizeof(l) - n, "That's the end of trivia night. You got %u out of %u. ", QuizScore, QuizCount);
        if (QuizScore == QuizCount) { n += _snprintf(l + n, sizeof(l) - n, "A perfect score! "); Unlock("trivia_ace"); }
        if ((LONG)QuizScore > Set.TriviaHigh) {
            if (Set.TriviaHigh > 0) n += _snprintf(l + n, sizeof(l) - n, "That's a new high score!");
            Set.TriviaHigh = (LONG)QuizScore;
            SettingsSave();
        } else n += _snprintf(l + n, sizeof(l) - n, "Your best is still %d.", Set.TriviaHigh);
    }
    Say(WHO_SAM, l);
    Speak(l);
}

VOID TriviaQuit(VOID) { TriviaEnd(TRUE, ""); }

static BOOLEAN TryTrivia(PCSTR Text)
{
    if (!TriviaOn) return FALSE;
    CHAR k[200];
    Normalize(Text, k, sizeof(k));
    if (!strcmp(k, "quit") || !strcmp(k, "stop") || !strcmp(k, "stoptrivia") || !strcmp(k, "iquit") || !strcmp(k, "endtrivia") || !strcmp(k, "enough")) {
        Say(WHO_YOU, Text);
        TriviaEnd(TRUE, "");
        return TRUE;
    }
    TRIVIA_Q *q = &Quiz[QuizAt];
    int choice = -1;
    static PCSTR const forms[4][7] = {
        { "a", "ay", "eh", "lettera", "answera", "optiona", NULL }, { "b", "be", "bee", "letterb", "answerb", "optionb", NULL },
        { "c", "see", "sea", "si", "letterc", "answerc", "optionc" }, { "d", "dee", "letterd", "answerd", "optiond", NULL, NULL } };
    for (int i = 0; i < 4 && choice < 0; i++) for (int f = 0; f < 7 && forms[i][f]; f++) if (!strcmp(k, forms[i][f])) choice = i;
    for (int i = 0; i < 4 && choice < 0; i++) { CHAR o[200]; Normalize(q->O[i], o, sizeof(o)); if (!strcmp(o, k)) choice = i; }
    if (choice < 0) return FALSE;
    Say(WHO_YOU, Text);
    BOOLEAN right = choice == q->Answer;
    if (right) QuizScore++;
    static PCSTR const cheers[] = { "Correct!", "That's right!", "Spot on!", "Nailed it!" };
    CHAR verdict[300];
    if (right) strcpy(verdict, cheers[SamRandom(4)]);
    else _snprintf(verdict, sizeof(verdict), "Sorry, it was %c, %s.", 'A' + q->Answer, q->O[q->Answer]);
    QuizAt++;
    if (QuizAt < QuizCount) QuizShow(verdict);
    else TriviaEnd(FALSE, verdict);
    return TRUE;
}

/* ================================================================ story time */
#define MAX_PARTS 64
static struct { BOOLEAN Mine; PCHAR Text; } Parts[MAX_PARTS];
static ULONG PartCount;
static BOOLEAN StorySkipNext;

static VOID PartsFree(VOID) { for (ULONG i = 0; i < PartCount; i++) ExFreePool(Parts[i].Text); PartCount = 0; }
static VOID PartAdd(BOOLEAN Mine, PCSTR t) { if (PartCount < MAX_PARTS && t[0]) { Parts[PartCount].Mine = Mine; Parts[PartCount].Text = OfcStrDup(t); PartCount++; } }

VOID Story(VOID)
{
    if (ChatBusy()) return;
    Unlock("game_night");
    PartsFree();
    StoryOn = FALSE;                        /* not yet: the request itself ends with "the end" */
    extern VOID Ask(PCSTR Text);
    Ask("Let's write a story together, taking turns. You start: give it a title and write the opening in two or three sentences, then stop and "
        "let me add the next bit. After each of my parts, carry on with two or three sentences of your own that pick up from what I wrote. "
        "Keep it fun, and don't wrap it up until I say the end.");
    StoryOn = TRUE;
    StorySkipNext = TRUE;
    Status("Story time! Take turns with Sam, and say \"the end\" to finish.");
}

VOID StoryCapture(PCSTR You, PCSTR Sam)
{
    if (!StoryOn) return;
    if (StorySkipNext) StorySkipNext = FALSE;
    else PartAdd(TRUE, You);
    PartAdd(FALSE, Sam);
}

static VOID StoryEnd(PCSTR UserText)
{
    StoryOn = FALSE;
    StorySkipNext = FALSE;
    if (!PartCount) { Answer(NULL, "We didn't get very far with that one! Maybe next time."); return; }
    Unlock("storyteller");
    static const CHAR intro[] = "The end! Here's our story, from the top.";
    Say(WHO_SAM, intro);
    if (UserText) ChatRemember(UserText, intro);
    StopSpeaking();
    int you = VoiceDuet() >= 0 && VoiceDuet() != VoiceMain() ? VoiceDuet() : VoiceMain();
    SpeakAs(intro, VoiceMain());
    OFC_BUF whole = { 0 };
    for (ULONG i = 0; i < PartCount; i++) {
        SpeakAs(Parts[i].Text, Parts[i].Mine ? you : VoiceMain());
        OfcPrintf(&whole, "%s\r\n\r\n", Parts[i].Text);
    }
    SpeakAs("The end.", VoiceMain());
    OfcPuts(&whole, "The end.\r\n");
    WCHAR d[260], p[260], name[64];
    TIME_FIELDS t;
    HalQueryRealTimeClock(&t);
    _snwprintf(name, ARRAYSIZE(name), L"Story %04u-%02u-%02u %02u%02u.txt", t.Year, t.Month, t.Day, t.Hour, t.Minute);
    if (Folder(L"Stories", d, ARRAYSIZE(d))) {
        ShJoinPath(p, ARRAYSIZE(p), d, name);
        Status(LvWriteFile(p, &whole) ? "The story was saved in Documents\\Apex Live\\Sam Assistant\\Stories." : "Couldn't save the story to a file.");
    }
    OfcBufFree(&whole);
    PartsFree();
}

VOID StoryFinish(VOID) { if (StoryOn) StoryEnd(NULL); }

static BOOLEAN TryStoryEnd(PCSTR Text)
{
    if (!StoryOn) return FALSE;
    CHAR low[1000];
    strncpy(low, Text, sizeof(low) - 1);
    low[sizeof(low) - 1] = 0;
    _strlwr(low);
    ULONG n = (ULONG)strlen(low);
    while (n && (low[n - 1] == '.' || low[n - 1] == '!' || low[n - 1] == ' ')) low[--n] = 0;
    if (n < 7 || strcmp(low + n - 7, "the end")) return FALSE;
    CHAR last[1000];
    ULONG k = n - 7;
    while (k && (low[k - 1] == ' ' || low[k - 1] == ',' || low[k - 1] == '.' || low[k - 1] == '!' || low[k - 1] == '-')) k--;
    memcpy(last, Text, k);
    last[k] = 0;
    if (k) { strncat(last, ".", sizeof(last) - k - 1); PartAdd(TRUE, last); }
    Say(WHO_YOU, Text);
    StoryEnd(Text);
    return TRUE;
}

/* ================================================================ singing */
const PCSTR Melodies[] = { "Up and down", "Climbing scale", "Wobbly", "Robot monotone", "Random" };
const ULONG MelodyCount = ARRAYSIZE(Melodies);

static int MelodyNote(int Melody, ULONG Step)
{
    static const int up[] = { 0, 2, 4, 5, 7, 5, 4, 2 }, scale[] = { 0, 2, 4, 5, 7, 9, 11, 12, 11, 9, 7, 5, 4, 2 }, wob[] = { 0, 5, -2, 4, -3, 3 }, penta[] = { -5, -3, 0, 2, 4, 7, 9 };
    switch (Melody) {
    case 1: return scale[Step % ARRAYSIZE(scale)];
    case 2: return wob[Step % ARRAYSIZE(wob)];
    case 3: return 0;
    case 4: return penta[SamRandom(ARRAYSIZE(penta))];
    default: return up[Step % ARRAYSIZE(up)];
    }
}

/* each word on its own note; "you[7]" sets a word's note in semitones */
VOID Sing(PCSTR Lyrics, int Melody)
{
    Unlock("karaoke");
    LONG rate = CLAMP(Set.Rate - 2, -10, 10);
    ULONG step = 0;
    OFC_BUF all = { 0 };
    CHAR word[64];
    for (PCSTR p = Lyrics; *p; ) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') { if (*p == '\n') OfcPuts(&all, "\n"); p++; }
        if (!*p) break;
        ULONG n = 0;
        int note = 0;
        BOOLEAN tagged = FALSE;
        while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
            if (*p == '[') {
                PCSTR q = p + 1;
                int sign = 1, v = 0;
                if (*q == '-' || *q == '+') { if (*q == '-') sign = -1; q++; }
                if (*q >= '0' && *q <= '9') { while (*q >= '0' && *q <= '9') v = v * 10 + (*q++ - '0'); if (*q == ']') { note = sign * v; tagged = TRUE; p = q + 1; continue; } }
            }
            if (*p != '\\' && *p != '[' && *p != ']' && *p != '<' && *p != '>' && n + 1 < sizeof(word)) word[n++] = *p;
            p++;
        }
        word[n] = 0;
        if (!tagged) note = MelodyNote(Melody, step);
        step++;
        if (!n) continue;
        SingWord(word, rate, CLAMP(note, -12, 12));
        OfcPrintf(&all, "%s ", word);
    }
    OfcPut(&all, "", 1);
    strncpy(LastSpoken, all.Data ? all.Data : "", sizeof(LastSpoken) - 1);
    OfcBufFree(&all);
}

static VOID Birthday(VOID)
{
    CHAR today[12];
    Today(today, sizeof(today));
    strcpy(Set.LastBirthdaySong, today);
    SettingsSave();
    Unlock("birthday");
    CHAR names[100] = "", shown[200];
    PCSTR who = Set.UserName[0] ? Set.UserName : "friend";
    ULONG i = 0, n = 0;
    for (PCSTR p = who; *p; ) {
        while (*p == ' ') p++;
        if (!*p) break;
        PCSTR e = p;
        while (*e && *e != ' ') e++;
        n += _snprintf(names + n, sizeof(names) - n, "%.*s[%d] ", (int)(e - p), p, i++ == 0 ? -1 : -3);
        p = e;
    }
    _snprintf(shown, sizeof(shown), "Happy birthday to you, happy birthday to you, happy birthday dear %s, happy birthday to you!", who);
    Say(WHO_SAM, shown);
    CHAR song[400];
    _snprintf(song, sizeof(song), "Hap[-5] pee[-5] birth[-3] day[-5] to[0] you[-1]\nHap[-5] pee[-5] birth[-3] day[-5] to[2] you[0]\n"
              "Hap[-5] pee[-5] birth[7] day[4] dear[0] %s\nHap[5] pee[5] birth[4] day[0] to[2] you[0]", names);
    Sing(song, 0);
}

/* ================================================================ the diary */
static VOID DiaryPath(BOOLEAN Entry, PCSTR Day, PWCHAR Out, ULONG Chars)
{
    WCHAR d[260], n[64];
    CHAR a[64];
    Out[0] = 0;
    if (!Folder(L"diary", d, ARRAYSIZE(d))) return;
    _snprintf(a, sizeof(a), "%s %s.txt", Day, Entry ? "diary" : "log");
    OfcToWide(n, ARRAYSIZE(n), a, (ULONG)strlen(a));
    ShJoinPath(Out, Chars, d, n);
}

VOID DiaryLog(PCSTR You, PCSTR Sam)
{
    if (!Set.Diary || !Sam[0]) return;
    CHAR day[12], l[2400];
    Today(day, sizeof(day));
    WCHAR p[260];
    DiaryPath(FALSE, day, p, ARRAYSIZE(p));
    TIME_FIELDS t;
    HalQueryRealTimeClock(&t);
    _snprintf(l, sizeof(l), "[%02u:%02u] You: %s\r\n[%02u:%02u] %s: %s\r\n", t.Hour, t.Minute, You, t.Hour, t.Minute, SamName(), Sam);
    AppendText(p, l);
}

VOID DiaryNow(VOID)
{
    if (ChatBusy()) return;
    CHAR day[12];
    Today(day, sizeof(day));
    WCHAR p[260];
    DiaryPath(FALSE, day, p, ARRAYSIZE(p));
    ULONG n = 0;
    PCHAR log = ReadText(p, &n);
    if (!log || !n) { if (log) ExFreePool(log); Answer(NULL, "Dear diary. Today, nobody talked to me. The end."); return; }
    PCSTR tail = n > 12000 ? log + n - 12000 : log;
    OFC_BUF q = { 0 }, sys = { 0 };
    OfcPuts(&q, "Below is a log of today's conversations between you and the user. Write tonight's diary entry: a short, warm and funny recap of what the "
                "two of you talked about today, in your own voice, starting with \"Dear diary\". Four to six sentences, plain spoken sentences only.\n\n");
    OfcPuts(&q, tail);
    OfcPut(&q, "", 1);
    OfcPrintf(&sys, "%s Your name is %s.", ChatSystemPrompt(), SamName());
    OfcPut(&sys, "", 1);
    CHAR st[80];
    _snprintf(st, sizeof(st), "%s is writing in his diary...", SamName());
    Status(st);
    ChatOneOff(ASK_DIARY, sys.Data, q.Data, 1024, FALSE);
    OfcBufFree(&q);
    OfcBufFree(&sys);
    ExFreePool(log);
}

VOID DiaryAnswer(PCSTR Entry)
{
    Say(WHO_SAM, Entry);
    Speak(Entry);
    CHAR day[12];
    Today(day, sizeof(day));
    WCHAR p[260];
    DiaryPath(TRUE, day, p, ARRAYSIZE(p));
    IoWriteWholeFile(p, (PVOID)Entry, (ULONG)strlen(Entry));
    Unlock("dear_diary");
    Status("Ready.");
}

static VOID DiaryCheck(VOID)
{
    TIME_FIELDS t;
    CHAR day[12];
    if (!Set.Diary || ChatBusy() || !HalQueryRealTimeClock(&t) || t.Hour < 22) return;
    Today(day, sizeof(day));
    if (!strcmp(Set.LastDiary, day)) return;
    WCHAR p[260];
    DiaryPath(FALSE, day, p, ARRAYSIZE(p));
    HANDLE h;
    if (!NT_SUCCESS(ZwOpenFile(&h, p, 0))) return;
    ZwClose(h);
    strcpy(Set.LastDiary, day);
    SettingsSave();
    DiaryNow();
}

/* ================================================================ the startup hello */
static BOOLEAN SongPending;

static VOID FixedHello(PCHAR Out, ULONG Size, BOOLEAN Birthday)
{
    TIME_FIELDS t;
    HalQueryRealTimeClock(&t);
    PCSTR part = t.Hour < 12 ? "Good morning" : t.Hour < 18 ? "Good afternoon" : "Good evening";
    CHAR you[64] = "";
    if (Set.UserName[0]) _snprintf(you, sizeof(you), ", %s", Set.UserName);
    if (Birthday) _snprintf(Out, Size, "%s%s, and happy birthday! %s is online, and this one's for you.", part, you, SamName());
    else _snprintf(Out, Size, "%s%s. %s is online.", part, you, SamName());
}

VOID Greet(VOID)
{
    CHAR today[12];
    Today(today, sizeof(today));
    FaceRefreshHoliday();
    BOOLEAN song = !strcmp(FaceHoliday, "birthday") && strcmp(Set.LastBirthdaySong, today);
    SongPending = song;
    if (!Set.Greet) { if (song) Birthday(); return; }
    if (Set.SmartGreet && Set.ApiKey[0]) {
        TIME_FIELDS t;
        HalQueryRealTimeClock(&t);
        static PCSTR const days[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
        static PCSTR const months[] = { "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December" };
        OFC_BUF q = { 0 }, sys = { 0 };
        OfcPrintf(&q, "The user has just opened the app. It is %s %u %s %u, %u:%02u %s. ", days[t.Weekday % 7], t.Day, months[(t.Month + 11) % 12], t.Year,
                  t.Hour % 12 ? t.Hour % 12 : 12, t.Minute, t.Hour < 12 ? "AM" : "PM");
        if (song) OfcPuts(&q, "Today is their birthday! Wish them a happy one. The app will sing to them straight after you speak, so don't sing yourself. ");
        /* notes on last time: the latest diary entry or log of the past week */
        for (int ago = 1; ago <= 7; ago++) {
            LARGE_INTEGER now;
            TIME_FIELDS d = t;
            if (!RtlTimeFieldsToTime(&d, &now)) break;
            now.QuadPart -= (LONGLONG)ago * 864000000000LL;
            RtlTimeToTimeFields(&now, &d);
            CHAR day[12];
            _snprintf(day, sizeof(day), "%04u-%02u-%02u", d.Year, d.Month, d.Day);
            WCHAR p[260];
            ULONG n = 0;
            DiaryPath(TRUE, day, p, ARRAYSIZE(p));
            PCHAR e = ReadText(p, &n);
            BOOLEAN entry = e != NULL;
            if (!e) { DiaryPath(FALSE, day, p, ARRAYSIZE(p)); e = ReadText(p, &n); }
            if (!e) continue;
            OfcPrintf(&q, "Here are your notes on the last time they used the app:\n%s %s: %s\n\n", ago == 1 ? "Yesterday" : "On", ago == 1 ? "" : days[d.Weekday % 7],
                      n > 1500 ? e + n - 1500 : e);
            UNREFERENCED_PARAMETER(entry);
            ExFreePool(e);
            break;
        }
        BOOLEAN weather = Set.WebSearch && Set.HomeTown[0];
        if (weather) OfcPrintf(&q, "Look up today's weather forecast for %s and mention it in a few words. Don't say that you're searching; just give the greeting. ", Set.HomeTown);
        OfcPuts(&q, "Greet them in two or three short, plain spoken sentences: good morning, afternoon or evening to suit the time, then a light, friendly "
                    "comment about their day or a quick callback to last time. No lists, no web addresses, nothing in brackets.");
        OfcPut(&q, "", 1);
        OfcPrintf(&sys, "%s Your name is %s.%s", ChatSystemPrompt(), SamName(), Notebook);
        OfcPut(&sys, "", 1);
        CHAR st[80];
        _snprintf(st, sizeof(st), "%s is waking up...", SamName());
        Status(st);
        BOOLEAN sent = ChatOneOff(ASK_HELLO, sys.Data, q.Data, 400, weather);
        OfcBufFree(&q);
        OfcBufFree(&sys);
        if (sent) return;
    }
    GreetAnswer(NULL, FALSE);
}

VOID GreetAnswer(PCSTR Hello, BOOLEAN Ok)
{
    CHAR h[600];
    if (Ok && Hello && Hello[0]) strncpy(h, Hello, sizeof(h) - 1), h[sizeof(h) - 1] = 0;
    else {
        if (Hello) Status("Couldn't reach Claude for the hello, so here's the usual one.");
        FixedHello(h, sizeof(h), SongPending);
    }
    if (Ok) Status("Ready.");
    Say(WHO_SAM, h);
    Speak(h);
    if (SongPending) { SongPending = FALSE; Birthday(); }
}

/* ================================================================ the screensaver */
BOOLEAN SaverOn;
static ULONG LastActivity;
static LONG SX = 40, SY = 30, DX = 3, DY = 2, SColor, Bounces, CheerTicks;
static const ULONG SaverColors[] = { 0xFF9ADF2E, 0xFF35D0F2, 0xFFFF6AD5, 0xFFFFD34D, 0xFFFF8C1A, 0xFFB08CFF, 0xFFFF4F4F, 0xFFFFFFFF };
static RECT SaverArea;

VOID SaverWake(VOID) { LastActivity = (ULONG)KeQueryTickCount(); if (SaverOn) { SaverOn = FALSE; ShInvalidateWindow(&SamWin); } }

VOID SaverTick(VOID)
{
    ULONG now = (ULONG)KeQueryTickCount();
    if (!LastActivity) LastActivity = now;
    if (!SaverOn) {
        if (Speaking() || ChatBusy()) { LastActivity = now; return; }
        if (!Set.Screensaver || SamWin.Minimized || !SamWin.Open || now - LastActivity < 5 * 60 * 1000) return;
        SaverOn = TRUE;
        Unlock("still_there");
    }
    LONG w = SaverArea.right - SaverArea.left - 96, h = SaverArea.bottom - SaverArea.top - 76;
    if (w <= 0 || h <= 0) return;
    SX += DX; SY += DY;
    BOOLEAN side = FALSE, tb = FALSE;
    if (SX <= 0 || SX >= w) { DX = -DX; SX = CLAMP(SX, 0, w); side = TRUE; }
    if (SY <= 0 || SY >= h) { DY = -DY; SY = CLAMP(SY, 0, h); tb = TRUE; }
    if (side && !tb && (SY <= 8 || SY >= h - 8)) { SY = SY <= 8 ? 0 : h; DY = SY == 0 ? ABS(DY) : -ABS(DY); tb = TRUE; }
    else if (tb && !side && (SX <= 8 || SX >= w - 8)) { SX = SX <= 8 ? 0 : w; DX = SX == 0 ? ABS(DX) : -ABS(DX); side = TRUE; }
    if (side || tb) { LONG n; do n = (LONG)SamRandom(ARRAYSIZE(SaverColors)); while (n == SColor); SColor = n; }
    if (side && tb) { Unlock("corner"); CheerTicks = 70; }
    else if (side && ++Bounces % 5 == 0) {
        /* line up a shot at a corner now and then, so nobody waits all night for one */
        LONG steps = w / MAX(ABS(DX), 1), toEdge = DY > 0 ? h - SY : SY;
        for (int extra = 0; extra < 4 && steps > 0; extra++) {
            LONG sp = (toEdge + extra * h) / steps;
            if (sp >= 1 && sp <= 4) { DY = (DY < 0 ? -1 : 1) * sp; break; }
        }
    }
    if (CheerTicks > 0) CheerTicks--;
    ShInvalidateWindow(&SamWin);
}

VOID SaverPaint(PSURFACE s, RECT r)
{
    SaverArea = r;
    GdiFillRect(s, r, 0xFF000000);
    RECT f = MakeRect(r.left + SX, r.top + SY, 96, 76);
    FacePaint(s, f, SaverColors[SColor], 0xFF10161C, SaverColors[SColor]);
    if (CheerTicks > 0) {
        PAPXFONT F = Apxw.FontDisplay;
        LONG tw = FontMeasure(F, "CORNER!");
        FontDraw(s, F, (r.left + r.right - tw) / 2, (r.top + r.bottom) / 2, "CORNER!", SaverColors[(CheerTicks / 3) % ARRAYSIZE(SaverColors)]);
    }
}

/* ================================================================ the dispatch */
VOID FunInit(VOID)
{
    MakeSounds();
    EggsLoad();
    FoundLoad();
    NotebookRefresh();
}

BOOLEAN FunHandle(PCSTR Text)
{
    if (TryHangman(Text) || TryTrivia(Text) || TryNotebook(Text) || TryStoryEnd(Text)) return TRUE;
    NotebookRefresh();                     /* picks up edits made in Notepad */
    return TryReminder(Text) || TryEgg(Text);
}

VOID FunTick(VOID)
{
    static ULONG last;
    ULONG now = (ULONG)KeQueryTickCount();
    RemindersTick();
    if (BoomAt == 1 && !Speaking()) {
        BoomAt = 0;
        SamSound(SND_BOOM);
        EffectKind = EF_BOOM; EffectStart = now; EffectLen = 140 * 24;
        ShakeUntil = now + 700;
    }
    if (now - last > 27000) { last = now; FaceRefreshHoliday(); DiaryCheck(); }
}
