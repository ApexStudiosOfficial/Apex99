/*
 * fp_mpeg.c - MPEG-1 video with MPEG-1 Layer II sound (.mpg), for Apex Media Center,
 * over the bundled pl_mpeg (MIT licence). Built like the other codecs: plain C with the
 * small libc shims, the x87/SSE maths on the calling thread (ShFpuEnable first).
 */
#include <stddef.h>
#include <string.h>
#include "fp_codec.h"

/* pl_mpeg's allocations carry their size, so a reallocation can copy the old block */
static void *MpgAlloc(size_t n)
{
    size_t *p = ShCodecAlloc(n + 16);
    if (!p) return 0;
    p[0] = n;
    return (char *)p + 16;
}
static void MpgFree(void *q) { if (q) ShCodecFree((char *)q - 16); }
static void *MpgRealloc(void *q, size_t n)
{
    if (!q) return MpgAlloc(n);
    size_t old = *(size_t *)((char *)q - 16);
    void *r = MpgAlloc(n);
    if (!r) return 0;
    memcpy(r, q, old < n ? old : n);
    MpgFree(q);
    return r;
}

#define PLM_NO_STDIO
#define PLM_MALLOC(sz) MpgAlloc(sz)
#define PLM_FREE(p) MpgFree(p)
#define PLM_REALLOC(p, sz) MpgRealloc(p, sz)
#define PL_MPEG_IMPLEMENTATION
#include "ext/pl_mpeg.h"

struct ApxMpeg { plm_t *Plm; int W, H; };

ApxMpeg *ApxMpegOpen(const unsigned char *Data, int Size, int *W, int *H, int *FrameMs, int *Rate, int *HasAudio, int *DurationMs)
{
    ShFpuEnable();
    plm_t *p = plm_create_with_memory((uint8_t *)Data, (size_t)Size, 0);
    if (!p) return 0;
    if (!plm_probe(p, 5000 * 1024) || !plm_get_num_video_streams(p)) { plm_destroy(p); return 0; }
    ApxMpeg *m = MpgAlloc(sizeof(ApxMpeg));
    if (!m) { plm_destroy(p); return 0; }
    m->Plm = p;
    m->W = plm_get_width(p);
    m->H = plm_get_height(p);
    plm_set_loop(p, 0);
    int audio = plm_get_num_audio_streams(p) > 0;
    plm_set_audio_enabled(p, audio);
    if (W) *W = m->W;
    if (H) *H = m->H;
    double fps = plm_get_framerate(p);
    if (FrameMs) *FrameMs = fps > 1 ? (int)(1000.0 / fps) : 40;
    if (Rate) *Rate = audio ? plm_get_samplerate(p) : 0;
    if (HasAudio) *HasAudio = audio;
    if (DurationMs) *DurationMs = (int)(plm_get_duration(p) * 1000.0);
    return m;
}

/* the next picture, as 0xAARRGGBB (W x H); 0 at the end */
int ApxMpegNextVideo(ApxMpeg *M, unsigned int *Argb, int *TimeMs)
{
    plm_frame_t *f = plm_decode_video(M->Plm);
    if (!f) return 0;
    plm_frame_to_bgra(f, (uint8_t *)Argb, M->W * 4);
    for (int i = 0, n = M->W * M->H; i < n; i++) Argb[i] |= 0xFF000000u;
    if (TimeMs) *TimeMs = (int)(f->time * 1000.0);
    return 1;
}

/* the next block of sound (1152 stereo frames), 16-bit; the number of frames, 0 at the end */
int ApxMpegNextAudio(ApxMpeg *M, short *Out)
{
    plm_samples_t *s = plm_decode_audio(M->Plm);
    if (!s) return 0;
    for (unsigned i = 0; i < s->count * 2; i++) {
        float v = s->interleaved[i] * 32767.f;
        Out[i] = (short)(v > 32767.f ? 32767 : v < -32768.f ? -32768 : (int)v);
    }
    return (int)s->count;
}

/* the picture at Ms (decoded from the key picture before it), 1 if there is one */
int ApxMpegSeek(ApxMpeg *M, int Ms, unsigned int *Argb, int *TimeMs)
{
    plm_frame_t *f = plm_seek_frame(M->Plm, Ms / 1000.0, 1);
    if (!f) return 0;
    plm_frame_to_bgra(f, (uint8_t *)Argb, M->W * 4);
    for (int i = 0, n = M->W * M->H; i < n; i++) Argb[i] |= 0xFF000000u;
    if (TimeMs) *TimeMs = (int)(f->time * 1000.0);
    return 1;
}

void ApxMpegClose(ApxMpeg *M)
{
    if (!M) return;
    plm_destroy(M->Plm);
    MpgFree(M);
}
