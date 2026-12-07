/*
 * mplayer.c - Media Player: plays MP3 and WAV files with a playlist, a seek bar,
 * shuffle and repeat, its own volume, and three visualizations (Bars, Wave
 * and Ambience) fed by the audio driver's stream tap. It starts with the
 * Sample Music from \SystemRoot\MEDIA\MUSIC; "Add files" (or opening a .mp3 or .wav
 * in Computer) puts more on the playlist. Closing it stops the music.
 */
#include "shell.h"

SHWINDOW MediaPlayerWindow;

#define LIST_W   230
#define CTRL_H   78
#define ROW_H    30
#define MAX_TRACKS 64
#define BANDS    24

typedef struct { WCHAR Path[260]; CHAR Title[80]; CHAR Artist[48]; ULONG Seconds; } TRACK;

static TRACK *Tracks;
static ULONG TrackCount;
static int Current = -1, Sel = -1, ListScroll;
static PVOID Data;                       /* the playing file, kept while the driver reads it */
static ULONG DataSize;
static BOOLEAN Playing, Paused, Shuffle, Repeat, Muted;
static ULONG Volume = 200;              /* 0..256 */
static AUD_STREAM_STATUS Status;
static LONG Bands[BANDS], Peaks[BANDS];
static ULONG VisMode;                   /* 0 bars, 1 wave, 2 ambience */
static ULONGLONG LastQuery;
static BOOLEAN Seeking;
static ULONG SeekFrame;
static CHAR TitleBuf[120];

enum {
    MP_PLAY = EL_FIRST, MP_STOP, MP_PREV, MP_NEXT, MP_SHUFFLE, MP_REPEAT, MP_MUTE, MP_VOLUME, MP_SEEK, MP_ADD, MP_VIS,
    MP_ROW = 100,
};
enum { MC_PLAY = 1, MC_REMOVE, MC_BARS, MC_WAVE, MC_AMBIENCE };

static PDEVICE_OBJECT Wave(VOID) { return Apxw.WaveDevice; }

/* ------------------------------------------------------------ the driver */
static VOID Control(ULONG Op, ULONG Value)
{
    if (!Wave()) return;
    AUD_STREAM_CONTROL c = { Op, Value };
    IoSyncDeviceControl(Wave(), IOCTL_AUD_STREAM_CONTROL, &c, sizeof(c), NULL, 0, NULL);
}

static VOID Query(VOID)
{
    if (!Wave()) { memset(&Status, 0, sizeof(Status)); return; }
    IoSyncDeviceControl(Wave(), IOCTL_AUD_STREAM_QUERY, NULL, 0, &Status, sizeof(Status), NULL);
}

static ULONG StreamVolume(VOID) { return Muted ? 0 : Volume; }

/* ------------------------------------------------------------ MP3s
   decoded ahead of the playback position into an in-memory WAV that the
   driver's stream voice reads (the Desktop thread does the decoding in Tick) */
static PVOID Mp3File;                   /* the compressed file */
static ApxMp3 *Mp3;
static ULONG Mp3Channels, Mp3Total, Mp3Done;   /* in PCM frames */

static BOOLEAN IsMp3(PCWSTR Path) { SIZE_T n = wcslen(Path); return n > 4 && !_wcsicmp(Path + n - 4, L".mp3"); }

static VOID Mp3Free(VOID)
{
    if (Mp3) { ApxMp3Close(Mp3); Mp3 = NULL; }
    if (Mp3File) { ExFreePool(Mp3File); Mp3File = NULL; }
    Mp3Total = Mp3Done = 0;
}

/* decode until Frames are ready (or the end) */
static VOID Mp3DecodeTo(ULONG Frames)
{
    if (!Mp3 || !Data) return;
    Frames = MIN(Frames, Mp3Total);
    PSHORT pcm = (PSHORT)((PUCHAR)Data + 44);
    while (Mp3Done < Frames) {
        int n = ApxMp3Decode(Mp3, pcm + (SIZE_T)Mp3Done * Mp3Channels, (int)MIN(Frames - Mp3Done, 8192u));
        if (n <= 0) { Mp3Total = Mp3Done; break; }
        Mp3Done += (ULONG)n;
    }
}

/* the title and artist from an ID3v1 tag, or the TIT2/TPE1 frames of an ID3v2.3/2.4 tag */
static VOID Id3(PUCHAR d, ULONG n, PCHAR Title, ULONG TSize, PCHAR Artist, ULONG ASize)
{
    if (n > 10 && !memcmp(d, "ID3", 3) && (d[3] == 3 || d[3] == 4)) {
        ULONG size = ((ULONG)(d[6] & 127) << 21) | ((ULONG)(d[7] & 127) << 14) | ((ULONG)(d[8] & 127) << 7) | (d[9] & 127);
        ULONG pos = 10, end = MIN(n, size + 10);
        while (pos + 10 < end) {
            PUCHAR f = d + pos;
            ULONG fs = d[3] == 4 ? ((ULONG)(f[4] & 127) << 21) | ((ULONG)(f[5] & 127) << 14) | ((ULONG)(f[6] & 127) << 7) | (f[7] & 127)
                                 : ((ULONG)f[4] << 24) | ((ULONG)f[5] << 16) | ((ULONG)f[6] << 8) | f[7];
            if (!f[0] || !fs || pos + 10 + fs > end) break;
            BOOLEAN t = !memcmp(f, "TIT2", 4), a = !memcmp(f, "TPE1", 4);
            if ((t || a) && fs > 1 && (f[10] == 0 || f[10] == 3)) {          /* Latin-1 or UTF-8 text */
                PCHAR out = t ? Title : Artist;
                ULONG cap = t ? TSize : ASize, k = 0;
                for (ULONG i = 1; i < fs && k + 1 < cap && f[10 + i]; i++) out[k++] = (CHAR)f[10 + i];
                out[k] = 0;
            }
            pos += 10 + fs;
        }
    }
    if (n > 128 && !memcmp(d + n - 128, "TAG", 3)) {
        if (!Title[0]) { ULONG k = 0; while (k < 30 && d[n - 125 + k] && k + 1 < TSize) { Title[k] = (CHAR)d[n - 125 + k]; k++; } Title[k] = 0; }
        if (!Artist[0]) { ULONG k = 0; while (k < 30 && d[n - 95 + k] && k + 1 < ASize) { Artist[k] = (CHAR)d[n - 95 + k]; k++; } Artist[k] = 0; }
        for (LONG k = (LONG)strlen(Title) - 1; k >= 0 && Title[k] == ' '; k--) Title[k] = 0;
        for (LONG k = (LONG)strlen(Artist) - 1; k >= 0 && Artist[k] == ' '; k--) Artist[k] = 0;
    }
}

/* ------------------------------------------------------------ the playlist */
static ULONG WavSeconds(PUCHAR w, ULONG n)
{
    if (n < 44 || memcmp(w, "RIFF", 4) || memcmp(w + 8, "WAVE", 4)) return 0;
    ULONG off = 12, rate = 0, align = 0;
    while (off + 8 <= n) {
        ULONG len = *(PULONG)(w + off + 4);
        if (!memcmp(w + off, "fmt ", 4) && len >= 16) { rate = *(PULONG)(w + off + 12); align = *(PUSHORT)(w + off + 20); }
        else if (!memcmp(w + off, "data", 4)) return rate && align ? MIN(len, n - off - 8) / align / rate : 0;
        off += 8 + ALIGN_UP(len, 2);
    }
    return 0;
}

static VOID AddTrack(PCWSTR Path, PCSTR Title, PCSTR Artist)
{
    if (!Tracks) Tracks = ExAllocatePoolZero(NonPagedPool, sizeof(TRACK) * MAX_TRACKS, 'reyP');
    if (!Tracks || TrackCount >= MAX_TRACKS) return;
    for (ULONG i = 0; i < TrackCount; i++) if (!_wcsicmp(Tracks[i].Path, Path)) return;
    TRACK *t = &Tracks[TrackCount];
    memset(t, 0, sizeof(*t));
    wcsncpy(t->Path, Path, 259);
    if (Title) strncpy(t->Title, Title, sizeof(t->Title) - 1);
    else {
        PCWSTR leaf = ShLeafName(Path);
        ShUtf16ToUtf8(t->Title, sizeof(t->Title), leaf, (ULONG)wcslen(leaf));
        PCHAR dot = NULL;
        for (PCHAR c = t->Title; *c; c++) if (*c == '.') dot = c;
        if (dot) *dot = 0;
    }
    if (Artist) strncpy(t->Artist, Artist, sizeof(t->Artist) - 1);
    /* the length (and for MP3s, the tags) */
    PVOID d;
    ULONG n;
    if (NT_SUCCESS(IoReadWholeFile(Path, &d, &n))) {
        if (IsMp3(Path)) {
            CHAR ti[80] = "", ar[48] = "";
            Id3(d, n, ti, sizeof(ti), ar, sizeof(ar));
            if (ti[0] && !Title) strcpy(t->Title, ti);
            if (ar[0] && !Artist) strcpy(t->Artist, ar);
            ShFpuEnable();
            int rate, ch, total;
            ApxMp3 *m = ApxMp3Open(d, (int)n, &rate, &ch, &total);
            if (m) { t->Seconds = (ULONG)total / (ULONG)rate; ApxMp3Close(m); }
        } else t->Seconds = WavSeconds(d, n);
        ExFreePool(d);
    }
    if (!t->Artist[0]) strcpy(t->Artist, "Unknown artist");
    TrackCount++;
}

static VOID LoadSampleMusic(VOID)
{
    static const struct { PCWSTR File; PCSTR Title; } samples[] = {
        { L"\\SystemRoot\\MEDIA\\MUSIC\\MORNING.WAV", "Morning Light" },
        { L"\\SystemRoot\\MEDIA\\MUSIC\\GLASS.WAV", "Glass City" },
        { L"\\SystemRoot\\MEDIA\\MUSIC\\PIXEL.MP3", "Pixel Parade" },
        { L"\\SystemRoot\\MEDIA\\MUSIC\\PIXEL.WAV", "Pixel Parade" },
    };
    for (ULONG i = 0; i < ARRAYSIZE(samples); i++) {
        HANDLE h;
        if (!NT_SUCCESS(ZwOpenFile(&h, samples[i].File, 0))) continue;
        ZwClose(h);
        AddTrack(samples[i].File, samples[i].Title, "Apex99 Sample Music");
    }
}

/* ------------------------------------------------------------ playing */
static VOID SetTitle(VOID)
{
    if (Current >= 0 && Playing) _snprintf(TitleBuf, sizeof(TitleBuf), "%s - Media Player", Tracks[Current].Title);
    else strcpy(TitleBuf, "Media Player");
    MediaPlayerWindow.Title = TitleBuf;
    ShInvalidateTaskbar();
}

static VOID StopAll(VOID)
{
    Control(AUD_STREAM_STOP, 0);
    Playing = Paused = FALSE;
    memset(&Status, 0, sizeof(Status));
    if (Data) { ExFreePool(Data); Data = NULL; }
    Mp3Free();
    memset(Bands, 0, sizeof(Bands));
    memset(Peaks, 0, sizeof(Peaks));
    SetTitle();
}

static VOID PlayTrack(int i)
{
    if (i < 0 || (ULONG)i >= TrackCount) return;
    StopAll();
    Current = i;
    if (!Wave()) { ShErrorBox(&MediaPlayerWindow, "Media Player", "Media Player can't play sound: no sound device was found.\n\n"
                              "In VirtualBox, turn on audio with an ICH AC97 or SoundBlaster 16 controller."); return; }
    NTSTATUS st;
    if (IsMp3(Tracks[i].Path)) {
        /* an MP3: a WAV header over room for all of it, the first seconds decoded now, the rest in Tick */
        ULONG fsize;
        Data = NULL;
        st = IoReadWholeFile(Tracks[i].Path, &Mp3File, &fsize);
        int rate = 0, ch = 0, total = 0;
        ULONG bytes = 0;
        if (NT_SUCCESS(st)) {
            ShFpuEnable();
            Mp3 = ApxMp3Open(Mp3File, (int)fsize, &rate, &ch, &total);
            if (!Mp3) st = STATUS_INVALID_PARAMETER;
        }
        if (NT_SUCCESS(st)) {
            Mp3Channels = (ULONG)ch;
            Mp3Total = (ULONG)total;
            Mp3Done = 0;
            bytes = Mp3Total * Mp3Channels * 2;
            DataSize = 44 + bytes;
            Data = ExAllocatePoolZero(NonPagedPool, DataSize, 'reyP');
            if (!Data) st = STATUS_INSUFFICIENT_RESOURCES;
        }
        if (NT_SUCCESS(st)) {
            PUCHAR h = Data;
            memcpy(h, "RIFF", 4); *(PULONG)(h + 4) = DataSize - 8; memcpy(h + 8, "WAVEfmt ", 8);
            *(PULONG)(h + 16) = 16; *(PUSHORT)(h + 20) = 1; *(PUSHORT)(h + 22) = (USHORT)ch; *(PULONG)(h + 24) = (ULONG)rate;
            *(PULONG)(h + 28) = (ULONG)rate * ch * 2; *(PUSHORT)(h + 32) = (USHORT)(ch * 2); *(PUSHORT)(h + 34) = 16;
            memcpy(h + 36, "data", 4); *(PULONG)(h + 40) = bytes;
            Mp3DecodeTo((ULONG)rate * 3);
            Tracks[i].Seconds = Mp3Total / (ULONG)rate;
        }
        if (!NT_SUCCESS(st)) { if (Data) ExFreePool(Data); Data = NULL; Mp3Free(); }
    } else st = IoReadWholeFile(Tracks[i].Path, &Data, &DataSize);
    if (NT_SUCCESS(st)) {
        AUD_STREAM_START rq = { Data, DataSize, StreamVolume(), 0 };
        st = IoSyncDeviceControl(Wave(), IOCTL_AUD_STREAM_START, &rq, sizeof(rq), NULL, 0, NULL);
        if (!NT_SUCCESS(st)) { ExFreePool(Data); Data = NULL; }
    } else Data = NULL;
    if (!NT_SUCCESS(st)) {
        CHAR m[260];
        _snprintf(m, sizeof(m), "Media Player can't play \"%s\".\n\nIt plays MP3 files and uncompressed WAV files.", Tracks[i].Title);
        ShErrorBox(&MediaPlayerWindow, "Media Player", m);
        return;
    }
    Playing = TRUE;
    Paused = FALSE;
    Sel = i;
    SetTitle();
    DbgPrint("MediaPlayer: playing \"%s\"\n", Tracks[i].Title);
    ShInvalidateWindow(&MediaPlayerWindow);
}

static int NextIndex(int Dir)
{
    if (!TrackCount) return -1;
    if (Shuffle && TrackCount > 1) {
        int n;
        do n = (int)((KeQueryTickCount() * 2654435761u >> 8) % TrackCount); while (n == Current);
        return n;
    }
    int n = Current + Dir;
    if (n >= (int)TrackCount) return Repeat ? 0 : -1;
    if (n < 0) return Repeat ? (int)TrackCount - 1 : 0;
    return n;
}

static VOID PlayPause(VOID)
{
    if (!Playing) { PlayTrack(Sel >= 0 ? Sel : Current >= 0 ? Current : 0); return; }
    Paused = !Paused;
    Control(Paused ? AUD_STREAM_PAUSE : AUD_STREAM_RESUME, 0);
    ShInvalidateWindow(&MediaPlayerWindow);
}

static VOID Skip(int Dir)
{
    if (Dir < 0 && Playing && Status.Rate && Status.Position > Status.Rate * 3) { Control(AUD_STREAM_SEEK, 0); return; }   /* back to the start first */
    int n = NextIndex(Dir);
    if (n < 0) n = Dir > 0 ? 0 : 0;
    PlayTrack(n);
}

/* ------------------------------------------------------------ layout */
static RECT ListRect(RECT c) { return (RECT){ c.left, c.top + 40, c.left + LIST_W, c.bottom - CTRL_H }; }
static RECT StageRect(RECT c) { return (RECT){ c.left + LIST_W, c.top, c.right, c.bottom - CTRL_H }; }
static RECT VisRect(RECT c) { RECT s = StageRect(c); return (RECT){ s.left + 20, s.top + 170, s.right - 20, s.bottom - 16 }; }
static RECT SeekRect(RECT c) { return (RECT){ c.left + 70, c.bottom - CTRL_H + 12, c.right - 70, c.bottom - CTRL_H + 18 }; }
static RECT BtnRect(RECT c, int id)
{
    LONG cx = (c.left + c.right) / 2, y = c.bottom - CTRL_H + 28;
    switch (id) {
    case MP_PLAY: return MakeRect(cx - 21, y - 2, 42, 42);
    case MP_STOP: return MakeRect(cx - 104, y + 6, 28, 28);
    case MP_PREV: return MakeRect(cx - 66, y + 6, 32, 28);
    case MP_NEXT: return MakeRect(cx + 34, y + 6, 32, 28);
    case MP_SHUFFLE: return MakeRect(c.left + 16, y + 8, 64, 24);
    case MP_REPEAT: return MakeRect(c.left + 86, y + 8, 64, 24);
    case MP_MUTE: return MakeRect(c.right - 170, y + 6, 28, 28);
    case MP_VOLUME: return MakeRect(c.right - 136, y + 12, 110, 16);
    }
    return MakeRect(0, 0, 0, 0);
}
static RECT AddRect(RECT c) { return MakeRect(c.left + LIST_W - 98, c.top + 9, 86, 24); }

/* ------------------------------------------------------------ painting */
static VOID FormatTime(PCHAR Out, ULONG Secs) { _snprintf(Out, 16, "%u:%02u", Secs / 60, Secs % 60); }

static VOID Glyph(PSURFACE s, RECT r, int id, ULONG c)
{
    LONG cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    switch (id) {
    case MP_PLAY:
        if (Playing && !Paused) { GdiFillRect(s, MakeRect(cx - 7, cy - 9, 5, 18), c); GdiFillRect(s, MakeRect(cx + 2, cy - 9, 5, 18), c); }
        else for (LONG i = 0; i < 10; i++) GdiFillRect(s, MakeRect(cx - 5 + i, cy - 10 + i, 1, 20 - 2 * i), c);
        break;
    case MP_STOP: GdiFillRect(s, MakeRect(cx - 6, cy - 6, 12, 12), c); break;
    case MP_PREV: case MP_NEXT: {                     /* two triangles and a bar */
        LONG d = id == MP_NEXT ? 1 : -1;
        for (int k = 0; k < 2; k++)
            for (LONG i = 0; i < 7; i++) {
                LONG x = d > 0 ? cx - 8 + k * 7 + i : cx + 7 - k * 7 - i;
                GdiFillRect(s, MakeRect(x, cy - 7 + i, 1, 14 - 2 * i), c);
            }
        GdiFillRect(s, MakeRect(d > 0 ? cx + 6 : cx - 8, cy - 7, 2, 14), c);
        break;
    }
    }
}

static VOID RoundButton(PSURFACE s, RECT r, int id, BOOLEAN Hot, BOOLEAN Big)
{
    LONG rad = (r.right - r.left) / 2;
    if (Big) {
        GdiSoftGlow(s, (r.left + r.right) / 2, (r.top + r.bottom) / 2, rad + 10, ARGB(Hot ? 110 : 60, 60, 160, 255));
        GdiRoundRect(s, r, rad, Hot ? RGB(110, 190, 255) : RGB(70, 150, 240), Hot ? RGB(30, 90, 200) : RGB(20, 70, 170));
        GdiRoundFrame(s, r, rad, ARGB(200, 200, 230, 255));
        GdiRoundRect(s, MakeRect(r.left + 6, r.top + 3, r.right - r.left - 12, (r.bottom - r.top) / 2 - 2), rad, ARGB(90, 255, 255, 255), ARGB(10, 255, 255, 255));
    } else if (Hot) GdiRoundRect(s, r, 6, ARGB(60, 255, 255, 255), ARGB(25, 255, 255, 255));
    Glyph(s, r, id, RGB(235, 240, 250));
}

static VOID Toggle(PSURFACE s, RECT r, PCSTR Text, BOOLEAN On, BOOLEAN Hot)
{
    GdiRoundRect(s, r, 4, On ? ARGB(150, 60, 150, 240) : ARGB(Hot ? 50 : 25, 255, 255, 255), On ? ARGB(150, 30, 100, 200) : ARGB(Hot ? 30 : 10, 255, 255, 255));
    GdiRoundFrame(s, r, 4, ARGB(On ? 200 : 70, 160, 200, 255));
    LONG w = FontMeasure(Apxw.FontSmall, Text);
    FontDraw(s, Apxw.FontSmall, (r.left + r.right - w) / 2, r.top + 16, Text, On ? RGB(255, 255, 255) : RGB(180, 190, 205));
}

/* a picture for each track, made from its name */
static VOID AlbumArt(PSURFACE s, RECT r, int i)
{
    ULONG h = 2166136261u;
    for (PCSTR c = i >= 0 ? Tracks[i].Title : "Apex99"; *c; c++) h = (h ^ (UCHAR)*c) * 16777619u;
    ULONG c0 = RGB(40 + (h & 0x7F), 40 + ((h >> 7) & 0x7F), 90 + ((h >> 14) & 0x7F));
    ULONG c1 = RGB(10 + ((h >> 3) & 0x3F), 10 + ((h >> 11) & 0x3F), 30 + ((h >> 19) & 0x3F));
    GdiRoundRect(s, r, 6, c0, c1);
    RECT old = s->Clip, cl;
    if (IntersectRect(&cl, &old, &r)) {
        GdiSetClip(s, &cl);
        for (int k = 0; k < 5; k++) {
            ULONG g = h >> (k * 5);
            LONG rad = 14 + (LONG)(g % 50);
            GdiSoftGlow(s, r.left + (LONG)((g >> 3) % (ULONG)(r.right - r.left)), r.top + (LONG)((g >> 9) % (ULONG)(r.bottom - r.top)), rad,
                        ARGB(90, 120 + (g & 0x7F), 180, 255 - (g & 0x3F)));
        }
        GdiSetClip(s, &old);
    }
    GdiRoundFrame(s, r, 6, ARGB(120, 255, 255, 255));
    if (i < 0) GdiDrawImageScaled(s, ShIcons.Media, MakeRect((r.left + r.right) / 2 - 24, (r.top + r.bottom) / 2 - 24, 48, 48), 255);
}

static VOID PaintVis(PSURFACE s, RECT v)
{
    GdiRoundRect(s, v, 6, ARGB(60, 0, 0, 0), ARGB(90, 0, 0, 0));
    BOOLEAN live = Playing && !Paused;
    LONG w = v.right - v.left, h = v.bottom - v.top;
    if (VisMode == 0) {
        LONG bw = (w - 16) / BANDS;
        for (int b = 0; b < BANDS; b++) {
            LONG bh = MIN(Bands[b], h - 20);
            RECT r = MakeRect(v.left + 8 + b * bw + 1, v.bottom - 8 - bh, bw - 3, bh);
            if (bh > 0) GdiGradientRect(s, r, RGB(120, 230, 255), RGB(30, 90, 220));
            LONG pk = MIN(Peaks[b], h - 20);
            GdiFillRect(s, MakeRect(r.left, v.bottom - 10 - pk, bw - 3, 2), RGB(220, 245, 255));
        }
    } else if (VisMode == 1) {
        LONG mid = (v.top + v.bottom) / 2, px = v.left, py = mid;
        for (LONG i = 0; i < AUD_TAP; i += 2) {
            LONG x = v.left + 6 + i * (w - 12) / AUD_TAP;
            LONG y = mid - (live ? Status.Tap[i] * (h / 2 - 8) / 32768 : 0);
            if (i) { GdiLine(s, px, py, x, y, RGB(130, 230, 255)); GdiLine(s, px, py + 1, x, y + 1, ARGB(120, 60, 160, 255)); }
            px = x; py = y;
        }
    } else {
        LONG level = 0;
        for (int b = 0; b < BANDS; b++) level += Bands[b];
        level /= BANDS;
        ULONGLONG t = KeQueryTickCount() / 20;
        RECT old = s->Clip, cl;
        if (IntersectRect(&cl, &old, &v)) {
            GdiSetClip(s, &cl);
            for (int k = 0; k < 6; k++) {
                LONG ang = (LONG)(t * (3 + k) + k * 170) & 1023;
                LONG x = (v.left + v.right) / 2 + GdiCos(ang) * (w / 3) / 4096, y = (v.top + v.bottom) / 2 + GdiSin(ang * 2 & 1023) * (h / 4) / 4096;
                GdiSoftGlow(s, x, y, 30 + level + (Bands[k * 3] / 2), ARGB(110, 60 + k * 30, 140, 255 - k * 25));
            }
            GdiSetClip(s, &old);
        }
    }
    if (!live) {
        PCSTR t = !Wave() ? "No sound device" : Paused ? "Paused" : "Double-click a song to play it";
        FontDraw(s, Apxw.FontUi, (v.left + v.right - FontMeasure(Apxw.FontUi, t)) / 2, v.top + 24, t, RGB(170, 185, 205));
    }
}

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    if (!TrackCount) LoadSampleMusic();
    GdiGradientRect(s, c, RGB(28, 34, 48), RGB(10, 12, 20));
    /* the playlist */
    RECT l = ListRect(c);
    GdiFillRect(s, MakeRect(c.left, c.top, LIST_W, c.bottom - CTRL_H - c.top), ARGB(90, 0, 0, 0));
    FontDraw(s, Apxw.FontUiBold, c.left + 12, c.top + 26, "Playlist", RGB(225, 232, 245));
    BOOLEAN ah = w->Hot == MP_ADD;
    RECT ar = AddRect(c);
    GdiRoundRect(s, ar, 4, ARGB(ah ? 90 : 50, 255, 255, 255), ARGB(ah ? 50 : 20, 255, 255, 255));
    FontDraw(s, Apxw.FontSmall, ar.left + 10, ar.top + 16, "Add files...", RGB(220, 230, 245));
    RECT clip = s->Clip, lc;
    if (IntersectRect(&lc, &clip, &l)) {
        GdiSetClip(s, &lc);
        for (ULONG i = 0; i < TrackCount; i++) {
            RECT r = MakeRect(l.left + 6, l.top + ((LONG)i - ListScroll) * ROW_H, LIST_W - 12, ROW_H - 2);
            if (r.bottom < l.top || r.top > l.bottom) continue;
            BOOLEAN sel = Sel == (int)i, hot = w->Hot == MP_ROW + (int)i, cur = Current == (int)i && Playing;
            if (sel || hot) GdiRoundRect(s, r, 4, ARGB(sel ? 110 : 50, 60, 140, 240), ARGB(sel ? 80 : 30, 40, 100, 200));
            ULONG ink = cur ? RGB(120, 210, 255) : RGB(225, 230, 240);
            if (cur) for (LONG k = 0; k < 4; k++) GdiFillRect(s, MakeRect(r.left + 6 + k, r.top + 9 + k, 1, 10 - 2 * k), ink);
            FontDrawFit(s, Apxw.FontUi, r.left + 16, r.top + 13, Tracks[i].Title, ink, r.right - r.left - 64);
            FontDrawFit(s, Apxw.FontSmall, r.left + 16, r.top + 25, Tracks[i].Artist, RGB(140, 150, 168), r.right - r.left - 64);
            CHAR t[16];
            FormatTime(t, Tracks[i].Seconds);
            FontDraw(s, Apxw.FontSmall, r.right - 8 - FontMeasure(Apxw.FontSmall, t), r.top + 13, t, RGB(150, 160, 178));
        }
        if (!TrackCount) FontDrawFit(s, Apxw.FontSmall, l.left + 12, l.top + 20, "No songs yet. Click Add files.", RGB(150, 160, 178), LIST_W - 24);
        GdiSetClip(s, &clip);
    }
    /* now playing */
    RECT st = StageRect(c);
    int shown = Current >= 0 ? Current : Sel;
    RECT art = MakeRect(st.left + 24, st.top + 20, 130, 130);
    AlbumArt(s, art, shown);
    if (shown >= 0) {
        FontDrawFit(s, Apxw.FontDisplay, art.right + 20, st.top + 56, Tracks[shown].Title, RGB(240, 245, 255), st.right - art.right - 40);
        FontDrawFit(s, Apxw.FontUi, art.right + 20, st.top + 82, Tracks[shown].Artist, RGB(160, 175, 195), st.right - art.right - 40);
    } else FontDraw(s, Apxw.FontDisplay, art.right + 20, st.top + 56, "Media Player", RGB(240, 245, 255));
    FontDraw(s, Apxw.FontSmall, art.right + 20, st.top + 110,
             Playing ? (Paused ? "Paused" : "Now playing") : "Stopped", RGB(120, 200, 255));
    static const PCSTR vis[] = { "Bars", "Wave", "Ambience" };
    CHAR vt[48];
    _snprintf(vt, sizeof(vt), "Visualization: %s (click to change)", vis[VisMode]);
    FontDraw(s, Apxw.FontSmall, art.right + 20, st.top + 130, vt, w->Hot == MP_VIS ? RGB(200, 230, 255) : RGB(130, 145, 165));
    PaintVis(s, VisRect(c));
    /* the control bar */
    RECT cb = { c.left, c.bottom - CTRL_H, c.right, c.bottom };
    GdiGradientRect(s, cb, RGB(46, 54, 72), RGB(18, 22, 32));
    GdiFillRect(s, MakeRect(cb.left, cb.top, cb.right - cb.left, 1), ARGB(90, 140, 180, 255));
    RECT sk = SeekRect(c);
    GdiRoundRect(s, sk, 3, RGB(60, 66, 82), RGB(50, 56, 70));
    ULONG pos = Seeking ? SeekFrame : Status.Position;
    if (Status.Frames) {
        LONG fill = (LONG)((ULONGLONG)pos * (ULONG)(sk.right - sk.left) / Status.Frames);
        GdiRoundRect(s, MakeRect(sk.left, sk.top, fill, sk.bottom - sk.top), 3, RGB(110, 200, 255), RGB(40, 120, 230));
        GdiRoundRect(s, MakeRect(sk.left + fill - 6, sk.top - 4, 12, 14), 6, RGB(255, 255, 255), RGB(200, 215, 235));
    }
    CHAR a[16], b[16];
    FormatTime(a, Status.Rate ? pos / Status.Rate : 0);
    FormatTime(b, Status.Rate ? Status.Frames / Status.Rate : (shown >= 0 ? Tracks[shown].Seconds : 0));
    FontDraw(s, Apxw.FontSmall, c.left + 22, sk.bottom + 2, a, RGB(190, 200, 215));
    FontDraw(s, Apxw.FontSmall, c.right - 22 - FontMeasure(Apxw.FontSmall, b), sk.bottom + 2, b, RGB(190, 200, 215));
    RoundButton(s, BtnRect(c, MP_STOP), MP_STOP, w->Hot == MP_STOP, FALSE);
    RoundButton(s, BtnRect(c, MP_PREV), MP_PREV, w->Hot == MP_PREV, FALSE);
    RoundButton(s, BtnRect(c, MP_NEXT), MP_NEXT, w->Hot == MP_NEXT, FALSE);
    RoundButton(s, BtnRect(c, MP_PLAY), MP_PLAY, w->Hot == MP_PLAY, TRUE);
    Toggle(s, BtnRect(c, MP_SHUFFLE), "Shuffle", Shuffle, w->Hot == MP_SHUFFLE);
    Toggle(s, BtnRect(c, MP_REPEAT), "Repeat", Repeat, w->Hot == MP_REPEAT);
    RECT mr = BtnRect(c, MP_MUTE);
    if (w->Hot == MP_MUTE) GdiRoundRect(s, mr, 6, ARGB(60, 255, 255, 255), ARGB(25, 255, 255, 255));
    ShDrawSpeaker(s, mr.left + 6, mr.top + 6, RGB(225, 232, 245), Muted, Volume > 170 ? 3 : Volume > 80 ? 2 : 1);
    RECT vr = BtnRect(c, MP_VOLUME);
    RECT tr = MakeRect(vr.left, vr.top + 6, vr.right - vr.left, 4);
    GdiRoundRect(s, tr, 2, RGB(60, 66, 82), RGB(50, 56, 70));
    LONG vx = tr.left + (LONG)(Volume * (ULONG)(tr.right - tr.left) / 256);
    GdiRoundRect(s, MakeRect(tr.left, tr.top, vx - tr.left, 4), 2, RGB(110, 200, 255), RGB(40, 120, 230));
    GdiRoundRect(s, MakeRect(vx - 6, tr.top - 5, 12, 14), 6, RGB(255, 255, 255), RGB(200, 215, 235));
}

/* ------------------------------------------------------------ the visualizer's numbers */
static VOID Analyse(VOID)
{
    for (int b = 0; b < BANDS; b++) {
        LONG target = 0;
        if (Playing && !Paused) {
            /* a small DFT over the tap: bands spaced roughly logarithmically */
            ULONG k = 1 + (ULONG)b + (ULONG)(b * b) / 20;
            LONGLONG re = 0, im = 0;
            for (ULONG n = 0; n < AUD_TAP; n++) {
                LONG ang = (LONG)((k * n * 4) & 1023);
                re += (LONGLONG)Status.Tap[n] * GdiCos(ang);
                im += (LONGLONG)Status.Tap[n] * GdiSin(ang);
            }
            LONGLONG mag = (re < 0 ? -re : re) + (im < 0 ? -im : im);
            target = (LONG)(mag >> 26);
            target = target * (4 + b * 3) / 4;
            target = MIN(target, 160);
        }
        Bands[b] = target > Bands[b] ? target : Bands[b] - (Bands[b] - target) / 4 - 1;
        if (Bands[b] < 0) Bands[b] = 0;
        Peaks[b] = Bands[b] > Peaks[b] ? Bands[b] : MAX(Peaks[b] - 2, 0);
    }
}

static VOID Tick(PSHWINDOW w)
{
    if (!Playing) return;
    ULONGLONG now = KeQueryTickCount();
    if (now - LastQuery < 60) return;
    LastQuery = now;
    Query();
    if (Mp3 && Mp3Done < Mp3Total) {                      /* stay several seconds ahead of the music */
        ULONG rate = Status.Rate ? Status.Rate : 44100;
        ULONG want = MAX(Status.Position, Seeking ? SeekFrame : 0) + rate * 6;
        if (want > Mp3Done) Mp3DecodeTo(MIN(want, Mp3Done + rate * 2));
    }
    if (!Status.Active && !Paused) {                     /* the song ended */
        int n = NextIndex(1);
        if (n >= 0) PlayTrack(n);
        else { StopAll(); Current = -1; }
        ShInvalidateWindow(w);
        return;
    }
    Analyse();
    if (w->Minimized) return;
    RECT c = ShClientRect(w);
    ShInvalidate(VisRect(c));
    ShInvalidate(MakeRect(c.left, c.bottom - CTRL_H, c.right - c.left, 36));
}

/* ------------------------------------------------------------ input */
static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    static const int btns[] = { MP_PLAY, MP_STOP, MP_PREV, MP_NEXT, MP_SHUFFLE, MP_REPEAT, MP_MUTE };
    RECT r;
    for (ULONG i = 0; i < ARRAYSIZE(btns); i++) { r = BtnRect(c, btns[i]); if (PtInRect(&r, x, y)) return btns[i]; }
    r = InflateRectR(BtnRect(c, MP_VOLUME), 4); if (PtInRect(&r, x, y)) return MP_VOLUME;
    r = SeekRect(c); r.top -= 8; r.bottom += 8; if (PtInRect(&r, x, y)) return MP_SEEK;
    r = AddRect(c); if (PtInRect(&r, x, y)) return MP_ADD;
    RECT st = StageRect(c);
    r = MakeRect(st.left + 174, st.top + 118, 260, 16); if (PtInRect(&r, x, y)) return MP_VIS;
    r = VisRect(c); if (PtInRect(&r, x, y)) return MP_VIS;
    RECT l = ListRect(c);
    if (PtInRect(&l, x, y)) {
        LONG i = (y - l.top) / ROW_H + ListScroll;
        if (i >= 0 && (ULONG)i < TrackCount) return MP_ROW + (int)i;
    }
    return 0;
}

static VOID SetVolumeAt(RECT c, LONG x)
{
    RECT vr = BtnRect(c, MP_VOLUME);
    Volume = (ULONG)CLAMP((x - vr.left) * 256 / (vr.right - vr.left), 0, 256);
    Muted = FALSE;
    Control(AUD_STREAM_VOLUME, StreamVolume());
}

static VOID Drag(PSHWINDOW w, int id, LONG x, LONG y, DRAG_PHASE Phase)
{
    UNREFERENCED_PARAMETER(y);
    RECT c = ShClientRect(w);
    if (id == MP_VOLUME) SetVolumeAt(c, x);
    else if (id == MP_SEEK && Status.Frames) {
        RECT sk = SeekRect(c);
        SeekFrame = (ULONG)((ULONGLONG)CLAMP(x - sk.left, 0, sk.right - sk.left) * Status.Frames / (ULONG)(sk.right - sk.left));
        Seeking = Phase != DRAG_END;
        if (Phase == DRAG_END) {
            if (Mp3) Mp3DecodeTo(SeekFrame + Status.Rate * 2);       /* decode up to there first */
            Control(AUD_STREAM_SEEK, SeekFrame);
            Status.Position = SeekFrame;
        }
    }
    ShInvalidate(MakeRect(c.left, c.bottom - CTRL_H, c.right - c.left, CTRL_H));
}

static VOID AddDone(PVOID Ctx, PCWSTR P)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (!P) return;
    ULONG before = TrackCount;
    AddTrack(P, NULL, NULL);
    if (TrackCount > before) PlayTrack((int)TrackCount - 1);
    ShInvalidateWindow(&MediaPlayerWindow);
}

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(y);
    RECT c = ShClientRect(w);
    switch (id) {
    case MP_PLAY: PlayPause(); break;
    case MP_STOP: StopAll(); break;
    case MP_PREV: Skip(-1); break;
    case MP_NEXT: Skip(1); break;
    case MP_SHUFFLE: Shuffle = !Shuffle; break;
    case MP_REPEAT: Repeat = !Repeat; break;
    case MP_MUTE: Muted = !Muted; Control(AUD_STREAM_VOLUME, StreamVolume()); break;
    case MP_VOLUME: SetVolumeAt(c, x); break;
    case MP_VIS: VisMode = (VisMode + 1) % 3; break;
    case MP_ADD: {
        WCHAR f[260];
        if (!ShGetUserFolder(L"Music", f, ARRAYSIZE(f), TRUE)) f[0] = 0;
        ShFileDialog(w, FALSE, "Add to Playlist", f, NULL, AddDone, NULL);
        return;
    }
    default:
        if (id >= MP_ROW) { Sel = id - MP_ROW; if (Dbl) PlayTrack(Sel); }
        break;
    }
    ShInvalidateWindow(w);
}

static VOID ContextMenu(PSHWINDOW w, int id, LONG x, LONG y)
{
    static SH_MENU_ITEM m[6];
    ULONG n = 0;
    if (id >= MP_ROW) {
        Sel = id - MP_ROW;
        m[n++] = (SH_MENU_ITEM){ "Play", MC_PLAY, .Bold = TRUE };
        m[n++] = (SH_MENU_ITEM){ "Remove from list", MC_REMOVE };
    } else {
        m[n++] = (SH_MENU_ITEM){ "Bars", MC_BARS, FALSE, VisMode == 0, .Radio = TRUE };
        m[n++] = (SH_MENU_ITEM){ "Wave", MC_WAVE, FALSE, VisMode == 1, .Radio = TRUE };
        m[n++] = (SH_MENU_ITEM){ "Ambience", MC_AMBIENCE, FALSE, VisMode == 2, .Radio = TRUE };
    }
    ShInvalidateWindow(w);
    ShShowPopupMenu(w, m, n, x, y);
}

static VOID RemoveSelected(VOID)
{
    if (Sel < 0 || (ULONG)Sel >= TrackCount) return;
    if (Sel == Current) { StopAll(); Current = -1; }
    else if (Current > Sel) Current--;
    for (ULONG k = (ULONG)Sel; k + 1 < TrackCount; k++) Tracks[k] = Tracks[k + 1];
    TrackCount--;
    if (Sel >= (int)TrackCount) Sel = (int)TrackCount - 1;
}

static VOID Menu(PSHWINDOW w, int Cmd)
{
    if (Cmd == MC_PLAY) PlayTrack(Sel);
    else if (Cmd == MC_REMOVE) RemoveSelected();
    else if (Cmd >= MC_BARS) VisMode = (ULONG)(Cmd - MC_BARS);
    ShInvalidateWindow(w);
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Code == 0x39 || (k->Ctrl && k->Code == 0x19)) PlayPause();            /* Space, Ctrl+P */
    else if (k->Ctrl && k->Code == 0x21) Skip(1);                                /* Ctrl+F */
    else if (k->Ctrl && k->Code == 0x30) Skip(-1);                               /* Ctrl+B */
    else if (k->Ctrl && k->Code == 0x1F) StopAll();                              /* Ctrl+S */
    else if (k->E0 && (k->Code == 0x48 || k->Code == 0x50) && TrackCount)
        Sel = CLAMP(Sel + (k->Code == 0x48 ? -1 : 1), 0, (int)TrackCount - 1);
    else if (k->Code == 0x1C && Sel >= 0) PlayTrack(Sel);
    else if (k->E0 && k->Code == 0x53) RemoveSelected();
    else if (k->Code == 0x01 && !k->E0) ShCloseWindow(w);
    ShInvalidateWindow(w);
}

static VOID Wheel(PSHWINDOW w, LONG Delta)
{
    RECT c = ShClientRect(w);
    if (ShMouseX < c.left + LIST_W) {
        LONG vis = (ListRect(c).bottom - ListRect(c).top) / ROW_H;
        ListScroll = CLAMP(ListScroll - Delta / 40, 0, MAX(0, (LONG)TrackCount - vis));
    } else {
        Volume = (ULONG)CLAMP((LONG)Volume + (Delta > 0 ? 16 : -16), 0, 256);
        Control(AUD_STREAM_VOLUME, StreamVolume());
    }
    ShInvalidateWindow(w);
}

static BOOLEAN QueryClose(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    StopAll();
    Current = -1;
    return TRUE;
}

VOID MediaPlayerOpenFile(PCWSTR Path)
{
    ShOpenWindow(&MediaPlayerWindow);
    if (!TrackCount) LoadSampleMusic();
    AddTrack(Path, NULL, NULL);
    for (ULONG i = 0; i < TrackCount; i++) if (!_wcsicmp(Tracks[i].Path, Path)) { PlayTrack((int)i); break; }
}

VOID MediaPlayerInitialize(VOID)
{
    SHWINDOW *w = &MediaPlayerWindow;
    strcpy(TitleBuf, "Media Player");
    w->Title = TitleBuf;
    w->Icon = ShIcons.Media16;
    w->Rect = MakeRect(130, 70, 780 + 2 * FRAME, 500 + TITLE_H + FRAME);
    w->MinW = 640;
    w->MinH = 420;
    w->Paint = Paint;
    w->NoDarkFilter = TRUE;              /* draws its own colours (dark mode leaves it, Milestone 27) */
    w->HitTest = HitTest;
    w->Click = Click;
    w->Drag = Drag;
    w->Key = Key;
    w->Wheel = Wheel;
    w->Tick = Tick;
    w->ContextMenu = ContextMenu;
    w->MenuCommand = Menu;
    w->QueryClose = QueryClose;
}
