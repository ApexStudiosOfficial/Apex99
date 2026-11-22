/*
 * mediactr.c - Apex Media Center, like Windows XP Media Center Edition's: a full-screen,
 * ten-foot room for your pictures, music and videos, driven by the arrow keys and Enter
 * (Backspace or Esc goes back) or the mouse.
 *
 *   Start          My Pictures, My Music, My Videos, Play Slide Show
 *   My Pictures    the Sample Pictures and your Pictures folder, as big thumbnails;
 *                  a picture full screen, Left/Right for the next, a slide show
 *   My Music       the Sample Music and your Music folder (MP3, WAV); Now Playing
 *   My Videos      the Sample Videos and your Videos folder: MPEG-1 (.mpg) with its
 *                  sound, played full screen (fp_mpeg.c, pl_mpeg)
 *
 * Music and video play on a worker thread of their own, through an ApexOS sound stream;
 * a video's pictures are timed against the sound that has actually been heard.
 * Part of ApexOS Media Center and Ultimate (FEAT_MEDIACENTER).
 */
#include "shell.h"
#include "fp_codec.h"

PAPXFONT WebFont(UCHAR Family, BOOLEAN Bold, BOOLEAN Italic, LONG Size);   /* weblayout.c: the big type */

SHWINDOW MediaCenterWindow;

enum { SC_HOME, SC_PICTURES, SC_PICTURE, SC_MUSIC, SC_NOWPLAYING, SC_VIDEOS, SC_VIDEO };
enum { EL_BACK = EL_FIRST, EL_ITEM = EL_FIRST + 10 };

#define MAX_FILES   200
#define THUMB_W     220
#define THUMB_H     150

typedef struct { WCHAR Path[260]; CHAR Name[96]; PSURFACE Thumb; BOOLEAN ThumbTried; } MCFILE;

static int Screen = SC_HOME, Sel, Scroll;
static int BackTo[8], Depth;
static MCFILE *Files;
static ULONG FileCount;
static int ListKind = -1;                  /* which screen Files was made for */
static int Viewing;                        /* the picture shown full screen */
static PSURFACE Big;                       /* it, decoded */
static int BigFor = -1;
static BOOLEAN SlideShow;
static ULONGLONG SlideAt, LastPaint;

/* ------------------------------------------------------------ the player (a worker thread) */
static struct {
    WCHAR Path[260];
    CHAR Title[96];
    BOOLEAN Video;
    volatile BOOLEAN Running, Stop, Paused, Ended;
    volatile ULONG PosMs, LenMs;
    LONG VW, VH;
    PULONG Frame[2];
    volatile LONG Shown;                   /* which buffer the screen shows */
    volatile ULONG FrameGen;
    LONG Stream;
} Pl;
static ULONG SeenGen;
static int PlayingIndex = -1;

static ULONG Clock(ULONGLONG Written, ULONG Rate)
{
    ULONG q = Pl.Stream >= 0 ? AudStreamQueued(Pl.Stream) : 0;
    return Rate ? (ULONG)((Written > q ? Written - q : 0) * 1000 / Rate) : 0;
}

/* write a block, without getting more than a quarter of a second ahead (so Stop is prompt) */
static VOID Feed(const SHORT *Pcm, ULONG Frames, ULONG Channels, ULONG Rate, ULONGLONG *Written)
{
    while (!Pl.Stop && (Pl.Paused || AudStreamQueued(Pl.Stream) > Rate / 4)) KeSleepMs(10);
    if (Pl.Stop) return;
    AudStreamWrite(Pl.Stream, Pcm, Frames, Channels, FALSE);
    *Written += Frames;
}

static VOID PlayAudio(PUCHAR Data, ULONG Size)
{
    ULONG rate = 0, ch = 0;
    ULONGLONG written = 0;
    PSHORT buf = ExAllocatePoolWithTag(NonPagedPool, 1152 * 2 * 2 * 2, 'tcMA');
    if (!buf) return;
    if (Size > 12 && !memcmp(Data, "RIFF", 4) && !memcmp(Data + 8, "WAVE", 4)) {
        ULONG off = 12, bits = 0, len = 0;
        PUCHAR pcm = NULL;
        while (off + 8 <= Size) {
            ULONG l = *(PULONG)(Data + off + 4);
            if (!memcmp(Data + off, "fmt ", 4) && l >= 16) { ch = *(PUSHORT)(Data + off + 10); rate = *(PULONG)(Data + off + 12); bits = *(PUSHORT)(Data + off + 22); }
            else if (!memcmp(Data + off, "data", 4)) { pcm = Data + off + 8; len = MIN(l, Size - off - 8); break; }
            off += 8 + ALIGN_UP(l, 2);
        }
        if (pcm && bits == 16 && (ch == 1 || ch == 2) && rate) {
            Pl.Stream = AudStreamOpen(rate, 2);
            ULONG frames = len / (2 * ch);
            Pl.LenMs = (ULONG)((ULONGLONG)frames * 1000 / rate);
            for (ULONG f = 0; f < frames && !Pl.Stop; f += 1152) {
                ULONG n = MIN(1152u, frames - f);
                Feed((PSHORT)pcm + (SIZE_T)f * ch, n, ch, rate, &written);
                Pl.PosMs = Clock(written, rate);
            }
        }
    } else {
        int r, c, total;
        ApxMp3 *m = ApxMp3Open(Data, (int)Size, &r, &c, &total);
        if (m) {
            rate = (ULONG)r; ch = (ULONG)c;
            Pl.LenMs = rate ? (ULONG)((ULONGLONG)total * 1000 / rate) : 0;
            Pl.Stream = AudStreamOpen(rate, 2);
            int n;
            while (!Pl.Stop && Pl.Stream >= 0 && (n = ApxMp3Decode(m, buf, 1152)) > 0) {
                Feed(buf, (ULONG)n, ch, rate, &written);
                Pl.PosMs = Clock(written, rate);
            }
            ApxMp3Close(m);
        }
    }
    /* let what's queued play out */
    while (!Pl.Stop && Pl.Stream >= 0 && AudStreamQueued(Pl.Stream)) { KeSleepMs(20); Pl.PosMs = Clock(written, rate); }
    ExFreePool(buf);
}

static VOID PlayVideo(PUCHAR Data, ULONG Size)
{
    int w, h, rate, audio, frameMs, dur;
    ApxMpeg *m = ApxMpegOpen(Data, (int)Size, &w, &h, &frameMs, &rate, &audio, &dur);
    if (!m) { DbgPrint("MediaCenter: not an MPEG-1 video\n"); return; }
    DbgPrint("MediaCenter: video %dx%d, %d ms a frame, sound %d Hz\n", w, h, frameMs, audio ? rate : 0);
    Pl.VW = w; Pl.VH = h;
    Pl.LenMs = (ULONG)MAX(dur, 0);
    for (int i = 0; i < 2; i++) Pl.Frame[i] = ExAllocatePoolWithTag(NonPagedPool, (SIZE_T)w * h * 4, 'vcMA');
    PSHORT pcm = ExAllocatePoolWithTag(NonPagedPool, 1152 * 2 * 2, 'tcMA');
    if (!Pl.Frame[0] || !Pl.Frame[1] || !pcm) goto out;
    if (audio && rate) Pl.Stream = AudStreamOpen((ULONG)rate, 2);
    ULONGLONG written = 0, start = KeQueryTickCount(), pausedFor = 0;
    BOOLEAN audioDone = !audio || Pl.Stream < 0, videoDone = FALSE;
    LONG next = 0;
    while (!Pl.Stop && !videoDone) {
        if (Pl.Paused) { ULONGLONG p0 = KeQueryTickCount(); while (Pl.Paused && !Pl.Stop) KeSleepMs(20); pausedFor += KeQueryTickCount() - p0; continue; }
        /* keep the sound a little ahead */
        while (!audioDone && AudStreamQueued(Pl.Stream) < (ULONG)rate / 5) {
            int n = ApxMpegNextAudio(m, pcm);
            if (n <= 0) { audioDone = TRUE; break; }
            AudStreamWrite(Pl.Stream, pcm, (ULONG)n, 2, FALSE);
            written += (ULONG)n;
        }
        ULONG now = audio && Pl.Stream >= 0 && written ? Clock(written, (ULONG)rate) : (ULONG)(KeQueryTickCount() - start - pausedFor);
        Pl.PosMs = now;
        if (next <= (LONG)now + 10) {
            LONG back = 1 - Pl.Shown;
            int t;
            if (!ApxMpegNextVideo(m, (unsigned int *)Pl.Frame[back], &t)) { videoDone = TRUE; break; }
            next = t + frameMs;
            if (t + 250 >= (LONG)now || !Pl.FrameGen) {             /* not hopelessly late: show it */
                Pl.Shown = back;
                Pl.FrameGen++;
            }
            continue;
        }
        KeSleepMs(5);
    }
    while (!Pl.Stop && Pl.Stream >= 0 && AudStreamQueued(Pl.Stream)) KeSleepMs(20);
out:
    if (pcm) ExFreePool(pcm);
    ApxMpegClose(m);
}

/* an AVI (Motion JPEG and PCM: Apex Film Editor's films, Milestone 32) */
static VOID PlayAvi(APX_AVI *a)
{
    const APX_AVI_INFO *in = AviInfo(a);
    LONG w = in->Width, h = in->Height;
    ULONG rate = in->AudioRate;
    DbgPrint("MediaCenter: AVI %ldx%ld, %lu pictures, sound %lu Hz\n", w, h, in->FrameCount, rate);
    Pl.VW = w; Pl.VH = h;
    Pl.LenMs = in->DurationMs;
    for (int i = 0; i < 2; i++) Pl.Frame[i] = ExAllocatePoolWithTag(NonPagedPool, (SIZE_T)w * h * 4, 'vcMA');
    PSHORT pcm = ExAllocatePoolWithTag(NonPagedPool, 2048 * 2 * 2, 'tcMA');
    if (!Pl.Frame[0] || !Pl.Frame[1] || !pcm) goto out;
    if (rate) Pl.Stream = AudStreamOpen(rate, 2);
    ULONGLONG written = 0, start = KeQueryTickCount(), pausedFor = 0;
    ULONG next = 0;
    BOOLEAN audioDone = !rate || Pl.Stream < 0;
    while (!Pl.Stop && next < in->FrameCount) {
        if (Pl.Paused) { ULONGLONG p0 = KeQueryTickCount(); while (Pl.Paused && !Pl.Stop) KeSleepMs(20); pausedFor += KeQueryTickCount() - p0; continue; }
        while (!audioDone && AudStreamQueued(Pl.Stream) < rate / 5) {
            ULONG n = AviAudio(a, (ULONG)written, pcm, 2048);
            if (!n) { audioDone = TRUE; break; }
            AudStreamWrite(Pl.Stream, pcm, n, 2, FALSE);
            written += n;
        }
        ULONG now = rate && Pl.Stream >= 0 && written ? Clock(written, rate) : (ULONG)(KeQueryTickCount() - start - pausedFor);
        Pl.PosMs = now;
        ULONG due = (ULONG)((ULONGLONG)next * in->FrameUs / 1000);
        if (due <= now + 10) {
            /* late by more than a few pictures: skip ahead rather than fall further behind */
            ULONG want = (ULONG)((ULONGLONG)now * 1000 / in->FrameUs);
            if (want > next + 3 && Pl.FrameGen) next = want;
            LONG back = 1 - Pl.Shown;
            if (AviFrame(a, next, Pl.Frame[back])) { Pl.Shown = back; Pl.FrameGen++; }
            next++;
            continue;
        }
        KeSleepMs(5);
    }
    while (!Pl.Stop && Pl.Stream >= 0 && AudStreamQueued(Pl.Stream)) KeSleepMs(20);
out:
    if (pcm) ExFreePool(pcm);
}

static VOID PlayerThread(PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
    ShFpuEnable();
    PVOID data;
    ULONG size;
    if (NT_SUCCESS(IoReadWholeFile(Pl.Path, &data, &size))) {
        APX_AVI *avi = Pl.Video ? AviOpen(data, size) : NULL;
        if (avi) { PlayAvi(avi); AviClose(avi); }
        else if (Pl.Video) PlayVideo(data, size); else PlayAudio(data, size);
        ExFreePool(data);
    } else DbgPrint("MediaCenter: can't read %S\n", Pl.Path);
    if (Pl.Stream >= 0) AudStreamClose(Pl.Stream);
    Pl.Stream = -1;
    Pl.Ended = !Pl.Stop;
    Pl.Running = FALSE;
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID StopPlayer(VOID)
{
    if (Pl.Running) {
        Pl.Stop = TRUE;
        Pl.Paused = FALSE;
        for (int i = 0; i < 400 && Pl.Running; i++) KeSleepMs(5);
    }
    for (int i = 0; i < 2; i++) if (Pl.Frame[i]) { ExFreePool(Pl.Frame[i]); Pl.Frame[i] = NULL; }
    Pl.Stop = FALSE;
    Pl.Ended = FALSE;
    PlayingIndex = -1;
}

static VOID StartPlayer(const MCFILE *f, BOOLEAN Video, int Index);
static struct { const MCFILE *F; int Index; } FamilyWait;
static VOID FamilyAllowedFilm(PVOID Ctx) { UNREFERENCED_PARAMETER(Ctx); StartPlayer(FamilyWait.F, TRUE, -1000 - FamilyWait.Index); }

static VOID StartPlayer(const MCFILE *f, BOOLEAN Video, int Index)
{
    /* Family Controls: the film's rating (a parent's password can allow it; Index < -999 means allowed) */
    if (Index <= -1000) Index = -1000 - Index;
    else if (Video) {
        FamilyWait.F = f;
        FamilyWait.Index = Index;
        if (!FamilyMayWatch(f->Path, FamilyAllowedFilm, NULL)) return;
    }
    StopPlayer();
    wcscpy(Pl.Path, f->Path);
    strcpy(Pl.Title, f->Name);
    Pl.Video = Video;
    Pl.PosMs = Pl.LenMs = 0;
    Pl.Shown = 0;
    Pl.FrameGen = 0;
    Pl.VW = Pl.VH = 0;
    Pl.Stream = -1;
    Pl.Running = TRUE;
    SeenGen = 0;
    PlayingIndex = Index;
    if (!NT_SUCCESS(PsCreateSystemThread(NULL, PlayerThread, NULL, 10, "MediaCenter"))) Pl.Running = FALSE;
}

/* ------------------------------------------------------------ the lists */
static BOOLEAN WantFile(PCWSTR Name, int Kind)
{
    PCWSTR dot = wcsrchr(Name, L'.');
    if (!dot) return FALSE;
    if (Kind == SC_PICTURES) return ShIsPictureFileName(Name);
    if (Kind == SC_MUSIC) return !_wcsicmp(dot, L".mp3") || !_wcsicmp(dot, L".wav");
    return !_wcsicmp(dot, L".mpg") || !_wcsicmp(dot, L".mpeg") || !_wcsicmp(dot, L".avi");
}

static VOID AddFolder(PCWSTR Dir, int Kind)
{
    HANDLE h;
    if (!NT_SUCCESS(ZwOpenFile(&h, Dir, FILE_DIRECTORY_FILE))) return;
    PUCHAR buf = ExAllocatePoolWithTag(NonPagedPool, 4096, 'lcMA');
    ULONG got;
    BOOLEAN restart = TRUE;
    while (buf && FileCount < MAX_FILES && NT_SUCCESS(ZwQueryDirectoryFile(h, buf, 4096, FALSE, restart, &got))) {
        restart = FALSE;
        for (PFILE_DIRECTORY_INFORMATION d = (PVOID)buf;; d = (PVOID)((PUCHAR)d + d->NextEntryOffset)) {
            WCHAR name[128];
            ULONG n = MIN(d->FileNameLength / 2, 127u);
            memcpy(name, d->FileName, n * 2);
            name[n] = 0;
            if (!(d->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) && WantFile(name, Kind) && FileCount < MAX_FILES) {
                MCFILE *f = &Files[FileCount++];
                memset(f, 0, sizeof(*f));
                ShJoinPath(f->Path, ARRAYSIZE(f->Path), Dir, name);
                PWCHAR dot = wcsrchr(name, L'.');
                if (dot) *dot = 0;
                ShUtf16ToUtf8(f->Name, sizeof(f->Name), name, (ULONG)wcslen(name));
                for (PCHAR p = f->Name; *p; p++) if (*p == '_') *p = ' ';
            }
            if (!d->NextEntryOffset) break;
        }
    }
    if (buf) ExFreePool(buf);
    ZwClose(h);
}

static VOID FreeList(VOID)
{
    for (ULONG i = 0; i < FileCount; i++) if (Files[i].Thumb) GdiFreeSurface(Files[i].Thumb);
    FileCount = 0;
    ListKind = -1;
}

static VOID LoadList(int Kind)
{
    if (ListKind == Kind) return;
    if (PlayingIndex >= 0 && Kind != ListKind) PlayingIndex = -1;
    FreeList();
    if (!Files) Files = ExAllocatePoolZero(NonPagedPool, sizeof(MCFILE) * MAX_FILES, 'lcMA');
    if (!Files) return;
    static const PCWSTR sample[] = { L"\\SystemRoot\\MEDIA\\PICTURES", L"\\SystemRoot\\MEDIA\\MUSIC", L"\\SystemRoot\\MEDIA\\VIDEOS" };
    static const PCWSTR mine[] = { L"Pictures", L"Music", L"Videos" };
    int k = Kind == SC_PICTURES ? 0 : Kind == SC_MUSIC ? 1 : 2;
    WCHAR user[260];
    if (ShGetUserFolder(mine[k], user, ARRAYSIZE(user), FALSE)) AddFolder(user, Kind);
    AddFolder(sample[k], Kind);
    ListKind = Kind;
}

/* a picture scaled to fit W x H, letterboxed on black */
static PSURFACE Fit(const ULONG *Src, LONG SW, LONG SH, LONG W, LONG H, BOOLEAN Fill)
{
    PSURFACE d = GdiCreateSurface(MAX(W, 1), MAX(H, 1));
    if (!d) return NULL;
    GdiFillRect(d, MakeRect(0, 0, W, H), RGB(0, 0, 0));
    LONG dw = W, dh = SH * W / MAX(SW, 1);
    if ((dh > H) != Fill) { dh = H; dw = SW * H / MAX(SH, 1); }
    LONG ox = (W - dw) / 2, oy = (H - dh) / 2;
    for (LONG y = 0; y < dh; y++) {
        LONG ty = oy + y;
        if (ty < 0 || ty >= H) continue;
        const ULONG *row = Src + (SIZE_T)(y * SH / dh) * SW;
        PULONG o = d->Bits + ty * d->Stride;
        for (LONG x = 0; x < dw; x++) {
            LONG tx = ox + x;
            if (tx >= 0 && tx < W) o[tx] = row[x * SW / dw] | 0xFF000000u;
        }
    }
    return d;
}

static PSURFACE DecodeFit(PCWSTR Path, LONG W, LONG H, BOOLEAN Fill)
{
    ApxImageInfo im;
    if (!ShDecodePictureFile(Path, &im)) return NULL;
    PSURFACE s = Fit((const ULONG *)im.Pixels, im.Width, im.Height, W, H, Fill);
    ShFreePicture(&im);
    return s;
}

/* ------------------------------------------------------------ painting */
static const ULONG Ink = RGB(255, 255, 255), Dim = RGB(170, 195, 230), Green = RGB(110, 200, 80);

static VOID Backdrop(PSURFACE s, RECT c)
{
    GdiGradientRect(s, c, RGB(14, 46, 120), RGB(4, 16, 52));
    /* the soft light and the swoosh behind everything, like Media Center's */
    GdiSoftGlow(s, c.left + (c.right - c.left) * 3 / 4, c.top + 80, 420, ARGB(70, 90, 160, 255));
    LONG w = c.right - c.left, hgt = c.bottom - c.top;
    for (int k = 0; k < 3; k++) {
        LONG px = c.left, py = c.top + hgt * (6 + k) / 10;
        for (LONG x = 0; x <= w; x += 8) {
            LONG y = c.top + hgt * (6 + k) / 10 - (LONG)(GdiSin((x * 512 / MAX(w, 1)) + k * 60) * (hgt / 9)) / 4096;
            if (x) GdiLine(s, px, py, c.left + x, y, ARGB(40 - k * 10, 150, 200, 255));
            px = c.left + x; py = y;
        }
    }
}

static VOID Header(PSURFACE s, RECT c, PCSTR Title, int Hot)
{
    PAPXFONT f = WebFont(0, FALSE, FALSE, 32);
    if (Depth > 0) {
        RECT b = MakeRect(c.left + 24, c.top + 22, 44, 44);
        GdiRoundRect(s, b, 22, Hot == EL_BACK ? ARGB(200, 120, 190, 255) : ARGB(90, 255, 255, 255), Hot == EL_BACK ? ARGB(200, 60, 120, 220) : ARGB(40, 255, 255, 255));
        GdiRoundFrame(s, b, 22, ARGB(160, 255, 255, 255));
        for (LONG i = 0; i < 9; i++) {
            GdiFillRect(s, MakeRect(b.left + 14 + i, b.top + 21 - i, 3, 2), Ink);
            GdiFillRect(s, MakeRect(b.left + 14 + i, b.top + 21 + i, 3, 2), Ink);
        }
    }
    if (ShIcons.MediaCenter) GdiDrawImageScaled(s, ShIcons.MediaCenter, MakeRect(c.right - 84, c.top + 18, 52, 52), 255);
    FontDraw(s, f, c.left + (Depth > 0 ? 86 : 32), c.top + 58, Title, Ink);
}

static RECT MenuRect(RECT c, int i) { return MakeRect(c.left + (c.right - c.left) / 2 - 260, c.top + 170 + i * 74, 520, 62); }
static const PCSTR HomeItems[] = { "My Pictures", "My Music", "My Videos", "Play Slide Show", "Close Media Center" };
#define HOME_COUNT 5

static int GridCols(RECT c) { return MAX(1, (c.right - c.left - 80) / (THUMB_W + 24)); }
static int GridRows(RECT c) { return MAX(1, (c.bottom - c.top - 130) / (THUMB_H + 50)); }
static RECT GridRect(RECT c, int i)
{
    int cols = GridCols(c), col = i % cols, row = i / cols - Scroll;
    LONG gw = cols * (THUMB_W + 24) - 24, x0 = c.left + (c.right - c.left - gw) / 2;
    return MakeRect(x0 + col * (THUMB_W + 24), c.top + 110 + row * (THUMB_H + 50), THUMB_W, THUMB_H);
}
static int ListRows(RECT c) { return MAX(1, (c.bottom - c.top - 150) / 56); }
static RECT ListRect(RECT c, int i) { return MakeRect(c.left + 90, c.top + 110 + (i - Scroll) * 56, MIN(760, c.right - c.left - 180), 48); }

static VOID Choice(PSURFACE s, RECT r, PCSTR Text, BOOLEAN On, PAPXFONT f)
{
    if (On) {
        GdiRoundRect(s, r, 8, RGB(120, 210, 90), RGB(40, 140, 50));
        GdiRoundFrame(s, r, 8, RGB(190, 255, 170));
    }
    FontDrawFit(s, f, r.left + 24, r.top + (r.bottom - r.top) / 2 + f->Ascent / 2 - 2, Text, On ? RGB(255, 255, 255) : Ink, r.right - r.left - 40);
}

static VOID TimeText(PCHAR b, ULONG n, ULONG Ms)
{
    ULONG s = Ms / 1000;
    _snprintf(b, n, "%u:%02u", s / 60, s % 60);
}

static VOID PaintProgress(PSURFACE s, RECT r)
{
    GdiRoundRect(s, r, 4, ARGB(70, 255, 255, 255), ARGB(50, 255, 255, 255));
    if (Pl.LenMs) {
        LONG w = (LONG)((r.right - r.left) * (ULONGLONG)MIN(Pl.PosMs, Pl.LenMs) / Pl.LenMs);
        if (w > 4) GdiRoundRect(s, MakeRect(r.left, r.top, w, r.bottom - r.top), 4, RGB(140, 230, 110), Green);
    }
    CHAR a[16], b[16], t[40];
    TimeText(a, sizeof(a), Pl.PosMs);
    TimeText(b, sizeof(b), Pl.LenMs);
    _snprintf(t, sizeof(t), "%s / %s", a, b);
    FontDraw(s, Apxw.FontUi, r.left, r.bottom + 22, t, Dim);
}

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    LastPaint = ShTicks();
    if (Screen == SC_VIDEO || Screen == SC_PICTURE) {
        GdiFillRect(s, c, RGB(0, 0, 0));
        LONG W = c.right - c.left, H = c.bottom - c.top;
        if (Screen == SC_PICTURE) {
            if (BigFor != Viewing || !Big || Big->Width != W || Big->Height != H) {
                if (Big) GdiFreeSurface(Big);
                Big = Viewing < (int)FileCount ? DecodeFit(Files[Viewing].Path, W, H, FALSE) : NULL;
                BigFor = Viewing;
            }
            if (Big) GdiBlit(s, c.left, c.top, Big);
            if (ShTicks() - SlideAt < 2500 || !SlideShow) {
                CHAR b[140];
                _snprintf(b, sizeof(b), "%s   (%d of %u)%s", Viewing < (int)FileCount ? Files[Viewing].Name : "", Viewing + 1, FileCount,
                          SlideShow ? "   Slide show" : "");
                FontDrawGlow(s, Apxw.FontUiBold, c.left + 24, c.bottom - 24, b, Ink, ARGB(160, 0, 0, 0));
            }
            return;
        }
        PULONG fr = Pl.Frame[Pl.Shown];
        if (fr && Pl.VW > 0 && Pl.FrameGen) {
            LONG dw = W, dh = Pl.VH * W / Pl.VW;
            if (dh > H) { dh = H; dw = Pl.VW * H / Pl.VH; }
            LONG ox = c.left + (W - dw) / 2, oy = c.top + (H - dh) / 2;
            static LONG xmap[4096];
            for (LONG x = 0; x < dw && x < 4096; x++) xmap[x] = x * Pl.VW / dw;
            RECT clip = s->Clip;
            for (LONG y = 0; y < dh; y++) {
                LONG ty = oy + y;
                if (ty < clip.top || ty >= clip.bottom) continue;
                const ULONG *src = fr + (SIZE_T)(y * Pl.VH / dh) * Pl.VW;
                PULONG o = s->Bits + ty * s->Stride;
                for (LONG x = 0; x < dw && x < 4096; x++) { LONG tx = ox + x; if (tx >= clip.left && tx < clip.right) o[tx] = src[xmap[x]]; }
            }
        } else if (!Pl.Running) FontDraw(s, Apxw.FontUi, c.left + 30, c.top + 40, "This video couldn't be played (Apex Media Center plays MPEG-1 .mpg and Motion JPEG .avi films).", Ink);
        if (Pl.Paused) FontDrawGlow(s, WebFont(0, TRUE, FALSE, 32), c.left + 30, c.top + 60, "Paused", Ink, ARGB(160, 0, 0, 0));
        return;
    }
    Backdrop(s, c);
    int hot = w->Hot;
    PAPXFONT big = WebFont(0, FALSE, FALSE, 24);
    switch (Screen) {
    case SC_HOME:
        Header(s, c, "Start", hot);
        for (int i = 0; i < HOME_COUNT; i++) Choice(s, MenuRect(c, i), HomeItems[i], Sel == i || hot == EL_ITEM + i, big);
        if (Pl.Running && !Pl.Video) {
            CHAR b[140];
            _snprintf(b, sizeof(b), "Now playing: %s", Pl.Title);
            FontDrawFit(s, Apxw.FontUiBold, c.left + 32, c.bottom - 30, b, Green, c.right - c.left - 64);
        }
        break;
    case SC_PICTURES: {
        Header(s, c, "My Pictures", hot);
        if (!FileCount) { FontDraw(s, big, c.left + 90, c.top + 150, "There are no pictures in your Pictures folder.", Dim); break; }
        int cols = GridCols(c), rows = GridRows(c);
        for (int i = Scroll * cols; i < (int)FileCount && i < (Scroll + rows) * cols; i++) {
            RECT r = GridRect(c, i);
            BOOLEAN on = Sel == i || hot == EL_ITEM + i;
            MCFILE *f = &Files[i];
            if (on) GdiRoundRect(s, InflateRectR(r, 6), 8, RGB(120, 210, 90), RGB(40, 140, 50));
            if (f->Thumb) GdiBlit(s, r.left, r.top, f->Thumb);
            else GdiFillRect(s, r, ARGB(60, 255, 255, 255));
            FontDrawFit(s, Apxw.FontUi, r.left, r.bottom + 22, f->Name, on ? Ink : Dim, THUMB_W);
        }
        break;
    }
    case SC_MUSIC: case SC_VIDEOS: {
        Header(s, c, Screen == SC_MUSIC ? "My Music" : "My Videos", hot);
        if (!FileCount) {
            FontDraw(s, big, c.left + 90, c.top + 150, Screen == SC_MUSIC ? "There's no music in your Music folder." : "There are no videos in your Videos folder.", Dim);
            break;
        }
        int rows = ListRows(c);
        for (int i = Scroll; i < (int)FileCount && i < Scroll + rows; i++) {
            RECT r = ListRect(c, i);
            CHAR b[120];
            _snprintf(b, sizeof(b), "%s%s", Files[i].Name, PlayingIndex == i && Pl.Running ? "   (playing)" : "");
            Choice(s, r, b, Sel == i || hot == EL_ITEM + i, big);
        }
        if (Screen == SC_VIDEOS)
            FontDraw(s, Apxw.FontSmall, c.left + 90, c.bottom - 20, "Videos play full screen. Space pauses; Backspace or Esc comes back here.", Dim);
        break;
    }
    case SC_NOWPLAYING: {
        Header(s, c, "Now Playing", hot);
        RECT art = MakeRect(c.left + 90, c.top + 130, 240, 240);
        GdiRoundRect(s, art, 10, RGB(40, 120, 200), RGB(10, 40, 110));
        if (ShIcons.Media) GdiDrawImageScaled(s, ShIcons.Media, InflateRectR(art, -60), 255);
        /* bars that move with the time, a simple visualization */
        for (int k = 0; k < 16; k++) {
            LONG v = Pl.Running && !Pl.Paused ? (LONG)((GdiSin((LONG)(Pl.PosMs / 6) + k * 97) + 4096) * 60 / 8192) + 10 : 6;
            GdiFillRect(s, MakeRect(art.right + 40 + k * 22, art.bottom - v, 16, v), ARGB(200, 120, 220, 100));
        }
        FontDrawFit(s, WebFont(0, TRUE, FALSE, 32), art.right + 40, art.top + 40, Pl.Title, Ink, c.right - art.right - 80);
        FontDraw(s, big, art.right + 40, art.top + 84, Pl.Running ? (Pl.Paused ? "Paused" : "Playing") : "Finished", Dim);
        PaintProgress(s, MakeRect(art.left, art.bottom + 40, MIN(700, c.right - c.left - 180), 10));
        FontDraw(s, Apxw.FontSmall, c.left + 90, c.bottom - 20, "Space: pause or play.  Left/Right: the previous or next song.  Backspace: back.", Dim);
        break;
    }
    }
}

/* ------------------------------------------------------------ hit testing and actions */
static int Count(VOID) { return Screen == SC_HOME ? HOME_COUNT : (int)FileCount; }

static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    if (Screen == SC_VIDEO || Screen == SC_PICTURE) return EL_ITEM;     /* anywhere: next / pause */
    RECT b = MakeRect(c.left + 24, c.top + 22, 44, 44);
    if (Depth > 0 && PtInRect(&b, x, y)) return EL_BACK;
    if (Screen == SC_HOME) { for (int i = 0; i < HOME_COUNT; i++) { RECT r = MenuRect(c, i); if (PtInRect(&r, x, y)) return EL_ITEM + i; } return 0; }
    if (Screen == SC_PICTURES) {
        int cols = GridCols(c), rows = GridRows(c);
        for (int i = Scroll * cols; i < (int)FileCount && i < (Scroll + rows) * cols; i++) { RECT r = GridRect(c, i); if (PtInRect(&r, x, y)) return EL_ITEM + i; }
        return 0;
    }
    if (Screen == SC_MUSIC || Screen == SC_VIDEOS) {
        int rows = ListRows(c);
        for (int i = Scroll; i < (int)FileCount && i < Scroll + rows; i++) { RECT r = ListRect(c, i); if (PtInRect(&r, x, y)) return EL_ITEM + i; }
    }
    return 0;
}

static VOID Go(int To)
{
    if (Depth < (int)ARRAYSIZE(BackTo)) BackTo[Depth++] = Screen | (Sel << 8);
    Screen = To;
    Sel = 0;
    Scroll = 0;
    if (To == SC_PICTURES || To == SC_MUSIC || To == SC_VIDEOS) LoadList(To);
    ShInvalidateWindow(&MediaCenterWindow);
}

static VOID Back(VOID)
{
    if (Screen == SC_VIDEO) StopPlayer();
    if (Screen == SC_PICTURE) { SlideShow = FALSE; if (Big) { GdiFreeSurface(Big); Big = NULL; BigFor = -1; } }
    if (!Depth) { ShRequestClose(&MediaCenterWindow); return; }
    int b = BackTo[--Depth];
    Screen = b & 255;
    Sel = b >> 8;
    if (Screen == SC_PICTURES || Screen == SC_MUSIC || Screen == SC_VIDEOS) LoadList(Screen);
    ShInvalidateWindow(&MediaCenterWindow);
}

static VOID Activate(int i)
{
    switch (Screen) {
    case SC_HOME:
        if (i == 0) Go(SC_PICTURES);
        else if (i == 1) Go(SC_MUSIC);
        else if (i == 2) Go(SC_VIDEOS);
        else if (i == 3) { Go(SC_PICTURES); if (FileCount) { Viewing = 0; SlideShow = TRUE; SlideAt = ShTicks(); Go(SC_PICTURE); } }
        else ShRequestClose(&MediaCenterWindow);
        break;
    case SC_PICTURES:
        if (i < (int)FileCount) { Viewing = i; SlideShow = FALSE; SlideAt = ShTicks(); Go(SC_PICTURE); }
        break;
    case SC_PICTURE:
        if (FileCount) { Viewing = (Viewing + 1) % (int)FileCount; SlideAt = ShTicks(); ShInvalidateWindow(&MediaCenterWindow); }
        break;
    case SC_MUSIC:
        if (i < (int)FileCount) { StartPlayer(&Files[i], FALSE, i); Go(SC_NOWPLAYING); }
        break;
    case SC_VIDEOS:
        if (i < (int)FileCount) { StartPlayer(&Files[i], TRUE, i); Go(SC_VIDEO); }
        break;
    case SC_VIDEO: case SC_NOWPLAYING:
        Pl.Paused = !Pl.Paused;
        ShInvalidateWindow(&MediaCenterWindow);
        break;
    }
}

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(w); UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl);
    if (id == EL_BACK) { Back(); return; }
    if (id >= EL_ITEM) { Sel = id - EL_ITEM; Activate(id - EL_ITEM); }
}

static VOID KeepVisible(RECT c)
{
    if (Screen == SC_PICTURES) {
        int cols = GridCols(c), rows = GridRows(c), row = Sel / cols;
        if (row < Scroll) Scroll = row;
        if (row >= Scroll + rows) Scroll = row - rows + 1;
    } else if (Screen == SC_MUSIC || Screen == SC_VIDEOS) {
        int rows = ListRows(c);
        if (Sel < Scroll) Scroll = Sel;
        if (Sel >= Scroll + rows) Scroll = Sel - rows + 1;
    }
}

static VOID NextSong(int Dir)
{
    if (ListKind != SC_MUSIC || !FileCount || PlayingIndex < 0) return;
    int i = (PlayingIndex + Dir + (int)FileCount) % (int)FileCount;
    StartPlayer(&Files[i], FALSE, i);
    ShInvalidateWindow(&MediaCenterWindow);
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    RECT c = ShClientRect(w);
    int n = Count();
    if ((k->Code == 0x01 && !k->E0) || k->Code == 0x0E) { Back(); return; }          /* Esc, Backspace */
    if (k->Code == 0x1C) { if (Screen == SC_PICTURE || Screen == SC_VIDEO || Screen == SC_NOWPLAYING) Activate(0); else if (Sel < n) Activate(Sel); return; }
    if (k->Ch == ' ' && (Screen == SC_VIDEO || Screen == SC_NOWPLAYING)) { Activate(0); return; }
    if (k->Ch == ' ' && Screen == SC_PICTURE) { SlideShow = !SlideShow; SlideAt = ShTicks(); ShInvalidateWindow(w); return; }
    if (!k->E0) return;
    int cols = Screen == SC_PICTURES ? GridCols(c) : 1;
    switch (k->Code) {
    case 0x48: if (Screen != SC_PICTURE && Sel - cols >= 0) Sel -= cols; break;                          /* Up */
    case 0x50: if (Screen != SC_PICTURE && Sel + cols < n) Sel += cols; break;                           /* Down */
    case 0x4B:                                                                                           /* Left */
        if (Screen == SC_PICTURE && FileCount) { Viewing = (Viewing + (int)FileCount - 1) % (int)FileCount; SlideAt = ShTicks(); }
        else if (Screen == SC_NOWPLAYING) NextSong(-1);
        else if (Screen == SC_PICTURES && Sel > 0) Sel--;
        break;
    case 0x4D:                                                                                           /* Right */
        if (Screen == SC_PICTURE && FileCount) { Viewing = (Viewing + 1) % (int)FileCount; SlideAt = ShTicks(); }
        else if (Screen == SC_NOWPLAYING) NextSong(1);
        else if (Screen == SC_PICTURES && Sel + 1 < n) Sel++;
        break;
    default: return;
    }
    KeepVisible(c);
    ShInvalidateWindow(w);
}

static VOID Wheel(PSHWINDOW w, LONG Delta)
{
    int n = Count(), step = Screen == SC_PICTURES ? GridCols(ShClientRect(w)) : 1;
    Sel = CLAMP(Sel + (Delta > 0 ? -step : step), 0, MAX(n - 1, 0));
    KeepVisible(ShClientRect(w));
    ShInvalidateWindow(w);
}

static VOID Tick(PSHWINDOW w)
{
    if (Screen == SC_VIDEO) {
        if (Pl.FrameGen != SeenGen) { SeenGen = Pl.FrameGen; ShInvalidateWindow(w); ShWantFrames(); }
        if (!Pl.Running && Pl.Ended) Back();                               /* the video finished */
        return;
    }
    if (Screen == SC_PICTURE && SlideShow && ShTicks() - SlideAt > 5000 && FileCount) {
        Viewing = (Viewing + 1) % (int)FileCount;
        SlideAt = ShTicks();
        ShInvalidateWindow(w);
        return;
    }
    if (Screen == SC_NOWPLAYING || (Screen == SC_HOME && Pl.Running)) {
        if (ShTicks() - LastPaint > 250) ShInvalidateWindow(w);
        if (!Pl.Running && Pl.Ended && Screen == SC_NOWPLAYING) { Pl.Ended = FALSE; NextSong(1); }
        return;
    }
    if (Screen == SC_PICTURES) {                               /* one thumbnail per pass, so it stays quick */
        RECT c = ShClientRect(w);
        int cols = GridCols(c), rows = GridRows(c);
        for (int i = Scroll * cols; i < (int)FileCount && i < (Scroll + rows) * cols; i++) {
            if (Files[i].ThumbTried) continue;
            Files[i].ThumbTried = TRUE;
            Files[i].Thumb = DecodeFit(Files[i].Path, THUMB_W, THUMB_H, TRUE);
            ShInvalidate(InflateRectR(GridRect(c, i), 8));
            break;
        }
    }
}

static VOID Opened(PSHWINDOW w)
{
    Screen = SC_HOME;
    Sel = Scroll = Depth = 0;
    if (!w->Maximized) ShToggleMaximize(w);
}

/* a film opened from a folder (or Apex Film Editor's Play): straight to playing it, full screen */
static MCFILE Opened_;
VOID MediaCenterOpenFile(PCWSTR Path)
{
    memset(&Opened_, 0, sizeof(Opened_));
    wcsncpy(Opened_.Path, Path, ARRAYSIZE(Opened_.Path) - 1);
    PCWSTR leaf = wcsrchr(Path, L'\\');
    ShUtf16ToUtf8(Opened_.Name, sizeof(Opened_.Name), leaf ? leaf + 1 : Path, (ULONG)wcslen(leaf ? leaf + 1 : Path));
    if (!MediaCenterWindow.Open) ShOpenWindow(&MediaCenterWindow);
    ShBringToFront(&MediaCenterWindow);
    StartPlayer(&Opened_, TRUE, -1);
    Go(SC_VIDEO);
}

static BOOLEAN QueryClose(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    StopPlayer();
    FreeList();
    if (Big) { GdiFreeSurface(Big); Big = NULL; BigFor = -1; }
    return TRUE;
}

VOID MediaCenterInitialize(VOID)
{
    SHWINDOW *w = &MediaCenterWindow;
    w->Title = "Apex Media Center";
    w->Icon = ShIcons.MediaCenter16;
    w->Rect = MakeRect(60, 40, 900, 640);
    w->MinW = 800;
    w->MinH = 560;
    w->Paint = Paint;
    w->NoDarkFilter = TRUE;              /* draws its own colours (dark mode leaves it, Milestone 27) */
    w->HitTest = HitTest;
    w->Click = Click;
    w->Key = Key;
    w->Wheel = Wheel;
    w->Tick = Tick;
    w->Opened = Opened;
    w->QueryClose = QueryClose;
    Pl.Stream = -1;
}
