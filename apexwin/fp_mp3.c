/*
 * fp_mp3.c - MP3 decoding with lieff's minimp3 (CC0, apexwin/ext/minimp3.h).
 * Built with the x87 FPU; only the Desktop thread calls it.
 */
#define MINIMP3_NO_SIMD
#define MINIMP3_IMPLEMENTATION
#include "ext/minimp3.h"
#include "fp_codec.h"

struct ApxMp3 {
    mp3dec_t Dec;
    const unsigned char *Data;
    int Size, Pos, Channels;
    short Left[MINIMP3_MAX_SAMPLES_PER_FRAME];   /* decoded but not yet handed out */
    int LeftCount, LeftPos;                      /* in frames */
};

ApxMp3 *ApxMp3Open(const unsigned char *Data, int Size, int *Rate, int *Channels, int *TotalFrames)
{
    ApxMp3 *m = ShCodecAlloc(sizeof(ApxMp3));
    if (!m) return 0;
    memset(m, 0, sizeof(*m));
    mp3dec_init(&m->Dec);
    m->Data = Data;
    m->Size = Size;
    /* walk the frame headers (no decoding) for the format and the length */
    mp3dec_t scan;
    mp3dec_init(&scan);
    mp3dec_frame_info_t info;
    int pos = 0, total = 0, rate = 0, ch = 0, guard = 0;
    while (pos < Size && guard++ < 2000000) {
        int n = mp3dec_decode_frame(&scan, Data + pos, Size - pos, 0, &info);
        if (!info.frame_bytes) break;
        pos += info.frame_bytes;
        if (n) { total += n; if (!rate) { rate = info.hz; ch = info.channels; } }
    }
    if (!rate || !total) { ShCodecFree(m); return 0; }
    m->Channels = ch;
    *Rate = rate;
    *Channels = ch;
    *TotalFrames = total;
    return m;
}

/* Out gets interleaved 16-bit PCM in the file's channel count */
int ApxMp3Decode(ApxMp3 *m, short *Out, int MaxFrames)
{
    int done = 0;
    while (done < MaxFrames) {
        if (m->LeftPos < m->LeftCount) {
            int n = m->LeftCount - m->LeftPos;
            if (n > MaxFrames - done) n = MaxFrames - done;
            memcpy(Out + done * m->Channels, m->Left + m->LeftPos * m->Channels, (size_t)n * m->Channels * 2);
            m->LeftPos += n;
            done += n;
            continue;
        }
        if (m->Pos >= m->Size) break;
        mp3dec_frame_info_t info;
        int n = mp3dec_decode_frame(&m->Dec, m->Data + m->Pos, m->Size - m->Pos, m->Left, &info);
        if (!info.frame_bytes) { m->Pos = m->Size; break; }
        m->Pos += info.frame_bytes;
        if (info.channels != m->Channels && n) {                  /* a stray mono frame in a stereo file */
            if (info.channels == 1 && m->Channels == 2) for (int i = n - 1; i >= 0; i--) m->Left[i * 2] = m->Left[i * 2 + 1] = m->Left[i];
            else for (int i = 0; i < n; i++) m->Left[i] = m->Left[i * 2];
        }
        m->LeftCount = n;
        m->LeftPos = 0;
    }
    return done;
}

void ApxMp3Close(ApxMp3 *m) { if (m) ShCodecFree(m); }
