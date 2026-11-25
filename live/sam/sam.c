/*
 * sam.c - Sam Assistant's window (SAM.EXE, Apex Live). A skinned window of its own drawing:
 * the title banner with Sam's online badge, the menus, the voice controls beside Sam's face,
 * the conversation, the box you type in, and the status bar. See sam.h for the other parts.
 */
#include "sam.h"

SAM_SETTINGS Set;
PAPEX_PROGRAM_ARGS ProgramArgs;
SHWINDOW SamWin;
CHAR LastSpoken[4000];
static LV_SETTINGS Ini;
static PAPXIMAGE IconBig, IconSmall;
static ULONG Owner;                         /* ours, in the speech queue */
static ULONG LastJob;
static ULONG Seed = 0x5A3C9E17;

ULONG SamRandom(ULONG Below)
{
    Seed = Seed * 1664525 + 1013904223 + (ULONG)KeQueryTickCount();
    return Below ? (Seed >> 8) % Below : 0;
}

PCSTR SamName(VOID) { return Set.Name[0] ? Set.Name : "Sam"; }
PCSTR SamModel(VOID) { return Set.Model[0] ? Set.Model : "claude-sonnet-5-5"; }

/* ================================================================ settings (Documents\Apex Live\sam.ini) */
static VOID Hex(PCHAR Out, const ULONG *v, ULONG n) { for (ULONG i = 0; i < n; i++) _snprintf(Out + i * 8, 9, "%08x", v[i]); }
static VOID Unhex(PCSTR In, ULONG *v, ULONG n)
{
    for (ULONG i = 0; i < n && In[i * 8]; i++) {
        ULONG x = 0;
        for (int k = 0; k < 8 && In[i * 8 + k]; k++) { CHAR c = In[i * 8 + k]; x = x * 16 + (ULONG)(c >= 'a' ? c - 'a' + 10 : c >= 'A' ? c - 'A' + 10 : c - '0'); }
        v[i] = x;
    }
}

static VOID GetS(PCSTR Key, PCHAR Out, ULONG Size, PCSTR Def) { strncpy(Out, LvGet(&Ini, Key, Def), Size - 1); Out[Size - 1] = 0; }

static VOID SettingsLoad(VOID)
{
    LvSettingsLoad(&Ini, L"sam.ini");
    GetS("ApiKey", Set.ApiKey, sizeof(Set.ApiKey), "");
    GetS("Model", Set.Model, sizeof(Set.Model), "");
    GetS("Name", Set.Name, sizeof(Set.Name), "");
    GetS("Personality", Set.Personality, sizeof(Set.Personality), "Classic Sam");
    GetS("Custom", Set.Custom, sizeof(Set.Custom), "");
    GetS("UserName", Set.UserName, sizeof(Set.UserName), "");
    GetS("Birthday", Set.Birthday, sizeof(Set.Birthday), "");
    GetS("HomeTown", Set.HomeTown, sizeof(Set.HomeTown), "");
    GetS("Skin", Set.Skin, sizeof(Set.Skin), "Y2K");
    GetS("Voice", Set.Voice, sizeof(Set.Voice), "");
    GetS("DuetVoice", Set.DuetVoice, sizeof(Set.DuetVoice), "");
    GetS("LastDiary", Set.LastDiary, sizeof(Set.LastDiary), "");
    GetS("LastBirthdaySong", Set.LastBirthdaySong, sizeof(Set.LastBirthdaySong), "");
    Set.Rate = CLAMP(LvGetInt(&Ini, "Rate", 0), -10, 10);
    Set.Pitch = CLAMP(LvGetInt(&Ini, "Pitch", 2), 0, 4);
    Set.Autosave = LvGetInt(&Ini, "Autosave", 0) != 0;
    Set.Greet = LvGetInt(&Ini, "Greet", 1) != 0;
    Set.SmartGreet = LvGetInt(&Ini, "SmartGreet", 0) != 0;
    Set.WebSearch = LvGetInt(&Ini, "WebSearch", 0) != 0;
    Set.HolidayFaces = LvGetInt(&Ini, "HolidayFaces", 1) != 0;
    Set.Sounds = LvGetInt(&Ini, "Sounds", 1) != 0;
    Set.Animated = LvGetInt(&Ini, "Animated", 1) != 0;
    Set.Dark = LvGetInt(&Ini, "Dark", 0) != 0;
    Set.Duet = LvGetInt(&Ini, "Duet", 0) != 0;
    Set.Diary = LvGetInt(&Ini, "Diary", 1) != 0;
    Set.Screensaver = LvGetInt(&Ini, "Screensaver", 1) != 0;
    Set.TriviaHigh = LvGetInt(&Ini, "TriviaHigh", 0);
    Unhex(LvGet(&Ini, "Achievements", ""), &Set.Achievements, 1);
    Unhex(LvGet(&Ini, "SkinsUsed", ""), Set.SkinsUsed, 8);
}

VOID SettingsSave(VOID)
{
    LvSet(&Ini, "ApiKey", Set.ApiKey); LvSet(&Ini, "Model", Set.Model); LvSet(&Ini, "Name", Set.Name);
    LvSet(&Ini, "Personality", Set.Personality); LvSet(&Ini, "Custom", Set.Custom); LvSet(&Ini, "UserName", Set.UserName);
    LvSet(&Ini, "Birthday", Set.Birthday); LvSet(&Ini, "HomeTown", Set.HomeTown); LvSet(&Ini, "Skin", Set.Skin);
    LvSet(&Ini, "Voice", Set.Voice); LvSet(&Ini, "DuetVoice", Set.DuetVoice); LvSet(&Ini, "LastDiary", Set.LastDiary);
    LvSet(&Ini, "LastBirthdaySong", Set.LastBirthdaySong);
    LvSetInt(&Ini, "Rate", Set.Rate); LvSetInt(&Ini, "Pitch", Set.Pitch); LvSetInt(&Ini, "Autosave", Set.Autosave);
    LvSetInt(&Ini, "Greet", Set.Greet); LvSetInt(&Ini, "SmartGreet", Set.SmartGreet); LvSetInt(&Ini, "WebSearch", Set.WebSearch);
    LvSetInt(&Ini, "HolidayFaces", Set.HolidayFaces); LvSetInt(&Ini, "Sounds", Set.Sounds); LvSetInt(&Ini, "Animated", Set.Animated);
    LvSetInt(&Ini, "Dark", Set.Dark); LvSetInt(&Ini, "Duet", Set.Duet); LvSetInt(&Ini, "Diary", Set.Diary);
    LvSetInt(&Ini, "Screensaver", Set.Screensaver); LvSetInt(&Ini, "TriviaHigh", Set.TriviaHigh);
    CHAR h[80];
    Hex(h, &Set.Achievements, 1); LvSet(&Ini, "Achievements", h);
    Hex(h, Set.SkinsUsed, 8); LvSet(&Ini, "SkinsUsed", h);
    LvSettingsSave(&Ini);
}

/* ================================================================ the transcript */
#define MAX_LINES 500
typedef struct { int Who; PCHAR Text; } LINE;
static LINE Lines[MAX_LINES];
static ULONG LineCount;
static LONG Scroll;                         /* pixels up from the bottom */
static CHAR StatusText[200] = "Ready.";

VOID Say(int Who, PCSTR Text)
{
    if (LineCount == MAX_LINES) { ExFreePool(Lines[0].Text); memmove(Lines, Lines + 1, sizeof(LINE) * (MAX_LINES - 1)); LineCount--; }
    Lines[LineCount].Who = Who;
    Lines[LineCount].Text = OfcStrDup(Text);
    if (Lines[LineCount].Text) LineCount++;
    Scroll = 0;
    ShInvalidateWindow(&SamWin);
}

VOID TranscriptClear(VOID) { for (ULONG i = 0; i < LineCount; i++) ExFreePool(Lines[i].Text); LineCount = 0; Scroll = 0; }

VOID Status(PCSTR Text) { strncpy(StatusText, Text, sizeof(StatusText) - 1); ShInvalidateWindow(&SamWin); }

/* ================================================================ speech */
static int Voices;                          /* how many the speech service has */
static SPK_VOICE_INFO VoiceInfo[16];

static VOID VoicesRefresh(VOID)
{
    Voices = (int)MIN(SpkVoiceCount(), 16u);
    for (int i = 0; i < Voices; i++) SpkVoiceInfo((ULONG)i, &VoiceInfo[i]);
}

static int VoiceNamed(PCSTR Name)
{
    for (int i = 0; i < Voices; i++) if (!_stricmp(VoiceInfo[i].Name, Name)) return i;
    return -1;
}

int VoiceMain(VOID)
{
    int v = Set.Voice[0] ? VoiceNamed(Set.Voice) : -1;
    if (v < 0) v = VoiceNamed("Microsoft Sam");            /* Sam, if msttsl.exe has been installed */
    if (v < 0) v = (int)SpkDefaultVoice();
    return Voices ? CLAMP(v, 0, Voices - 1) : 0;
}

int VoiceDuet(VOID) { return Set.DuetVoice[0] ? VoiceNamed(Set.DuetVoice) : -1; }

/* pitch: a percent of normal, from semitones */
static int Pct(int Semis)
{
    static const USHORT t[] = { 50, 53, 56, 59, 63, 67, 71, 75, 79, 84, 89, 94, 100, 106, 112, 119, 126, 133, 141, 150, 159, 168, 178, 189, 200 };
    return t[CLAMP(Semis, -12, 12) + 12];
}

static ULONG Queue(int Voice, PCSTR Text, LONG Rate, int Semis)
{
    if (!Owner) Owner = SpkNewOwner();
    if (Voice >= 0 && Voice < Voices && !strncmp(VoiceInfo[Voice].Name, "Microsoft", 9)) Unlock("custom_voice");
    ULONG j = SpkSpeakEx(Owner, (ULONG)MAX(Voice, 0), CLAMP(Rate, -10, 10), 100, Pct(Semis), Text);
    if (j) LastJob = j;
    return j;
}

BOOLEAN Speaking(VOID)
{
    if (!LastJob) return FALSE;
    ULONG s = SpkState(LastJob);
    if (s == SPK_QUEUED || s == SPK_SPEAKING) return TRUE;
    LastJob = 0;
    return FALSE;
}

VOID StopSpeaking(VOID) { if (Owner) SpkPurge(Owner); LastJob = 0; }

static int DuetTurn;
VOID SpeakEx(PCSTR Text, LONG Rate, int PitchStep, BOOLEAN Interrupt)
{
    if (!Text || !Text[0]) return;
    if (Interrupt) StopSpeaking();
    strncpy(LastSpoken, Text, sizeof(LastSpoken) - 1);
    LastSpoken[sizeof(LastSpoken) - 1] = 0;
    int semis = PitchStep * 3;
    int duet = VoiceDuet();
    if (!Set.Duet || duet < 0) { Queue(VoiceMain(), Text, Rate, semis); return; }
    /* a duet: the two voices take alternate sentences */
    Unlock("duet");
    CHAR s[1200];
    for (PCSTR p = Text; *p; ) {
        while (*p == ' ' || *p == '\n' || *p == '\r') p++;
        if (!*p) break;
        ULONG n = 0;
        while (*p && n + 1 < sizeof(s)) {
            CHAR c = *p++;
            s[n++] = c;
            if ((c == '.' || c == '!' || c == '?' || c == '\n') && (*p == ' ' || *p == '\n' || !*p)) break;
        }
        s[n] = 0;
        Queue(DuetTurn++ % 2 ? duet : VoiceMain(), s, Rate, semis);
    }
}

VOID Speak(PCSTR Text) { SpeakEx(Text, Set.Rate, (int)Set.Pitch - 2, TRUE); }
VOID SpeakAs(PCSTR Text, int Voice) { if (Text && Text[0]) Queue(Voice < 0 ? VoiceMain() : Voice, Text, Set.Rate, ((int)Set.Pitch - 2) * 3); }
VOID SingWord(PCSTR Word, LONG Rate, int Semitones) { Queue(VoiceMain(), Word, Rate, ((int)Set.Pitch - 2) * 3 + Semitones); }

/* ================================================================ files */
static WCHAR CurrentFile[260];
static PCHAR PendingImage;                  /* base64 */
static CHAR PendingMedia[16], PendingName[64];
static PCHAR AskText;                       /* the question out with Claude */

static VOID ChatsFolder(PWCHAR Out, ULONG Chars)
{
    WCHAR d[260];
    if (LvDataFolder(L"Sam Assistant", d, ARRAYSIZE(d))) { wcsncpy(Out, d, Chars - 1); Out[Chars - 1] = 0; }
    else Out[0] = 0;
}

static VOID Rebuild(VOID)
{
    TranscriptClear();
    for (ULONG i = 0; i < MessageCount; i++) {
        SAM_MESSAGE *m = &Messages[i];
        if (m->Image) {
            CHAR t[4200];
            _snprintf(t, sizeof(t), "%s\n[a picture]", m->Text);
            Say(m->User ? WHO_YOU : WHO_SAM, t);
        } else Say(m->User ? WHO_YOU : WHO_SAM, m->Text);
    }
}

static VOID Autosave(VOID)
{
    if (!Set.Autosave || !MessageCount) return;
    if (!CurrentFile[0]) {
        WCHAR d[260];
        ChatsFolder(d, ARRAYSIZE(d));
        if (!d[0]) return;
        ShJoinPath(CurrentFile, ARRAYSIZE(CurrentFile), d, L"Autosave.samchat");
    }
    ChatSave(CurrentFile);
}

static VOID SaveTo(PVOID Ctx, PCWSTR Path)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (!Path) return;
    wcsncpy(CurrentFile, Path, ARRAYSIZE(CurrentFile) - 1);
    if (!OfcHasExt(CurrentFile, L".samchat") && wcslen(CurrentFile) + 9 < ARRAYSIZE(CurrentFile)) wcscat(CurrentFile, L".samchat");
    Status(ChatSave(CurrentFile) ? "Conversation saved." : "The conversation couldn't be saved.");
}

static VOID SaveAs(VOID)
{
    WCHAR d[260];
    ChatsFolder(d, ARRAYSIZE(d));
    ShFileDialogEx(&SamWin, TRUE, "Save conversation", d, L"Conversation.samchat", L".samchat", "Sam Assistant conversations (.samchat)", SaveTo, NULL);
}

static VOID OpenFrom(PVOID Ctx, PCWSTR Path)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (!Path) return;
    CHAR err[160];
    if (!ChatLoad(Path, err, sizeof(err))) { Say(WHO_ERROR, err); return; }
    wcsncpy(CurrentFile, Path, ARRAYSIZE(CurrentFile) - 1);
    StopSpeaking();
    Rebuild();
    Status("Conversation opened.");
}

static VOID ExportTo(PVOID Ctx, PCWSTR Path)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (!Path) return;
    OFC_BUF b = { 0 };
    OfcPrintf(&b, "Sam Assistant conversation\r\n\r\n");
    for (ULONG i = 0; i < LineCount; i++) {
        PCSTR who = Lines[i].Who == WHO_YOU ? "You" : Lines[i].Who == WHO_SAM ? SamName() : Lines[i].Who == WHO_ERROR ? "Error" : "Note";
        OfcPrintf(&b, "%s: ", who);
        for (PCSTR p = Lines[i].Text; *p; p++) { if (*p == '\n') OfcPuts(&b, "\r\n"); else OfcPut(&b, p, 1); }
        OfcPuts(&b, "\r\n\r\n");
    }
    Status(LvWriteFile(Path, &b) ? "Conversation exported." : "The conversation couldn't be exported.");
    OfcBufFree(&b);
}

static VOID NewChat(VOID)
{
    if (ChatBusy()) return;
    StopSpeaking();
    ChatReset();
    TranscriptClear();
    CurrentFile[0] = 0;
    HangmanQuit();
    TriviaOn = FALSE;
    StoryOn = FALSE;
    Status("New chat. Say hello!");
}

static VOID PictureFrom(PVOID Ctx, PCWSTR Path)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (!Path) return;
    PCSTR media = OfcHasExt(Path, L".jpg") || OfcHasExt(Path, L".jpeg") ? "image/jpeg" : OfcHasExt(Path, L".png") ? "image/png" :
                  OfcHasExt(Path, L".gif") ? "image/gif" : OfcHasExt(Path, L".webp") ? "image/webp" : NULL;
    if (!media) { Say(WHO_ERROR, "Sam can look at JPEG, PNG, GIF and WebP pictures."); return; }
    PUCHAR d;
    ULONG n;
    if (!NT_SUCCESS(IoReadWholeFile(Path, (PVOID *)&d, &n))) { Say(WHO_ERROR, "That picture couldn't be read."); return; }
    if (n > 3700000) { ExFreePool(d); Say(WHO_ERROR, "That picture is too big to send (keep it under about 3.5 MB)."); return; }
    OFC_BUF b = { 0 };
    Base64Encode(&b, d, n);
    OfcPut(&b, "", 1);
    ExFreePool(d);
    if (b.Failed) { OfcBufFree(&b); return; }
    if (PendingImage) ExFreePool(PendingImage);
    PendingImage = b.Data;
    strcpy(PendingMedia, media);
    OfcLeafUtf8(Path, PendingName, sizeof(PendingName));
    ShInvalidateWindow(&SamWin);
}

/* ================================================================ talking to Sam */
VOID Ask(PCSTR Text)
{
    if (ChatBusy() || !Text[0]) return;
    Unlock("first_words");
    TIME_FIELDS t;
    if (HalQueryRealTimeClock(&t) && t.Hour >= 2 && t.Hour < 5) Unlock("night_owl");
    if (!PendingImage && FunHandle(Text)) { Autosave(); return; }
    if (!Set.ApiKey[0]) {
        Say(WHO_YOU, Text);
        Say(WHO_ERROR, "No Claude API key yet. Paste yours in Settings > Preferences (you get one from the Claude Console, platform.claude.com).");
        PrefsOpen(TRUE);
        return;
    }
    if (PendingImage) {
        CHAR shown[4200];
        _snprintf(shown, sizeof(shown), "%s\n[picture: %s]", Text, PendingName);
        Say(WHO_YOU, shown);
        Unlock("show_and_tell");
    } else Say(WHO_YOU, Text);
    ChatAdd(TRUE, Text, PendingImage, PendingImage ? PendingMedia : NULL);
    if (PendingImage) { ExFreePool(PendingImage); PendingImage = NULL; }
    if (!ChatSend()) { ChatDropLast(); Say(WHO_ERROR, "Couldn't start talking to Claude."); return; }
    if (AskText) ExFreePool(AskText);
    AskText = OfcStrDup(Text);
    Status("Thinking...");
}

static VOID Answered(int Purpose, BOOLEAN Ok, PCHAR Text)
{
    switch (Purpose) {
    case ASK_CHAT:
        if (Ok) {
            ChatAdd(FALSE, Text, NULL, NULL);
            Say(WHO_SAM, Text);
            Speak(Text);
            Status("Ready.");
            Autosave();
            DiaryLog(AskText ? AskText : "", Text);
            StoryCapture(AskText ? AskText : "", Text);
            if (MessageCount >= 100) Unlock("chatterbox");
        } else {
            ChatDropLast();
            Say(WHO_ERROR, Text);
            SamSound(SND_ERROR);
            Status("Something went wrong. See the message above.");
        }
        break;
    case ASK_TRIVIA:
        if (Ok) TriviaAnswer(Text);
        else { CHAR m[400]; _snprintf(m, sizeof(m), "Couldn't set up trivia night: %s", Text); Say(WHO_ERROR, m); Status("Something went wrong. See the message above."); }
        break;
    case ASK_HELLO: GreetAnswer(Text, Ok); break;
    case ASK_DIARY:
        if (Ok) DiaryAnswer(Text);
        else { CHAR m[400]; _snprintf(m, sizeof(m), "Couldn't write the diary: %s", Text); Say(WHO_ERROR, m); }
        break;
    }
}

/* ================================================================ the window's parts */
enum {
    E_CAPTION = EL_FIRST, E_MIN, E_MAX, E_CLOSE, E_GRIP,
    E_MENU = 20,                            /* + 0..5 */
    E_VOICE = 30, E_RATE, E_PITCH, E_DUET, E_DUETVOICE, E_STOP, E_NEW, E_FACE,
    E_LOG = 40, E_INPUT, E_SEND, E_IMAGE, E_REMOVE, E_TOAST,
};
static PCSTR const MenuNames[] = { "File", "Voice", "View", "Games", "Settings", "Help" };
typedef struct {
    RECT Inner, Banner, Min, Max, Close, MenuBar, Menu[6], Group, Voice, Rate, Pitch, Duet, DuetVoice, Stop, New, Face;
    RECT Log, Attach, Remove, Input, Send, Image, StatusBar, Grip;
} LAYOUT;

static VOID Layout(RECT r, LAYOUT *L)
{
    memset(L, 0, sizeof(*L));
    L->Inner = InflateRectR(r, -7);
    RECT in = L->Inner;
    L->Banner = MakeRect(in.left, in.top, in.right - in.left, 38);
    LONG cy = L->Banner.top + 8;
    L->Close = MakeRect(L->Banner.right - 32, cy, 24, 22);
    L->Max = MakeRect(L->Close.left - 28, cy, 24, 22);
    L->Min = MakeRect(L->Max.left - 28, cy, 24, 22);
    L->MenuBar = MakeRect(in.left, L->Banner.bottom + 4, in.right - in.left, 22);
    LONG x = in.left + 4;
    for (int i = 0; i < 6; i++) { LONG w = FontMeasure(Apxw.FontUi, MenuNames[i]) + 16; L->Menu[i] = MakeRect(x, L->MenuBar.top, w, 22); x += w; }
    LONG top = L->MenuBar.bottom + 6;
    L->Face = MakeRect(in.right - 4 - 92, top, 92, 72);
    L->Group = MakeRect(in.left + 2, top, L->Face.left - 10 - in.left - 2, 72);
    LONG gx = L->Group.left + 10, y1 = top + 14, y2 = top + 44;
    L->Voice = MakeRect(gx + 44, y1, 180, 22);
    L->Rate = MakeRect(L->Voice.right + 58, y1, 90, 22);
    L->Pitch = MakeRect(L->Rate.right + 48, y1, 70, 22);
    L->Duet = MakeRect(gx, y2 + 4, 80, 16);
    L->DuetVoice = MakeRect(gx + 86, y2, 160, 22);
    L->Stop = MakeRect(L->DuetVoice.right + 14, y2, 100, 22);
    L->New = MakeRect(L->Stop.right + 8, y2, 90, 22);
    L->StatusBar = MakeRect(in.left, in.bottom - 20, in.right - in.left, 20);
    L->Input = MakeRect(in.left + 2, L->StatusBar.top - 6 - 48, in.right - in.left - 2 - 196, 48);
    L->Send = MakeRect(L->Input.right + 8, L->Input.top, 90, 48);
    L->Image = MakeRect(L->Send.right + 6, L->Input.top, 90, 48);
    LONG logBottom = L->Input.top - 6;
    if (PendingImage) {
        L->Attach = MakeRect(in.left + 2, logBottom - 30, in.right - in.left - 4, 28);
        L->Remove = MakeRect(L->Attach.right - 86, L->Attach.top + 3, 80, 22);
        logBottom = L->Attach.top - 4;
    }
    L->Log = MakeRect(in.left + 2, top + 80, in.right - in.left - 4, logBottom - top - 80);
    L->Grip = MakeRect(r.right - 16, r.bottom - 16, 16, 16);
}

static OFC_TEXT Compose;
static BOOLEAN ComposeFocus = TRUE;

static LONG LineHeight(LINE *l, LONG Width)
{
    PCSTR who = l->Who == WHO_YOU ? "You: " : l->Who == WHO_ERROR ? "Error: " : l->Who == WHO_NOTE ? "" : "Sam: ";
    LONG hw = FontMeasure(Apxw.FontUiBold, who);
    LONG h = ShDrawWrapped(NULL, Apxw.FontUi, 0, 0, Width - hw, l->Text, 0, 200);
    return h + 12;
}

static VOID PaintLog(PSURFACE s, RECT r)
{
    ULONG back = SkinDark ? 0xFF1A1B1F : 0xFFFFFFFF, ink = SkinDark ? 0xFFE6E6E6 : 0xFF141414;
    ULONG accent = SkinColor(&Skin()->B[B_ACCENT]) | 0xFF000000, cap = SkinColor(&Skin()->B[B_CAPSULE]) | 0xFF000000;
    GdiFillRect(s, r, back);
    GdiRoundFrame(s, r, 2, SkinDark ? 0xFF505058 : 0xFFA0A8B4);
    RECT clip = s->Clip, in = InflateRectR(r, -2), cl;
    if (!IntersectRect(&cl, &clip, &in)) return;
    GdiSetClip(s, &cl);
    LONG width = r.right - r.left - 28;
    LONG y = r.bottom - 6 + Scroll;
    ULONG band = SkinDark ? SkinMix(0xFF1A1B1F, cap, 40) : SkinMix(0xFFFFFFFF, cap, 22);
    ULONG errBand = SkinDark ? 0xFF3A1E1E : 0xFFFDECEC;
    ULONG samName = SkinReadable(SkinMix(cap, 0xFF000000, SkinDark ? 0 : 40), band), youName = SkinDark ? 0xFF8FC8FF : 0xFF1F5FBF;
    UNREFERENCED_PARAMETER(accent);
    for (ULONG i = LineCount; i-- > 0 && y > r.top; ) {
        LINE *l = &Lines[i];
        LONG h = LineHeight(l, width);
        y -= h;
        if (y > r.bottom) continue;
        RECT row = MakeRect(r.left + 6, y, r.right - r.left - 12, h - 4);
        if (l->Who == WHO_SAM) GdiRoundRect(s, row, 4, band, band);
        else if (l->Who == WHO_ERROR) GdiRoundRect(s, row, 4, errBand, errBand);
        PCSTR who = l->Who == WHO_YOU ? "You: " : l->Who == WHO_ERROR ? "Error: " : l->Who == WHO_NOTE ? "" : NULL;
        CHAR name[48];
        if (!who) { _snprintf(name, sizeof(name), "%s: ", SamName()); who = name; }
        ULONG nc = l->Who == WHO_YOU ? youName : l->Who == WHO_ERROR ? 0xFFC0302A : samName;
        LONG base = y + 4 + Apxw.FontUi->Ascent;
        LONG hw = FontDraw(s, Apxw.FontUiBold, row.left + 8, base, who, nc);
        ShDrawWrapped(s, Apxw.FontUi, row.left + 8 + hw, base, width - hw, l->Text, ink, 200);
    }
    GdiSetClip(s, &clip);
}

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT r)
{
    const SAM_SKIN *k = Skin();
    LAYOUT L;
    Layout(r, &L);
    ULONG now = (ULONG)KeQueryTickCount();
    /* the shell and the body */
    if (SkinDark) GdiRoundRect(s, r, k->ShellR, SkinC(B_SHELL), SkinC(B_SHELL));
    else SkinFill(s, r, k->ShellR, &k->B[B_SHELL]);
    GdiRoundFrame(s, r, k->ShellR, 0x80000000);
    RECT body = InflateRectR(r, -5);
    if (SkinDark) GdiRoundRect(s, body, MAX(k->ShellR - 4, 0), SkinC(B_BODY), SkinC(B_BODY));
    else SkinFill(s, body, MAX(k->ShellR - 4, 0), &k->B[B_BODY]);
    /* the banner */
    SkinBanner(s, L.Banner, now);
    ULONG title = SkinColor(&k->B[B_TITLE]) | 0xFF000000;
    if (IconSmall) GdiDrawImage(s, IconSmall, L.Banner.left + 12, L.Banner.top + 11, 255);
    FontDraw(s, Apxw.FontUiBold, L.Banner.left + 36, L.Banner.top + 24, "Sam Assistant", title);
    /* the online badge: it blinks (the "pulse" effect) */
    LONG bx = L.Banner.left + 44 + FontMeasure(Apxw.FontUiBold, "Sam Assistant");
    BOOLEAN pulse = FALSE;
    for (int i = 0; i < k->FxCount; i++) if (k->Fx[i].Kind == FX_PULSE) pulse = TRUE;
    BOOLEAN lit = !SkinAnimated || !pulse || (now / 800) % 2 == 0;
    ULONG acc = SkinColor(&k->B[B_ACCENT]) | 0xFF000000;
    GdiRoundRect(s, MakeRect(bx, L.Banner.top + 13, 54, 14), 7, lit ? acc : SkinMix(acc, 0xFF000000, 120), lit ? acc : SkinMix(acc, 0xFF000000, 120));
    FontDraw(s, Apxw.FontSmall, bx + 9, L.Banner.top + 24, "ONLINE", SkinReadable(0xFF000000, acc));
    SkinOrb(s, L.Min, 0, w->Hot == E_MIN, w->Pressed == E_MIN);
    SkinOrb(s, L.Max, 1, w->Hot == E_MAX, w->Pressed == E_MAX);
    SkinOrb(s, L.Close, 2, w->Hot == E_CLOSE, w->Pressed == E_CLOSE);
    /* the menus */
    ULONG text = SkinC(B_TEXT), body0 = SkinC(B_BODY);
    for (int i = 0; i < 6; i++) {
        if (w->Hot == E_MENU + i) GdiRoundRect(s, L.Menu[i], 3, SkinMix(body0, acc, 90), SkinMix(body0, acc, 70));
        FontDraw(s, Apxw.FontUi, L.Menu[i].left + 8, L.Menu[i].top + 16, MenuNames[i], text);
    }
    if (SaverOn) { RECT all = MakeRect(L.Inner.left, L.MenuBar.bottom + 2, L.Inner.right - L.Inner.left, L.StatusBar.bottom - L.MenuBar.bottom - 2); SaverPaint(s, all); return; }
    /* the voice controls */
    GdiRoundFrame(s, L.Group, 3, SkinMix(body0, 0xFF000000, 70));
    GdiFillRect(s, MakeRect(L.Group.left + 8, L.Group.top - 1, FontMeasure(Apxw.FontSmall, "Voice") + 8, 3), body0);
    FontDraw(s, Apxw.FontSmall, L.Group.left + 12, L.Group.top + 4, "Voice", text);
    FontDraw(s, Apxw.FontUi, L.Group.left + 10, L.Voice.top + 16, "Voice:", text);
    SkinDrop(s, L.Voice, Voices ? VoiceInfo[VoiceMain()].Name : "(no voices)", w->Hot == E_VOICE);
    FontDraw(s, Apxw.FontUi, L.Voice.right + 10, L.Voice.top + 16, "Speed:", text);
    SkinSlider(s, L.Rate, Set.Rate, -10, 10, w->Hot == E_RATE);
    FontDraw(s, Apxw.FontUi, L.Rate.right + 8, L.Rate.top + 16, "Pitch:", text);
    SkinSlider(s, L.Pitch, Set.Pitch, 0, 4, w->Hot == E_PITCH);
    SkinCheck(s, L.Duet.left, L.Duet.top + 1, Set.Duet, w->Hot == E_DUET);
    FontDraw(s, Apxw.FontUi, L.Duet.left + 18, L.Duet.top + 13, "Duet with:", text);
    int dv = VoiceDuet();
    SkinDrop(s, L.DuetVoice, dv >= 0 ? VoiceInfo[dv].Name : "(pick a voice)", w->Hot == E_DUETVOICE);
    SkinButton(s, L.Stop, "Stop talking", w->Hot == E_STOP, w->Pressed == E_STOP, !Speaking());
    SkinButton(s, L.New, "New chat", w->Hot == E_NEW, w->Pressed == E_NEW, ChatBusy());
    FacePaint(s, L.Face, acc, 0xFF10161C, SkinColor(&k->B[B_SHELL]) | 0xFF000000);
    /* the conversation */
    PaintLog(s, L.Log);
    EffectsPaint(s, L.Log);
    if (PendingImage) {
        GdiRoundRect(s, L.Attach, 4, SkinMix(body0, acc, 50), SkinMix(body0, acc, 50));
        CHAR t[120];
        _snprintf(t, sizeof(t), "Picture attached: %s (it goes with your next message)", PendingName);
        FontDrawFit(s, Apxw.FontUi, L.Attach.left + 10, L.Attach.top + 19, t, SkinReadable(text, SkinMix(body0, acc, 50)), L.Remove.left - L.Attach.left - 20);
        SkinButton(s, L.Remove, "Remove", w->Hot == E_REMOVE, w->Pressed == E_REMOVE, FALSE);
    }
    /* typing */
    RECT ib = L.Input;
    GdiFillRect(s, ib, SkinDark ? 0xFF2A2B30 : 0xFFFFFFFF);
    GdiRoundFrame(s, ib, Skin()->Theme == THEME_LUNA ? 2 : 0, ComposeFocus ? acc : (SkinDark ? 0xFF606068 : 0xFF7F9DB9));
    Compose.Color = SkinDark ? 0xFFECECEC : 0xFF000000;
    OfcTextPaint(&Compose, s, InflateRectR(ib, -5), ComposeFocus && ShIsActive(w), (now / 530) % 2 == 0);
    if (!Compose.Len && !ComposeFocus) FontDraw(s, Apxw.FontUi, ib.left + 8, ib.top + 20, "Type a message and press Enter", 0xFF909090);
    SkinButton(s, L.Send, "Send", w->Hot == E_SEND, w->Pressed == E_SEND, ChatBusy());
    SkinButton(s, L.Image, "Picture...", w->Hot == E_IMAGE, w->Pressed == E_IMAGE, ChatBusy());
    /* the status bar */
    FontDrawFit(s, Apxw.FontSmall, L.StatusBar.left + 6, L.StatusBar.top + 14, StatusText, text, L.StatusBar.right - L.StatusBar.left - 140);
    if (Speaking()) {
        CHAR t[64];
        _snprintf(t, sizeof(t), "%s is talking...", SamName());
        LONG tw = FontMeasure(Apxw.FontSmall, t);
        FontDraw(s, Apxw.FontSmall, L.StatusBar.right - tw - 22, L.StatusBar.top + 14, t, text);
    }
    for (int i = 0; i < 3; i++) GdiLine(s, r.right - 6 - i * 4, r.bottom - 6, r.right - 6, r.bottom - 6 - i * 4, 0x80000000);
    /* an achievement, for a few seconds */
    if (ToastWhich >= 0 && (LONG)(ToastUntil - now) > 0) {
        const SAM_ACHIEVEMENT *a = &Achievements[ToastWhich];
        LONG tw = MAX(FontMeasure(Apxw.FontUiBold, a->Title), FontMeasure(Apxw.FontSmall, a->Text)) + 40;
        RECT t = MakeRect(L.Log.right - tw - 12, L.Log.bottom - 76, tw, 64);
        SkinFill(s, t, 8, &k->B[B_CAPSULE]);
        GdiRoundFrame(s, t, 8, acc);
        GdiRoundFrame(s, InflateRectR(t, -1), 7, acc);
        FontDraw(s, Apxw.FontSmall, t.left + 14, t.top + 18, "Achievement unlocked!", title);
        FontDraw(s, Apxw.FontUiBold, t.left + 14, t.top + 38, a->Title, title);
        FontDraw(s, Apxw.FontSmall, t.left + 14, t.top + 55, a->Text, title);
    }
}

static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT r)
{
    UNREFERENCED_PARAMETER(w);
    LAYOUT L;
    Layout(r, &L);
    if (SaverOn) return E_LOG;
#define HIT(R, id) if (PtInRect(&L.R, x, y)) return id
    HIT(Close, E_CLOSE); HIT(Max, E_MAX); HIT(Min, E_MIN);
    HIT(Banner, E_CAPTION);
    for (int i = 0; i < 6; i++) if (PtInRect(&L.Menu[i], x, y)) return E_MENU + i;
    HIT(Voice, E_VOICE); HIT(Rate, E_RATE); HIT(Pitch, E_PITCH); HIT(Duet, E_DUET); HIT(DuetVoice, E_DUETVOICE);
    HIT(Stop, E_STOP); HIT(New, E_NEW); HIT(Face, E_FACE);
    if (PendingImage) HIT(Remove, E_REMOVE);
    HIT(Input, E_INPUT); HIT(Send, E_SEND); HIT(Image, E_IMAGE); HIT(Log, E_LOG); HIT(Grip, E_GRIP);
#undef HIT
    return E_CAPTION + 100;                  /* the frame: drags the window too */
}

/* ================================================================ menus */
enum {
    C_NEW = 100, C_OPEN, C_SAVE, C_SAVEAS, C_EXPORT, C_EXIT,
    C_STOP = 120, C_READ, C_READCLIP, C_SAVEAUDIO,
    C_SKINS = 140, C_ANIMATED, C_DARK, C_TROPHIES, C_DIARY, C_DIARYFOLDER,
    C_HANGMAN = 160, C_20Q_SAM, C_20Q_YOU, C_TRIVIA, C_STORY, C_SING, C_SURPRISE, C_QUITHANG, C_QUITTRIVIA, C_FINISHSTORY,
    C_AUTOSAVE = 180, C_CANCELREM, C_EGGS, C_NOTEBOOK, C_PREFS,
    C_SECRETS = 200, C_ABOUT,
    C_VOICE = 300,                          /* + voice */
    C_DUETVOICE = 340,
};

static VOID ShowMenu(int Which, RECT At)
{
    static SH_MENU_ITEM m[16];
    ULONG n = 0;
#define ITEM(t, c) (m[n++] = (SH_MENU_ITEM){ t, c, FALSE, FALSE, NULL, 0, FALSE, FALSE })
#define SEP() (m[n++] = (SH_MENU_ITEM){ NULL, 0 })
    switch (Which) {
    case 0: ITEM("New chat\tCtrl+N", C_NEW); ITEM("Open conversation...\tCtrl+O", C_OPEN); SEP(); ITEM("Save conversation\tCtrl+S", C_SAVE);
            ITEM("Save conversation as...", C_SAVEAS); ITEM("Export as text...", C_EXPORT); SEP(); ITEM("Exit", C_EXIT); break;
    case 1: ITEM("Stop talking\tEsc", C_STOP); SEP(); ITEM("Read text aloud...", C_READ); ITEM("Read clipboard aloud", C_READCLIP);
            ITEM("Save last reply as audio...", C_SAVEAUDIO); break;
    case 2: ITEM("Skins...", C_SKINS); ITEM("Animated skins", C_ANIMATED); m[n - 1].Checked = SkinAnimated; ITEM("Dark mode\tCtrl+D", C_DARK); m[n - 1].Checked = SkinDark;
            SEP(); ITEM("Trophy room...", C_TROPHIES); SEP(); ITEM("Read today's diary now", C_DIARY); ITEM("Open the diary folder", C_DIARYFOLDER); break;
    case 3: ITEM("Hangman", C_HANGMAN); ITEM("20 Questions: Sam guesses", C_20Q_SAM); ITEM("20 Questions: you guess", C_20Q_YOU); ITEM("Trivia night", C_TRIVIA);
            ITEM("Story time", C_STORY); ITEM("Sing-along...", C_SING); ITEM("Surprise me (a random easter egg)", C_SURPRISE); SEP();
            ITEM("Give up on hangman", C_QUITHANG); m[n - 1].Disabled = !HangmanOn; ITEM("Stop the trivia", C_QUITTRIVIA); m[n - 1].Disabled = !TriviaOn;
            ITEM("Finish the story (the end)", C_FINISHSTORY); m[n - 1].Disabled = !StoryOn; break;
    case 4: ITEM("Autosave after every reply", C_AUTOSAVE); m[n - 1].Checked = Set.Autosave; SEP(); ITEM("Cancel all reminders and timers", C_CANCELREM); SEP();
            ITEM("Easter eggs (opens eggs.txt)", C_EGGS); ITEM("Memory notebook (opens memory.txt)", C_NOTEBOOK); ITEM("Preferences...", C_PREFS); break;
    case 5: ITEM("Secrets...", C_SECRETS); SEP(); ITEM("About Sam Assistant...", C_ABOUT); break;
    }
#undef ITEM
#undef SEP
    ShShowPopupMenu(&SamWin, m, n, At.left, At.bottom);
}

static VOID VoiceMenu(RECT At, BOOLEAN Duet)
{
    static SH_MENU_ITEM m[17];
    static CHAR names[16][48];
    VoicesRefresh();
    ULONG n = 0;
    int cur = Duet ? VoiceDuet() : VoiceMain();
    for (int i = 0; i < Voices; i++) {
        strcpy(names[i], VoiceInfo[i].Name);
        m[n++] = (SH_MENU_ITEM){ names[i], (Duet ? C_DUETVOICE : C_VOICE) + i, FALSE, i == cur, NULL, 0, TRUE, FALSE };
    }
    ShShowPopupMenu(&SamWin, m, n, At.left, At.bottom);
}

static VOID OpenInNotepad(PCWSTR Path)
{
    CHAR p[300], cmd[340];
    ShUtf16ToUtf8(p, sizeof(p), Path, (ULONG)wcslen(Path));
    _snprintf(cmd, sizeof(cmd), "notepad \"%s\"", p);
    ShLaunch(cmd);
}

static VOID Question(PCSTR Text) { if (!ChatBusy()) { Unlock("game_night"); Ask(Text); } }

static VOID SaveAudioTo(PVOID Ctx, PCWSTR Path)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (!Path || !LastSpoken[0]) return;
    ULONG rate = 16000, n = SpkRender((ULONG)VoiceMain(), Set.Rate, LastSpoken, NULL, 0, &rate);
    if (!n) { Say(WHO_ERROR, "That voice couldn't be recorded."); return; }
    OFC_BUF b = { 0 };
    UCHAR h[44];
    memcpy(h, "RIFF", 4); *(PULONG)(h + 4) = 36 + n * 2; memcpy(h + 8, "WAVEfmt ", 8); *(PULONG)(h + 16) = 16;
    *(PUSHORT)(h + 20) = 1; *(PUSHORT)(h + 22) = 1; *(PULONG)(h + 24) = rate; *(PULONG)(h + 28) = rate * 2;
    *(PUSHORT)(h + 32) = 2; *(PUSHORT)(h + 34) = 16; memcpy(h + 36, "data", 4); *(PULONG)(h + 40) = n * 2;
    OfcPut(&b, (PCSTR)h, 44);
    PSHORT pcm = OfcAlloc(n * 2 + 2);
    if (pcm) { SpkRender((ULONG)VoiceMain(), Set.Rate, LastSpoken, pcm, n, &rate); OfcPut(&b, (PCSTR)pcm, n * 2); ExFreePool(pcm); }
    Status(!b.Failed && LvWriteFile(Path, &b) ? "Saved the last reply as a .wav file." : "The sound couldn't be saved.");
    OfcBufFree(&b);
}

static VOID MenuCommand(PSHWINDOW w, int c)
{
    WCHAR d[260];
    if (c >= C_VOICE && c < C_VOICE + 16) { strcpy(Set.Voice, VoiceInfo[c - C_VOICE].Name); SettingsSave(); SpeakAs("Hello!", -1); ShInvalidateWindow(w); return; }
    if (c >= C_DUETVOICE && c < C_DUETVOICE + 16) { strcpy(Set.DuetVoice, VoiceInfo[c - C_DUETVOICE].Name); Set.Duet = TRUE; SettingsSave(); ShInvalidateWindow(w); return; }
    switch (c) {
    case C_NEW: NewChat(); break;
    case C_OPEN: ChatsFolder(d, ARRAYSIZE(d)); ShFileDialogEx(w, FALSE, "Open conversation", d, NULL, L".samchat", "Sam Assistant conversations (.samchat)", OpenFrom, NULL); break;
    case C_SAVE: if (CurrentFile[0]) SaveTo(NULL, CurrentFile); else SaveAs(); break;
    case C_SAVEAS: SaveAs(); break;
    case C_EXPORT: ChatsFolder(d, ARRAYSIZE(d)); ShFileDialogEx(w, TRUE, "Export conversation", d, L"Conversation.txt", L".txt", "Text files (.txt)", ExportTo, NULL); break;
    case C_EXIT: ShRequestClose(w); break;
    case C_STOP: StopSpeaking(); break;
    case C_READ: ReadAloudOpen(); break;
    case C_READCLIP: {
        ULONG n = 0;
        PCSTR t = ShGetClipboardText(&n);
        if (!t || !n) { Status("There's no text on the clipboard."); break; }
        PCHAR copy = OfcStrDupN(t, MIN(n, 3999u));
        Unlock("read_aloud");
        Speak(copy);
        ExFreePool(copy);
        break;
    }
    case C_SAVEAUDIO:
        if (!LastSpoken[0]) { Status("Sam hasn't said anything yet."); break; }
        ChatsFolder(d, ARRAYSIZE(d));
        ShFileDialogEx(w, TRUE, "Save last reply as audio", d, L"Sam.wav", L".wav", "Sound files (.wav)", SaveAudioTo, NULL);
        break;
    case C_SKINS: SkinsOpen(); break;
    case C_ANIMATED: SkinAnimated = Set.Animated = !Set.Animated; SettingsSave(); break;
    case C_DARK: SkinDark = Set.Dark = !Set.Dark; if (SkinDark) Unlock("dark_side"); SettingsSave(); break;
    case C_TROPHIES: TrophiesOpen(); break;
    case C_DIARY: DiaryNow(); break;
    case C_DIARYFOLDER: {
        WCHAR p[260];
        if (LvDataFolder(L"Sam Assistant\\diary", p, ARRAYSIZE(p))) { CHAR a[300], cmd[340]; ShUtf16ToUtf8(a, sizeof(a), p, (ULONG)wcslen(p)); _snprintf(cmd, sizeof(cmd), "explorer \"%s\"", a); ShLaunch(cmd); }
        break;
    }
    case C_HANGMAN: Hangman(); break;
    case C_20Q_SAM: Question("Let's play 20 Questions. I'm thinking of something. Ask me yes or no questions, one at a time, and try to guess what it is in 20 "
                             "questions or fewer. Keep count of how many you've asked. Go ahead with your first question."); break;
    case C_20Q_YOU: Question("Let's play 20 Questions the other way round. Think of a well-known thing, animal, person or place and keep it secret. I'll ask yes "
                             "or no questions and you answer honestly, keeping count. If I haven't got it after 20, tell me what it was. Let me know when you've got one in mind."); break;
    case C_TRIVIA: Trivia(); break;
    case C_STORY: Story(); break;
    case C_SING: SingAlongOpen(); break;
    case C_SURPRISE: Surprise(); break;
    case C_QUITHANG: HangmanQuit(); break;
    case C_QUITTRIVIA: TriviaQuit(); break;
    case C_FINISHSTORY: StoryFinish(); break;
    case C_AUTOSAVE: Set.Autosave = !Set.Autosave; SettingsSave(); if (Set.Autosave) Autosave(); break;
    case C_CANCELREM: RemindersCancel(); Status("All reminders and timers are cancelled."); break;
    case C_EGGS: { WCHAR p[260]; OfcToWide(p, ARRAYSIZE(p), EggsPath(), (ULONG)strlen(EggsPath())); OpenInNotepad(p); break; }
    case C_NOTEBOOK: {
        HANDLE h;
        if (!NT_SUCCESS(ZwOpenFile(&h, NotebookPath(), 0))) {
            static const CHAR head[] = "# Sam's memory notebook. One thing per line; lines starting with # are ignored.\r\n"
                                       "# Sam is told everything here with every message, so keep it short and sweet.\r\n"
                                       "# Write from your point of view, e.g.:  My dog is called Biscuit\r\n";
            IoWriteWholeFile(NotebookPath(), (PVOID)head, sizeof(head) - 1);
        } else ZwClose(h);
        OpenInNotepad(NotebookPath());
        break;
    }
    case C_PREFS: PrefsOpen(FALSE); break;
    case C_SECRETS: {
        static PCSTR const ok[] = { "OK" };
        CHAR t[600];
        _snprintf(t, sizeof(t), "Sam knows a few tricks. Some phrases make him do things: try mentioning a ROFLCopter, a double rainbow or a self destruct.\n\n"
                  "You've found %u of %u easter eggs so far. Add your own in Settings > Easter eggs.\n\n"
                  "Say \"remind me in ten minutes to ...\" or \"set a timer for five minutes\" for reminders, and \"remember that ...\" for things Sam should always know.",
                  EggsFoundCount(), EggsTotal());
        ShMessageBox(w, "Secrets", t, MB_ICON_INFO, ok, 1, 0, 0, NULL, NULL);
        break;
    }
    case C_ABOUT: {
        static PCSTR const ok[] = { "OK" };
        CHAR t[700];
        ULONG got = 0;
        for (ULONG i = 0; i < AchievementCount; i++) if (Set.Achievements & (1u << i)) got++;
        _snprintf(t, sizeof(t), "Sam Assistant 1.0 for Apex Live\n\nA talking desktop assistant from another era: Claude does the thinking (model: %s), "
                  "and the classic voices do the talking. Install your msttsl.exe on ApexOS for Microsoft Sam, Mike and Mary.\n\n"
                  "Skin: %s. Achievements: %u of %u. Easter eggs found: %u of %u.\n\nMade by Apex Studios; ported from the Windows version.",
                  SamModel(), Skin()->Name, got, AchievementCount, EggsFoundCount(), EggsTotal());
        ShMessageBox(w, "About Sam Assistant", t, MB_ICON_INFO, ok, 1, 0, 0, NULL, NULL);
        break;
    }
    }
    ShInvalidateWindow(w);
}

/* ================================================================ input */
static VOID SendCompose(VOID)
{
    if (!Compose.Len || ChatBusy()) return;
    PCHAR t = OfcStrDupN(Compose.Text, MIN(Compose.Len, 4000u));
    OfcTextSet(&Compose, "", 0);
    if (t) { Ask(t); ExFreePool(t); }
}

static VOID Minimize(PSHWINDOW w) { w->Minimized = TRUE; ShInvalidateWindow(w); ShInvalidateTaskbar(); }

static VOID ToggleMax(PSHWINDOW w)
{
    ShInvalidateWindow(w);
    if (w->Maximized) { w->Rect = w->Restore; w->Maximized = FALSE; }
    else { w->Restore = w->Rect; w->Rect = ShWorkArea(); w->Maximized = TRUE; }
    ShInvalidateWindow(w);
}

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    LAYOUT L;
    Layout(w->Rect, &L);
    SaverWake();
    if (id != E_INPUT && id != E_SEND) ComposeFocus = id == E_LOG ? ComposeFocus : FALSE;
    switch (id) {
    case E_CLOSE: ShRequestClose(w); return;
    case E_MIN: Minimize(w); return;
    case E_MAX: ToggleMax(w); return;
    case E_CAPTION: if (Dbl) ToggleMax(w); break;
    case E_VOICE: VoiceMenu(L.Voice, FALSE); break;
    case E_DUETVOICE: VoiceMenu(L.DuetVoice, TRUE); break;
    case E_DUET: Set.Duet = !Set.Duet; SettingsSave(); break;
    case E_RATE: Set.Rate = CLAMP(LvSliderValue(L.Rate, -10, 10, x), -10, 10); SettingsSave(); break;
    case E_PITCH: Set.Pitch = CLAMP(LvSliderValue(L.Pitch, 0, 4, x), 0, 4); SettingsSave(); break;
    case E_STOP: StopSpeaking(); break;
    case E_NEW: NewChat(); break;
    case E_FACE: if (Dbl) { FaceHold("happy"); Speak("Hi there!"); } break;
    case E_INPUT: ComposeFocus = TRUE; OfcTextClick(&Compose, InflateRectR(L.Input, -5), x, y, FALSE, Dbl); break;
    case E_SEND: ComposeFocus = TRUE; SendCompose(); break;
    case E_IMAGE: if (!ChatBusy()) { WCHAR d[260]; OfcDocumentsFolder(d, ARRAYSIZE(d)); ShFileDialog(w, FALSE, "Show Sam a picture", d, NULL, PictureFrom, NULL); } break;
    case E_REMOVE: if (PendingImage) { ExFreePool(PendingImage); PendingImage = NULL; } break;
    default: if (id >= E_MENU && id < E_MENU + 6) ShowMenu(id - E_MENU, L.Menu[id - E_MENU]); break;
    }
    ShInvalidateWindow(w);
}

static LONG GrabX, GrabY;
static RECT GrabRect;
static VOID Drag(PSHWINDOW w, int id, LONG x, LONG y, DRAG_PHASE Phase)
{
    LAYOUT L;
    Layout(w->Rect, &L);
    if (id == E_RATE || id == E_PITCH) { Click(w, id, x, y, FALSE); return; }
    if (id == E_INPUT) { OfcTextDrag(&Compose, InflateRectR(L.Input, -5), x, y); ShInvalidateWindow(w); return; }
    if (id != E_CAPTION && id != E_CAPTION + 100 && id != E_GRIP) return;
    if (Phase == DRAG_BEGIN) { GrabX = x; GrabY = y; GrabRect = w->Rect; return; }
    if (w->Maximized && id != E_GRIP) {
        /* dragging a maximized window: back to its size, under the pointer */
        LONG ww = w->Restore.right - w->Restore.left;
        ShInvalidateWindow(w);
        w->Maximized = FALSE;
        GrabRect = MakeRect(x - ww / 2, GrabRect.top, ww, w->Restore.bottom - w->Restore.top);
        GrabX = x;
        GrabY = y;
    }
    RECT r = GrabRect;
    if (id == E_GRIP) { r.right = MAX(r.left + 660, r.right + x - GrabX); r.bottom = MAX(r.top + 480, r.bottom + y - GrabY); }
    else { LONG dx = x - GrabX, dy = y - GrabY; r = MakeRect(r.left + dx, MAX(0, r.top + dy), r.right - r.left, r.bottom - r.top); }
    ShInvalidateWindow(w);
    w->Rect = r;
    ShInvalidateWindow(w);
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Up) return;
    SaverWake();
    if (k->Code == 0x01) { StopSpeaking(); ShInvalidateWindow(w); return; }
    if (k->Ctrl && !k->Alt) {
        switch (k->Code) {
        case 0x31: MenuCommand(w, C_NEW); return;
        case 0x18: MenuCommand(w, C_OPEN); return;
        case 0x1F: MenuCommand(w, C_SAVE); return;
        case 0x20: MenuCommand(w, C_DARK); return;
        }
    }
    ComposeFocus = TRUE;
    if (k->Ch == '\n' && !k->Shift) { SendCompose(); ShInvalidateWindow(w); return; }
    if (OfcTextKey(&Compose, k)) ShInvalidateWindow(w);
}

static VOID Wheel(PSHWINDOW w, LONG Delta)
{
    SaverWake();
    Scroll = MAX(0, Scroll + Delta / 2);
    ShInvalidateWindow(w);
}

static BOOLEAN QueryClose(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    StopSpeaking();
    SamSound(SND_BYE);
    Autosave();
    SettingsSave();
    return TRUE;
}

static VOID Tick(PSHWINDOW w)
{
    static ULONG lastFace, lastShake;
    ULONG now = (ULONG)KeQueryTickCount();
    int purpose;
    BOOLEAN ok;
    PCHAR text;
    if (ChatPoll(&purpose, &ok, &text)) { Answered(purpose, ok, text ? text : ""); if (text) ExFreePool(text); ShInvalidateWindow(w); }
    if (now - lastFace >= 90) {
        lastFace = now;
        FaceTick(Speaking());
        FunTick();
        SaverTick();
        /* the shake effect moves the whole window */
        LONG off = ShakeOffset();
        if (off != (LONG)lastShake) {
            ShInvalidateWindow(w);
            w->Rect.left += off - (LONG)lastShake;
            w->Rect.right += off - (LONG)lastShake;
            lastShake = (ULONG)off;
        }
        if (w->Open && !w->Minimized) {
            LAYOUT L;
            Layout(w->Rect, &L);
            ShInvalidate(L.Face);
            if (SkinAnimated) ShInvalidate(L.Banner);
            ShInvalidate(L.StatusBar);
            ShInvalidate(L.Input);
            ShInvalidate(L.Stop);
            ShInvalidate(L.Log);
        }
    }
    if (SkinAnimated || Speaking()) ShWantFrames();
}

/* ================================================================ the skin, kept */
VOID SkinApply(ULONG Index)
{
    if (Index >= SamSkinCount) return;
    SkinIndex = Index;
    strncpy(Set.Skin, SamSkins[Index].Name, sizeof(Set.Skin) - 1);
    Set.SkinsUsed[Index / 32] |= 1u << (Index % 32);
    ULONG used = 0;
    for (ULONG i = 0; i < SamSkinCount; i++) if (Set.SkinsUsed[i / 32] & (1u << (i % 32))) used++;
    _snprintf(SkinNote, sizeof(SkinNote), "the \"%s\" skin: %s", SamSkins[Index].Name, SamSkins[Index].Desc);
    SettingsSave();
    if (used >= 10) Unlock("fashionista");
    if (used >= SamSkinCount) Unlock("wardrobe");
    ShInvalidateWindow(&SamWin);
}

/* ================================================================ the program */
NTSTATUS ProgramMain(PAPEX_PROGRAM_ARGS Args)
{
    ProgramArgs = Args;
    if (Args->FirstRun) {
        IconBig = LvIcon(Args, L"SAM.AIM");
        IconSmall = LvIcon(Args, L"SAM16.AIM");
        SettingsLoad();
        int k = SkinFind(Set.Skin);
        SkinIndex = k >= 0 ? (ULONG)k : 0;
        SkinApply(SkinIndex);
        SkinDark = Set.Dark;
        SkinAnimated = Set.Animated;
        OfcTextInit(&Compose, Apxw.FontUi);
        VoicesRefresh();
        Owner = SpkNewOwner();
        FunInit();

        SamWin.Title = "Sam Assistant";
        SamWin.Icon = IconSmall ? IconSmall : ShIcons.Doc16;
        RECT wa = ShWorkArea();
        LONG ww = MIN(780, wa.right - wa.left - 40), wh = MIN(620, wa.bottom - wa.top - 30);
        SamWin.Rect = MakeRect(wa.left + (wa.right - wa.left - ww) / 2, wa.top + (wa.bottom - wa.top - wh) / 2, ww, wh);
        SamWin.MinW = 660;
        SamWin.MinH = 480;
        SamWin.Frameless = TRUE;
        SamWin.NoDarkFilter = TRUE;
        SamWin.Paint = Paint;
        SamWin.HitTest = HitTest;
        SamWin.Click = Click;
        SamWin.Drag = Drag;
        SamWin.Key = Key;
        SamWin.Wheel = Wheel;
        SamWin.Tick = Tick;
        SamWin.MenuCommand = MenuCommand;
        SamWin.QueryClose = QueryClose;
        ShRegisterWindow(&SamWin);
        ShOpenWindow(&SamWin);
        ShBringToFront(&SamWin);
        SamSound(SND_START);
        if (Args->Document && OfcHasExt(Args->Document, L".samchat")) OpenFrom(NULL, Args->Document);
        if (!Set.ApiKey[0]) {
            Say(WHO_NOTE, "Welcome to Sam Assistant! Sam needs a Claude API key to talk: you get one from the Claude Console (platform.claude.com). "
                          "Paste it in the Preferences window that just opened; it stays on this computer, in Documents\\Apex Live\\sam.ini.");
            PrefsOpen(TRUE);
        }
        Greet();
        return STATUS_SUCCESS;
    }
    if (Args->Document && OfcHasExt(Args->Document, L".samchat")) OpenFrom(NULL, Args->Document);
    if (!SamWin.Open) ShOpenWindow(&SamWin);
    SamWin.Minimized = FALSE;
    ShBringToFront(&SamWin);
    return STATUS_SUCCESS;
}
