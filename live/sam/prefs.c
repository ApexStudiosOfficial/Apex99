/*
 * prefs.c - Sam Assistant's small windows: Preferences (the API key, the model, who Sam is and
 * who you are, and the switches), the skin chooser (187 skins by category), the trophy room,
 * Read text aloud, and the sing-along.
 */
#include "sam.h"

extern const PCSTR PersonalityNames[];
extern const ULONG PersonalityCount;

/* ================================================================ Preferences */
static SHWINDOW PrefWin;
enum { PF_EDIT = EL_FIRST, PF_PERSONALITY = EL_FIRST + 20, PF_CHECK = EL_FIRST + 30, PF_OK = EL_FIRST + 50, PF_CANCEL, PF_SHOWKEY };
enum { PE_KEY, PE_MODEL, PE_NAME, PE_CUSTOM, PE_USER, PE_BIRTHDAY, PE_TOWN, PE_COUNT };
static SH_EDIT Edits[PE_COUNT];
static int Focus;
static CHAR Personality[24];
static BOOLEAN Checks[7], FirstRunPrefs;
static PCSTR const EditLabels[PE_COUNT] = { "Claude API key:", "Model:", "Assistant's name:", "Custom personality:", "Your name:", "Your birthday (MM-DD):", "Your town:" };
static PCSTR const CheckLabels[7] = { "Say hello when Sam starts", "Hello about my day (uses Claude)", "Let Sam search the web (costs extra)",
                                      "Holiday costumes", "Sounds", "Screensaver after 5 quiet minutes", "Keep a diary (read at 10 pm)" };

static RECT EditRect(RECT c, int i) { int row = i < PE_CUSTOM ? i : i + 1; return MakeRect(c.left + 170, c.top + 56 + row * 30, c.right - c.left - 190, 24); }
static RECT PersRect(RECT c) { return MakeRect(c.left + 170, c.top + 56 + 3 * 30, 200, 24); }
static RECT CheckRect(RECT c, int i) { return MakeRect(c.left + 20 + (i % 2) * 250, c.top + 56 + 8 * 30 + 6 + (i / 2) * 24, 240, 20); }
static RECT BtnRect(RECT c, int i) { return MakeRect(c.right - 196 + i * 92, c.bottom - 40, 84, 28); }

static VOID PfPaint(PSHWINDOW w, PSURFACE s, RECT c)
{
    GdiFillRect(s, c, 0xFFFFFFFF);
    FontDraw(s, Apxw.FontUiBold, c.left + 20, c.top + 26, "Preferences", ShColors.Heading);
    FontDrawFit(s, Apxw.FontSmall, c.left + 20, c.top + 44, FirstRunPrefs ? "Paste your Claude API key (from platform.claude.com) to start talking to Sam."
                : "Kept in Documents\\Apex Live\\sam.ini on this computer.", 0xFF606870, c.right - c.left - 40);
    for (int i = 0; i < PE_COUNT; i++) {
        RECT r = EditRect(c, i);
        FontDraw(s, Apxw.FontUi, c.left + 20, r.top + 16, EditLabels[i], 0xFF1E242E);
        ShEditPaint(s, r, &Edits[i], Focus == i && ShIsActive(w), (KeQueryTickCount() / 530) % 2 == 0);
    }
    RECT p = PersRect(c);
    FontDraw(s, Apxw.FontUi, c.left + 20, p.top + 16, "Personality:", 0xFF1E242E);
    ShDrawButton(s, p, Personality, w->Hot == PF_PERSONALITY, w->Pressed == PF_PERSONALITY);
    if (Edits[PE_KEY].Password) ShDrawButton(s, MakeRect(c.right - 80, EditRect(c, 0).top - 26, 60, 22), "Show", w->Hot == PF_SHOWKEY, FALSE);
    for (int i = 0; i < 7; i++) {
        RECT r = CheckRect(c, i);
        ShDrawCheckbox(s, r.left, r.top + 3, Checks[i], w->Hot == PF_CHECK + i);
        FontDrawFit(s, Apxw.FontUi, r.left + 20, r.top + 15, CheckLabels[i], 0xFF1E242E, r.right - r.left - 20);
    }
    static PCSTR const b[] = { "OK", "Cancel" };
    for (int i = 0; i < 2; i++) ShDrawButton(s, BtnRect(c, i), b[i], w->Hot == PF_OK + i, w->Pressed == PF_OK + i);
}

static int PfHit(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    for (int i = 0; i < PE_COUNT; i++) { RECT r = EditRect(c, i); if (PtInRect(&r, x, y)) return PF_EDIT + i; }
    RECT r = PersRect(c); if (PtInRect(&r, x, y)) return PF_PERSONALITY;
    r = MakeRect(c.right - 80, EditRect(c, 0).top - 26, 60, 22); if (Edits[PE_KEY].Password && PtInRect(&r, x, y)) return PF_SHOWKEY;
    for (int i = 0; i < 7; i++) { r = CheckRect(c, i); if (PtInRect(&r, x, y)) return PF_CHECK + i; }
    for (int i = 0; i < 2; i++) { r = BtnRect(c, i); if (PtInRect(&r, x, y)) return PF_OK + i; }
    return 0;
}

static VOID PfSave(VOID)
{
    PCHAR outs[PE_COUNT] = { Set.ApiKey, Set.Model, Set.Name, Set.Custom, Set.UserName, Set.Birthday, Set.HomeTown };
    ULONG sizes[PE_COUNT] = { sizeof(Set.ApiKey), sizeof(Set.Model), sizeof(Set.Name), sizeof(Set.Custom), sizeof(Set.UserName), sizeof(Set.Birthday), sizeof(Set.HomeTown) };
    for (int i = 0; i < PE_COUNT; i++) {
        PCSTR t = Edits[i].Text;
        while (*t == ' ') t++;
        strncpy(outs[i], t, sizes[i] - 1);
        outs[i][sizes[i] - 1] = 0;
        ULONG n = (ULONG)strlen(outs[i]);
        while (n && outs[i][n - 1] == ' ') outs[i][--n] = 0;
    }
    /* a birthday has to look like MM-DD */
    if (Set.Birthday[0] && (strlen(Set.Birthday) != 5 || Set.Birthday[2] != '-' || atoi(Set.Birthday) < 1 || atoi(Set.Birthday) > 12)) Set.Birthday[0] = 0;
    strcpy(Set.Personality, Personality);
    BOOLEAN *flags[7] = { &Set.Greet, &Set.SmartGreet, &Set.WebSearch, &Set.HolidayFaces, &Set.Sounds, &Set.Screensaver, &Set.Diary };
    for (int i = 0; i < 7; i++) *flags[i] = Checks[i];
    SettingsSave();
    NotebookRefresh();
    FaceRefreshHoliday();
    if (FirstRunPrefs && Set.ApiKey[0]) { Say(WHO_NOTE, "Your key is saved. Say hello to Sam!"); }
}

static VOID PfClick(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl);
    RECT c = ShClientRect(w);
    if (id >= PF_EDIT && id < PF_EDIT + PE_COUNT) { Focus = id - PF_EDIT; ShEditClick(&Edits[Focus], EditRect(c, Focus), x); }
    else if (id == PF_PERSONALITY) {
        static SH_MENU_ITEM m[8];
        for (ULONG i = 0; i < PersonalityCount; i++) m[i] = (SH_MENU_ITEM){ PersonalityNames[i], 500 + (int)i, FALSE, !strcmp(Personality, PersonalityNames[i]), NULL, 0, TRUE, FALSE };
        RECT p = PersRect(c);
        ShShowPopupMenu(w, m, PersonalityCount, p.left, p.bottom);
    } else if (id == PF_SHOWKEY) Edits[PE_KEY].Password = FALSE;
    else if (id >= PF_CHECK && id < PF_CHECK + 7) Checks[id - PF_CHECK] = !Checks[id - PF_CHECK];
    else if (id == PF_OK) { PfSave(); ShCloseWindow(w); return; }
    else if (id == PF_CANCEL) { ShCloseWindow(w); return; }
    ShInvalidateWindow(w);
}

static VOID PfMenu(PSHWINDOW w, int Cmd)
{
    if (Cmd >= 500 && Cmd < 500 + (int)PersonalityCount) strcpy(Personality, PersonalityNames[Cmd - 500]);
    ShInvalidateWindow(w);
}

static VOID PfKey(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Up) return;
    if (k->Code == 0x01) { ShCloseWindow(w); return; }
    if (k->Ch == '\n') { PfSave(); ShCloseWindow(w); return; }
    if (k->Code == 0x0F) { Focus = (Focus + (k->Shift ? PE_COUNT - 1 : 1)) % PE_COUNT; ShInvalidateWindow(w); return; }
    if (ShEditKey(&Edits[Focus], k)) ShInvalidateWindow(w);
}

static VOID PfTick(PSHWINDOW w) { static ULONG last; ULONG t = (ULONG)KeQueryTickCount() / 530; if (t != last) { last = t; ShInvalidateWindow(w); } }

VOID PrefsOpen(BOOLEAN FirstRun)
{
    FirstRunPrefs = FirstRun;
    PCSTR vals[PE_COUNT] = { Set.ApiKey, Set.Model[0] ? Set.Model : SamModel(), Set.Name[0] ? Set.Name : "Sam", Set.Custom, Set.UserName, Set.Birthday, Set.HomeTown };
    for (int i = 0; i < PE_COUNT; i++) ShEditSet(&Edits[i], vals[i], FALSE);
    Edits[PE_KEY].Password = Set.ApiKey[0] != 0;
    strcpy(Personality, Set.Personality[0] ? Set.Personality : "Classic Sam");
    BOOLEAN flags[7] = { Set.Greet, Set.SmartGreet, Set.WebSearch, Set.HolidayFaces, Set.Sounds, Set.Screensaver, Set.Diary };
    memcpy(Checks, flags, sizeof(Checks));
    Focus = 0;
    if (!PrefWin.Paint) {
        PrefWin.Title = "Sam Assistant - Preferences";
        PrefWin.Icon = SamWin.Icon;
        PrefWin.FixedSize = TRUE;
        PrefWin.Paint = PfPaint;
        PrefWin.HitTest = PfHit;
        PrefWin.Click = PfClick;
        PrefWin.Key = PfKey;
        PrefWin.Tick = PfTick;
        PrefWin.MenuCommand = PfMenu;
        ShRegisterWindow(&PrefWin);
    }
    PrefWin.Rect = MakeRect(SamWin.Rect.left + 60, SamWin.Rect.top + 50, 540 + 2 * FRAME, 470 + TITLE_H + FRAME);
    ShOpenWindow(&PrefWin);
    ShBringToFront(&PrefWin);
}

/* ================================================================ the skin chooser */
static SHWINDOW SkinWin;
static LONG SkinScroll;
#define TILE_W 168
#define TILE_H 58
enum { SK_TILE = 1000, SK_CLOSE = EL_FIRST };

/* where each thing goes: category headings and tiles, laid out down the window */
typedef struct { BOOLEAN Head; ULONG Index; RECT R; } SKIN_ITEM;
static SKIN_ITEM SkinItems[220];
static ULONG SkinItemCount;
static LONG SkinTotal;

static VOID SkLayout(RECT c)
{
    SkinItemCount = 0;
    LONG cols = MAX(1, (c.right - c.left - 24) / TILE_W), y = c.top + 46 - SkinScroll;
    for (ULONG cat = 0; cat < SamCategoryCount; cat++) {
        ULONG n = 0;
        for (ULONG i = 0; i < SamSkinCount; i++) if (SamSkins[i].Category == cat) n++;
        if (!n) continue;
        SkinItems[SkinItemCount++] = (SKIN_ITEM){ TRUE, cat, MakeRect(c.left + 12, y, c.right - c.left - 24, 26) };
        y += 28;
        ULONG k = 0;
        for (ULONG i = 0; i < SamSkinCount && SkinItemCount < ARRAYSIZE(SkinItems); i++) {
            if (SamSkins[i].Category != cat) continue;
            SkinItems[SkinItemCount++] = (SKIN_ITEM){ FALSE, i, MakeRect(c.left + 12 + (LONG)(k % (ULONG)cols) * TILE_W, y + (LONG)(k / (ULONG)cols) * TILE_H, TILE_W - 8, TILE_H - 6) };
            k++;
        }
        y += (LONG)((k + (ULONG)cols - 1) / (ULONG)cols) * TILE_H + 6;
    }
    SkinTotal = y + SkinScroll - c.top;
}

static VOID SkPaint(PSHWINDOW w, PSURFACE s, RECT c)
{
    GdiFillRect(s, c, 0xFFF4F5F7);
    SkLayout(c);
    RECT clip = s->Clip, area = MakeRect(c.left, c.top + 40, c.right - c.left, c.bottom - c.top - 40), cl;
    for (ULONG i = 0; i < SkinItemCount; i++) {
        SKIN_ITEM *it = &SkinItems[i];
        if (it->R.bottom < area.top || it->R.top > area.bottom) continue;
        if (!IntersectRect(&cl, &clip, &area)) break;
        GdiSetClip(s, &cl);
        if (it->Head) {
            FontDraw(s, Apxw.FontUiBold, it->R.left, it->R.top + 18, SamCategories[it->Index], ShColors.Heading);
            GdiFillRect(s, MakeRect(it->R.left, it->R.bottom - 2, it->R.right - it->R.left, 1), 0xFFD0D4DA);
        } else {
            BOOLEAN cur = it->Index == SkinIndex, hot = w->Hot == SK_TILE + (int)it->Index;
            if (cur || hot) GdiRoundRect(s, it->R, 4, cur ? 0xFFCCE4F7 : 0xFFE5F1FB, cur ? 0xFFCCE4F7 : 0xFFE5F1FB);
            if (cur) GdiRoundFrame(s, it->R, 4, 0xFF3C7FB1);
            SkinSwatch(s, MakeRect(it->R.left + 4, it->R.top + 4, 60, it->R.bottom - it->R.top - 8), it->Index);
            ShDrawWrapped(s, Apxw.FontSmall, it->R.left + 70, it->R.top + 16, it->R.right - it->R.left - 74, SamSkins[it->Index].Name, 0xFF1E242E, 3);
        }
        GdiSetClip(s, &clip);
    }
    GdiFillRect(s, MakeRect(c.left, c.top, c.right - c.left, 40), 0xFFFFFFFF);
    CHAR t[160];
    _snprintf(t, sizeof(t), "%u skins. Wearing: %s. Click one to put it on.", SamSkinCount, Skin()->Name);
    FontDraw(s, Apxw.FontUi, c.left + 14, c.top + 25, t, 0xFF1E242E);
    GdiFillRect(s, MakeRect(c.left, c.top + 39, c.right - c.left, 1), 0xFFD0D4DA);
}

static int SkHit(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    if (y < c.top + 40) return 0;
    SkLayout(c);
    for (ULONG i = 0; i < SkinItemCount; i++) if (!SkinItems[i].Head && PtInRect(&SkinItems[i].R, x, y)) return SK_TILE + (int)SkinItems[i].Index;
    return 0;
}

static VOID SkClick(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl);
    if (id >= SK_TILE && id < SK_TILE + (int)SamSkinCount) SkinApply((ULONG)(id - SK_TILE));
    ShInvalidateWindow(w);
}

static VOID SkWheel(PSHWINDOW w, LONG Delta)
{
    RECT c = ShClientRect(w);
    SkinScroll = CLAMP(SkinScroll - Delta, 0, MAX(0, SkinTotal - (c.bottom - c.top) + 20));
    ShInvalidateWindow(w);
}

static VOID SkKey(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Up) return;
    if (k->Code == 0x01) ShCloseWindow(w);
    else if (k->Code == 0x49) SkWheel(w, 300);
    else if (k->Code == 0x51) SkWheel(w, -300);
}

VOID SkinsOpen(VOID)
{
    if (!SkinWin.Paint) {
        SkinWin.Title = "Sam Assistant - Skins";
        SkinWin.Icon = SamWin.Icon;
        SkinWin.MinW = 420;
        SkinWin.MinH = 300;
        SkinWin.Paint = SkPaint;
        SkinWin.HitTest = SkHit;
        SkinWin.Click = SkClick;
        SkinWin.Wheel = SkWheel;
        SkinWin.Key = SkKey;
        ShRegisterWindow(&SkinWin);
        RECT wa = ShWorkArea();
        SkinWin.Rect = MakeRect(wa.left + 60, wa.top + 30, MIN(4 * TILE_W + 40 + 2 * FRAME, wa.right - wa.left - 80), MIN(620, wa.bottom - wa.top - 60));
    }
    ShOpenWindow(&SkinWin);
    ShBringToFront(&SkinWin);
}

/* ================================================================ the trophy room */
static SHWINDOW TrophyWin;
static LONG TrophyScroll;

static VOID TrPaint(PSHWINDOW w, PSURFACE s, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    GdiFillRect(s, c, 0xFF20242C);
    ULONG got = 0;
    for (ULONG i = 0; i < AchievementCount; i++) if (Set.Achievements & (1u << i)) got++;
    CHAR t[80];
    _snprintf(t, sizeof(t), "Trophy room: %u of %u", got, AchievementCount);
    FontDraw(s, Apxw.FontUiBold, c.left + 16, c.top + 28, t, 0xFFFFD34D);
    RECT clip = s->Clip, area = MakeRect(c.left, c.top + 44, c.right - c.left, c.bottom - c.top - 44), cl;
    if (!IntersectRect(&cl, &clip, &area)) return;
    GdiSetClip(s, &cl);
    for (ULONG i = 0; i < AchievementCount; i++) {
        BOOLEAN have = (Set.Achievements & (1u << i)) != 0;
        LONG y = c.top + 48 + (LONG)i * 46 - TrophyScroll;
        RECT r = MakeRect(c.left + 12, y, c.right - c.left - 24, 40);
        GdiRoundRect(s, r, 6, have ? 0xFF3A3420 : 0xFF2A2E36, have ? 0xFF2C281A : 0xFF262A31);
        /* a cup, or a lock */
        LONG cx = r.left + 22, cy = r.top + 20;
        if (have) {
            GdiRoundRect(s, MakeRect(cx - 9, cy - 11, 18, 13), 6, 0xFFFFD34D, 0xFFE0A520);
            GdiFillRect(s, MakeRect(cx - 2, cy + 2, 4, 5), 0xFFE0A520);
            GdiFillRect(s, MakeRect(cx - 7, cy + 7, 14, 3), 0xFFE0A520);
        } else {
            GdiRoundFrame(s, MakeRect(cx - 5, cy - 11, 10, 10), 5, 0xFF707784);
            GdiRoundRect(s, MakeRect(cx - 8, cy - 4, 16, 12), 2, 0xFF707784, 0xFF5A606B);
        }
        FontDraw(s, Apxw.FontUiBold, r.left + 44, r.top + 17, Achievements[i].Title, have ? 0xFFFFFFFF : 0xFF9AA0AA);
        FontDraw(s, Apxw.FontSmall, r.left + 44, r.top + 33, Achievements[i].Text, have ? 0xFFDDD6C0 : 0xFF7A808A);
    }
    GdiSetClip(s, &clip);
}

static VOID TrWheel(PSHWINDOW w, LONG Delta)
{
    RECT c = ShClientRect(w);
    TrophyScroll = CLAMP(TrophyScroll - Delta, 0, MAX(0, (LONG)AchievementCount * 46 + 60 - (c.bottom - c.top)));
    ShInvalidateWindow(w);
}
static int TrHit(PSHWINDOW w, LONG x, LONG y, RECT c) { UNREFERENCED_PARAMETER(w); UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(c); return 0; }
static VOID TrKey(PSHWINDOW w, PKEY_EVENT k) { if (!k->Up && k->Code == 0x01) ShCloseWindow(w); }

VOID TrophiesOpen(VOID)
{
    if (!TrophyWin.Paint) {
        TrophyWin.Title = "Sam Assistant - Trophy room";
        TrophyWin.Icon = SamWin.Icon;
        TrophyWin.FixedSize = TRUE;
        TrophyWin.Paint = TrPaint;
        TrophyWin.HitTest = TrHit;
        TrophyWin.Wheel = TrWheel;
        TrophyWin.Key = TrKey;
        TrophyWin.NoDarkFilter = TRUE;
        ShRegisterWindow(&TrophyWin);
    }
    TrophyWin.Rect = MakeRect(SamWin.Rect.left + 80, SamWin.Rect.top + 40, 440 + 2 * FRAME, MIN(560, ShWorkArea().bottom - SamWin.Rect.top - 60) + TITLE_H + FRAME);
    ShOpenWindow(&TrophyWin);
    ShBringToFront(&TrophyWin);
}

/* ================================================================ Read text aloud, and the sing-along */
static SHWINDOW TextWin;
static OFC_TEXT Box;
static BOOLEAN Singing;
static int Melody;
enum { TX_BOX = EL_FIRST, TX_GO, TX_STOP, TX_MELODY };

static RECT TxBox(RECT c) { return MakeRect(c.left + 14, c.top + 44, c.right - c.left - 28, c.bottom - c.top - 100); }
static RECT TxBtn(RECT c, int i) { return MakeRect(c.right - 14 - (2 - i) * 104, c.bottom - 44, 96, 28); }
static RECT TxMelody(RECT c) { return MakeRect(c.left + 80, c.bottom - 44, 170, 28); }

static VOID TxPaint(PSHWINDOW w, PSURFACE s, RECT c)
{
    GdiFillRect(s, c, 0xFFFFFFFF);
    FontDrawFit(s, Apxw.FontUi, c.left + 14, c.top + 26, Singing ? "Lyrics, one line at a time. A number in brackets after a word, like you[7], sets its note."
                : "Type or paste something for Sam to read out.", 0xFF1E242E, c.right - c.left - 28);
    RECT b = TxBox(c);
    GdiRoundFrame(s, b, 0, 0xFF7F9DB9);
    OfcTextPaint(&Box, s, InflateRectR(b, -4), ShIsActive(w), (KeQueryTickCount() / 530) % 2 == 0);
    if (Singing) {
        FontDraw(s, Apxw.FontUi, c.left + 14, c.bottom - 25, "Melody:", 0xFF1E242E);
        ShDrawButton(s, TxMelody(c), Melodies[Melody], w->Hot == TX_MELODY, w->Pressed == TX_MELODY);
    }
    ShDrawButton(s, TxBtn(c, 0), Singing ? "Sing" : "Read aloud", w->Hot == TX_GO, w->Pressed == TX_GO);
    ShDrawButton(s, TxBtn(c, 1), "Stop", w->Hot == TX_STOP, w->Pressed == TX_STOP);
}

static int TxHit(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    RECT r = TxBox(c); if (PtInRect(&r, x, y)) return TX_BOX;
    r = TxBtn(c, 0); if (PtInRect(&r, x, y)) return TX_GO;
    r = TxBtn(c, 1); if (PtInRect(&r, x, y)) return TX_STOP;
    r = TxMelody(c); if (Singing && PtInRect(&r, x, y)) return TX_MELODY;
    return 0;
}

static VOID TxClick(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    RECT c = ShClientRect(w);
    if (id == TX_BOX) OfcTextClick(&Box, InflateRectR(TxBox(c), -4), x, y, FALSE, Dbl);
    else if (id == TX_STOP) StopSpeaking();
    else if (id == TX_MELODY) {
        static SH_MENU_ITEM m[8];
        for (ULONG i = 0; i < MelodyCount; i++) m[i] = (SH_MENU_ITEM){ Melodies[i], 600 + (int)i, FALSE, (int)i == Melody, NULL, 0, TRUE, FALSE };
        RECT r = TxMelody(c);
        ShShowPopupMenu(w, m, MelodyCount, r.left, r.bottom);
    } else if (id == TX_GO && Box.Len) {
        PCHAR t = OfcStrDupN(Box.Text, Box.Len);
        if (t) {
            StopSpeaking();
            if (Singing) Sing(t, Melody);
            else {
                Unlock("read_aloud");
                if (Set.Duet && VoiceDuet() >= 0) {
                    /* a duet: the two voices take alternate lines, like a script */
                    int k = 0;
                    for (PCHAR l = t; l && *l; ) { PCHAR e = strchr(l, '\n'); if (e) *e++ = 0; if (*l) SpeakAs(l, k++ % 2 ? VoiceDuet() : VoiceMain()); l = e; }
                } else Speak(t);
            }
            ExFreePool(t);
        }
    }
    ShInvalidateWindow(w);
}

static VOID TxMenu(PSHWINDOW w, int Cmd) { if (Cmd >= 600 && Cmd < 600 + (int)MelodyCount) Melody = Cmd - 600; ShInvalidateWindow(w); }
static VOID TxKey(PSHWINDOW w, PKEY_EVENT k) { if (k->Up) return; if (k->Code == 0x01) { ShCloseWindow(w); return; } if (OfcTextKey(&Box, k)) ShInvalidateWindow(w); }
static VOID TxDrag(PSHWINDOW w, int id, LONG x, LONG y, DRAG_PHASE p) { UNREFERENCED_PARAMETER(p); if (id == TX_BOX) { OfcTextDrag(&Box, InflateRectR(TxBox(ShClientRect(w)), -4), x, y); ShInvalidateWindow(w); } }

static VOID TextOpen(BOOLEAN Sing)
{
    if (!TextWin.Paint) {
        OfcTextInit(&Box, Apxw.FontUi);
        TextWin.Icon = SamWin.Icon;
        TextWin.MinW = 420;
        TextWin.MinH = 260;
        TextWin.Paint = TxPaint;
        TextWin.HitTest = TxHit;
        TextWin.Click = TxClick;
        TextWin.Key = TxKey;
        TextWin.Drag = TxDrag;
        TextWin.MenuCommand = TxMenu;
        ShRegisterWindow(&TextWin);
        TextWin.Rect = MakeRect(SamWin.Rect.left + 100, SamWin.Rect.top + 80, 520, 380);
    }
    if (Singing != Sing || !Box.Len) {
        Singing = Sing;
        static const CHAR twinkle[] = "Twin[0] kle[0] twin[7] kle[7] lit[9] tle[9] star[7]\nHow[5] I[5] won[4] der[4] what[2] you[2] are[0]";
        if (Sing) OfcTextSet(&Box, twinkle, sizeof(twinkle) - 1);
        else OfcTextSet(&Box, "", 0);
    }
    TextWin.Title = Sing ? "Sam Assistant - Sing-along" : "Sam Assistant - Read aloud";
    ShOpenWindow(&TextWin);
    ShBringToFront(&TextWin);
}

VOID ReadAloudOpen(VOID) { TextOpen(FALSE); }
VOID SingAlongOpen(VOID) { TextOpen(TRUE); }
