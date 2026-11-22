/*
 * fe.h - Apex Film Editor (FILMEDIT.EXE, Apex Live), Milestone 32: a film from your videos, photos
 * and music, as simply as the movie makers of 2009 - and, when you want it, the colour tools,
 * scopes and timeline of a grading suite.
 *
 *   media.c     what the project uses: videos (MPEG-1 .mpg, Motion JPEG .avi), photos, music
 *               (.mp3, .wav); thumbnails, pictures at a time, sound as 44.1 kHz stereo
 *   render.c    a frame of the film at a time: the clips, pan and zoom, colour grading,
 *               transitions, titles and captions; the scopes; the sound, mixed
 *   export.c    saving the film: an AVI of JPEG pictures and PCM sound, on a thread of its own
 *   project.c   the project file (.afp)
 *   filmedit.c  the window: the Ribbon; the Edit, Color and Deliver pages
 */
#pragma once
#include "lv.h"

static inline LONG FeAtoi(PCSTR s) { LONG v = 0; BOOLEAN n = *s == '-'; if (n) s++; while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0'); return n ? -v : v; }

/* ------------------------------------------------------------ media */
enum { MK_VIDEO, MK_PHOTO, MK_AUDIO };
typedef struct {
    WCHAR Path[260];
    CHAR Name[64];
    int Kind;
    LONG W, H, DurMs, FrameMs;
    BOOLEAN HasAudio, Missing;
    PUCHAR Data;                    /* videos and sound: the file (kept while the project is open) */
    ULONG Size;
    PSURFACE Thumb;                 /* 160 x 90 */
    PULONG Photo;                   /* photos: the picture (at most 2048 across) */
    PSHORT Pcm;                     /* the sound, 44.1 kHz stereo, made when first needed */
    ULONG PcmFrames;
    BOOLEAN PcmTried;
    BOOLEAN IsAvi;
} MEDIA;
#define MAX_MEDIA 64
extern MEDIA Media[MAX_MEDIA];
extern ULONG MediaCount;

int     MediaAdd(PCWSTR Path);                   /* its index (or the one it already has), or -1 */
VOID    MediaFreeAll(VOID);
BOOLEAN MediaPcm(MEDIA *m);                      /* decodes the sound if it hasn't been */
PCWSTR  MediaKindName(int Kind);

/* pictures from a video, a decoder per film being read (a few kept open) */
typedef struct {
    int Media;
    PVOID Dec;                      /* ApxMpeg or APX_AVI */
    PULONG Frame;
    LONG FrameT, NextT;
    ULONG AviIndex;
    ULONGLONG Used;
} VDEC;
typedef struct { VDEC D[4]; PSURFACE Scratch; } DECODERS;   /* one per thread that renders */
PULONG  VideoFrame(DECODERS *Ds, int Media, LONG Ms);    /* W x H of the media, or NULL */
VOID    DecodersFree(DECODERS *Ds);

/* ------------------------------------------------------------ the project */
enum { TR_NONE, TR_FADE, TR_BLACK, TR_WHITE, TR_WIPE, TR_SLIDE, TR_ZOOM, TR_IRIS, TR_COUNT };
enum { MO_NONE, MO_ZOOMIN, MO_ZOOMOUT, MO_LEFT, MO_RIGHT, MO_UP, MO_DOWN, MO_COUNT };
enum { TS_CLASSIC, TS_LOWER, TS_TYPE, TS_FADE, TS_CREDITS, TS_COUNT };
enum { LK_NONE, LK_VIVID, LK_FILM, LK_TEAL, LK_BLEACH, LK_NOIR, LK_SEPIA, LK_COLD, LK_WARM, LK_FADED, LK_COUNT };
extern PCSTR const TransNames[TR_COUNT], MotionNames[MO_COUNT], TitleNames[TS_COUNT], LookNames[LK_COUNT];

typedef struct {
    SHORT Lift[4], Gamma[4], Gain[4];   /* R, G, B and all three; -100..100 */
    SHORT Exposure, Contrast, Sat, Temp, Tint;
    UCHAR Look;
} GRADE;

typedef struct {
    int Media;                      /* -1: a title card */
    LONG In, Out;                   /* what's used of the media, ms (photos and titles: 0..length) */
    SHORT Speed;                    /* percent: 25..400 */
    UCHAR Trans, Motion;            /* the transition into this clip; pan and zoom (photos) */
    LONG TransMs;
    GRADE G;
    SHORT Volume;                   /* the clip's own sound, percent */
    BOOLEAN Mute;
    CHAR Text[200];                 /* a title card's words, or a caption over the clip */
    UCHAR TextStyle;
    ULONG TextColor, Back;
} CLIP;
#define MAX_CLIPS 200

typedef struct {
    int Media;
    LONG Start, In, Len;            /* where on the film, from where in the song, how long (ms) */
    SHORT Volume;
    LONG FadeIn, FadeOut;
} MUSIC;
#define MAX_MUSIC 16

typedef struct {
    CHAR Title[96];
    CLIP Clips[MAX_CLIPS];
    ULONG ClipCount;
    MUSIC Music[MAX_MUSIC];
    ULONG MusicCount;
    BOOLEAN Wide;                   /* 16:9 (or 4:3) */
    SHORT MusicVolume, VideoVolume;
} PROJECT;
extern PROJECT Pj;

LONG ClipLen(const CLIP *c);                     /* on the film, ms */
LONG ClipStart(ULONG i);                         /* where clip i starts (transitions overlap the one before) */
LONG FilmLen(VOID);
int  ClipAt(LONG Ms);                            /* the clip showing at Ms (the later one in a transition) */

/* ------------------------------------------------------------ rendering */
VOID RenderFrame(DECODERS *Ds, PSURFACE Out, LONG Ms, BOOLEAN Fast);   /* the film at Ms */
VOID RenderClip(DECODERS *Ds, PSURFACE Out, ULONG Index, LONG Local, BOOLEAN Fast, BOOLEAN Overlay);
VOID GradeLook(GRADE *g, int Look);              /* a preset */
VOID GradeSurface(PSURFACE s, const GRADE *g);
BOOLEAN GradeIsPlain(const GRADE *g);
VOID AutoColor(PSURFACE s, GRADE *g);
enum { SC_WAVE, SC_PARADE, SC_VECTOR, SC_HISTO, SC_COUNT };
VOID DrawScope(PSURFACE s, RECT r, PSURFACE Frame, int Kind);
ULONG MixAudio(LONG FromFrame, PSHORT Out, ULONG Frames);   /* 44.1 kHz stereo from the film's sample FromFrame */
PAPXFONT TitleFont(LONG OutH, BOOLEAN Big);

/* ------------------------------------------------------------ saving the film */
typedef struct {
    WCHAR Path[260];
    LONG W, H, Fps, Quality;
    volatile LONG Done, Total;      /* pictures */
    volatile BOOLEAN Running, Cancel, Failed, Finished;
    CHAR Error[160];
    ULONGLONG Started;
} EXPORT;
extern EXPORT Ex;
VOID ExportStart(VOID);

/* ------------------------------------------------------------ the project file */
BOOLEAN ProjectSave(PCWSTR Path);
BOOLEAN ProjectLoad(PCWSTR Path);
VOID    ProjectNew(VOID);
