/*
 * filmedit.c - Apex Film Editor's window (Milestone 32).
 *
 * Three pages, along the bottom like a grading suite's:
 *   Edit      the media you've added, the monitor, and the timeline - video, words, the clips'
 *             sound and music - where clips are dragged into order and trimmed at their edges
 *   Color     the monitor beside the scopes (waveform, RGB parade, vectorscope, histogram);
 *             lift, gamma and gain wheels with their masters; exposure, contrast, saturation,
 *             temperature and tint; Auto Color; one clip at a time, or copied to all
 *   Deliver   the film's size, frame rate and quality, where it goes, and Render
 * and the Ribbon above, the way the movie makers had it: Home (add, titles, captions, credits,
 * AutoMovie, split), Animations (transitions, pan and zoom), Visual Effects (looks), Project,
 * View, and the clip's own tabs when one is picked.
 */
#include "fe.h"

static SHWINDOW Win;
static const OFC_APP App = { "Apex Film Editor", RGB(122, 52, 150), RGB(90, 34, 112), OBS_DOCUMENT, NULL, 0,
                             G_TRANSITION, "Make films from your videos, photos and music" };
static OFC_DOC Doc;
static DECODERS Ui;                          /* the window's decoders (the export has its own) */
static int Page;                             /* 0 Edit, 1 Color, 2 Deliver */
static int Sel = -1, SelMusic = -1, SelMedia = -1;
static LONG Playhead;                        /* ms */
static LONG Pps = 60;                        /* the timeline's pixels a second */
static LONG TlScroll;                        /* ms at the timeline's left edge */
static LONG PoolScroll;
static int ScopeKind = SC_WAVE;
static CHAR Status[200];
static LV_SETTINGS Set;
static GRADE Copied;
static BOOLEAN HaveCopied;

static VOID FirstLine(PCSTR t, PCHAR o, ULONG n) { ULONG i = 0; while (t[i] && t[i] != '\n' && i + 1 < n) { o[i] = t[i]; i++; } o[i] = 0; }
static BOOLEAN IsChrome(int id) { return id >= OFC_TABID && id < 0x500000; }
static VOID Changed(VOID) { OfcDocChanged(&Doc); }

/* ------------------------------------------------------------ the preview */
static PSURFACE Prev;
static LONG PrevAt = -1;
static BOOLEAN PrevDirty = TRUE;
static volatile BOOLEAN Playing;
static LONG PlayFrom;
static ULONGLONG PlayT0;
/* the sound, fed by a thread while playing */
static volatile BOOLEAN AudRun;
static volatile LONG AudStream = -1;
static volatile LONGLONG AudWritten;
static volatile BOOLEAN AudAlive;

static VOID AudioThread(PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    PSHORT buf = OfcAlloc(2048 * 4);
    LONG s = AudStreamOpen(44100, 2);
    AudStream = s;
    LONG from = (LONG)((LONGLONG)PlayFrom * 441 / 10);
    while (AudRun && buf && s >= 0) {
        if (AudStreamQueued(s) > 44100 / 4) { KeSleepMs(10); continue; }
        MixAudio(from + (LONG)AudWritten, buf, 2048);
        AudStreamWrite(s, buf, 2048, 2, FALSE);
        AudWritten += 2048;
    }
    if (s >= 0) AudStreamClose(s);
    AudStream = -1;
    if (buf) ExFreePool(buf);
    AudAlive = FALSE;
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static LONG PlayClock(VOID)
{
    LONG s = AudStream;
    if (s >= 0 && AudWritten) {
        LONGLONG played = AudWritten - (LONGLONG)AudStreamQueued(s);
        return PlayFrom + (LONG)(MAX(played, 0LL) * 10 / 441);
    }
    return PlayFrom + (LONG)(KeQueryTickCount() - PlayT0);
}

static VOID Stop(VOID)
{
    if (!Playing) return;
    Playing = FALSE;
    AudRun = FALSE;
    while (AudAlive) KeSleepMs(5);
    PrevDirty = TRUE;
}

static VOID Play(VOID)
{
    if (Playing) { Playhead = PlayClock(); Stop(); return; }
    if (!Pj.ClipCount) return;
    if (Playhead >= FilmLen() - 50) Playhead = 0;
    strcpy(Status, "Getting the sound ready...");
    ShInvalidateWindow(&Win);
    for (ULONG i = 0; i < MediaCount; i++) if (Media[i].HasAudio) MediaPcm(&Media[i]);
    Status[0] = 0;
    PlayFrom = Playhead;
    PlayT0 = KeQueryTickCount();
    AudWritten = 0;
    AudRun = TRUE;
    AudAlive = TRUE;
    if (!NT_SUCCESS(PsCreateSystemThread(NULL, AudioThread, NULL, 9, "FilmSound"))) AudAlive = AudRun = FALSE;
    Playing = TRUE;
}

static VOID Seek(LONG Ms)
{
    BOOLEAN was = Playing;
    Stop();
    Playhead = CLAMP(Ms, 0, MAX(FilmLen() - 1, 0));
    PrevDirty = TRUE;
    if (was) Play();
}

/* ------------------------------------------------------------ the Ribbon */
enum {
    ID_ADDVIDEO = OFC_FIRST, ID_ADDMUSIC, ID_TITLE, ID_CAPTION, ID_CREDITS, ID_AUTOMOVIE, ID_SPLIT, ID_DELETE, ID_SNAPSHOT, ID_SAVEMOVIE,
    ID_TRANS, ID_TRANSLEN, ID_TRANSALL, ID_MOTION, ID_MOTIONALL,
    ID_LOOKS, ID_AUTOCOLOR, ID_COLORPAGE, ID_LOOKALL, ID_RESETCOLOR,
    ID_WIDE, ID_NARROW, ID_VIDVOL, ID_MUSVOL, ID_FILMNAME,
    ID_ZOOMIN, ID_ZOOMOUT, ID_FIT, ID_EDITPAGE, ID_DELIVERPAGE,
    ID_HASCLIP, ID_HASTEXT, ID_HASMUSIC,
    ID_VOLUME, ID_MUTE, ID_SPEED, ID_DURATION, ID_SETSTART, ID_SETEND, ID_EDITTEXT, ID_TEXTSTYLE, ID_TEXTCOLOR, ID_BACKCOLOR,
    ID_MUSICVOL, ID_FADEIN, ID_FADEOUT, ID_MUSICDEL, ID_MOVELEFT, ID_MOVERIGHT,
    ID_SAVE, ID_UNDO_, ID_PLAY,
};
enum { M_VOLUME = 2000, M_SPEED = 2100, M_DURATION = 2200, M_TRANSLEN = 2300, M_VIDVOL = 2400, M_MUSVOL = 2500, M_FADEIN = 2600, M_FADEOUT = 2700, M_MUSICVOL = 2800 };

static const OFC_ITEM AddItems[] = {
    { ID_ADDVIDEO, OB_BUTTON, G_PICTURE, OF_LARGE, "Add Videos\nand Photos", 0, "Add Videos and Photos\nMPEG-1 and Motion JPEG films; PNG, JPEG, GIF, BMP and WebP photos." },
    { ID_ADDMUSIC, OB_BUTTON, G_PLAY, OF_LARGE, "Add\nMusic", 0, "Add Music\nAn MP3 or WAV song under the film, from the playhead." },
    { ID_TITLE, OB_BUTTON, G_HEADING, 0, "Title", 0, "Title\nA card of words before the clip that's picked." },
    { ID_CAPTION, OB_BUTTON, G_TEXTBOX, OF_ROW, "Caption", 0, "Caption\nWords over the picked clip." },
    { ID_CREDITS, OB_BUTTON, G_LIST, OF_ROW, "Credits", 0, "Credits\nRolling credits at the end." },
};
static const OFC_ITEM AutoItems[] = {
    { ID_AUTOMOVIE, OB_BUTTON, G_SPELL, OF_LARGE, "AutoMovie", 0, "AutoMovie\nTransitions, pan and zoom, a title and credits, all at once." },
};
static const OFC_ITEM EditItems[] = {
    { ID_SPLIT, OB_BUTTON, G_SPLIT, 0, "Split", 0, "Split (M)\nCut the clip in two at the playhead." },
    { ID_DELETE, OB_BUTTON, G_DELETE, OF_ROW, "Remove", 0, "Remove (Delete)\nTake the picked clip out of the film." },
    { ID_SNAPSHOT, OB_BUTTON, G_PICTURE, OF_ROW, "Snapshot", 0, "Snapshot\nSave the picture at the playhead as a photo." },
};
static const OFC_ITEM ShareItems[] = {
    { ID_SAVEMOVIE, OB_BUTTON, G_SAVEAS, OF_LARGE, "Save\nMovie", 0, "Save Movie\nMake the film: choose its size and quality on the Deliver page." },
};
static const OFC_GROUP HomeGroups[] = {
    OFC_GROUP_OF("Add", AddItems, 0), OFC_GROUP_OF("AutoMovie", AutoItems, 0), OFC_GROUP_OF("Editing", EditItems, 0), OFC_GROUP_OF("Share", ShareItems, 0),
};
static const OFC_ITEM TransItems[] = {
    { ID_TRANS, OB_GALLERY, G_NONE, 0, "Transitions", 380, "Transition\nHow the picked clip begins: out of the one before." },
    { ID_TRANSLEN, OB_DROP, G_NONE, OF_COL, "Duration", 80, "How long the transition takes" },
    { ID_TRANSALL, OB_BUTTON, G_SELECT, OF_ROW, "Apply to All", 0, "Use this transition between every clip" },
};
static const OFC_ITEM MotionItems[] = {
    { ID_MOTION, OB_GALLERY, G_NONE, 0, "Pan and Zoom", 300, "Pan and Zoom\nMove across a photo while it's on screen." },
    { ID_MOTIONALL, OB_BUTTON, G_SELECT, OF_COL, "Apply to All", 0, "Pan and zoom every photo (alternating)" },
};
static const OFC_GROUP AnimGroups[] = { OFC_GROUP_OF("Transitions", TransItems, 0), OFC_GROUP_OF("Pan and Zoom", MotionItems, 0) };
static const OFC_ITEM LookItems[] = {
    { ID_LOOKS, OB_GALLERY, G_NONE, 0, "Looks", 440, "Look\nA grade for the picked clip: film, teal and orange, noir..." },
    { ID_LOOKALL, OB_BUTTON, G_SELECT, OF_COL, "Apply to All", 0, "Give every clip this clip's grade" },
    { ID_RESETCOLOR, OB_BUTTON, G_UNDO, OF_ROW, "Reset", 0, "Back to the clip's own colours" },
};
static const OFC_ITEM GradeItems[] = {
    { ID_AUTOCOLOR, OB_BUTTON, G_SPELL, OF_LARGE, "Auto\nColor", 0, "Auto Color\nBalance the picked clip's colours and range." },
    { ID_COLORPAGE, OB_BUTTON, G_FILL, OF_LARGE, "Color\nPage", 0, "Color Page\nWheels, sliders and scopes, for grading by hand." },
};
static const OFC_GROUP FxGroups[] = { OFC_GROUP_OF("Looks", LookItems, 0), OFC_GROUP_OF("Grade", GradeItems, 0) };
static const OFC_ITEM ShapeItems[] = {
    { ID_WIDE, OB_TOGGLE, G_LAYOUT, OF_LARGE, "Widescreen\n(16:9)", 0, "Widescreen (16:9)" },
    { ID_NARROW, OB_TOGGLE, G_PAGE, OF_LARGE, "Standard\n(4:3)", 0, "Standard (4:3)" },
};
static const OFC_ITEM MixItems[] = {
    { ID_VIDVOL, OB_DROP, G_NONE, 0, "Video", 90, "The clips' own sound, over the whole film" },
    { ID_MUSVOL, OB_DROP, G_NONE, OF_ROW, "Music", 90, "The music, over the whole film" },
    { ID_FILMNAME, OB_BUTTON, G_PEN, OF_COL, "Film Name...", 0, "The film's name (for the file and the credits)" },
};
static const OFC_GROUP ProjGroups[] = { OFC_GROUP_OF("Shape", ShapeItems, 0), OFC_GROUP_OF("Audio Mix", MixItems, 0) };
static const OFC_ITEM ZoomItems[] = {
    { ID_ZOOMIN, OB_BUTTON, G_GROW, OF_LARGE, "Zoom\nIn", 0, "Zoom In (+)" },
    { ID_ZOOMOUT, OB_BUTTON, G_SHRINK, OF_LARGE, "Zoom\nOut", 0, "Zoom Out (-)" },
    { ID_FIT, OB_BUTTON, G_ZOOM, OF_LARGE, "Whole\nFilm", 0, "The whole film on the timeline" },
};
static const OFC_ITEM PageItems[] = {
    { ID_EDITPAGE, OB_TOGGLE, G_TRANSITION, OF_LARGE, "Edit", 0, "The Edit page" },
    { ID_COLORPAGE, OB_TOGGLE, G_FILL, OF_LARGE, "Color", 0, "The Color page" },
    { ID_DELIVERPAGE, OB_TOGGLE, G_SAVEAS, OF_LARGE, "Deliver", 0, "The Deliver page" },
};
static const OFC_GROUP ViewGroups[] = { OFC_GROUP_OF("Timeline", ZoomItems, 0), OFC_GROUP_OF("Pages", PageItems, 0) };
/* the picked clip's tabs */
static const OFC_ITEM ClipAudio[] = {
    { ID_VOLUME, OB_DROP, G_NONE, 0, "Volume", 90, "The clip's sound" },
    { ID_MUTE, OB_TOGGLE, G_NONE, OF_ROW, "Mute", 0, "No sound from this clip" },
};
static const OFC_ITEM ClipAdjust[] = {
    { ID_SPEED, OB_DROP, G_NONE, 0, "Speed", 90, "Faster or slower (sound plays at normal speed only)" },
    { ID_DURATION, OB_DROP, G_NONE, OF_ROW, "Duration", 90, "How long a photo or title stays" },
};
static const OFC_ITEM ClipEdit[] = {
    { ID_SPLIT, OB_BUTTON, G_SPLIT, OF_LARGE, "Split", 0, "Split at the playhead" },
    { ID_SETSTART, OB_BUTTON, G_PREV, 0, "Set Start Point", 0, "The clip starts at the playhead" },
    { ID_SETEND, OB_BUTTON, G_NEXT, OF_ROW, "Set End Point", 0, "The clip ends at the playhead" },
    { ID_MOVELEFT, OB_BUTTON, G_BACKOBJ, OF_COL, "Move Earlier", 0, "Move the clip one place earlier" },
    { ID_MOVERIGHT, OB_BUTTON, G_FORWARDOBJ, OF_ROW, "Move Later", 0, "Move the clip one place later" },
};
static const OFC_GROUP ClipGroups[] = { OFC_GROUP_OF("Audio", ClipAudio, 0), OFC_GROUP_OF("Adjust", ClipAdjust, 0), OFC_GROUP_OF("Editing", ClipEdit, 0) };
static const OFC_ITEM TextItems[] = {
    { ID_EDITTEXT, OB_BUTTON, G_PEN, OF_LARGE, "Edit\nText", 0, "Edit Text\nThe words (Shift+Enter in the box: a new line)." },
    { ID_TEXTSTYLE, OB_GALLERY, G_NONE, 0, "Effects", 300, "How the words appear" },
    { ID_TEXTCOLOR, OB_COLOR, G_TEXTCOLOR, OF_COL, "Text Color", 0, "Text Color" },
    { ID_BACKCOLOR, OB_COLOR, G_FILL, OF_ROW, "Background", 0, "A title card's background" },
};
static const OFC_GROUP TextGroups[] = { OFC_GROUP_OF("Text", TextItems, 0) };
static const OFC_ITEM MusicItems[] = {
    { ID_MUSICVOL, OB_DROP, G_NONE, 0, "Volume", 90, "The song's volume" },
    { ID_FADEIN, OB_DROP, G_NONE, OF_ROW, "Fade In", 90, "Fade In" },
    { ID_FADEOUT, OB_DROP, G_NONE, OF_ROW, "Fade Out", 90, "Fade Out" },
    { ID_MUSICDEL, OB_BUTTON, G_DELETE, OF_LARGE | OF_COL, "Remove", 0, "Take the song out" },
};
static const OFC_GROUP MusicGroups[] = { OFC_GROUP_OF("Music", MusicItems, 0) };
static const OFC_TAB Tabs[] = {
    OFC_TAB_OF("Home", HomeGroups), OFC_TAB_OF("Animations", AnimGroups), OFC_TAB_OF("Visual Effects", FxGroups),
    OFC_TAB_OF("Project", ProjGroups), OFC_TAB_OF("View", ViewGroups),
    { "Edit", ClipGroups, ARRAYSIZE(ClipGroups), ID_HASCLIP, "Video Tools", RGB(220, 120, 30) },
    { "Format", TextGroups, ARRAYSIZE(TextGroups), ID_HASTEXT, "Text Tools", RGB(60, 150, 70) },
    { "Options", MusicGroups, ARRAYSIZE(MusicGroups), ID_HASMUSIC, "Music Tools", RGB(40, 120, 200) },
};
static const OFC_ITEM Qat[] = {
    { ID_SAVE, OB_BUTTON, G_SAVE, OF_NOLABEL, "Save", 0, "Save Project (Ctrl+S)" },
    { ID_PLAY, OB_BUTTON, G_PLAY, OF_NOLABEL, "Play", 0, "Play (Space)" },
};

static CLIP *SelClip(VOID) { return Sel >= 0 && (ULONG)Sel < Pj.ClipCount ? &Pj.Clips[Sel] : NULL; }
static MUSIC *SelMus(VOID) { return SelMusic >= 0 && (ULONG)SelMusic < Pj.MusicCount ? &Pj.Music[SelMusic] : NULL; }
static BOOLEAN IsPhotoish(CLIP *c) { return c->Media < 0 || (ULONG)c->Media >= MediaCount || Media[c->Media].Kind == MK_PHOTO; }

static CHAR T1[24], T2[24], T3[24], T4[24], T5[24], T6[24], T7[24], T8[24];
static VOID Secs(PCHAR o, LONG ms) { _snprintf(o, 24, "%ld.%ld s", ms / 1000, ms % 1000 / 100); }
static VOID GetState(int Id, OFC_STATE *s)
{
    CLIP *c = SelClip();
    MUSIC *m = SelMus();
    switch (Id) {
    case ID_HASCLIP: s->Checked = c && SelMusic < 0 && Page == 0; break;
    case ID_HASTEXT: s->Checked = c && SelMusic < 0 && (c->Text[0] || c->Media < 0) && Page == 0; break;
    case ID_HASMUSIC: s->Checked = m != NULL && Page == 0; break;
    case ID_CAPTION: case ID_SPLIT: case ID_DELETE: case ID_AUTOCOLOR: case ID_LOOKALL: case ID_RESETCOLOR: case ID_TRANSALL: s->Disabled = !c; break;
    case ID_TRANS: s->Count = TR_COUNT; s->Selected = c ? c->Trans : 0; s->TileW = 46; s->TileH = 56; s->Disabled = !c || Sel == 0; break;
    case ID_MOTION: s->Count = MO_COUNT; s->Selected = c ? c->Motion : 0; s->TileW = 44; s->TileH = 56; s->Disabled = !c || !IsPhotoish(c) || c->Media < 0; break;
    case ID_LOOKS: s->Count = LK_COUNT; s->Selected = c ? c->G.Look : 0; s->TileW = 60; s->TileH = 56; s->Disabled = !c; break;
    case ID_TRANSLEN: Secs(T1, c ? c->TransMs : 1000); s->Text = T1; s->Disabled = !c || Sel == 0; break;
    case ID_WIDE: s->Checked = Pj.Wide; break;
    case ID_NARROW: s->Checked = !Pj.Wide; break;
    case ID_VIDVOL: _snprintf(T2, 24, "%d%%", Pj.VideoVolume); s->Text = T2; break;
    case ID_MUSVOL: _snprintf(T3, 24, "%d%%", Pj.MusicVolume); s->Text = T3; break;
    case ID_EDITPAGE: s->Checked = Page == 0; break;
    case ID_COLORPAGE: s->Checked = Page == 1; break;
    case ID_DELIVERPAGE: s->Checked = Page == 2; break;
    case ID_SAVEMOVIE: s->Disabled = !Pj.ClipCount; break;
    case ID_VOLUME: _snprintf(T4, 24, "%d%%", c ? c->Volume : 100); s->Text = T4; s->Disabled = !c || c->Media < 0 || !Media[c->Media].HasAudio; break;
    case ID_MUTE: s->Checked = c && c->Mute; s->Disabled = !c || c->Media < 0 || !Media[c->Media].HasAudio; break;
    case ID_SPEED: _snprintf(T5, 24, "%d%%", c ? c->Speed : 100); s->Text = T5; s->Disabled = !c || IsPhotoish(c); break;
    case ID_DURATION: Secs(T6, c ? ClipLen(c) : 0); s->Text = T6; s->Disabled = !c || !IsPhotoish(c); break;
    case ID_SETSTART: case ID_SETEND: s->Disabled = !c; break;
    case ID_TEXTSTYLE: s->Count = TS_COUNT; s->Selected = c ? c->TextStyle : 0; s->TileW = 58; s->TileH = 56; break;
    case ID_TEXTCOLOR: s->Color = c && c->TextColor ? c->TextColor : RGB(255, 255, 255); break;
    case ID_BACKCOLOR: s->Color = c && c->Back ? c->Back : RGB(0, 0, 0); s->Disabled = !c || c->Media >= 0; break;
    case ID_MUSICVOL: _snprintf(T7, 24, "%d%%", m ? m->Volume : 100); s->Text = T7; break;
    case ID_FADEIN: Secs(T8, m ? m->FadeIn : 0); s->Text = T8; break;
    case ID_FADEOUT: { static CHAR t[24]; Secs(t, m ? m->FadeOut : 0); s->Text = t; break; }
    case ID_MOVELEFT: s->Disabled = !c || Sel == 0; break;
    case ID_MOVERIGHT: s->Disabled = !c || (ULONG)Sel + 1 >= Pj.ClipCount; break;
    }
}

/* the galleries' tiles */
static VOID DrawTile(int Id, LONG Index, PSURFACE s, RECT r, BOOLEAN Hot)
{
    UNREFERENCED_PARAMETER(Hot);
    RECT p = MakeRect(r.left + 4, r.top + 4, r.right - r.left - 8, r.bottom - r.top - 22);
    LONG w = p.right - p.left, h = p.bottom - p.top;
    PCSTR name = "";
    if (Id == ID_TRANS) {
        name = TransNames[Index];
        ULONG A = RGB(70, 130, 220), B = RGB(240, 160, 60);
        switch (Index) {
        case TR_NONE: GdiFillRect(s, p, A); GdiFillRect(s, MakeRect(p.left + w / 2, p.top, w / 2, h), B); break;
        case TR_FADE: GdiGradient(s, p, 0, &(GDI_GRADIENT){ .Count = 2, .Angle = 90, .Color = { A, B }, .Pos = { -1, -1 } }); break;
        case TR_BLACK: GdiFillRect(s, p, RGB(0, 0, 0)); GdiFillRect(s, MakeRect(p.left, p.top, w / 4, h), A); GdiFillRect(s, MakeRect(p.right - w / 4, p.top, w / 4, h), B); break;
        case TR_WHITE: GdiFillRect(s, p, RGB(255, 255, 255)); GdiFillRect(s, MakeRect(p.left, p.top, w / 4, h), A); GdiFillRect(s, MakeRect(p.right - w / 4, p.top, w / 4, h), B); break;
        case TR_WIPE: GdiFillRect(s, p, A); GdiFillRect(s, MakeRect(p.left, p.top, w * 2 / 3, h), B); break;
        case TR_SLIDE: GdiFillRect(s, p, A); GdiFillRect(s, MakeRect(p.left + w / 3, p.top, w * 2 / 3, h), B); GdiFillRect(s, MakeRect(p.left + w / 3 - 1, p.top, 2, h), RGB(255, 255, 255)); break;
        case TR_ZOOM: GdiFillRect(s, p, B); GdiFillRect(s, InflateRectR(p, -w / 5), A); break;
        case TR_IRIS: GdiFillRect(s, p, A); GdiRoundRect(s, MakeRect(p.left + w / 2 - h / 3, p.top + h / 6, h * 2 / 3, h * 2 / 3), h / 3, B, B); break;
        }
    } else if (Id == ID_MOTION) {
        name = MotionNames[Index];
        GdiGradientRect(s, p, RGB(120, 170, 220), RGB(70, 140, 80));
        LONG cx = (p.left + p.right) / 2, cy = (p.top + p.bottom) / 2;
        ULONG k = RGB(255, 255, 255);
        switch (Index) {
        case MO_ZOOMIN: GdiRoundFrame(s, InflateRectR(p, -w / 4), 0, k); break;
        case MO_ZOOMOUT: GdiRoundFrame(s, InflateRectR(p, -3), 0, k); GdiRoundFrame(s, InflateRectR(p, -w / 4), 0, ARGB(140, 255, 255, 255)); break;
        case MO_LEFT: case MO_RIGHT: { LONG d = Index == MO_LEFT ? -1 : 1; GdiLine(s, cx - 8 * d, cy, cx + 8 * d, cy, k); GdiLine(s, cx + 8 * d, cy, cx + 4 * d, cy - 4, k); GdiLine(s, cx + 8 * d, cy, cx + 4 * d, cy + 4, k); break; }
        case MO_UP: case MO_DOWN: { LONG d = Index == MO_UP ? -1 : 1; GdiLine(s, cx, cy - 8 * d, cx, cy + 8 * d, k); GdiLine(s, cx, cy + 8 * d, cx - 4, cy + 4 * d, k); GdiLine(s, cx, cy + 8 * d, cx + 4, cy + 4 * d, k); break; }
        }
    } else if (Id == ID_LOOKS) {
        name = LookNames[Index];
        CLIP *c = SelClip();
        PSURFACE t = GdiCreateSurface(w, h);
        if (t) {
            GdiSetClip(t, NULL);
            PSURFACE src = c && c->Media >= 0 && (ULONG)c->Media < MediaCount ? Media[c->Media].Thumb : NULL;
            if (src) GdiStretchSurface(t, MakeRect(0, 0, w, h), src, MakeRect(0, 0, src->Width, src->Height), 0);
            else GdiGradientRect(t, MakeRect(0, 0, w, h), RGB(250, 190, 120), RGB(60, 120, 170));
            GRADE g;
            GradeLook(&g, (int)Index);
            GradeSurface(t, &g);
            GdiBlit(s, p.left, p.top, t);
            GdiFreeSurface(t);
        }
    } else if (Id == ID_TEXTSTYLE) {
        name = TitleNames[Index];
        GdiFillRect(s, p, RGB(30, 34, 44));
        ULONG k = RGB(255, 255, 255);
        switch (Index) {
        case TS_CLASSIC: GdiFillRect(s, MakeRect(p.left + 8, p.top + h / 2 - 2, w - 16, 4), k); break;
        case TS_LOWER: GdiFillRect(s, MakeRect(p.left + 4, p.bottom - 12, w / 2, 8), ARGB(200, 0, 0, 0)); GdiFillRect(s, MakeRect(p.left + 4, p.bottom - 12, 2, 8), RGB(255, 196, 0)); GdiFillRect(s, MakeRect(p.left + 8, p.bottom - 9, w / 2 - 8, 2), k); break;
        case TS_TYPE: for (int i = 0; i < 4; i++) GdiFillRect(s, MakeRect(p.left + 6 + i * 7, p.top + h / 2 - 2, 5, 4), k); GdiFillRect(s, MakeRect(p.left + 36, p.top + h / 2 - 5, 1, 10), k); break;
        case TS_FADE: GdiFillRect(s, MakeRect(p.left + 4, p.top + h / 2 - 2, w / 2, 4), ARGB(120, 255, 255, 255)); GdiFillRect(s, MakeRect(p.left + w / 2, p.top + h / 2 - 2, w / 3, 4), k); break;
        case TS_CREDITS: for (int i = 0; i < 4; i++) GdiFillRect(s, MakeRect(p.left + w / 4, p.top + 4 + i * 8, w / 2, 3), ARGB(255 - i * 50, 255, 255, 255)); break;
        }
    }
    FontDrawFit(s, Apxw.FontSmall, r.left + 3, r.bottom - 6, name, RGB(40, 44, 52), r.right - r.left - 6);
}

static CHAR InfoBuf[300];
static PCSTR Info(VOID)
{
    LONG l = FilmLen();
    _snprintf(InfoBuf, sizeof(InfoBuf), "Film\t%s\nLength\t%ld:%02ld\nClips\t%lu\nMedia\t%lu\nShape\t%s", Pj.Title, l / 60000, l / 1000 % 60, Pj.ClipCount, MediaCount, Pj.Wide ? "Widescreen (16:9)" : "Standard (4:3)");
    return InfoBuf;
}
static OFC_BAR Bar = { &App, Tabs, ARRAYSIZE(Tabs), GetState, DrawTile, Qat, ARRAYSIZE(Qat), NULL, Info };

/* ------------------------------------------------------------ layout */
#define POOL_W 236
#define TL_H 196
#define PAGEBAR_H 30
#define LABEL_W 64
enum { ROW_RULER, ROW_VIDEO, ROW_TEXT, ROW_AUDIO, ROW_MUSIC, ROW_COUNT };
static const LONG RowH[ROW_COUNT] = { 22, 64, 22, 24, 36 };
static RECT Cc(RECT c) { RECT r = OfcContentRect(&Bar, c); r.bottom -= PAGEBAR_H; return r; }
static RECT PageBar(RECT c) { RECT r = OfcContentRect(&Bar, c); return (RECT){ r.left, r.bottom - PAGEBAR_H, r.right, r.bottom }; }
static RECT PoolRect(RECT c) { RECT r = Cc(c); return (RECT){ r.left, r.top, r.left + POOL_W, r.bottom - TL_H }; }
static RECT MonitorArea(RECT c) { RECT r = Cc(c); return Page == 1 ? (RECT){ r.left, r.top, r.left + (r.right - r.left) * 56 / 100, r.top + (r.bottom - r.top) * 52 / 100 } : (RECT){ r.left + POOL_W, r.top, r.right, r.bottom - TL_H }; }
static RECT TlRect(RECT c) { RECT r = Cc(c); return (RECT){ r.left, r.bottom - TL_H, r.right, r.bottom }; }
static LONG RowTop(RECT tl, int row) { LONG y = tl.top; for (int i = 0; i < row; i++) y += RowH[i]; return y; }
static LONG TimeX(RECT tl, LONG Ms) { return tl.left + LABEL_W + (LONG)((LONGLONG)(Ms - TlScroll) * Pps / 1000); }
static LONG XTime(RECT tl, LONG X) { return TlScroll + (LONG)((LONGLONG)(X - tl.left - LABEL_W) * 1000 / MAX(Pps, 1)); }

/* the monitor: the picture (fitted to the film's shape) and its transport bar under it */
static RECT Screen(RECT c)
{
    RECT a = MonitorArea(c);
    LONG aw = a.right - a.left - 20, ah = a.bottom - a.top - 52;
    LONG w = aw, h = Pj.Wide ? w * 9 / 16 : w * 3 / 4;
    if (h > ah) { h = ah; w = Pj.Wide ? h * 16 / 9 : h * 4 / 3; }
    return MakeRect(a.left + (a.right - a.left - w) / 2, a.top + 8, MAX(w, 32), MAX(h, 18));
}
enum { EL_RULER = 10, EL_PREVIEW, EL_PLAY, EL_HOME, EL_BACKF, EL_FWDF, EL_END, EL_TLSCROLL, EL_ADDMEDIA, EL_POOL,
       EL_PAGE = 20, EL_SCOPETAB = 24, EL_WHEEL = 30, EL_MASTER = 33, EL_CSLIDER = 36, EL_CBTN = 41,
       EL_DRES = 50, EL_DFPS = 55, EL_DQ = 58, EL_DNAME = 61, EL_DRENDER, EL_DCANCEL, EL_DPLAY, EL_DFOLDER,
       EL_MEDIA = 100, EL_MUSIC = 170, EL_MUSICL = 190, EL_MUSICR = 210, EL_CLIP = 230, EL_CLIPL = 430,
       EL_CLIPR = 0x600000, EL_STRIP = 0x610000 };
static RECT TransportBtn(RECT c, int k) { RECT s = Screen(c); LONG x0 = (s.left + s.right) / 2 - 5 * 38 / 2; return MakeRect(x0 + k * 38, s.bottom + 8, 34, 30); }

/* ------------------------------------------------------------ painting: the monitor */
static VOID EnsurePreview(RECT c)
{
    RECT s = Screen(c);
    LONG w = s.right - s.left, h = s.bottom - s.top;
    if (!Prev || Prev->Width != w || Prev->Height != h) { if (Prev) GdiFreeSurface(Prev); Prev = GdiCreateSurface(w, h); PrevDirty = TRUE; }
    LONG t = Playing ? PlayClock() : Playhead;
    if (Prev && (PrevDirty || t != PrevAt)) {
        if (Pj.ClipCount) RenderFrame(&Ui, Prev, t, TRUE);
        else { GdiSetClip(Prev, NULL); GdiFillRect(Prev, MakeRect(0, 0, w, h), RGB(0, 0, 0)); }
        PrevAt = t;
        PrevDirty = FALSE;
    }
}

static VOID TimeText(PCHAR o, ULONG n, LONG ms) { _snprintf(o, n, "%ld:%02ld.%02ld", ms / 60000, ms / 1000 % 60, ms % 1000 / 10); }

static VOID PaintMonitor(PSHWINDOW w, PSURFACE s, RECT c)
{
    RECT a = MonitorArea(c), clip = s->Clip, x;
    if (!IntersectRect(&x, &clip, &a)) return;
    GdiSetClip(s, &x);
    GdiFillRect(s, a, RGB(30, 32, 38));
    EnsurePreview(c);
    RECT sc = Screen(c);
    if (Prev) GdiBlit(s, sc.left, sc.top, Prev);
    GdiRoundFrame(s, InflateRectR(sc, 1), 0, RGB(60, 64, 74));
    if (!Pj.ClipCount) {
        PCSTR t = "Add videos and photos to start your film.";
        FontDraw(s, Apxw.FontUi, sc.left + (sc.right - sc.left - FontMeasure(Apxw.FontUi, t)) / 2, (sc.top + sc.bottom) / 2, t, RGB(200, 204, 214));
    }
    /* transport */
    for (int k = 0; k < 5; k++) {
        RECT b = TransportBtn(c, k);
        BOOLEAN hot = w->Hot == (k == 0 ? EL_HOME : k == 1 ? EL_BACKF : k == 2 ? EL_PLAY : k == 3 ? EL_FWDF : EL_END);
        GdiRoundRect(s, b, 4, hot ? RGB(80, 86, 100) : RGB(52, 56, 66), hot ? RGB(70, 76, 90) : RGB(44, 48, 58));
        LONG cx = (b.left + b.right) / 2, cy = (b.top + b.bottom) / 2;
        ULONG ink = RGB(230, 232, 240);
        switch (k) {
        case 0: GdiFillRect(s, MakeRect(cx - 7, cy - 6, 2, 12), ink); for (int i = 0; i < 6; i++) GdiFillRect(s, MakeRect(cx - 4 + i, cy - 6 + i, 1, 12 - 2 * i), ink); break;
        case 1: for (int i = 0; i < 6; i++) GdiFillRect(s, MakeRect(cx - 3 + i, cy - 6 + i, 1, 12 - 2 * i), ink); GdiFillRect(s, MakeRect(cx + 4, cy - 6, 2, 12), ink); break;
        case 2:
            if (Playing) { GdiFillRect(s, MakeRect(cx - 5, cy - 7, 4, 14), ink); GdiFillRect(s, MakeRect(cx + 2, cy - 7, 4, 14), ink); }
            else for (int i = 0; i < 8; i++) GdiFillRect(s, MakeRect(cx - 4 + i, cy - 8 + i, 1, 16 - 2 * i), ink);
            break;
        case 3: GdiFillRect(s, MakeRect(cx - 6, cy - 6, 2, 12), ink); for (int i = 0; i < 6; i++) GdiFillRect(s, MakeRect(cx - 2 + i, cy - 6 + i, 1, 12 - 2 * i), ink); break;
        case 4: for (int i = 0; i < 6; i++) GdiFillRect(s, MakeRect(cx - 4 + i, cy - 6 + i, 1, 12 - 2 * i), ink); GdiFillRect(s, MakeRect(cx + 3, cy - 6, 2, 12), ink); break;
        }
    }
    CHAR t1[24], t2[24], tt[60];
    TimeText(t1, sizeof(t1), Playing ? PlayClock() : Playhead);
    TimeText(t2, sizeof(t2), FilmLen());
    _snprintf(tt, sizeof(tt), "%s / %s", t1, t2);
    FontDraw(s, Apxw.FontMono, TransportBtn(c, 4).right + 14, TransportBtn(c, 4).top + 20, tt, RGB(220, 224, 232));
    GdiSetClip(s, &clip);
}

/* ------------------------------------------------------------ painting: the media pool */
#define CELL_W 104
#define CELL_H 86
static RECT MediaCell(RECT c, ULONG i)
{
    RECT p = PoolRect(c);
    return MakeRect(p.left + 10 + (LONG)(i % 2) * (CELL_W + 8), p.top + 40 + (LONG)(i / 2) * CELL_H - PoolScroll, CELL_W, CELL_H - 6);
}

static VOID PaintPool(PSHWINDOW w, PSURFACE s, RECT c)
{
    RECT p = PoolRect(c), clip = s->Clip, x;
    if (!IntersectRect(&x, &clip, &p)) return;
    GdiSetClip(s, &x);
    GdiFillRect(s, p, RGB(38, 40, 48));
    FontDraw(s, Apxw.FontUiBold, p.left + 12, p.top + 22, "Media", RGB(230, 232, 240));
    RECT add = MakeRect(p.right - 86, p.top + 7, 76, 24);
    GdiRoundRect(s, add, 4, w->Hot == EL_ADDMEDIA ? RGB(140, 80, 170) : RGB(122, 52, 150), RGB(100, 40, 128));
    FontDraw(s, Apxw.FontUi, add.left + 14, add.top + 17, "+ Add", RGB(255, 255, 255));
    RECT inner = { p.left, p.top + 36, p.right, p.bottom };
    RECT ix;
    if (IntersectRect(&ix, &x, &inner)) GdiSetClip(s, &ix);
    for (ULONG i = 0; i < MediaCount; i++) {
        RECT r = MediaCell(c, i);
        if (r.bottom < p.top + 36 || r.top > p.bottom) continue;
        MEDIA *m = &Media[i];
        if (SelMedia == (int)i) GdiRoundRect(s, InflateRectR(r, 3), 4, RGB(90, 70, 110), RGB(90, 70, 110));
        else if (w->Hot == EL_MEDIA + (int)i) GdiRoundRect(s, InflateRectR(r, 3), 4, RGB(56, 60, 72), RGB(56, 60, 72));
        RECT th = MakeRect(r.left, r.top, CELL_W, 58);
        if (m->Thumb) GdiStretchSurface(s, th, m->Thumb, MakeRect(0, 0, 160, 90), 0);
        else { GdiFillRect(s, th, RGB(60, 30, 30)); FontDraw(s, Apxw.FontSmall, th.left + 6, th.top + 30, "Missing", RGB(255, 180, 180)); }
        if (m->Kind == MK_VIDEO) {
            CHAR d[16];
            _snprintf(d, sizeof(d), "%ld:%02ld", m->DurMs / 60000, m->DurMs / 1000 % 60);
            LONG dw = FontMeasure(Apxw.FontSmall, d) + 8;
            GdiFillRect(s, MakeRect(th.right - dw - 2, th.bottom - 16, dw, 14), ARGB(170, 0, 0, 0));
            FontDraw(s, Apxw.FontSmall, th.right - dw + 2, th.bottom - 5, d, RGB(255, 255, 255));
        }
        FontDrawFit(s, Apxw.FontSmall, r.left + 2, r.top + 74, m->Name, RGB(210, 214, 224), CELL_W - 4);
    }
    if (!MediaCount) ShDrawWrapped(s, Apxw.FontSmall, p.left + 14, p.top + 60, POOL_W - 28, "Your videos, photos and music show here. Double-click one, or drag it to the timeline, to put it in the film.", RGB(170, 176, 190), 6);
    GdiSetClip(s, &clip);
}

/* ------------------------------------------------------------ painting: the timeline */
static VOID PaintTimeline(PSHWINDOW w, PSURFACE s, RECT c)
{
    RECT tl = TlRect(c), clip = s->Clip, x;
    if (!IntersectRect(&x, &clip, &tl)) return;
    GdiSetClip(s, &x);
    GdiFillRect(s, tl, RGB(26, 28, 34));
    static PCSTR const names[ROW_COUNT] = { "", "Video", "Text", "Audio", "Music" };
    for (int r = 0; r < ROW_COUNT; r++) {
        LONG y = RowTop(tl, r);
        GdiFillRect(s, MakeRect(tl.left, y, LABEL_W, RowH[r]), RGB(40, 42, 50));
        GdiFillRect(s, MakeRect(tl.left, y + RowH[r] - 1, tl.right - tl.left, 1), RGB(48, 50, 60));
        FontDraw(s, Apxw.FontSmall, tl.left + 8, y + RowH[r] / 2 + 5, names[r], RGB(170, 176, 190));
    }
    RECT lanes = { tl.left + LABEL_W, tl.top, tl.right, tl.bottom };
    RECT lx;
    if (IntersectRect(&lx, &x, &lanes)) GdiSetClip(s, &lx);
    /* the ruler: a mark a second (or more, zoomed out) */
    LONG step = Pps >= 40 ? 1000 : Pps >= 15 ? 5000 : 15000;
    for (LONG t = (TlScroll / step) * step; ; t += step) {
        LONG px = TimeX(tl, t);
        if (px > tl.right) break;
        if (px < tl.left + LABEL_W - 40) continue;
        GdiFillRect(s, MakeRect(px, tl.top + 14, 1, 8), RGB(120, 126, 140));
        if ((t / step) % (Pps >= 120 ? 1 : 2) == 0) { CHAR n[16]; _snprintf(n, sizeof(n), "%ld:%02ld", t / 60000, t / 1000 % 60); FontDraw(s, Apxw.FontSmall, px + 3, tl.top + 12, n, RGB(170, 176, 190)); }
    }
    /* the clips */
    LONG vy = RowTop(tl, ROW_VIDEO), ty = RowTop(tl, ROW_TEXT), ay = RowTop(tl, ROW_AUDIO), my = RowTop(tl, ROW_MUSIC);
    for (ULONG i = 0; i < Pj.ClipCount; i++) {
        CLIP *cl = &Pj.Clips[i];
        LONG st = ClipStart(i), len = ClipLen(cl);
        LONG x0 = TimeX(tl, st), x1 = TimeX(tl, st + len);
        if (x1 < lanes.left || x0 > tl.right) continue;
        RECT b = MakeRect(x0, vy + 3, MAX(x1 - x0, 3), RowH[ROW_VIDEO] - 6);
        BOOLEAN card = cl->Media < 0 || (ULONG)cl->Media >= MediaCount;
        MEDIA *m = card ? NULL : &Media[cl->Media];
        GdiRoundRect(s, b, 3, card ? RGB(90, 60, 120) : m->Kind == MK_PHOTO ? RGB(60, 110, 160) : RGB(50, 90, 150), card ? RGB(70, 44, 96) : RGB(40, 70, 120));
        if (m && m->Thumb) {
            RECT tclip = b, tcx;
            if (IntersectRect(&tcx, &lx, &tclip)) {
                GdiSetClip(s, &tcx);
                LONG tw = (RowH[ROW_VIDEO] - 10) * 16 / 9;
                for (LONG tx = b.left + 2; tx < b.right - 2; tx += tw + 2) GdiStretchSurface(s, MakeRect(tx, b.top + 2, tw, b.bottom - b.top - 4), m->Thumb, MakeRect(0, 0, 160, 90), 0);
                GdiSetClip(s, &lx);
            }
        } else if (card) { CHAR l1[64]; FirstLine(cl->Text[0] ? cl->Text : "Title", l1, sizeof(l1)); FontDrawFit(s, Apxw.FontSmall, b.left + 6, b.top + 20, l1, RGB(240, 230, 255), b.right - b.left - 10); }
        if (!GradeIsPlain(&cl->G)) GdiRoundRect(s, MakeRect(b.right - 14, b.top + 4, 8, 8), 4, RGB(255, 140, 60), RGB(255, 140, 60));
        if (Sel == (int)i && SelMusic < 0) {
            GdiRoundFrame(s, b, 3, RGB(255, 200, 40));
            GdiRoundFrame(s, InflateRectR(b, -1), 3, RGB(255, 200, 40));
            GdiFillRect(s, MakeRect(b.left, b.top, 5, b.bottom - b.top), RGB(255, 200, 40));
            GdiFillRect(s, MakeRect(b.right - 5, b.top, 5, b.bottom - b.top), RGB(255, 200, 40));
        }
        if (i && cl->Trans != TR_NONE) {                               /* the transition's overlap */
            LONG tr = MIN(cl->TransMs, MIN(ClipLen(&Pj.Clips[i - 1]), len) / 2);
            LONG tx1 = TimeX(tl, st + tr);
            GdiFillRect(s, MakeRect(x0, vy + 3, MAX(tx1 - x0, 2), 10), ARGB(170, 255, 255, 255));
            GdiLine(s, x0, vy + 12, tx1, vy + 3, RGB(40, 40, 60));
        }
        /* words */
        if (cl->Text[0] && !card) {
            RECT tb = MakeRect(x0, ty + 3, MAX(x1 - x0, 3), RowH[ROW_TEXT] - 6);
            GdiRoundRect(s, tb, 3, RGB(70, 130, 80), RGB(54, 104, 62));
            CHAR l1[64];
            FirstLine(cl->Text, l1, sizeof(l1));
            FontDrawFit(s, Apxw.FontSmall, tb.left + 4, tb.top + 12, l1, RGB(230, 255, 230), tb.right - tb.left - 6);
        }
        /* the clip's sound */
        if (m && m->HasAudio && m->Kind == MK_VIDEO) {
            RECT ab = MakeRect(x0, ay + 3, MAX(x1 - x0, 3), RowH[ROW_AUDIO] - 6);
            BOOLEAN on = !cl->Mute && cl->Speed == 100;
            GdiRoundRect(s, ab, 3, on ? RGB(50, 120, 90) : RGB(70, 74, 82), on ? RGB(40, 96, 72) : RGB(60, 64, 72));
            for (LONG k = ab.left + 2; k < ab.right - 2; k += 3) { LONG hh = 3 + (LONG)(((ULONG)(k * 2654435761u + i) >> 28)); GdiFillRect(s, MakeRect(k, (ab.top + ab.bottom) / 2 - hh / 2, 2, hh), on ? RGB(140, 220, 180) : RGB(120, 124, 132)); }
        }
    }
    /* the music */
    for (ULONG i = 0; i < Pj.MusicCount; i++) {
        MUSIC *mu = &Pj.Music[i];
        LONG x0 = TimeX(tl, mu->Start), x1 = TimeX(tl, mu->Start + mu->Len);
        RECT b = MakeRect(x0, my + 3, MAX(x1 - x0, 3), RowH[ROW_MUSIC] - 6);
        GdiRoundRect(s, b, 3, RGB(40, 140, 80), RGB(30, 110, 62));
        if (mu->FadeIn) GdiLine(s, x0, b.bottom - 2, TimeX(tl, mu->Start + mu->FadeIn), b.top + 2, RGB(200, 255, 220));
        if (mu->FadeOut) GdiLine(s, TimeX(tl, mu->Start + mu->Len - mu->FadeOut), b.top + 2, x1, b.bottom - 2, RGB(200, 255, 220));
        PCSTR n = mu->Media >= 0 && (ULONG)mu->Media < MediaCount ? Media[mu->Media].Name : "";
        FontDrawFit(s, Apxw.FontSmall, b.left + 8, b.top + 19, n, RGB(230, 255, 236), b.right - b.left - 12);
        if (SelMusic == (int)i) { GdiRoundFrame(s, b, 3, RGB(255, 200, 40)); GdiFillRect(s, MakeRect(b.left, b.top, 5, b.bottom - b.top), RGB(255, 200, 40)); GdiFillRect(s, MakeRect(b.right - 5, b.top, 5, b.bottom - b.top), RGB(255, 200, 40)); }
    }
    /* the playhead */
    LONG px = TimeX(tl, Playing ? PlayClock() : Playhead);
    GdiFillRect(s, MakeRect(px, tl.top, 2, tl.bottom - tl.top), RGB(255, 60, 60));
    for (int i = 0; i < 6; i++) GdiFillRect(s, MakeRect(px - 5 + i, tl.top + i, 12 - 2 * i, 1), RGB(255, 60, 60));
    GdiSetClip(s, &clip);
    UNREFERENCED_PARAMETER(w);
}

/* ------------------------------------------------------------ painting: the Color page */
static RECT ScopeRect(RECT c) { RECT r = Cc(c), m = MonitorArea(c); return (RECT){ m.right + 8, r.top + 34, r.right - 8, m.bottom - 6 }; }
static RECT StripArea(RECT c) { RECT m = MonitorArea(c), r = Cc(c); return (RECT){ r.left, m.bottom, r.right, m.bottom + 84 }; }
static RECT StripCell(RECT c, ULONG i) { RECT a = StripArea(c); return MakeRect(a.left + 10 + (LONG)i * 112 - PoolScroll, a.top + 8, 104, 58); }
static RECT WheelRect(RECT c, int k) { RECT r = Cc(c); LONG top = StripArea(c).bottom + 8, size = MIN(150L, r.bottom - top - 40); return MakeRect(r.left + 20 + k * (size + 46), top + 18, size, size); }
static RECT MasterRect(RECT c, int k) { RECT w = WheelRect(c, k); return MakeRect(w.right + 8, w.top, 14, w.bottom - w.top); }
static RECT CSlider(RECT c, int k) { RECT w = WheelRect(c, 2), r = Cc(c); LONG x0 = w.right + 56; return MakeRect(x0, w.top + 2 + k * 27, MIN(240L, r.right - x0 - 250), 16); }
static RECT CButton(RECT c, int k) { RECT s = CSlider(c, 0); return MakeRect(s.right + 24 + (k % 2) * 116, s.top - 2 + (k / 2) * 32, 110, 26); }
static PCSTR const CSliderNames[5] = { "Exposure", "Contrast", "Saturation", "Temperature", "Tint" };
static PCSTR const CButtonNames[5] = { "Auto Color", "Reset", "Copy Grade", "Paste Grade", "Apply to All" };
static PSHORT CSliderValue(GRADE *g, int k) { return k == 0 ? &g->Exposure : k == 1 ? &g->Contrast : k == 2 ? &g->Sat : k == 3 ? &g->Temp : &g->Tint; }

/* the colour wheels: R, G and B at their vectorscope angles; a point is the three offsets together */
static const LONG WheelAngle[3] = { 293, 685, 987 };                     /* of 1024 */
static VOID WheelPoint(const GRADE *g, int k, LONG R, PLONG X, PLONG Y)
{
    const SHORT *v = k == 0 ? g->Lift : k == 1 ? g->Gamma : g->Gain;
    LONG x = 0, y = 0;
    for (int ch = 0; ch < 3; ch++) { x += v[ch] * GdiCos(WheelAngle[ch]) / 4096; y -= v[ch] * GdiSin(WheelAngle[ch]) / 4096; }
    *X = x * 2 / 3 * R / 100;
    *Y = y * 2 / 3 * R / 100;
}
static VOID WheelSet(GRADE *g, int k, LONG Dx, LONG Dy, LONG R)
{
    SHORT *v = k == 0 ? g->Lift : k == 1 ? g->Gamma : g->Gain;
    LONG d2 = Dx * Dx + Dy * Dy;
    if (d2 > R * R) { LONG d = 1; while ((d + 1) * (d + 1) <= d2) d++; Dx = Dx * R / d; Dy = Dy * R / d; }
    for (int ch = 0; ch < 3; ch++) {
        LONG p = (Dx * GdiCos(WheelAngle[ch]) - Dy * GdiSin(WheelAngle[ch])) / 4096;
        v[ch] = (SHORT)CLAMP(p * 100 / MAX(R, 1), -100, 100);
    }
}

static VOID PaintColor(PSHWINDOW w, PSURFACE s, RECT c)
{
    RECT r = Cc(c), clip = s->Clip;
    GdiFillRect(s, r, RGB(30, 32, 38));
    PaintMonitor(w, s, c);
    /* the scopes */
    static PCSTR const scopes[SC_COUNT] = { "Waveform", "Parade", "Vectorscope", "Histogram" };
    RECT sr = ScopeRect(c);
    for (int k = 0; k < SC_COUNT; k++) {
        RECT t = MakeRect(sr.left + k * 100, sr.top - 28, 96, 24);
        GdiRoundRect(s, t, 3, k == ScopeKind ? RGB(122, 52, 150) : w->Hot == EL_SCOPETAB + k ? RGB(66, 70, 82) : RGB(48, 52, 62), k == ScopeKind ? RGB(100, 40, 128) : RGB(44, 48, 58));
        FontDraw(s, Apxw.FontSmall, t.left + 10, t.top + 16, scopes[k], RGB(230, 232, 240));
    }
    DrawScope(s, sr, Prev, ScopeKind);
    /* the clips, to pick the one to grade */
    RECT st = StripArea(c);
    GdiFillRect(s, st, RGB(38, 40, 48));
    RECT sx;
    if (IntersectRect(&sx, &clip, &st)) {
        GdiSetClip(s, &sx);
        for (ULONG i = 0; i < Pj.ClipCount; i++) {
            RECT b = StripCell(c, i);
            if (b.right < st.left || b.left > st.right) continue;
            CLIP *cl = &Pj.Clips[i];
            if (Sel == (int)i) GdiRoundRect(s, InflateRectR(b, 3), 4, RGB(255, 200, 40), RGB(255, 200, 40));
            if (cl->Media >= 0 && (ULONG)cl->Media < MediaCount && Media[cl->Media].Thumb) {
                PSURFACE t = GdiCreateSurface(104, 58);
                if (t) { GdiSetClip(t, NULL); GdiStretchSurface(t, MakeRect(0, 0, 104, 58), Media[cl->Media].Thumb, MakeRect(0, 0, 160, 90), 0); GradeSurface(t, &cl->G); GdiBlit(s, b.left, b.top, t); GdiFreeSurface(t); }
            } else { CHAR l1[64]; FirstLine(cl->Text, l1, sizeof(l1)); GdiFillRect(s, b, cl->Back ? cl->Back : RGB(0, 0, 0)); FontDrawFit(s, Apxw.FontSmall, b.left + 4, b.top + 32, l1, RGB(255, 255, 255), 96); }
            CHAR n[8];
            _snprintf(n, sizeof(n), "%lu", i + 1);
            FontDraw(s, Apxw.FontSmall, b.left + 3, b.bottom + 12, n, RGB(180, 186, 200));
            if (!GradeIsPlain(&cl->G)) FontDraw(s, Apxw.FontSmall, b.right - 40, b.bottom + 12, LookNames[cl->G.Look], RGB(255, 170, 90));
        }
        GdiSetClip(s, &clip);
    }
    CLIP *cl = SelClip();
    if (!cl) { FontDraw(s, Apxw.FontUi, r.left + 20, st.bottom + 40, "Pick a clip above to grade it.", RGB(200, 204, 214)); return; }
    /* the wheels */
    static PCSTR const wn[3] = { "Lift", "Gamma", "Gain" };
    for (int k = 0; k < 3; k++) {
        RECT wr = WheelRect(c, k);
        LONG R = (wr.right - wr.left) / 2, cx = wr.left + R, cy = wr.top + R;
        FontDraw(s, Apxw.FontUiBold, wr.left, wr.top - 6, wn[k], RGB(230, 232, 240));
        /* the ring of colours */
        for (int a = 0; a < 1024; a += 4) {
            LONG ca = GdiCos(a), sa = GdiSin(a);
            /* the colour at this angle: each channel by how near it is */
            LONG col[3];
            for (int ch = 0; ch < 3; ch++) { LONG d = (a - WheelAngle[ch] + 1536) % 1024 - 512; d = d < 0 ? -d : d; col[ch] = CLAMP(255 - d * 255 / 340, 40, 255); }
            for (LONG rr = R - 6; rr < R; rr++) GdiFillRect(s, MakeRect(cx + ca * rr / 4096, cy - sa * rr / 4096, 2, 2), RGB(col[0], col[1], col[2]));
        }
        GdiRoundRect(s, MakeRect(cx - R + 7, cy - R + 7, 2 * R - 14, 2 * R - 14), R - 7, RGB(44, 46, 54), RGB(36, 38, 46));
        GdiFillRect(s, MakeRect(cx - R + 10, cy, 2 * R - 20, 1), RGB(70, 74, 86));
        GdiFillRect(s, MakeRect(cx, cy - R + 10, 1, 2 * R - 20), RGB(70, 74, 86));
        LONG px, py;
        WheelPoint(&cl->G, k, R - 10, &px, &py);
        GdiRoundRect(s, MakeRect(cx + px - 6, cy + py - 6, 12, 12), 6, RGB(255, 255, 255), RGB(220, 220, 220));
        GdiRoundFrame(s, MakeRect(cx + px - 6, cy + py - 6, 12, 12), 6, RGB(0, 0, 0));
        /* the master: all three channels together */
        RECT mr = MasterRect(c, k);
        GdiRoundRect(s, mr, 4, RGB(50, 54, 64), RGB(40, 44, 54));
        SHORT mv = k == 0 ? cl->G.Lift[3] : k == 1 ? cl->G.Gamma[3] : cl->G.Gain[3];
        LONG my = mr.top + (mr.bottom - mr.top) * (100 - mv) / 200;
        GdiFillRect(s, MakeRect(mr.left - 3, my - 2, mr.right - mr.left + 6, 5), w->Hot == EL_MASTER + k ? RGB(255, 210, 120) : RGB(230, 232, 240));
        CHAR v[40];
        const SHORT *vv = k == 0 ? cl->G.Lift : k == 1 ? cl->G.Gamma : cl->G.Gain;
        _snprintf(v, sizeof(v), "%d  %d  %d  %d", vv[0], vv[1], vv[2], vv[3]);
        FontDraw(s, Apxw.FontSmall, wr.left, wr.bottom + 16, v, RGB(170, 176, 190));
    }
    for (int k = 0; k < 5; k++) {
        RECT sl = CSlider(c, k);
        CHAR t[40];
        SHORT v = *CSliderValue(&cl->G, k);
        _snprintf(t, sizeof(t), "%s  %s%d", CSliderNames[k], v > 0 ? "+" : "", v);
        FontDraw(s, Apxw.FontSmall, sl.left - 2, sl.top - 2, t, RGB(210, 214, 224));
        LvSlider(s, MakeRect(sl.left, sl.top + 2, sl.right - sl.left, sl.bottom - sl.top), v, -100, 100, w->Hot == EL_CSLIDER + k, RGB(160, 90, 190));
    }
    for (int k = 0; k < 5; k++) ShDrawButton(s, CButton(c, k), CButtonNames[k], w->Hot == EL_CBTN + k, FALSE);
}

/* ------------------------------------------------------------ painting: the Deliver page */
static const LONG ResW[2][3] = { { 1280, 854, 640 }, { 960, 640, 480 } }, ResH[2][3] = { { 720, 480, 360 }, { 720, 480, 360 } };
static const LONG Fpss[3] = { 24, 25, 30 }, Quals[3] = { 90, 80, 65 };
static PCSTR const QualNames[3] = { "Best", "Good", "Small file" };
static int DRes, DFps = 2, DQ = 1;
static SH_EDIT DName;
static BOOLEAN DNameFocus;
static RECT DOpt(RECT c, int row, int k) { RECT r = Cc(c); return MakeRect(r.left + 180 + k * 150, r.top + 70 + row * 56, 140, 32); }
static RECT DNameRect(RECT c) { RECT r = Cc(c); return MakeRect(r.left + 180, r.top + 70 + 3 * 56, 440, 28); }
static RECT DBig(RECT c, int k) { RECT r = Cc(c); return MakeRect(r.left + 180 + k * 160, r.top + 70 + 4 * 56 + 20, 150, 40); }

static VOID OutPath(PWCHAR Out)
{
    WCHAR dir[260], n[120];
    if (!ShGetUserFolder(L"Videos", dir, ARRAYSIZE(dir), TRUE)) OfcDocumentsFolder(dir, ARRAYSIZE(dir));
    CHAR name[120];
    _snprintf(name, sizeof(name), "%s.avi", DName.Text[0] ? DName.Text : "My Film");
    OfcToWide(n, ARRAYSIZE(n), name, (ULONG)strlen(name));
    _snwprintf(Out, 260, L"%s\\%s", dir, n);
}

static VOID PaintDeliver(PSHWINDOW w, PSURFACE s, RECT c)
{
    RECT r = Cc(c);
    GdiFillRect(s, r, RGB(246, 247, 250));
    FontDraw(s, Apxw.FontDisplay, r.left + 30, r.top + 40, "Save your film", RGB(70, 30, 90));
    static PCSTR const rows[4] = { "Size", "Frame rate", "Quality", "File name" };
    for (int row = 0; row < 4; row++) FontDraw(s, Apxw.FontUiBold, r.left + 30, r.top + 92 + row * 56, rows[row], RGB(40, 44, 54));
    int wide = Pj.Wide ? 0 : 1;
    for (int k = 0; k < 3; k++) {
        CHAR t[32];
        _snprintf(t, sizeof(t), "%ld x %ld", ResW[wide][k], ResH[wide][k]);
        RECT b = DOpt(c, 0, k);
        BOOLEAN on = DRes == k;
        GdiRoundRect(s, b, 4, on ? RGB(122, 52, 150) : w->Hot == EL_DRES + k ? RGB(236, 226, 244) : RGB(255, 255, 255), on ? RGB(100, 40, 128) : RGB(246, 246, 250));
        GdiRoundFrame(s, b, 4, on ? RGB(90, 30, 118) : RGB(196, 200, 210));
        FontDraw(s, Apxw.FontUi, b.left + 14, b.top + 21, t, on ? RGB(255, 255, 255) : RGB(30, 34, 44));
        _snprintf(t, sizeof(t), "%ld frames a second", Fpss[k]);
        b = DOpt(c, 1, k);
        on = DFps == k;
        GdiRoundRect(s, b, 4, on ? RGB(122, 52, 150) : w->Hot == EL_DFPS + k ? RGB(236, 226, 244) : RGB(255, 255, 255), on ? RGB(100, 40, 128) : RGB(246, 246, 250));
        GdiRoundFrame(s, b, 4, on ? RGB(90, 30, 118) : RGB(196, 200, 210));
        FontDraw(s, Apxw.FontUi, b.left + 14, b.top + 21, t, on ? RGB(255, 255, 255) : RGB(30, 34, 44));
        b = DOpt(c, 2, k);
        on = DQ == k;
        GdiRoundRect(s, b, 4, on ? RGB(122, 52, 150) : w->Hot == EL_DQ + k ? RGB(236, 226, 244) : RGB(255, 255, 255), on ? RGB(100, 40, 128) : RGB(246, 246, 250));
        GdiRoundFrame(s, b, 4, on ? RGB(90, 30, 118) : RGB(196, 200, 210));
        FontDraw(s, Apxw.FontUi, b.left + 14, b.top + 21, QualNames[k], on ? RGB(255, 255, 255) : RGB(30, 34, 44));
    }
    RECT nr = DNameRect(c);
    ShEditPaint(s, nr, &DName, DNameFocus, (KeQueryTickCount() / 530) % 2 == 0);
    FontDraw(s, Apxw.FontUi, nr.right + 8, nr.top + 19, ".avi  -  in your Videos folder", RGB(100, 108, 120));
    LONG len = FilmLen();
    LONG kbps = ResW[wide][DRes] * ResH[wide][DRes] / 1000 * Quals[DQ] / 80 * Fpss[DFps] / 10 + 1411;
    CHAR t[160];
    _snprintf(t, sizeof(t), "The film is %ld:%02ld long; the file will be about %ld MB (Motion JPEG pictures, CD-quality sound).", len / 60000, len / 1000 % 60, (LONG)((LONGLONG)kbps * len / 8 / 1000 / 1000));
    FontDraw(s, Apxw.FontUi, r.left + 30, DBig(c, 0).top - 18, t, RGB(80, 86, 100));
    if (Ex.Running) {
        ShDrawButton(s, DBig(c, 0), "Cancel", w->Hot == EL_DCANCEL, FALSE);
        RECT pb = MakeRect(r.left + 180, DBig(c, 0).bottom + 24, 600, 18);
        LvProgress(s, pb, (ULONG)Ex.Done, (ULONG)MAX(Ex.Total, 1));
        ULONGLONG el = KeQueryTickCount() - Ex.Started;
        LONG left = Ex.Done ? (LONG)(el * (ULONGLONG)(Ex.Total - Ex.Done) / (ULONGLONG)Ex.Done / 1000) : 0;
        _snprintf(t, sizeof(t), "Making the film: picture %ld of %ld - about %ld:%02ld to go", Ex.Done, Ex.Total, left / 60, left % 60);
        FontDraw(s, Apxw.FontUi, pb.left, pb.bottom + 22, t, RGB(60, 66, 80));
    } else {
        RECT b = DBig(c, 0);
        GdiRoundRect(s, b, 5, w->Hot == EL_DRENDER ? RGB(150, 80, 180) : RGB(122, 52, 150), RGB(96, 36, 124));
        LONG tw = FontMeasure(Apxw.FontUiBold, "Render");
        FontDraw(s, Apxw.FontUiBold, b.left + (b.right - b.left - tw) / 2, b.top + 25, "Render", RGB(255, 255, 255));
        if (Ex.Finished) {
            ShDrawButton(s, DBig(c, 1), "Play", w->Hot == EL_DPLAY, FALSE);
            ShDrawButton(s, DBig(c, 2), "Open Folder", w->Hot == EL_DFOLDER, FALSE);
            CHAR p[300];
            ShUtf16ToUtf8(p, sizeof(p), Ex.Path, (ULONG)wcslen(Ex.Path));
            _snprintf(t, sizeof(t), "Saved: %s", p);
            FontDrawFit(s, Apxw.FontUi, r.left + 180, DBig(c, 0).bottom + 34, t, RGB(30, 120, 60), r.right - r.left - 220);
        } else if (Ex.Failed) FontDraw(s, Apxw.FontUi, r.left + 180, DBig(c, 0).bottom + 34, Ex.Error, RGB(190, 40, 40));
        else if (!Pj.ClipCount) FontDraw(s, Apxw.FontUi, r.left + 180, DBig(c, 0).bottom + 34, "There's nothing in the film yet.", RGB(120, 126, 140));
    }
}

/* ------------------------------------------------------------ painting */
static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    CHAR st[200], right[80];
    if (Status[0]) strcpy(st, Status);
    else if (SelMus()) _snprintf(st, sizeof(st), "Music: %s", Media[SelMus()->Media].Name);
    else if (SelClip()) {
        CLIP *cl = SelClip();
        _snprintf(st, sizeof(st), "Clip %d of %lu: %s", Sel + 1, Pj.ClipCount, cl->Media >= 0 ? Media[cl->Media].Name : "Title");
    } else _snprintf(st, sizeof(st), "%lu clips", Pj.ClipCount);
    if (Ex.Running) _snprintf(right, sizeof(right), "Saving the film: %ld%%", Ex.Total ? Ex.Done * 100 / Ex.Total : 0); else right[0] = 0;
    OfcPaintChrome(w, s, c, &Bar, st, right);
    RECT cc = Cc(c);
    if (Page == 0) {
        GdiFillRect(s, cc, RGB(30, 32, 38));
        PaintPool(w, s, c);
        PaintMonitor(w, s, c);
        PaintTimeline(w, s, c);
    } else if (Page == 1) PaintColor(w, s, c);
    else PaintDeliver(w, s, c);
    /* the pages */
    RECT pb = PageBar(c);
    GdiFillRect(s, pb, RGB(22, 24, 30));
    static PCSTR const pn[3] = { "Edit", "Color", "Deliver" };
    LONG x0 = (pb.left + pb.right) / 2 - 3 * 110 / 2;
    for (int k = 0; k < 3; k++) {
        RECT b = MakeRect(x0 + k * 110, pb.top + 3, 104, PAGEBAR_H - 6);
        if (k == Page) GdiRoundRect(s, b, 4, RGB(122, 52, 150), RGB(100, 40, 128));
        else if (w->Hot == EL_PAGE + k) GdiRoundRect(s, b, 4, RGB(56, 60, 72), RGB(56, 60, 72));
        LONG tw = FontMeasure(Apxw.FontUi, pn[k]);
        FontDraw(s, Apxw.FontUi, b.left + (b.right - b.left - tw) / 2, b.top + 17, pn[k], k == Page ? RGB(255, 255, 255) : RGB(190, 194, 206));
    }
    OfcOverlaysPaint(s, w->Hot);
}

/* ------------------------------------------------------------ adding things */
static VOID Select(int Clip) { Sel = Clip; SelMusic = -1; PrevDirty = TRUE; }

static VOID InsertClip(ULONG At, CLIP *c)
{
    if (Pj.ClipCount >= MAX_CLIPS) return;
    At = MIN(At, Pj.ClipCount);
    memmove(&Pj.Clips[At + 1], &Pj.Clips[At], sizeof(CLIP) * (Pj.ClipCount - At));
    Pj.Clips[At] = *c;
    Pj.ClipCount++;
    Select((int)At);
    Changed();
}

static VOID NewClipFor(int Mi, CLIP *c)
{
    memset(c, 0, sizeof(*c));
    c->Media = Mi;
    c->Speed = 100;
    c->Volume = 100;
    c->TransMs = 1000;
    c->In = 0;
    c->Out = Mi >= 0 ? Media[Mi].DurMs : 4000;
    c->TextColor = RGB(255, 255, 255);
}

static VOID AddMediaToFilm(int Mi, LONG AtMs)
{
    if (Mi < 0) return;
    MEDIA *m = &Media[Mi];
    if (m->Kind == MK_AUDIO) {
        if (Pj.MusicCount >= MAX_MUSIC) return;
        MUSIC *mu = &Pj.Music[Pj.MusicCount];
        memset(mu, 0, sizeof(*mu));
        mu->Media = Mi;
        mu->Start = AtMs >= 0 ? AtMs : Playhead;
        mu->Len = m->DurMs;
        LONG film = FilmLen();
        if (film > mu->Start + 1000 && mu->Start + mu->Len > film) mu->Len = film - mu->Start;    /* to the film's end */
        mu->Volume = 100;
        mu->FadeOut = MIN(2000L, mu->Len / 4);
        SelMusic = (int)Pj.MusicCount++;
        Sel = -1;
        Changed();
        return;
    }
    CLIP c;
    NewClipFor(Mi, &c);
    ULONG at = Pj.ClipCount;
    if (AtMs >= 0) { at = 0; while (at < Pj.ClipCount && ClipStart(at) + ClipLen(&Pj.Clips[at]) / 2 < AtMs) at++; }
    InsertClip(at, &c);
}

static VOID AddDone(PVOID Ctx, PCWSTR File)
{
    if (!File) return;
    int i = MediaAdd(File);
    if (i < 0) { ShErrorBox(&Win, "Apex Film Editor", "That file couldn't be added. Apex Film Editor takes MPEG-1 (.mpg) and Motion JPEG (.avi) videos, PNG, JPEG, GIF, BMP and WebP photos, and MP3 and WAV music."); return; }
    SelMedia = i;
    if (Ctx) AddMediaToFilm(i, -1);
    Changed();
}

/* the photos Apex Live Slideshow's Make a Movie hands over */
static BOOLEAN PhotoList(PCWSTR File)
{
    OFC_LINES L;
    if (!OfcLinesOpen(&L, File)) return FALSE;
    PCHAR l = OfcNextLine(&L);
    if (!l || strcmp(l, "APEXPHOTOLIST")) { OfcLinesClose(&L); return FALSE; }
    OfcDocNew(&Doc, 0);
    while ((l = OfcNextLine(&L))) {
        WCHAR w[260];
        OfcToWide(w, 260, l, (ULONG)strlen(l));
        int i = MediaAdd(w);
        if (i >= 0) AddMediaToFilm(i, -1);
    }
    OfcLinesClose(&L);
    for (ULONG i = 0; i < Pj.ClipCount; i++) { Pj.Clips[i].Motion = (UCHAR)(i % 2 ? MO_ZOOMOUT : MO_ZOOMIN); if (i) Pj.Clips[i].Trans = TR_FADE; }
    Select(0);
    strcpy(Status, "The photos are in. AutoMovie adds a title and credits; Add Music puts a song under them.");
    return TRUE;
}

static VOID AutoMovie(VOID)
{
    if (!Pj.ClipCount) return;
    for (ULONG i = 0; i < Pj.ClipCount; i++) {
        CLIP *c = &Pj.Clips[i];
        if (i) { c->Trans = TR_FADE; c->TransMs = 1000; }
        if (c->Media >= 0 && Media[c->Media].Kind == MK_PHOTO && c->Motion == MO_NONE) c->Motion = (UCHAR)(i % 4 == 0 ? MO_ZOOMIN : i % 4 == 1 ? MO_LEFT : i % 4 == 2 ? MO_ZOOMOUT : MO_RIGHT);
    }
    if (Pj.Clips[0].Media >= 0) {
        CLIP t;
        NewClipFor(-1, &t);
        strncpy(t.Text, Pj.Title, sizeof(t.Text) - 1);
        t.Back = RGB(20, 16, 40);
        InsertClip(0, &t);
        Pj.Clips[1].Trans = TR_BLACK;
    }
    if (Pj.Clips[Pj.ClipCount - 1].Media >= 0 || Pj.Clips[Pj.ClipCount - 1].TextStyle != TS_CREDITS) {
        CLIP t;
        NewClipFor(-1, &t);
        t.Out = 7000;
        t.TextStyle = TS_CREDITS;
        _snprintf(t.Text, sizeof(t.Text), "%s\n\nDirected by %s\n\nMade with Apex Film Editor", Pj.Title, ShUserName);
        t.Trans = TR_BLACK;
        InsertClip(Pj.ClipCount, &t);
    }
    if (Pj.MusicCount) Pj.Music[0].Len = MAX(1000L, FilmLen() - Pj.Music[0].Start);
    Select(0);
    Changed();
    strcpy(Status, "AutoMovie added transitions, pan and zoom, a title and credits.");
}

static VOID TextDone(PVOID Ctx, PCSTR Text, BOOLEAN Checked)
{
    UNREFERENCED_PARAMETER(Checked);
    if (!Text) return;
    int what = (int)(ULONG_PTR)Ctx;
    if (what == 1) { strncpy(Pj.Title, Text[0] ? Text : "My Film", sizeof(Pj.Title) - 1); ShEditSet(&DName, Pj.Title, FALSE); Changed(); return; }
    CLIP *c = SelClip();
    if (!c) return;
    /* "\n" typed as | (the box has one line) */
    CHAR t[200];
    ULONG n = 0;
    for (PCSTR p = Text; *p && n + 1 < sizeof(t); p++) t[n++] = *p == '|' ? '\n' : *p;
    t[n] = 0;
    strcpy(c->Text, t);
    PrevDirty = TRUE;
    Changed();
}

static VOID EditText(VOID)
{
    CLIP *c = SelClip();
    if (!c) return;
    CHAR t[200];
    ULONG n = 0;
    for (PCSTR p = c->Text; *p && n + 1 < sizeof(t); p++) t[n++] = *p == '\n' ? '|' : *p;
    t[n] = 0;
    ShInputBox(&Win, c->Media < 0 ? "Title" : "Caption", "The words (a | starts a new line):", t, "OK", NULL, FALSE, TextDone, NULL);
}

static VOID Split(VOID)
{
    CLIP *c = SelClip();
    if (!c || Pj.ClipCount >= MAX_CLIPS) return;
    LONG st = ClipStart((ULONG)Sel), local = Playhead - st, len = ClipLen(c);
    if (local < 200 || local > len - 200) { strcpy(Status, "Move the playhead into the clip (not right at its ends) to split it."); return; }
    CLIP b = *c;
    LONG srcCut = IsPhotoish(c) ? c->In + local : c->In + (LONG)((LONGLONG)local * c->Speed / 100);
    c->Out = srcCut;
    b.In = srcCut;
    b.Trans = TR_NONE;
    if (IsPhotoish(c)) { b.In = 0; b.Out = len - local; c->In = 0; c->Out = local; }
    InsertClip((ULONG)Sel + 1, &b);
}

static VOID SnapDone(PVOID Ctx, PCWSTR File)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (!File) return;
    PSURFACE s = GdiCreateSurface(Pj.Wide ? 1280 : 960, 720);
    if (!s) return;
    DECODERS d;
    memset(&d, 0, sizeof(d));
    for (int i = 0; i < 4; i++) d.D[i].Media = -1;
    RenderFrame(&d, s, Playhead, FALSE);
    DecodersFree(&d);
    if (d.Scratch) GdiFreeSurface(d.Scratch);
    NTSTATUS st = ShSavePicture(File, s);
    GdiFreeSurface(s);
    if (!NT_SUCCESS(st)) ShErrorBox(&Win, "Snapshot", "The picture couldn't be saved.");
    else { strcpy(Status, "Snapshot saved."); ShFilesChanged(); }
}

static VOID MoveClip(ULONG From, ULONG To)
{
    if (From >= Pj.ClipCount || To >= Pj.ClipCount || From == To) return;
    CLIP t = Pj.Clips[From];
    if (From < To) memmove(&Pj.Clips[From], &Pj.Clips[From + 1], sizeof(CLIP) * (To - From));
    else memmove(&Pj.Clips[To + 1], &Pj.Clips[To], sizeof(CLIP) * (From - To));
    Pj.Clips[To] = t;
    Pj.Clips[0].Trans = TR_NONE;
    Select((int)To);
    Changed();
}

static VOID GoPage(int P)
{
    Stop();
    Page = P;
    if (P == 1 && Sel < 0 && Pj.ClipCount) Sel = 0;
    if (P == 2 && !DName.Text[0]) ShEditSet(&DName, Pj.Title, FALSE);
    PoolScroll = 0;
    PrevDirty = TRUE;
    ShInvalidateWindow(&Win);
}

static VOID StartRender(VOID)
{
    if (Ex.Running || !Pj.ClipCount) return;
    int wide = Pj.Wide ? 0 : 1;
    Ex.W = ResW[wide][DRes];
    Ex.H = ResH[wide][DRes];
    Ex.Fps = Fpss[DFps];
    Ex.Quality = Quals[DQ];
    OutPath(Ex.Path);
    strcpy(Status, "Getting the sound ready...");
    ShInvalidateWindow(&Win);
    ExportStart();
    Status[0] = 0;
    LvSetInt(&Set, "Size", DRes);
    LvSetInt(&Set, "Fps", DFps);
    LvSetInt(&Set, "Quality", DQ);
    LvSettingsSave(&Set);
}

/* ------------------------------------------------------------ the Ribbon's commands */
static PCSTR VolList(LONG i, PAPXFONT *F) { UNREFERENCED_PARAMETER(F); static CHAR t[8]; _snprintf(t, 8, "%ld%%", i * 25); return t; }
static PCSTR SpeedList(LONG i, PAPXFONT *F) { UNREFERENCED_PARAMETER(F); static const PCSTR t[] = { "25%", "50%", "75%", "100%", "150%", "200%", "400%" }; return t[i]; }
static const SHORT Speeds[] = { 25, 50, 75, 100, 150, 200, 400 };
static PCSTR SecList(LONG i, PAPXFONT *F) { UNREFERENCED_PARAMETER(F); static CHAR t[12]; _snprintf(t, 12, "%ld.%ld s", (i + 1) / 2, (i + 1) % 2 * 5); return t; }

static VOID Execute(OFC_COMMAND *c)
{
    if (c->Kind == OFC_CMD_SAVE || c->Kind == OFC_CMD_SAVEAS || c->Kind == OFC_CMD_OPEN || c->Kind == OFC_CMD_NEW || c->Kind == OFC_CMD_CLOSE) Stop();
    if (OfcDocCommand(&Doc, c)) { PrevDirty = TRUE; return; }
    RECT r = c->Anchor;
    CLIP *cl = SelClip();
    MUSIC *mu = SelMus();
    Status[0] = 0;
    switch (c->Id) {
    case ID_ADDVIDEO: case ID_ADDMUSIC: {
        WCHAR f[260];
        if (!ShGetUserFolder(c->Id == ID_ADDMUSIC ? L"Music" : L"Videos", f, ARRAYSIZE(f), FALSE)) wcscpy(f, c->Id == ID_ADDMUSIC ? L"\\SystemRoot\\MEDIA\\MUSIC" : L"\\SystemRoot\\MEDIA\\VIDEOS");
        ShFileDialogEx(&Win, FALSE, c->Id == ID_ADDMUSIC ? "Add Music" : "Add Videos and Photos", f, NULL, NULL,
                       c->Id == ID_ADDMUSIC ? "MP3 or WAV music" : "Videos (.mpg, .avi) and photos", AddDone, (PVOID)1);
        break;
    }
    case ID_TITLE: { CLIP t; NewClipFor(-1, &t); strcpy(t.Text, Pj.ClipCount ? "A New Chapter" : Pj.Title); t.Back = RGB(20, 16, 40); InsertClip(Sel >= 0 ? (ULONG)Sel : 0, &t); EditText(); break; }
    case ID_CAPTION: if (cl) { if (!cl->Text[0]) strcpy(cl->Text, "Caption"); cl->TextStyle = TS_LOWER; PrevDirty = TRUE; Changed(); EditText(); } break;
    case ID_CREDITS: { CLIP t; NewClipFor(-1, &t); t.Out = 7000; t.TextStyle = TS_CREDITS; _snprintf(t.Text, sizeof(t.Text), "%s\n\nDirected by %s\n\nMade with Apex Film Editor", Pj.Title, ShUserName); InsertClip(Pj.ClipCount, &t); break; }
    case ID_AUTOMOVIE: AutoMovie(); break;
    case ID_SPLIT: Split(); break;
    case ID_DELETE:
        if (mu) { memmove(mu, mu + 1, sizeof(MUSIC) * (Pj.MusicCount - SelMusic - 1)); Pj.MusicCount--; SelMusic = -1; Changed(); }
        else if (cl) { memmove(cl, cl + 1, sizeof(CLIP) * (Pj.ClipCount - Sel - 1)); Pj.ClipCount--; if (Pj.ClipCount) Pj.Clips[0].Trans = TR_NONE; Select(MIN(Sel, (int)Pj.ClipCount - 1)); Changed(); }
        break;
    case ID_MUSICDEL: if (mu) { memmove(mu, mu + 1, sizeof(MUSIC) * (Pj.MusicCount - SelMusic - 1)); Pj.MusicCount--; SelMusic = -1; Changed(); } break;
    case ID_SNAPSHOT: {
        WCHAR f[260], n[64];
        if (!ShGetUserFolder(L"Pictures", f, ARRAYSIZE(f), TRUE)) OfcDocumentsFolder(f, ARRAYSIZE(f));
        _snwprintf(n, ARRAYSIZE(n), L"Snapshot.png");
        ShFileDialogEx(&Win, TRUE, "Save Snapshot", f, n, L".png", "PNG or JPEG picture", SnapDone, NULL);
        break;
    }
    case ID_SAVEMOVIE: case ID_DELIVERPAGE: GoPage(2); return;
    case ID_EDITPAGE: GoPage(0); return;
    case ID_COLORPAGE: GoPage(1); return;
    case ID_TRANS: if (cl && Sel > 0 && c->Index >= 0) { cl->Trans = (UCHAR)c->Index; if (!cl->TransMs) cl->TransMs = 1000; Changed(); Seek(ClipStart((ULONG)Sel)); } break;
    case ID_TRANSLEN: if (cl) OfcListOpen(&Win, r, ID_TRANSLEN, 6, SecList, cl->TransMs / 500 - 1, 24, 90); break;
    case ID_TRANSALL: if (cl) { for (ULONG i = 1; i < Pj.ClipCount; i++) { Pj.Clips[i].Trans = cl->Trans ? cl->Trans : TR_FADE; Pj.Clips[i].TransMs = cl->TransMs; } Changed(); } break;
    case ID_MOTION: if (cl && c->Index >= 0) { cl->Motion = (UCHAR)c->Index; Changed(); PrevDirty = TRUE; } break;
    case ID_MOTIONALL: for (ULONG i = 0, k = 0; i < Pj.ClipCount; i++) if (Pj.Clips[i].Media >= 0 && Media[Pj.Clips[i].Media].Kind == MK_PHOTO) { static const UCHAR seq[4] = { MO_ZOOMIN, MO_LEFT, MO_ZOOMOUT, MO_RIGHT }; Pj.Clips[i].Motion = seq[k++ % 4]; } Changed(); break;
    case ID_LOOKS: if (cl && c->Index >= 0) { GradeLook(&cl->G, (int)c->Index); PrevDirty = TRUE; Changed(); } break;
    case ID_LOOKALL: if (cl) { for (ULONG i = 0; i < Pj.ClipCount; i++) Pj.Clips[i].G = cl->G; PrevDirty = TRUE; Changed(); } break;
    case ID_RESETCOLOR: if (cl) { memset(&cl->G, 0, sizeof(cl->G)); PrevDirty = TRUE; Changed(); } break;
    case ID_AUTOCOLOR:
        if (cl) {
            PSURFACE t = GdiCreateSurface(320, 180);
            if (t) {
                GRADE keep = cl->G;
                memset(&cl->G, 0, sizeof(cl->G));
                LONG mid = ClipLen(cl) / 2;
                RenderClip(&Ui, t, (ULONG)Sel, mid, TRUE, FALSE);
                cl->G = keep;
                cl->G.Look = LK_NONE;
                for (int i = 0; i < 3; i++) cl->G.Lift[i] = cl->G.Gain[i] = 0;
                AutoColor(t, &cl->G);
                GdiFreeSurface(t);
                PrevDirty = TRUE;
                Changed();
                strcpy(Status, "Auto Color balanced the clip.");
            }
        }
        break;
    case ID_WIDE: Pj.Wide = TRUE; PrevDirty = TRUE; Changed(); break;
    case ID_NARROW: Pj.Wide = FALSE; PrevDirty = TRUE; Changed(); break;
    case ID_VIDVOL: OfcListOpen(&Win, r, ID_VIDVOL, 9, VolList, Pj.VideoVolume / 25, 24, 90); break;
    case ID_MUSVOL: OfcListOpen(&Win, r, ID_MUSVOL, 9, VolList, Pj.MusicVolume / 25, 24, 90); break;
    case ID_FILMNAME: ShInputBox(&Win, "Film Name", "What the film is called:", Pj.Title, "OK", NULL, FALSE, TextDone, (PVOID)1); break;
    case ID_ZOOMIN: Pps = MIN(Pps * 3 / 2, 400L); break;
    case ID_ZOOMOUT: Pps = MAX(Pps * 2 / 3, 4L); break;
    case ID_FIT: { RECT tl = TlRect(ShClientRect(&Win)); Pps = CLAMP((tl.right - tl.left - LABEL_W - 20) * 1000 / MAX(FilmLen(), 1000), 4, 400); TlScroll = 0; break; }
    case ID_VOLUME: if (cl) OfcListOpen(&Win, r, ID_VOLUME, 9, VolList, cl->Volume / 25, 24, 90); break;
    case ID_MUTE: if (cl) { cl->Mute = !cl->Mute; Changed(); } break;
    case ID_SPEED: if (cl) OfcListOpen(&Win, r, ID_SPEED, ARRAYSIZE(Speeds), SpeedList, 3, 24, 90); break;
    case ID_DURATION: if (cl) OfcListOpen(&Win, r, ID_DURATION, 24, SecList, ClipLen(cl) / 500 - 1, 24, 90); break;
    case ID_SETSTART: case ID_SETEND:
        if (cl) {
            LONG local = Playhead - ClipStart((ULONG)Sel), len = ClipLen(cl);
            if (local <= 100 || local >= len - 100) { strcpy(Status, "Put the playhead inside the clip first."); break; }
            if (IsPhotoish(cl)) { if (c->Id == ID_SETEND) cl->Out = cl->In + local; else cl->Out = cl->In + len - local; }
            else { LONG src = cl->In + (LONG)((LONGLONG)local * cl->Speed / 100); if (c->Id == ID_SETSTART) cl->In = src; else cl->Out = src; }
            if (c->Id == ID_SETSTART) Playhead = ClipStart((ULONG)Sel);
            PrevDirty = TRUE;
            Changed();
        }
        break;
    case ID_MOVELEFT: if (cl && Sel > 0) MoveClip((ULONG)Sel, (ULONG)Sel - 1); break;
    case ID_MOVERIGHT: if (cl && (ULONG)Sel + 1 < Pj.ClipCount) MoveClip((ULONG)Sel, (ULONG)Sel + 1); break;
    case ID_EDITTEXT: EditText(); break;
    case ID_TEXTSTYLE: if (cl && c->Index >= 0) { cl->TextStyle = (UCHAR)c->Index; if (c->Index == TS_CREDITS && IsPhotoish(cl) && ClipLen(cl) < 6000) cl->Out = cl->In + 7000; PrevDirty = TRUE; Changed(); } break;
    case ID_TEXTCOLOR: if (cl) OfcPaletteOpen(&Win, r, ID_TEXTCOLOR, FALSE); break;
    case ID_BACKCOLOR: if (cl) OfcPaletteOpen(&Win, r, ID_BACKCOLOR, FALSE); break;
    case ID_MUSICVOL: if (mu) OfcListOpen(&Win, r, ID_MUSICVOL, 9, VolList, mu->Volume / 25, 24, 90); break;
    case ID_FADEIN: if (mu) OfcListOpen(&Win, r, ID_FADEIN, 12, SecList, mu->FadeIn / 500 - 1, 24, 90); break;
    case ID_FADEOUT: if (mu) OfcListOpen(&Win, r, ID_FADEOUT, 12, SecList, mu->FadeOut / 500 - 1, 24, 90); break;
    case ID_SAVE: Stop(); OfcDocSave(&Doc); break;
    case ID_PLAY: Play(); break;
    }
    ShInvalidateWindow(&Win);
}

/* ------------------------------------------------------------ input */
static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    int o = OfcOverlaysHit(x, y);
    if (o) return o;
    int t = OfcHitTest(&Bar, c, x, y);
    if (t > 0) return t;
    if (t < 0) return 0;
    RECT pb = PageBar(c), r;
    if (PtInRect(&pb, x, y)) {
        LONG x0 = (pb.left + pb.right) / 2 - 3 * 110 / 2;
        for (int k = 0; k < 3; k++) { r = MakeRect(x0 + k * 110, pb.top + 3, 104, PAGEBAR_H - 6); if (PtInRect(&r, x, y)) return EL_PAGE + k; }
        return 0;
    }
    if (Page == 2) {
        for (int row = 0; row < 3; row++) for (int k = 0; k < 3; k++) { r = DOpt(c, row, k); if (PtInRect(&r, x, y)) return (row == 0 ? EL_DRES : row == 1 ? EL_DFPS : EL_DQ) + k; }
        r = DNameRect(c); if (PtInRect(&r, x, y)) return EL_DNAME;
        r = DBig(c, 0); if (PtInRect(&r, x, y)) return Ex.Running ? EL_DCANCEL : EL_DRENDER;
        if (Ex.Finished && !Ex.Running) { r = DBig(c, 1); if (PtInRect(&r, x, y)) return EL_DPLAY; r = DBig(c, 2); if (PtInRect(&r, x, y)) return EL_DFOLDER; }
        return 0;
    }
    /* the monitor's transport */
    static const int tb[5] = { EL_HOME, EL_BACKF, EL_PLAY, EL_FWDF, EL_END };
    for (int k = 0; k < 5; k++) { r = TransportBtn(c, k); if (PtInRect(&r, x, y)) return tb[k]; }
    r = Screen(c); if (PtInRect(&r, x, y)) return EL_PREVIEW;
    if (Page == 1) {
        for (int k = 0; k < SC_COUNT; k++) { RECT sr = ScopeRect(c); r = MakeRect(sr.left + k * 100, sr.top - 28, 96, 24); if (PtInRect(&r, x, y)) return EL_SCOPETAB + k; }
        for (ULONG i = 0; i < Pj.ClipCount; i++) { r = StripCell(c, i); RECT a = StripArea(c); if (PtInRect(&r, x, y) && PtInRect(&a, x, y)) return EL_STRIP + (int)i; }
        if (SelClip()) {
            for (int k = 0; k < 3; k++) { r = WheelRect(c, k); if (PtInRect(&r, x, y)) return EL_WHEEL + k; r = InflateRectR(MasterRect(c, k), 4); if (PtInRect(&r, x, y)) return EL_MASTER + k; }
            for (int k = 0; k < 5; k++) { r = InflateRectR(CSlider(c, k), 4); if (PtInRect(&r, x, y)) return EL_CSLIDER + k; r = CButton(c, k); if (PtInRect(&r, x, y)) return EL_CBTN + k; }
        }
        return 0;
    }
    /* the media pool */
    RECT p = PoolRect(c);
    if (PtInRect(&p, x, y)) {
        r = MakeRect(p.right - 86, p.top + 7, 76, 24);
        if (PtInRect(&r, x, y)) return EL_ADDMEDIA;
        for (ULONG i = 0; i < MediaCount; i++) { r = MediaCell(c, i); if (r.top >= p.top + 30 && PtInRect(&r, x, y)) return EL_MEDIA + (int)i; }
        return EL_POOL;
    }
    /* the timeline */
    RECT tl = TlRect(c);
    if (!PtInRect(&tl, x, y) || x < tl.left + LABEL_W) return 0;
    LONG vy = RowTop(tl, ROW_VIDEO), my = RowTop(tl, ROW_MUSIC);
    if (y < vy) return EL_RULER;
    if (y >= my && y < my + RowH[ROW_MUSIC]) {
        for (ULONG i = 0; i < Pj.MusicCount; i++) {
            LONG x0 = TimeX(tl, Pj.Music[i].Start), x1 = TimeX(tl, Pj.Music[i].Start + Pj.Music[i].Len);
            if (x >= x0 && x < x1) return SelMusic == (int)i && x < x0 + 6 ? EL_MUSICL + (int)i : SelMusic == (int)i && x >= x1 - 6 ? EL_MUSICR + (int)i : EL_MUSIC + (int)i;
        }
        return EL_RULER;
    }
    for (ULONG i = Pj.ClipCount; i-- > 0; ) {
        LONG st = ClipStart(i), x0 = TimeX(tl, st), x1 = TimeX(tl, st + ClipLen(&Pj.Clips[i]));
        if (x >= x0 && x < x1) {
            if (Sel == (int)i && SelMusic < 0 && y >= vy && y < vy + RowH[ROW_VIDEO]) {
                if (x < x0 + 6) return EL_CLIPL + (int)i;
                if (x >= x1 - 6) return EL_CLIPR + (int)i;
            }
            return EL_CLIP + (int)i;
        }
    }
    return EL_RULER;
}

static LONG DragX0, DragY0, DragIn0, DragOut0, DragStart0;
static BOOLEAN DragMoved;
static int DragMedia = -1;

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    RECT c = ShClientRect(w);
    if (id >= OFC_PALETTE && id <= OFC_PALETTE + 41) {
        if (id <= OFC_PALETTE + 40) {
            ULONG col;
            BOOLEAN has = OfcPaletteColor(id, &col);
            int f = OfcPaletteFor();
            OfcPaletteClose(w);
            CLIP *cl = SelClip();
            if (cl && has) { if (f == ID_TEXTCOLOR) cl->TextColor = col | 0xFF000000u; else cl->Back = col | 0xFF000000u; PrevDirty = TRUE; Changed(); }
        }
        return;
    }
    if (id >= OFC_LISTITEM - 1 && id < OFC_LISTITEM + 64 && OfcListIsOpen()) {
        if (id == OFC_LISTITEM - 1) return;
        LONG k = id - OFC_LISTITEM;
        int f = OfcListFor();
        OfcListClose(w);
        CLIP *cl = SelClip();
        MUSIC *mu = SelMus();
        switch (f) {
        case ID_TRANSLEN: if (cl) cl->TransMs = (k + 1) * 500; break;
        case ID_VIDVOL: Pj.VideoVolume = (SHORT)(k * 25); break;
        case ID_MUSVOL: Pj.MusicVolume = (SHORT)(k * 25); break;
        case ID_VOLUME: if (cl) cl->Volume = (SHORT)(k * 25); break;
        case ID_SPEED: if (cl) cl->Speed = Speeds[k]; break;
        case ID_DURATION: if (cl) cl->Out = cl->In + (k + 1) * 500; break;
        case ID_MUSICVOL: if (mu) mu->Volume = (SHORT)(k * 25); break;
        case ID_FADEIN: if (mu) mu->FadeIn = (k + 1) * 500; break;
        case ID_FADEOUT: if (mu) mu->FadeOut = (k + 1) * 500; break;
        }
        PrevDirty = TRUE;
        Changed();
        return;
    }
    if (OfcOverlayOpen()) { OfcOverlaysClose(w); return; }
    OFC_COMMAND cmd;
    if (IsChrome(id) && OfcClick(&Bar, w, c, id, Dbl, &cmd)) { Execute(&cmd); return; }
    Status[0] = 0;
    DNameFocus = id == EL_DNAME;
    DragX0 = x; DragY0 = y; DragMoved = FALSE; DragMedia = -1;
    switch (id) {
    case EL_PAGE: case EL_PAGE + 1: case EL_PAGE + 2: GoPage(id - EL_PAGE); return;
    case EL_PLAY: Play(); break;
    case EL_HOME: Seek(0); break;
    case EL_END: Seek(FilmLen() - 1); break;
    case EL_BACKF: Seek(Playhead - 40); break;
    case EL_FWDF: Seek(Playhead + 40); break;
    case EL_PREVIEW: Play(); break;
    case EL_ADDMEDIA: Execute(&(OFC_COMMAND){ OFC_CMD_ITEM, ID_ADDVIDEO, -1 }); return;
    case EL_RULER: { RECT tl = TlRect(c); Seek(XTime(tl, x)); Sel = Sel; break; }
    case EL_DNAME: ShEditClick(&DName, DNameRect(c), x); break;
    case EL_DRENDER: StartRender(); break;
    case EL_DCANCEL: Ex.Cancel = TRUE; break;
    case EL_DPLAY: MediaCenterOpenFile(Ex.Path); break;
    case EL_DFOLDER: { WCHAR d[260]; wcsncpy(d, Ex.Path, 259); PWCHAR s = wcsrchr(d, L'\\'); if (s) *s = 0; ExplorerOpenFolder(d); break; }
    default:
        if (id >= EL_DRES && id < EL_DRES + 3) DRes = id - EL_DRES;
        else if (id >= EL_DFPS && id < EL_DFPS + 3) DFps = id - EL_DFPS;
        else if (id >= EL_DQ && id < EL_DQ + 3) DQ = id - EL_DQ;
        else if (id >= EL_SCOPETAB && id < EL_SCOPETAB + SC_COUNT) ScopeKind = id - EL_SCOPETAB;
        else if (id >= EL_CBTN && id < EL_CBTN + 5) {
            CLIP *cl = SelClip();
            if (!cl) break;
            switch (id - EL_CBTN) {
            case 0: Execute(&(OFC_COMMAND){ OFC_CMD_ITEM, ID_AUTOCOLOR, -1 }); return;
            case 1: memset(&cl->G, 0, sizeof(cl->G)); break;
            case 2: Copied = cl->G; HaveCopied = TRUE; strcpy(Status, "Grade copied: pick another clip and Paste Grade."); break;
            case 3: if (HaveCopied) cl->G = Copied; break;
            case 4: for (ULONG i = 0; i < Pj.ClipCount; i++) Pj.Clips[i].G = cl->G; strcpy(Status, "Every clip has this grade now."); break;
            }
            PrevDirty = TRUE;
            Changed();
        } else if (id >= EL_STRIP && id < EL_STRIP + MAX_CLIPS) { Select(id - EL_STRIP); Seek(ClipStart((ULONG)Sel) + ClipLen(&Pj.Clips[Sel]) / 2); }
        else if (id >= EL_MEDIA && id < EL_MEDIA + MAX_MEDIA) {
            SelMedia = id - EL_MEDIA;
            DragMedia = SelMedia;
            if (Dbl) { AddMediaToFilm(SelMedia, -1); DragMedia = -1; }
        } else if (id >= EL_CLIP && id < EL_CLIP + MAX_CLIPS) {
            Select(id - EL_CLIP);
            RECT tl = TlRect(c);
            LONG t = XTime(tl, x);
            if (Dbl) Seek(ClipStart((ULONG)Sel));
            else if (t >= ClipStart((ULONG)Sel) && t < ClipStart((ULONG)Sel) + ClipLen(&Pj.Clips[Sel])) Seek(t);
        } else if ((id >= EL_CLIPL && id < EL_CLIPL + MAX_CLIPS) || (id >= EL_CLIPR && id < EL_CLIPR + MAX_CLIPS)) {
            CLIP *cl = SelClip();
            if (cl) { DragIn0 = cl->In; DragOut0 = cl->Out; }
        } else if (id >= EL_MUSIC && id < EL_MUSICR + MAX_MUSIC) {
            int k = id >= EL_MUSICR ? id - EL_MUSICR : id >= EL_MUSICL ? id - EL_MUSICL : id - EL_MUSIC;
            SelMusic = k; Sel = -1;
            DragStart0 = Pj.Music[k].Start; DragIn0 = Pj.Music[k].In; DragOut0 = Pj.Music[k].Len;
        }
        break;
    }
    ShInvalidateWindow(w);
}

static VOID Drag(PSHWINDOW w, int id, LONG x, LONG y, DRAG_PHASE Phase)
{
    RECT c = ShClientRect(w), tl = TlRect(c);
    if (Phase != DRAG_BEGIN && (x - DragX0 > 4 || DragX0 - x > 4 || y - DragY0 > 4 || DragY0 - y > 4)) DragMoved = TRUE;
    LONG dms = (LONG)((LONGLONG)(x - DragX0) * 1000 / MAX(Pps, 1));
    if (id == EL_RULER || (id == EL_PREVIEW && FALSE)) { if (Phase != DRAG_END) { Stop(); Playhead = CLAMP(XTime(tl, x), 0, MAX(FilmLen() - 1, 0)); PrevDirty = TRUE; } }
    else if (id == EL_DNAME) return;
    else if (id >= EL_WHEEL && id < EL_WHEEL + 3) {
        CLIP *cl = SelClip();
        if (!cl) return;
        RECT wr = WheelRect(c, id - EL_WHEEL);
        LONG R = (wr.right - wr.left) / 2 - 10;
        WheelSet(&cl->G, id - EL_WHEEL, x - (wr.left + R + 10), y - (wr.top + R + 10), R);
        cl->G.Look = LK_NONE;
        PrevDirty = TRUE;
        if (Phase == DRAG_END) Changed();
    } else if (id >= EL_MASTER && id < EL_MASTER + 3) {
        CLIP *cl = SelClip();
        if (!cl) return;
        RECT mr = MasterRect(c, id - EL_MASTER);
        SHORT v = (SHORT)CLAMP(100 - (y - mr.top) * 200 / MAX(mr.bottom - mr.top, 1), -100, 100);
        int k = id - EL_MASTER;
        if (k == 0) cl->G.Lift[3] = v; else if (k == 1) cl->G.Gamma[3] = v; else cl->G.Gain[3] = v;
        PrevDirty = TRUE;
        if (Phase == DRAG_END) Changed();
    } else if (id >= EL_CSLIDER && id < EL_CSLIDER + 5) {
        CLIP *cl = SelClip();
        if (!cl) return;
        RECT sl = CSlider(c, id - EL_CSLIDER);
        *CSliderValue(&cl->G, id - EL_CSLIDER) = (SHORT)LvSliderValue(MakeRect(sl.left, sl.top + 2, sl.right - sl.left, sl.bottom - sl.top), -100, 100, x);
        PrevDirty = TRUE;
        if (Phase == DRAG_END) Changed();
    } else if (id >= EL_CLIPL && id < EL_CLIPL + MAX_CLIPS) {
        CLIP *cl = SelClip();
        if (!cl || Phase == DRAG_BEGIN) return;
        if (IsPhotoish(cl)) cl->Out = CLAMP(DragOut0 - dms, cl->In + 500, cl->In + 60000);
        else cl->In = CLAMP(DragIn0 + dms * cl->Speed / 100, 0, cl->Out - 300);
        PrevDirty = TRUE;
        if (Phase == DRAG_END) Changed();
    } else if (id >= EL_CLIPR && id < EL_CLIPR + MAX_CLIPS) {
        CLIP *cl = SelClip();
        if (!cl || Phase == DRAG_BEGIN) return;
        LONG lim = cl->Media >= 0 && (ULONG)cl->Media < MediaCount && Media[cl->Media].Kind == MK_VIDEO ? Media[cl->Media].DurMs : cl->In + 60000;
        cl->Out = CLAMP(DragOut0 + (IsPhotoish(cl) ? dms : dms * cl->Speed / 100), cl->In + 300, lim);
        PrevDirty = TRUE;
        if (Phase == DRAG_END) Changed();
    } else if (id >= EL_CLIP && id < EL_CLIP + MAX_CLIPS) {
        if (Phase == DRAG_END && DragMoved) {
            /* dropped: the place it lands in */
            LONG t = XTime(tl, x);
            ULONG to = 0;
            while (to + 1 < Pj.ClipCount && ClipStart(to) + ClipLen(&Pj.Clips[to]) / 2 < t) to++;
            MoveClip((ULONG)(id - EL_CLIP), to);
        }
    } else if (id >= EL_MUSIC && id < EL_MUSICR + MAX_MUSIC) {
        MUSIC *mu = SelMus();
        if (!mu || Phase == DRAG_BEGIN) return;
        if (id >= EL_MUSICR) mu->Len = CLAMP(DragOut0 + dms, 1000, Media[mu->Media].DurMs - mu->In);
        else if (id >= EL_MUSICL) { LONG d = CLAMP(dms, -DragIn0, DragOut0 - 1000); mu->In = DragIn0 + d; mu->Start = MAX(0L, DragStart0 + d); mu->Len = DragOut0 - d; }
        else mu->Start = MAX(0L, DragStart0 + dms);
        if (Phase == DRAG_END) Changed();
    } else if (id >= EL_MEDIA && id < EL_MEDIA + MAX_MEDIA && Phase == DRAG_END && DragMoved && DragMedia >= 0) {
        if (PtInRect(&tl, x, y)) AddMediaToFilm(DragMedia, CLAMP(XTime(tl, x), 0, FilmLen()));
        DragMedia = -1;
    }
    ShInvalidateWindow(w);
}

static VOID Wheel(PSHWINDOW w, LONG Delta)
{
    if (OfcListWheel(w, Delta)) return;
    RECT c = ShClientRect(w), tl = TlRect(c);
    LONG my = ShMouseY - w->Rect.top;
    UNREFERENCED_PARAMETER(my);
    if (Page == 0 && ShMouseY >= tl.top + (w->Rect.top - c.top) && ShMouseY < tl.bottom + (w->Rect.top - c.top) + 40) {
        if (ShModifiers() & SH_MOD_CTRL) Pps = CLAMP(Delta > 0 ? Pps * 3 / 2 : Pps * 2 / 3, 4, 400);
        else TlScroll = CLAMP(TlScroll - (LONG)((LONGLONG)Delta * 60 * 1000 / 120 / MAX(Pps, 1)), 0, MAX(FilmLen() - 1000, 0));
    } else PoolScroll = MAX(0L, PoolScroll - Delta / 2);
    ShInvalidateWindow(w);
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Up) return;
    if (OfcKey(&Bar, w, k)) return;
    if (OfcOverlayOpen()) { OfcOverlaysClose(w); if (k->Code == 0x01) return; }
    if (DNameFocus && Page == 2) {
        if (k->Ch == '\n') { DNameFocus = FALSE; StartRender(); ShInvalidateWindow(w); return; }
        if (ShEditKey(&DName, k)) ShInvalidateWindow(w);
        return;
    }
    if (k->Ctrl && k->Code == 0x1F) { Stop(); OfcDocSave(&Doc); return; }
    if (k->Ctrl && k->Code == 0x18) { Stop(); OfcDocOpen(&Doc, NULL); return; }
    if (k->Ctrl && k->Code == 0x31) { Stop(); OfcDocNew(&Doc, 0); return; }
    switch (k->Code) {
    case 0x39: Play(); break;                                                  /* Space */
    case 0x4B: Seek(Playhead - (k->Shift ? 1000 : 40)); break;
    case 0x4D: Seek(Playhead + (k->Shift ? 1000 : 40)); break;
    case 0x47: Seek(0); break;
    case 0x4F: Seek(FilmLen() - 1); break;
    case 0x53: Execute(&(OFC_COMMAND){ OFC_CMD_ITEM, ID_DELETE, -1 }); return;
    case 0x32: Split(); break;                                                 /* M */
    case 0x0D: case 0x4E: Execute(&(OFC_COMMAND){ OFC_CMD_ITEM, ID_ZOOMIN, -1 }); return;
    case 0x0C: case 0x4A: Execute(&(OFC_COMMAND){ OFC_CMD_ITEM, ID_ZOOMOUT, -1 }); return;
    default: return;
    }
    ShInvalidateWindow(w);
}

static VOID Tick(PSHWINDOW w)
{
    OfcTick(&Bar, w);
    if (Playing) {
        LONG t = PlayClock();
        if (t >= FilmLen()) { Stop(); Playhead = MAX(FilmLen() - 1, 0); }
        else {
            /* keep the playhead on the timeline */
            RECT tl = TlRect(ShClientRect(w));
            LONG px = TimeX(tl, t);
            if (px > tl.right - 40) TlScroll = t - 2000;
        }
        ShInvalidateWindow(w);
    } else if (PrevDirty || Ex.Running || (Ex.Finished && Page == 2)) ShInvalidateWindow(w);
    static BOOLEAN wasRunning;
    if (wasRunning && !Ex.Running) { ShInvalidateWindow(w); if (Ex.Finished) { ShPlaySound(SND_NOTIFY); ShFilesChanged(); } }
    wasRunning = Ex.Running;
    if (Page == 2 && DNameFocus) ShInvalidateWindow(w);
}

static BOOLEAN QueryClose(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    if (Ex.Running) { OfcMessage(&Win, "Apex Film Editor", "The film is still being saved. Wait for it to finish, or Cancel it on the Deliver page."); return FALSE; }
    Stop();
    return OfcDocQueryClose(&Doc);
}

/* the project's document hooks */
static VOID DocNew(LONG T) { UNREFERENCED_PARAMETER(T); Stop(); DecodersFree(&Ui); ProjectNew(); Sel = SelMusic = SelMedia = -1; Playhead = 0; TlScroll = 0; PrevDirty = TRUE; ShEditSet(&DName, Pj.Title, FALSE); }
static BOOLEAN DocLoad(PCWSTR Path)
{
    Stop();
    DecodersFree(&Ui);
    if (!ProjectLoad(Path)) return FALSE;
    Sel = Pj.ClipCount ? 0 : -1;
    SelMusic = SelMedia = -1;
    Playhead = 0;
    TlScroll = 0;
    PrevDirty = TRUE;
    ShEditSet(&DName, Pj.Title, FALSE);
    ULONG missing = 0;
    for (ULONG i = 0; i < MediaCount; i++) if (Media[i].Missing) missing++;
    if (missing) _snprintf(Status, sizeof(Status), "%lu of the project's files couldn't be found; their clips show black.", missing);
    return TRUE;
}
static BOOLEAN DocSave(PCWSTR Path) { return ProjectSave(Path); }

NTSTATUS ProgramMain(PAPEX_PROGRAM_ARGS Args)
{
    if (Args->FirstRun) {
        OfcInit(&Bar, Args);
        for (int i = 0; i < 4; i++) Ui.D[i].Media = -1;
        LvSettingsLoad(&Set, L"filmedit.ini");
        DRes = (int)CLAMP(LvGetInt(&Set, "Size", 0), 0, 2);
        DFps = (int)CLAMP(LvGetInt(&Set, "Fps", 2), 0, 2);
        DQ = (int)CLAMP(LvGetInt(&Set, "Quality", 1), 0, 2);
        Doc = (OFC_DOC){ &Win, &Bar, L".afp", "Apex Film Editor projects (.afp)", "Film", DocNew, DocLoad, DocSave };
        Win.Icon = ShIcons.Doc16;
        PAPXIMAGE ic = LvIcon(Args, L"FILMEDIT16.AIM");
        if (ic) Win.Icon = ic;
        RECT wa = ShWorkArea();
        LONG ww = MIN(1180, wa.right - wa.left - 10), wh = MIN(800, wa.bottom - wa.top - 10);
        Win.Rect = MakeRect(wa.left + (wa.right - wa.left - ww) / 2, wa.top + 5, ww, wh);
        Win.MinW = 900;
        Win.MinH = 600;
        Win.Paint = Paint;
        Win.HitTest = HitTest;
        Win.Click = Click;
        Win.Drag = Drag;
        Win.Wheel = Wheel;
        Win.Key = Key;
        Win.Tick = Tick;
        Win.QueryClose = QueryClose;
        OfcDocInit(&Doc);
        ShRegisterWindow(&Win);
    }
    if (Args->Document) {
        if (OfcHasExt(Args->Document, L".txt")) PhotoList(Args->Document);
        else if (OfcHasExt(Args->Document, L".afp")) OfcDocOpen(&Doc, Args->Document);
        else { int i = MediaAdd(Args->Document); if (i >= 0) AddMediaToFilm(i, -1); }
    }
    OfcOpen(&Bar, &Win, Args);
    return STATUS_SUCCESS;
}
