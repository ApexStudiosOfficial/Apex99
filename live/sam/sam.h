/*
 * sam.h - Sam Assistant (SAM.EXE, Apex Live): a talking desktop assistant from another era.
 * Claude does the thinking, and the classic voices (Microsoft Sam, Mike and Mary once the user's
 * msttsl.exe is installed, or ApexOS's own) do the talking. Ported from the Windows (WPF) version.
 *
 *   sam.c       the window: the skinned frame, menus, the voice controls, the transcript, typing
 *   skin.c      the skins (skindata.c: 187 of them) - brushes, readable text, the banner's animations
 *   face.c      Sam's face: talking, blinking, idling, expressions and holiday costumes
 *   claude.c    the conversation and the Claude API (HTTPS, on a thread of its own); a little JSON
 *   fun.c       easter eggs, reminders, the memory notebook, games, achievements, the diary, sounds
 *   prefs.c     Preferences, the skin chooser, the trophy room and the other small windows
 */
#pragma once
#include "lv.h"
#include "../../apexwin/http.h"

static inline int SamAtoi(PCSTR s)
{
    int v = 0, sign = 1;
    while (*s == ' ') s++;
    if (*s == '-' || *s == '+') { if (*s == '-') sign = -1; s++; }
    while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
    return v * sign;
}
static inline PCHAR SamLower(PCHAR s) { for (PCHAR p = s; *p; p++) if (*p >= 'A' && *p <= 'Z') *p += 32; return s; }
#ifndef ABS
#define ABS(x) ((x) < 0 ? -(x) : (x))
#endif
#define atoi SamAtoi
#define _strlwr SamLower

/* ------------------------------------------------------------ skins (skin.c, skindata.c) */
typedef struct { UCHAR Kind, Vertical, Count; struct { ULONG Argb; USHORT Off; } S[6]; } SAM_BRUSH;
enum { SB_NONE, SB_SOLID, SB_LINEAR, SB_RADIAL, SB_PINSTRIPES };
enum { B_CAPSULE, B_GLOSS, B_BUTTON, B_ACCENT, B_SHELL, B_BODY, B_HOVER, B_TITLE, B_CAPEDGE, B_BTNEDGE, B_TEXT, B_COUNT };
typedef struct { UCHAR Kind; USHORT Tenths; UCHAR Count, Shape; ULONG Color[6]; UCHAR Colors; } SAM_FX;
enum { FX_SHEEN, FX_FLOW, FX_PULSE, FX_EDGE, FX_TINT, FX_SCAN, FX_SWIRL, FX_MARQUEE, FX_FLICKER, FX_RIPPLE, FX_LIGHTS,
       FX_WAVE, FX_BOUNCE, FX_RISE, FX_FALL, FX_DRIFT, FX_TWINKLE };
enum { SH_CIRCLE, SH_CLOUD, SH_CROSS, SH_DIAMOND, SH_HEART, SH_LEAF, SH_LINE, SH_MIXED, SH_NARROW, SH_RING, SH_SQUARE,
       SH_STAR, SH_STEEP, SH_TRIANGLE, SH_WIDE };
enum { THEME_LUNA, THEME_AERO, THEME_AERO2, THEME_CLASSIC };   /* the look of the buttons, sliders and menus */
typedef struct {
    PCSTR Name, Desc;
    SAM_BRUSH B[B_COUNT];
    UCHAR ShellR, CapR, BtnR, Theme, Category;
    SAM_FX Fx[3];
    UCHAR FxCount;
} SAM_SKIN;
extern const SAM_SKIN SamSkins[];
extern const ULONG SamSkinCount;
extern const PCSTR SamCategories[];
extern const ULONG SamCategoryCount;

extern ULONG SkinIndex;                     /* the one worn */
extern BOOLEAN SkinDark, SkinAnimated;
const SAM_SKIN *Skin(VOID);
int     SkinFind(PCSTR Name);               /* -1 if there's none */
VOID    SkinFill(PSURFACE s, RECT r, LONG Radius, const SAM_BRUSH *b);
ULONG   SkinColor(const SAM_BRUSH *b);      /* one colour standing for the brush */
ULONG   SkinC(int Which);                   /* the current skin's colour, dark mode applied */
ULONG   SkinReadable(ULONG Text, ULONG Back);   /* Text, or black or white if it would be hard to read on Back */
ULONG   SkinMix(ULONG A, ULONG B, int T256);
VOID    SkinButton(PSURFACE s, RECT r, PCSTR Text, BOOLEAN Hot, BOOLEAN Pressed, BOOLEAN Disabled);
VOID    SkinOrb(PSURFACE s, RECT r, int Glyph, BOOLEAN Hot, BOOLEAN Pressed);    /* caption buttons: 0 min, 1 max, 2 close */
VOID    SkinBanner(PSURFACE s, RECT r, ULONG Tick);   /* the capsule with its gloss and animations */
VOID    SkinSlider(PSURFACE s, RECT r, LONG Value, LONG Min, LONG Max, BOOLEAN Hot);
VOID    SkinCheck(PSURFACE s, LONG x, LONG y, BOOLEAN On, BOOLEAN Hot);
VOID    SkinDrop(PSURFACE s, RECT r, PCSTR Text, BOOLEAN Hot);
VOID    SkinSwatch(PSURFACE s, RECT r, ULONG Index);  /* a little picture of a skin (the chooser) */

/* ------------------------------------------------------------ the face (face.c) */
extern CHAR FaceExpression[16];             /* an easter egg's ("" = his everyday face) */
extern CHAR FaceHoliday[16];
VOID    FaceSet(PCSTR Expression);          /* NULL or "none": back to normal */
VOID    FaceHold(PCSTR Expression);         /* the same, held a few seconds (the egg editor's preview) */
VOID    FaceTick(BOOLEAN Speaking);         /* about 11 times a second */
VOID    FacePaint(PSURFACE s, RECT r, ULONG Accent, ULONG Screen, ULONG Edge);
VOID    FaceRefreshHoliday(VOID);

/* ------------------------------------------------------------ the conversation and Claude (claude.c) */
#define SAM_MAX_MESSAGES 400
typedef struct { BOOLEAN User; PCHAR Text; PCHAR Image; CHAR MediaType[16]; } SAM_MESSAGE;   /* Image: base64 */
extern SAM_MESSAGE Messages[SAM_MAX_MESSAGES];
extern ULONG MessageCount;
extern CHAR EggNotes[6000], SkinNote[600], Notebook[8000];
VOID    ChatReset(VOID);
VOID    ChatRemember(PCSTR User, PCSTR Assistant);          /* an exchange the app handled itself */
VOID    ChatAdd(BOOLEAN User, PCSTR Text, PCSTR Image, PCSTR MediaType);
VOID    ChatDropLast(VOID);
/* requests: one at a time, on a thread; the answer is picked up by ChatPoll from the window's Tick */
enum { ASK_CHAT = 1, ASK_ONEOFF };
BOOLEAN ChatBusy(VOID);
BOOLEAN ChatSend(VOID);                     /* the conversation so far, for Sam's next reply */
BOOLEAN ChatOneOff(int Purpose, PCSTR System, PCSTR Question, ULONG MaxTokens, BOOLEAN WebSearch);
BOOLEAN ChatPoll(int *Purpose, BOOLEAN *Ok, PCHAR *Text);   /* Text: OfcStrDup'd (free with ExFreePool) */
PCSTR   ChatSystemPrompt(VOID);
BOOLEAN ChatSave(PCWSTR Path);              /* .samchat: the same JSON as the Windows version's */
BOOLEAN ChatLoad(PCWSTR Path, PCHAR Error, ULONG Size);
/* a little JSON */
typedef struct JVAL JVAL;
enum { J_NULL, J_FALSE, J_TRUE, J_NUM, J_STR, J_ARR, J_OBJ };
struct JVAL { UCHAR Type; PCHAR Str; LONG Num; ULONG Count; JVAL **Items; PCHAR *Keys; };
JVAL   *JsonParse(PCSTR Text, ULONG Len);   /* free with JsonFree */
VOID    JsonFree(JVAL *v);
JVAL   *JsonGet(JVAL *Obj, PCSTR Key);
PCSTR   JsonStr(JVAL *v);                   /* "" unless a string */
VOID    JsonEscape(OFC_BUF *B, PCSTR Text);
PCSTR   JsonNextObject(PCSTR Text, PCSTR End, PCSTR *ObjEnd);   /* the next complete {...} at the top level */
VOID    Base64Encode(OFC_BUF *B, const UCHAR *Data, ULONG Len);
ULONG   Base64Decode(PCSTR In, PUCHAR Out, ULONG Max);

/* ------------------------------------------------------------ settings (sam.c) */
typedef struct {
    CHAR ApiKey[200], Model[64], Name[32], Personality[24], Custom[220];
    CHAR UserName[48], Birthday[8], HomeTown[64], Skin[48], Voice[48], DuetVoice[48];
    LONG Rate, Pitch;                       /* -10..10; 0..4 (2 = normal) */
    BOOLEAN Autosave, Greet, SmartGreet, WebSearch, HolidayFaces, Sounds, Animated, Dark, Duet, Diary, Screensaver;
    CHAR LastDiary[12], LastBirthdaySong[12];
    LONG TriviaHigh;
    ULONG Achievements;                     /* bits, Achievements[] order */
    ULONG SkinsUsed[8];                     /* bits, one per skin */
} SAM_SETTINGS;
extern SAM_SETTINGS Set;
VOID    SettingsSave(VOID);
PCSTR   SamName(VOID);
PCSTR   SamModel(VOID);
extern PAPEX_PROGRAM_ARGS ProgramArgs;
extern SHWINDOW SamWin;
extern ULONG SamRandom(ULONG Below);

/* the transcript (sam.c) */
enum { WHO_YOU, WHO_SAM, WHO_ERROR, WHO_NOTE };
VOID    Say(int Who, PCSTR Text);           /* a line in the transcript */
VOID    Status(PCSTR Text);
VOID    TranscriptClear(VOID);

/* speech (sam.c) */
VOID    Speak(PCSTR Text);                  /* now, instead of whatever was being said */
VOID    SpeakEx(PCSTR Text, LONG Rate, int PitchStep, BOOLEAN Interrupt);   /* PitchStep -2..2 */
VOID    SpeakAs(PCSTR Text, int Voice);     /* queued, in a given voice (Voice -1: the main one) */
VOID    SingWord(PCSTR Word, LONG Rate, int Semitones);
VOID    StopSpeaking(VOID);
BOOLEAN Speaking(VOID);
int     VoiceMain(VOID), VoiceDuet(VOID);
extern CHAR LastSpoken[4000];

/* ------------------------------------------------------------ the fun (fun.c) */
VOID    FunInit(VOID);
BOOLEAN FunHandle(PCSTR Text);              /* games, notebook, reminders, eggs: TRUE if answered here */
VOID    FunTick(VOID);
VOID    Unlock(PCSTR Id);
VOID    EggsLoad(VOID);
PCSTR   EggsPath(VOID);
VOID    NotebookRefresh(VOID);
PCWSTR  NotebookPath(VOID);
VOID    Hangman(VOID), HangmanQuit(VOID);
VOID    Trivia(VOID), TriviaQuit(VOID);
BOOLEAN TriviaAnswer(PCSTR Reply);          /* Claude's questions arrived (ASK_ONEOFF purpose TRIVIA) */
VOID    Story(VOID), StoryFinish(VOID);
VOID    StoryCapture(PCSTR You, PCSTR Sam);
VOID    Surprise(VOID);
VOID    Sing(PCSTR Lyrics, int Melody);
extern const PCSTR Melodies[];
extern const ULONG MelodyCount;
VOID    RemindersCancel(VOID);
VOID    DiaryLog(PCSTR You, PCSTR Sam);
VOID    DiaryNow(VOID);
VOID    DiaryAnswer(PCSTR Entry);
VOID    Greet(VOID);
VOID    GreetAnswer(PCSTR Hello, BOOLEAN Ok);
VOID    Effect(PCSTR Name, PCSTR BoxTitle, PCSTR BoxText);
VOID    EffectsPaint(PSURFACE s, RECT Client);
LONG    ShakeOffset(VOID);
extern BOOLEAN StoryOn, HangmanOn, TriviaOn;
/* the purposes of one-off requests */
enum { ASK_TRIVIA = 10, ASK_HELLO, ASK_DIARY };
/* sounds, made here (no files) */
enum { SND_START, SND_BYE, SND_ACHIEVE, SND_REMIND, SND_ERROR, SND_BOOM };
VOID    SamSound(int Which);
/* achievements */
typedef struct { PCSTR Id, Title, Text; } SAM_ACHIEVEMENT;
extern const SAM_ACHIEVEMENT Achievements[];
extern const ULONG AchievementCount;
extern ULONG ToastUntil;
extern int ToastWhich;
extern ULONG EggsFoundCount(VOID), EggsTotal(VOID);
/* the screensaver: Sam's face bouncing about the window */
extern BOOLEAN SaverOn;
VOID    SaverTick(VOID);
VOID    SaverPaint(PSURFACE s, RECT r);
VOID    SaverWake(VOID);
VOID    SingAlongOpen(VOID);

/* ------------------------------------------------------------ the small windows (prefs.c) */
VOID    PrefsOpen(BOOLEAN FirstRun);
VOID    SkinsOpen(VOID);
VOID    TrophiesOpen(VOID);
VOID    SkinApply(ULONG Index);
VOID    ReadAloudOpen(VOID);
