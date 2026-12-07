/*
 * sound.c - system sounds: the event table, sound schemes, the master volume
 * and the "Sound" window where you choose them (Windows' mmsys.cpl).
 *
 * Every event has a .WAV per scheme under \SystemRoot\MEDIA\<scheme>; a scheme
 * may leave an event silent. Each event can also borrow the sound of another
 * scheme, which turns the scheme name into "... (modified)", like Windows.
 * Sounds are read on first use and kept, so playing one never waits for the
 * disc again. Settings live in the [Sounds] section of settings.ini.
 */
#include "shell.h"

/* the schemes, by number (kept in settings.ini): 3 is "No Sounds" and stays 3, so the family schemes
   of Milestone 27 come after it. Milestone 38's schemes took the places of Calm (1) and Retro (2) and
   follow Kid's Toy (6); each has its own startup sound */
#define SCHEME_COUNT    11
#define SCHEME_ORIGINAL 0
#define SCHEME_FLUENT   2                   /* the default: Apex99 Default (slot 2, MEDIA\\APEX99) */
#define SCHEME_METRO15  8                   /* Apex Plus's */
#define SRC_NONE        3                   /* "(None)" */
#define IsFileScheme(i) ((i) < SCHEME_COUNT && (i) != SRC_NONE)

typedef struct _SND_EVENT {
    PCSTR Name;                 /* shown in the Sound window */
    PCWSTR File;                /* MEDIA\<scheme>\<File>.WAV */
    PCSTR Group;                /* the first event of a group carries its heading */
} SND_EVENT;

static const SND_EVENT Events[SND_COUNT] = {
    { "Start Apex99", L"STARTUP", NULL },           /* fixed: not in the list (see ShPlaySound) */
    { "Exit Apex99", L"SHUTDOWN", "Apex99" },
    { "Critical Stop", L"CRITICAL", NULL },
    { "Exclamation", L"EXCLAIM", NULL },
    { "Asterisk", L"ASTERISK", NULL },
    { "Question", L"QUESTION", NULL },
    { "Default Beep", L"DING", NULL },
    { "Notification", L"NOTIFY", NULL },
    { "Empty Garbage Bin", L"RECYCLE", "Computer" },
    { "Start Navigation", L"NAVIGATE", NULL },
    { "Minimize", L"MINIMIZE", "Windows" },
    { "Maximize", L"MAXIMIZE", NULL },
    { "Restore Down", L"RESTORE", NULL },
    { "Menu Popup", L"MENU", NULL },
    { "Open Program", L"OPEN", NULL },
    { "Close Program", L"CLOSE", NULL },
    { "Apex99 Logon", L"LOGON", NULL },
    { "Apex99 Logoff", L"LOGOFF", NULL },
};

/* the order the Sound window lists them in (the startup sound isn't one you can change) */
static const UCHAR Order[] = {
    SND_SHUTDOWN, SND_LOGOFF, SND_LOGON, SND_CRITICAL, SND_EXCLAIM, SND_ASTERISK, SND_QUESTION, SND_DING, SND_NOTIFY,
    SND_RECYCLE, SND_NAVIGATE, SND_MINIMIZE, SND_MAXIMIZE, SND_RESTORE, SND_MENU, SND_OPEN, SND_CLOSE,
};
#define LISTED ARRAYSIZE(Order)
static ULONG PosOf(ULONG Ev) { for (ULONG i = 0; i < LISTED; i++) if (Order[i] == Ev) return i; return 0; }

#define MEDIA_DIR L"\\SystemRoot\\MEDIA\\"
static const struct { PCSTR Name; PCWSTR Folder; } Schemes[SCHEME_COUNT] = {
    { "Apex99 Original", MEDIA_DIR L"APEX" }, { "Space", MEDIA_DIR L"SPACE" }, { "Apex99 Default", MEDIA_DIR L"APEX99" },
    { "No Sounds", NULL }, { "Fluent (Default)", MEDIA_DIR L"FLUENT" }, { "Metro", MEDIA_DIR L"METRO" },
    { "Kid's Toy", MEDIA_DIR L"PLAY" }, { "Aero", MEDIA_DIR L"AERO" }, { "Metro 2015", SH_PLUS_FOLDER L"\\Sounds" },
    { "Underwater", MEDIA_DIR L"SEA" }, { "Field", MEDIA_DIR L"FIELD" },
};

/* is the scheme there to pick? (Metro 2015 comes with Apex Plus's themes) */
static BOOLEAN SchemeOffered(ULONG i) { return i == 2 || i == 3; }       /* (Apex99: its own sounds, or none) */

/* which scheme's file each event plays (SRC_NONE = silent) */
static UCHAR Map[SND_COUNT];
static ULONG SchemeBase;                    /* the scheme last picked as a whole */
static BOOLEAN StartupSound = TRUE;
static ULONG Volume = 90;                   /* percent */
static BOOLEAN Muted;

static struct { PVOID Data; ULONG Size; BOOLEAN Tried; } Cache[SCHEME_COUNT][SND_COUNT];

/* ------------------------------------------------------------ engine */
static VOID ApplySchemeToMap(ULONG Scheme, UCHAR *Out)
{
    for (ULONG i = 0; i < SND_COUNT; i++) Out[i] = (UCHAR)(IsFileScheme(Scheme) ? Scheme : SRC_NONE);
}

static BOOLEAN LoadSound(ULONG Src, ULONG Ev, PVOID *Data, PULONG Size)
{
    if (!IsFileScheme(Src) || Ev >= SND_COUNT) return FALSE;
    if (!SchemeOffered(Src)) return FALSE;          /* not looked for (or remembered missing) until Apex Plus is there */
    if (!Cache[Src][Ev].Tried) {
        Cache[Src][Ev].Tried = TRUE;
        WCHAR path[128];
        _snwprintf(path, ARRAYSIZE(path), L"%s\\%s.WAV", Schemes[Src].Folder, Events[Ev].File);
        PVOID d;
        ULONG n;
        if (Ev == SND_STARTUP && Src == SCHEME_ORIGINAL) {      /* ApexOS Original's: the boot module copy */
            Cache[Src][Ev].Data = Apxw.StartupWave;
            Cache[Src][Ev].Size = Apxw.StartupWaveSize;
        } else if (NT_SUCCESS(IoReadWholeFile(path, &d, &n))) { Cache[Src][Ev].Data = d; Cache[Src][Ev].Size = n; }
    }
    *Data = Cache[Src][Ev].Data;
    *Size = Cache[Src][Ev].Size;
    return *Data != NULL;
}

/* does this scheme have a file for the event? (the files are fixed, so the answer is too) */
static BOOLEAN HasSound(ULONG Src, ULONG Ev)
{
    PVOID d;
    ULONG n;
    return LoadSound(Src, Ev, &d, &n);
}

static VOID PlayFrom(ULONG Src, ULONG Ev)
{
    PVOID d;
    ULONG n;
    if (Muted || !Apxw.WaveDevice || !LoadSound(Src, Ev, &d, &n)) return;
    if (Ev == SND_STARTUP || Ev == SND_SHUTDOWN || Ev == SND_LOGON || Ev == SND_LOGOFF)
        DbgPrint("Sound: %s (%s, %u KB)\n", Events[Ev].Name, Schemes[Src].Name, n / 1024);
    ApxwPlaySound(d, n, 256);
}

/* where the startup sound comes from: the scheme picked last (as a whole), or ApexOS Original's if
   that scheme has none here (Metro 2015 without Apex Plus) */
static ULONG StartupSource(VOID)
{
    ULONG s = Map[SND_STARTUP];
    if (s == SRC_NONE) return SRC_NONE;
    return IsFileScheme(s) && HasSound(s, SND_STARTUP) ? s : SCHEME_ORIGINAL;
}

VOID ShPlaySound(SH_SOUND Event)
{
    if ((ULONG)Event >= SND_COUNT) return;
    if (Event == SND_STARTUP) {                     /* the scheme's own (Milestone 38); "Play ApexOS Startup sound" turns it off */
        if (StartupSound) PlayFrom(StartupSource(), SND_STARTUP);
        return;
    }
    PlayFrom(Map[Event], Event);
}

/* how long the event's sound lasts, for the shutdown screen */
ULONG ShSoundLengthMs(SH_SOUND Event)
{
    PVOID d;
    ULONG n;
    if (Muted || !Apxw.WaveDevice || (ULONG)Event >= SND_COUNT || !LoadSound(Event == SND_STARTUP ? StartupSource() : Map[Event], Event, &d, &n) || n < 44) return 0;
    PUCHAR w = d;
    ULONG byteRate = *(PULONG)(w + 28);
    return byteRate ? (ULONG)((ULONGLONG)(n - 44) * 1000 / byteRate) : 0;
}

static VOID PushVolume(VOID)
{
    if (!Apxw.WaveDevice) return;
    ULONG v = Muted ? 0 : Volume * 256 / 100;
    IoSyncDeviceControl(Apxw.WaveDevice, IOCTL_AUD_SET_VOLUME, &v, sizeof(v), NULL, 0, NULL);
}

ULONG ShGetVolume(VOID) { return Volume; }
BOOLEAN ShGetMute(VOID) { return Muted; }
BOOLEAN ShSoundAvailable(VOID) { return Apxw.WaveDevice != NULL; }
VOID ShSetVolume(ULONG Percent) { Volume = MIN(Percent, 100u); PushVolume(); }
VOID ShSetMute(BOOLEAN Mute) { Muted = Mute; PushVolume(); }

static ULONG MatchingScheme(const UCHAR *M)
{
    for (ULONG s = 0; s < SCHEME_COUNT; s++) {
        UCHAR ref[SND_COUNT];
        ApplySchemeToMap(s, ref);
        BOOLEAN same = TRUE;
        for (ULONG i = 0; i < SND_COUNT && same; i++) {
            if (i == SND_STARTUP) continue;
            /* an event the scheme has no file for counts as silent either way */
            BOOLEAN a = M[i] != SRC_NONE && HasSound(M[i], i), b = ref[i] != SRC_NONE && HasSound(ref[i], i);
            same = a == b && (!a || M[i] == ref[i]);
        }
        if (same) return s;
    }
    return 0xFFFFFFFF;
}

/* ------------------------------------------------------------ settings */
BOOLEAN ShSoundSetting(PCSTR Key, PCSTR Value)
{
    ULONG v = 0;
    for (PCSTR q = Value; *q >= '0' && *q <= '9'; q++) v = v * 10 + (*q - '0');
    if (!_stricmp(Key, "SoundScheme")) { SchemeBase = MIN(v, (ULONG)SCHEME_COUNT - 1); ApplySchemeToMap(SchemeBase, Map); }
    else if (!_stricmp(Key, "SoundMap")) {          /* one digit per event, after SoundScheme */
        for (ULONG i = 0; i < SND_COUNT && Value[i] >= '0' && Value[i] < '0' + SCHEME_COUNT; i++) Map[i] = (UCHAR)(Value[i] - '0');
    }
    else if (!_stricmp(Key, "StartupSound")) StartupSound = v != 0;
    else if (!_stricmp(Key, "Volume")) Volume = MIN(v, 100u);
    else if (!_stricmp(Key, "Mute")) Muted = v != 0;
    else return FALSE;
    return TRUE;
}

ULONG ShSoundWriteSettings(PCHAR Out, ULONG Size)
{
    CHAR map[SND_COUNT + 1];
    for (ULONG i = 0; i < SND_COUNT; i++) map[i] = (CHAR)('0' + Map[i]);
    map[SND_COUNT] = 0;
    ULONG m = MatchingScheme(Map);
    return (ULONG)_snprintf(Out, Size, "[Sounds]\r\nSoundScheme=%u\r\nSchemeName=%s\r\nSoundMap=%s\r\nStartupSound=%u\r\n"
                            "Volume=%u\r\nMute=%u\r\n", SchemeBase, m < SCHEME_COUNT ? Schemes[m].Name : "modified", map,
                            StartupSound ? 1 : 0, Volume, Muted ? 1 : 0);
}

/* call after settings.ini was read and the wave device opened */
VOID ShSoundsInitialize(VOID) { PushVolume(); }

VOID ShSoundsDefaults(VOID) { SchemeBase = SCHEME_FLUENT; ApplySchemeToMap(SCHEME_FLUENT, Map); }

/* Milestone 27: a theme family's own scheme, used when a theme is picked - unless the sounds were
   chosen by hand (not one scheme as it comes) or are off */
VOID ShSoundsForTheme(ULONG Theme)
{
    if (Theme >= SH_THEME_COUNT) return;
    ULONG Style = ShThemes[Theme].Style;
    ULONG want = Style == STYLE_FLUENT ? SCHEME_FLUENT : Style == STYLE_METRO ? 5 : Style == STYLE_LUNA ? 6 : Style == STYLE_CLASSIC ? 2 : 7;
    if (Style == STYLE_METRO && ShThemes[Theme].Look == LOOK_METRO10 && SchemeOffered(SCHEME_METRO15)) want = SCHEME_METRO15;   /* Metro 2015's look */
    ULONG m = MatchingScheme(Map);
    /* hand-picked, No Sounds, or a scheme that isn't a family's (Original, Space, Underwater, Field): left alone */
    if (m >= SCHEME_COUNT || m == SRC_NONE || m == SCHEME_ORIGINAL || m == 1 || m == 9 || m == 10 || m == want) return;
    SchemeBase = want;
    ApplySchemeToMap(want, Map);
    DbgPrint("Sound: the %s scheme, with the theme\n", Schemes[want].Name);
}

/* ------------------------------------------------------------ small drawings shared with the taskbar */
VOID ShDrawSpeaker(PSURFACE s, LONG x, LONG y, ULONG Color, BOOLEAN Muted, ULONG Waves)
{
    /* a 16x16 speaker: a box, a cone, and arcs for the volume */
    GdiFillRect(s, MakeRect(x + 1, y + 5, 4, 6), Color);
    for (LONG i = 0; i < 5; i++) GdiFillRect(s, MakeRect(x + 5 + i, y + 5 - i, 1, 6 + 2 * i), Color);
    if (Muted) {
        for (LONG d = 0; d < 2; d++) {
            GdiLine(s, x + 11 + d, y + 5, x + 15 + d, y + 10, RGB(220, 50, 40));
            GdiLine(s, x + 15 + d, y + 5, x + 11 + d, y + 10, RGB(220, 50, 40));
        }
        return;
    }
    for (ULONG w = 0; w < Waves && w < 3; w++) {
        LONG r = 3 + (LONG)w * 3;
        for (LONG a = -r + 1; a < r; a++) {         /* a ")" arc */
            LONG dx = 0;
            while ((dx + 1) * (dx + 1) + a * a <= r * r) dx++;
            GdiFillRect(s, MakeRect(x + 10 + dx - 1, y + 8 + a, 1, 1), Color);
        }
    }
}

VOID ShDrawCombo(PSURFACE s, RECT r, PCSTR Text, BOOLEAN Hot, BOOLEAN Enabled)
{
    GdiGradientRect(s, r, Hot && Enabled ? RGB(248, 252, 255) : RGB(252, 252, 252), Hot && Enabled ? RGB(226, 240, 252) : RGB(236, 236, 236));
    GdiRoundFrame(s, r, 2, Hot && Enabled ? ShColors.SelBorder : RGB(172, 172, 172));
    RECT clip = s->Clip, tc;
    if (IntersectRect(&tc, &clip, &(RECT){ r.left + 2, r.top, r.right - 22, r.bottom })) {
        GdiSetClip(s, &tc);
        FontDraw(s, Apxw.FontUi, r.left + 7, r.top + (r.bottom - r.top) / 2 + 5, Text, Enabled ? RGB(16, 16, 16) : RGB(150, 150, 150));
        GdiSetClip(s, &clip);
    }
    GdiFillRect(s, MakeRect(r.right - 20, r.top + 4, 1, r.bottom - r.top - 8), RGB(200, 200, 200));
    LONG ax = r.right - 14, ay = r.top + (r.bottom - r.top) / 2 - 1;
    for (LONG i = 0; i < 4; i++) GdiFillRect(s, MakeRect(ax + i, ay + i, 7 - 2 * i, 1), Enabled ? RGB(60, 60, 60) : RGB(160, 160, 160));
}

/* ================================================================ the Sound window */
SHWINDOW SoundsWindow;

enum {
    EL_SCHEME = EL_FIRST, EL_SOUNDCOMBO, EL_TEST, EL_STARTUPCK, EL_VOLUME, EL_MUTE, EL_OK, EL_CANCEL, EL_APPLY,
    EL_EVENT = 40,              /* + event */
};
enum { CMD_SCHEME = 100, CMD_SOURCE = 200 };

#define ROW_H   18

static UCHAR Pending[SND_COUNT];
static ULONG PendingBase;
static BOOLEAN PendingStartup, Dirty;
static ULONG SelEvent = SND_CRITICAL;

static RECT SchemeRect(RECT c) { return MakeRect(c.left + 16, c.top + 82, 260, 26); }
#define LIST_ROWS 20            /* 17 events and 3 headings */
static RECT ListRect(RECT c) { return (RECT){ c.left + 16, c.top + 128, c.right - 16, c.top + 128 + LIST_ROWS * ROW_H + 4 }; }
static LONG RowY(RECT c, ULONG Ev)
{
    /* event rows plus one heading row before each group */
    LONG row = 0;
    ULONG pos = PosOf(Ev);
    for (ULONG i = 0; i <= pos; i++) { if (Events[Order[i]].Group) row++; if (i < pos) row++; }
    return ListRect(c).top + 2 + row * ROW_H;
}
static RECT EventRect(RECT c, ULONG Ev) { RECT l = ListRect(c); return MakeRect(l.left + 2, RowY(c, Ev), l.right - l.left - 4, ROW_H); }
static LONG BelowList(RECT c) { return ListRect(c).bottom + 12; }
static RECT StartupRect(RECT c) { return MakeRect(c.left + 16, BelowList(c), 220, 18); }
static RECT SoundComboRect(RECT c) { return MakeRect(c.left + 76, BelowList(c) + 28, 230, 26); }
static RECT TestRect(RECT c) { return MakeRect(c.left + 316, BelowList(c) + 28, 84, 26); }
static RECT VolTrack(RECT c) { return (RECT){ c.left + 120, BelowList(c) + 84, c.right - 120, BelowList(c) + 88 }; }
static RECT VolHit(RECT c) { RECT t = VolTrack(c); return (RECT){ t.left - 8, t.top - 12, t.right + 8, t.bottom + 12 }; }
static RECT MuteRect(RECT c) { return MakeRect(c.right - 92, BelowList(c) + 77, 76, 18); }
static RECT ButtonRect(RECT c, int Id)
{
    LONG x = c.right - 12 - (EL_APPLY - Id + 1) * 88;
    return MakeRect(x + 4, c.bottom - 38, 80, 26);
}

static PCSTR SourceName(ULONG Src) { return !IsFileScheme(Src) ? "(None)" : Schemes[Src].Name; }

static VOID PaintSounds(PSHWINDOW w, PSURFACE s, RECT c)
{
    CHAR b[96];
    LONG x = c.left + 16;
    ShDrawSpeaker(s, x, c.top + 14, ShColors.Heading, FALSE, 3);
    FontDraw(s, Apxw.FontUiBold, x + 24, c.top + 27, "Sounds", ShColors.Heading);
    FontDrawFit(s, Apxw.FontUi, x, c.top + 50, "A sound scheme is a set of sounds for events in Apex99.",
                RGB(70, 80, 92), c.right - x - 16);
    FontDraw(s, Apxw.FontUi, x, c.top + 74, "Sound Scheme:", RGB(20, 20, 20));
    ULONG m = MatchingScheme(Pending);
    if (m < SCHEME_COUNT) strcpy(b, Schemes[m].Name);
    else _snprintf(b, sizeof(b), "%s (modified)", Schemes[PendingBase].Name);
    ShDrawCombo(s, SchemeRect(c), b, w->Hot == EL_SCHEME, TRUE);

    FontDraw(s, Apxw.FontUi, x, c.top + 122, "Program Events:", RGB(20, 20, 20));
    RECT l = ListRect(c);
    GdiFillRect(s, l, RGB(255, 255, 255));
    GdiRoundFrame(s, l, 1, RGB(130, 135, 144));
    for (ULONG p = 0; p < LISTED; p++) {
        ULONG i = Order[p];
        RECT r = EventRect(c, i);
        if (Events[i].Group) {
            RECT ir = MakeRect(r.left + 4, r.top - ROW_H + 1, 16, 16);
            if (p == 0) GdiDrawImageScaled(s, Apxw.Orb, ir, 255);
            else GdiDrawImage(s, i == SND_RECYCLE ? ShIcons.Garbage16 : ShIcons.Folder16, ir.left, ir.top, 255);
            FontDraw(s, Apxw.FontUiBold, r.left + 26, r.top - ROW_H + 14, Events[i].Group, RGB(20, 20, 20));
        }
        BOOLEAN on = Pending[i] != SRC_NONE && HasSound(Pending[i], i);
        if (i == SelEvent) GdiFillRect(s, r, ShIsActive(w) ? ShColors.Accent : RGB(205, 210, 218));
        ULONG ink = i == SelEvent && ShIsActive(w) ? RGB(255, 255, 255) : RGB(20, 20, 20);
        if (on) ShDrawSpeaker(s, r.left + 24, r.top + 1, ink, FALSE, 2);
        FontDraw(s, Apxw.FontUi, r.left + 46, r.top + 14, Events[i].Name, ink);
    }

    LONG y = BelowList(c);
    RECT ck = StartupRect(c);
    ShDrawCheckbox(s, ck.left, ck.top + 1, PendingStartup, w->Hot == EL_STARTUPCK);
    FontDraw(s, Apxw.FontUi, ck.left + 22, ck.top + 13, "Play Apex99 Startup sound", RGB(20, 20, 20));

    FontDraw(s, Apxw.FontUi, x, y + 46, "Sounds:", RGB(20, 20, 20));
    BOOLEAN on = Pending[SelEvent] != SRC_NONE && HasSound(Pending[SelEvent], SelEvent);
    ShDrawCombo(s, SoundComboRect(c), on ? SourceName(Pending[SelEvent]) : "(None)", w->Hot == EL_SOUNDCOMBO, TRUE);
    RECT tr0 = TestRect(c);
    BOOLEAN testOk = on && ShSoundAvailable();
    ShDrawFlatButton(s, tr0, "    Test", w->Hot == EL_TEST, w->Pressed == EL_TEST, testOk);
    for (LONG i = 0; i < 5; i++)                                    /* a "play" triangle */
        GdiFillRect(s, MakeRect(tr0.left + 18 + i, tr0.top + 8 + i, 1, 10 - 2 * i), testOk ? RGB(30, 130, 40) : RGB(160, 160, 160));

    /* volume */
    FontDraw(s, Apxw.FontUi, x, y + 91, "Volume:", RGB(20, 20, 20));
    RECT tr = VolTrack(c);
    LONG tx = tr.left + (tr.right - tr.left) * (LONG)Volume / 100;
    GdiRoundRect(s, InflateRectR(tr, 1), 2, RGB(190, 196, 204), RGB(225, 228, 232));
    if (!Muted) GdiRoundRect(s, (RECT){ tr.left, tr.top, tx, tr.bottom }, 2, ShMix(ShColors.Accent, RGB(255, 255, 255), 60), ShColors.Accent);
    RECT thumb = MakeRect(tx - 6, tr.top - 9, 12, 22);
    BOOLEAN hot = w->Hot == EL_VOLUME || w->Pressed == EL_VOLUME;
    GdiRoundRect(s, thumb, 3, hot ? ShColors.HotTop : RGB(250, 250, 250), hot ? ShColors.SelBottom : RGB(214, 214, 214));
    GdiRoundFrame(s, thumb, 3, hot ? ShColors.SelBorder : RGB(112, 112, 112));
    _snprintf(b, sizeof(b), "%u%%", Volume);
    FontDraw(s, Apxw.FontSmall, x + 60, y + 91, b, RGB(110, 120, 132));
    RECT mr = MuteRect(c);
    ShDrawCheckbox(s, mr.left, mr.top + 1, Muted, w->Hot == EL_MUTE);
    FontDraw(s, Apxw.FontUi, mr.left + 22, mr.top + 13, "Mute", RGB(20, 20, 20));
    if (!ShSoundAvailable())
        FontDrawFit(s, Apxw.FontSmall, x, y + 120, KeHasBootOption("/NOSOUND") ? "Sound is turned off by the boot menu option."
                    : "No sound card was found, so sounds can't play.", RGB(170, 90, 20), c.right - x - 16);

    /* footer */
    RECT f = { c.left, c.bottom - 50, c.right, c.bottom };
    GdiFillRect(s, f, RGB(240, 240, 240));
    GdiFillRect(s, MakeRect(f.left, f.top, f.right - f.left, 1), RGB(223, 223, 223));
    ShDrawButton(s, ButtonRect(c, EL_OK), "OK", w->Hot == EL_OK, w->Pressed == EL_OK);
    ShDrawButton(s, ButtonRect(c, EL_CANCEL), "Cancel", w->Hot == EL_CANCEL, w->Pressed == EL_CANCEL);
    ShDrawFlatButton(s, ButtonRect(c, EL_APPLY), "Apply", w->Hot == EL_APPLY, w->Pressed == EL_APPLY, Dirty);
    if (Dirty) GdiRoundFrame(s, ButtonRect(c, EL_APPLY), 2, RGB(172, 172, 172));
}

static int HitSounds(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    RECT r;
#define TRY(R, ID) do { r = (R); if (PtInRect(&r, x, y)) return (ID); } while (0)
    TRY(SchemeRect(c), EL_SCHEME);
    TRY(SoundComboRect(c), EL_SOUNDCOMBO);
    TRY(TestRect(c), EL_TEST);
    TRY(StartupRect(c), EL_STARTUPCK);
    TRY(VolHit(c), EL_VOLUME);
    TRY(MuteRect(c), EL_MUTE);
    TRY(ButtonRect(c, EL_OK), EL_OK);
    TRY(ButtonRect(c, EL_CANCEL), EL_CANCEL);
    TRY(ButtonRect(c, EL_APPLY), EL_APPLY);
    for (ULONG p = 0; p < LISTED; p++) TRY(EventRect(c, Order[p]), EL_EVENT + (int)Order[p]);
#undef TRY
    return 0;
}

static VOID Commit(VOID)
{
    memcpy(Map, Pending, sizeof(Map));
    SchemeBase = PendingBase;
    StartupSound = PendingStartup;
    Dirty = FALSE;
    ShSaveSettings();
}

static VOID SetVolumeFromX(PSHWINDOW w, LONG x)
{
    RECT tr = VolTrack(ShClientRect(w));
    LONG v = (x - tr.left) * 100 / MAX(1, tr.right - tr.left);
    v = CLAMP(v, 0, 100);
    if ((ULONG)v != Volume) { ShSetVolume((ULONG)v); ShInvalidateWindow(w); ShVolumeChanged(); }
}

static VOID DragSounds(PSHWINDOW w, int id, LONG x, LONG y, DRAG_PHASE Phase)
{
    UNREFERENCED_PARAMETER(y);
    if (id != EL_VOLUME) return;
    SetVolumeFromX(w, x);
    if (Phase == DRAG_END) { ShPlaySound(SND_DING); ShSaveSettings(); }
}

static VOID ClickSounds(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(y);
    RECT c = ShClientRect(w);
    if (id == EL_SCHEME) {
        SH_MENU_ITEM m[SCHEME_COUNT];
        ULONG cur = MatchingScheme(Pending);
        ULONG n = 0;
        /* in the order people look for them: the default first, the themes' own, the rest, then none */
        static const UCHAR List[] = { 2, SRC_NONE };      /* (Apex99) */
        for (ULONG k = 0; k < ARRAYSIZE(List); k++)
            if (SchemeOffered(List[k])) m[n++] = (SH_MENU_ITEM){ Schemes[List[k]].Name, CMD_SCHEME + List[k], FALSE, cur == List[k] };
        RECT r = SchemeRect(c);
        ShShowPopupMenu(w, m, n, r.left, r.bottom + 1);
    } else if (id == EL_SOUNDCOMBO) {
        SH_MENU_ITEM m[SCHEME_COUNT];
        ULONG n = 0;
        BOOLEAN on = Pending[SelEvent] != SRC_NONE && HasSound(Pending[SelEvent], SelEvent);
        m[n++] = (SH_MENU_ITEM){ "(None)", CMD_SOURCE + SRC_NONE, FALSE, !on };
        for (ULONG i = 0; i < SCHEME_COUNT; i++)
            if (IsFileScheme(i) && SchemeOffered(i) && HasSound(i, SelEvent)) m[n++] = (SH_MENU_ITEM){ Schemes[i].Name, CMD_SOURCE + (int)i, FALSE, on && Pending[SelEvent] == i };
        RECT r = SoundComboRect(c);
        ShShowPopupMenu(w, m, n, r.left, r.bottom + 1);
    } else if (id == EL_TEST) {
        if (Pending[SelEvent] != SRC_NONE) PlayFrom(Pending[SelEvent], SelEvent);
    } else if (id == EL_STARTUPCK) {
        PendingStartup = !PendingStartup;
        Dirty = TRUE;
    } else if (id == EL_VOLUME) {
        SetVolumeFromX(w, x);
    } else if (id == EL_MUTE) {
        ShSetMute(!Muted);
        ShVolumeChanged();
        ShSaveSettings();
    } else if (id == EL_OK) {
        if (Dirty) Commit();
        ShCloseWindow(w);
    } else if (id == EL_CANCEL) {
        ShCloseWindow(w);
    } else if (id == EL_APPLY) {
        if (Dirty) Commit();
    } else if (id >= EL_EVENT && id < EL_EVENT + SND_COUNT) {
        SelEvent = (ULONG)(id - EL_EVENT);
        if (Dbl && Pending[SelEvent] != SRC_NONE) PlayFrom(Pending[SelEvent], SelEvent);
    }
    ShInvalidateWindow(w);
}

static VOID MenuSounds(PSHWINDOW w, int Cmd)
{
    if (Cmd >= CMD_SCHEME && Cmd < CMD_SCHEME + SCHEME_COUNT) {
        PendingBase = (ULONG)(Cmd - CMD_SCHEME);
        ApplySchemeToMap(PendingBase, Pending);
        Dirty = TRUE;
    } else if (Cmd >= CMD_SOURCE && Cmd < CMD_SOURCE + SCHEME_COUNT) {
        Pending[SelEvent] = (UCHAR)(Cmd - CMD_SOURCE);
        if (Pending[SelEvent] != SRC_NONE) PlayFrom(Pending[SelEvent], SelEvent);
        Dirty = TRUE;
    }
    ShInvalidateWindow(w);
}

static VOID KeySounds(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->E0 && k->Code == 0x48 && PosOf(SelEvent) > 0) SelEvent = Order[PosOf(SelEvent) - 1];
    else if (k->E0 && k->Code == 0x50 && PosOf(SelEvent) + 1 < LISTED) SelEvent = Order[PosOf(SelEvent) + 1];
    else if (k->Code == 0x1C) { if (Dirty) Commit(); ShCloseWindow(w); return; }
    else if (k->Code == 0x01 && !k->E0) { ShCloseWindow(w); return; }
    else if (k->Ch == ' ' && Pending[SelEvent] != SRC_NONE) PlayFrom(Pending[SelEvent], SelEvent);
    else return;
    ShInvalidateWindow(w);
}

static VOID OpenedSounds(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    memcpy(Pending, Map, sizeof(Pending));
    PendingBase = SchemeBase;
    PendingStartup = StartupSound;
    Dirty = FALSE;
}

VOID SoundsInitialize(VOID)
{
    SHWINDOW *w = &SoundsWindow;
    w->Title = "Sound";
    w->Icon = ShIcons.Speaker;
    w->Rect = MakeRect(300, 10, 440 + 2 * FRAME, 128 + LIST_ROWS * ROW_H + 4 + 12 + 136 + 50 + TITLE_H + FRAME);
    w->FixedSize = TRUE;
    w->Paint = PaintSounds;
    w->HitTest = HitSounds;
    w->Click = ClickSounds;
    w->Drag = DragSounds;
    w->Key = KeySounds;
    w->MenuCommand = MenuSounds;
    w->Opened = OpenedSounds;
}
