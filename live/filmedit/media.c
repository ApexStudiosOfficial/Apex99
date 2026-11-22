/*
 * media.c - Apex Film Editor's media: what's been added to the project, its thumbnails, its
 * pictures (a decoder per video being read) and its sound (decoded once, as 44.1 kHz stereo).
 */
#include "fe.h"

MEDIA Media[MAX_MEDIA];
ULONG MediaCount;

static BOOLEAN Ext(PCWSTR p, PCWSTR const *List, ULONG n) { for (ULONG i = 0; i < n; i++) if (OfcHasExt(p, List[i])) return TRUE; return FALSE; }
static const PCWSTR VideoExt[] = { L".mpg", L".mpeg", L".avi" };
static const PCWSTR PhotoExt[] = { L".jpg", L".jpeg", L".png", L".gif", L".bmp", L".webp" };
static const PCWSTR AudioExt[] = { L".mp3", L".wav" };

PCWSTR MediaKindName(int Kind) { return Kind == MK_VIDEO ? L"Video" : Kind == MK_PHOTO ? L"Photo" : L"Music"; }

/* a picture into a 160 x 90 thumbnail, letterboxed on black */
static PSURFACE Thumb(const ULONG *Px, LONG W, LONG H)
{
    PSURFACE t = GdiCreateSurface(160, 90);
    if (!t) return NULL;
    GdiSetClip(t, NULL);
    GdiFillRect(t, MakeRect(0, 0, 160, 90), RGB(0, 0, 0));
    if (!Px || W <= 0 || H <= 0) return t;
    LONG w = 160, h = (LONG)((LONGLONG)H * 160 / W);
    if (h > 90) { h = 90; w = (LONG)((LONGLONG)W * 90 / H); }
    LONG ox = (160 - w) / 2, oy = (90 - h) / 2;
    for (LONG y = 0; y < h; y++)
        for (LONG x = 0; x < w; x++) {
            LONG x0 = x * W / w, x1 = MAX(x0 + 1, (x + 1) * W / w), y0 = y * H / h, y1 = MAX(y0 + 1, (y + 1) * H / h);
            ULONG r = 0, g = 0, b = 0, n = 0;
            for (LONG yy = y0; yy < y1; yy += MAX(1, (y1 - y0) / 2))
                for (LONG xx = x0; xx < x1; xx += MAX(1, (x1 - x0) / 2)) { ULONG c = Px[yy * W + xx]; r += (c >> 16) & 255; g += (c >> 8) & 255; b += c & 255; n++; }
            t->Bits[(oy + y) * t->Stride + ox + x] = RGB(r / n, g / n, b / n);
        }
    return t;
}

static PSURFACE MusicThumb(PCSTR Name)
{
    PSURFACE t = GdiCreateSurface(160, 90);
    if (!t) return NULL;
    GdiSetClip(t, NULL);
    GdiGradientRect(t, MakeRect(0, 0, 160, 90), RGB(40, 120, 70), RGB(20, 70, 40));
    /* a little waveform */
    for (LONG x = 8; x < 152; x += 3) {
        LONG h = 6 + (LONG)(((ULONG)(x * 2654435761u) >> 27) % 22);
        GdiFillRect(t, MakeRect(x, 45 - h / 2, 2, h), RGB(170, 230, 190));
    }
    FontDrawFit(t, Apxw.FontSmall, 6, 84, Name, RGB(230, 255, 236), 148);
    return t;
}

/* a photo, no more than 2048 across */
static PULONG Shrink(const ULONG *Px, LONG W, LONG H, PLONG Ow, PLONG Oh)
{
    LONG w = W, h = H;
    if (w > 2048 || h > 2048) { if (w >= h) { h = (LONG)((LONGLONG)H * 2048 / W); w = 2048; } else { w = (LONG)((LONGLONG)W * 2048 / H); h = 2048; } }
    PULONG o = OfcAlloc((ULONG)(w * h * 4));
    if (!o) return NULL;
    for (LONG y = 0; y < h; y++) for (LONG x = 0; x < w; x++) {
        ULONG c = Px[(y * H / h) * W + x * W / w], a = c >> 24;
        /* see-through parts over black, as a film shows them */
        o[y * w + x] = RGB(((c >> 16) & 255) * a / 255, ((c >> 8) & 255) * a / 255, (c & 255) * a / 255);
    }
    *Ow = MAX(w, 1);
    *Oh = MAX(h, 1);
    return o;
}

int MediaAdd(PCWSTR Path)
{
    for (ULONG i = 0; i < MediaCount; i++) if (!_wcsicmp(Media[i].Path, Path)) return (int)i;
    if (MediaCount >= MAX_MEDIA) return -1;
    MEDIA *m = &Media[MediaCount];
    memset(m, 0, sizeof(*m));
    wcsncpy(m->Path, Path, 259);
    OfcLeafUtf8(Path, m->Name, sizeof(m->Name));
    if (Ext(Path, VideoExt, ARRAYSIZE(VideoExt))) m->Kind = MK_VIDEO;
    else if (Ext(Path, PhotoExt, ARRAYSIZE(PhotoExt))) m->Kind = MK_PHOTO;
    else if (Ext(Path, AudioExt, ARRAYSIZE(AudioExt))) m->Kind = MK_AUDIO;
    else return -1;
    PVOID d;
    ULONG n;
    if (!NT_SUCCESS(IoReadWholeFile(Path, &d, &n))) return -1;
    ShFpuEnable();
    BOOLEAN ok = FALSE;
    if (m->Kind == MK_PHOTO) {
        ApxImageInfo img;
        memset(&img, 0, sizeof(img));
        if (ShDecodePictureData(d, n, &img) && img.Pixels) {
            m->Photo = Shrink((PULONG)img.Pixels, img.Width, img.Height, &m->W, &m->H);
            m->Thumb = m->Photo ? Thumb(m->Photo, m->W, m->H) : NULL;
            m->DurMs = 5000;
            ok = m->Photo != NULL;
            ShCodecFree(img.Pixels);
            if (img.Delays) ShCodecFree(img.Delays);
        }
        ExFreePool(d);
    } else if (m->Kind == MK_VIDEO) {
        m->Data = d;
        m->Size = n;
        APX_AVI *a = AviOpen(d, n);
        if (a) {
            const APX_AVI_INFO *in = AviInfo(a);
            m->IsAvi = TRUE;
            m->W = in->Width; m->H = in->Height;
            m->FrameMs = (LONG)MAX(in->FrameUs / 1000, 1u);
            m->DurMs = (LONG)in->DurationMs;
            m->HasAudio = in->AudioRate != 0;
            PULONG f = OfcAlloc((ULONG)(m->W * m->H * 4));
            if (f && AviFrame(a, MIN(in->FrameCount - 1, in->FrameCount / 10), f)) m->Thumb = Thumb(f, m->W, m->H);
            if (f) ExFreePool(f);
            AviClose(a);
            ok = TRUE;
        } else {
            int w, h, fms, rate, audio, dur;
            ApxMpeg *mp = ApxMpegOpen(d, (int)n, &w, &h, &fms, &rate, &audio, &dur);
            if (mp) {
                m->W = w; m->H = h; m->FrameMs = MAX(fms, 1); m->DurMs = dur; m->HasAudio = audio != 0;
                PULONG f = OfcAlloc((ULONG)(w * h * 4));
                int t;
                if (f && ApxMpegSeek(mp, MIN(dur / 10, 2000), (unsigned int *)f, &t)) m->Thumb = Thumb(f, w, h);
                else if (f && ApxMpegNextVideo(mp, (unsigned int *)f, &t)) m->Thumb = Thumb(f, w, h);
                if (f) ExFreePool(f);
                ApxMpegClose(mp);
                ok = m->DurMs > 0;
            }
        }
        if (!ok) { ExFreePool(d); m->Data = NULL; }
    } else {
        m->Data = d;
        m->Size = n;
        if (n > 12 && !memcmp(d, "RIFF", 4) && !memcmp((PUCHAR)d + 8, "WAVE", 4)) {
            PUCHAR p = d;
            ULONG off = 12, ch = 0, rate = 0, bits = 0, len = 0;
            while (off + 8 <= n) {
                ULONG l = *(PULONG)(p + off + 4);
                if (!memcmp(p + off, "fmt ", 4) && l >= 16) { ch = *(PUSHORT)(p + off + 10); rate = *(PULONG)(p + off + 12); bits = *(PUSHORT)(p + off + 22); }
                else if (!memcmp(p + off, "data", 4)) { len = MIN(l, n - off - 8); break; }
                off += 8 + ALIGN_UP(l, 2);
            }
            if (rate && ch && bits) { m->DurMs = (LONG)((ULONGLONG)len / (ch * bits / 8) * 1000 / rate); ok = m->DurMs > 0; }
        } else {
            int rate, ch, total;
            ApxMp3 *mp = ApxMp3Open(d, (int)n, &rate, &ch, &total);
            if (mp) { m->DurMs = rate ? (LONG)((LONGLONG)total * 1000 / rate) : 0; ApxMp3Close(mp); ok = m->DurMs > 0; }
        }
        m->HasAudio = TRUE;
        m->Thumb = MusicThumb(m->Name);
        if (!ok) { ExFreePool(d); m->Data = NULL; }
    }
    if (!ok) { if (m->Thumb) GdiFreeSurface(m->Thumb); return -1; }
    return (int)MediaCount++;
}

VOID MediaFreeAll(VOID)
{
    for (ULONG i = 0; i < MediaCount; i++) {
        MEDIA *m = &Media[i];
        if (m->Data) ExFreePool(m->Data);
        if (m->Photo) ExFreePool(m->Photo);
        if (m->Pcm) ExFreePool(m->Pcm);
        if (m->Thumb) GdiFreeSurface(m->Thumb);
    }
    memset(Media, 0, sizeof(Media));
    MediaCount = 0;
}

/* ------------------------------------------------------------ sound */
typedef struct { PSHORT S; ULONG N, Cap; } PCMBUF;
static BOOLEAN Append(PCMBUF *b, const SHORT *s, ULONG Frames, ULONG Ch)
{
    if (b->N + Frames > b->Cap) {
        ULONG cap = MAX(b->Cap * 2, b->N + Frames + 44100);
        if (cap > 44100 * 60 * 15) cap = 44100 * 60 * 15;                /* fifteen minutes at most */
        if (b->N + Frames > cap) return FALSE;
        PSHORT n = OfcAlloc(cap * 4);
        if (!n) return FALSE;
        if (b->S) { memcpy(n, b->S, b->N * 4); ExFreePool(b->S); }
        b->S = n;
        b->Cap = cap;
    }
    for (ULONG i = 0; i < Frames; i++) {
        b->S[(b->N + i) * 2] = s[i * Ch];
        b->S[(b->N + i) * 2 + 1] = Ch > 1 ? s[i * Ch + 1] : s[i * Ch];
    }
    b->N += Frames;
    return TRUE;
}

/* to 44.1 kHz, straight lines between the samples */
static VOID Resample(MEDIA *m, PCMBUF *b, ULONG Rate)
{
    if (!b->S || !b->N) return;
    if (Rate == 44100 || !Rate) { m->Pcm = b->S; m->PcmFrames = b->N; return; }
    ULONG out = (ULONG)((ULONGLONG)b->N * 44100 / Rate);
    PSHORT o = OfcAlloc(out * 4 + 4);
    if (!o) { ExFreePool(b->S); return; }
    for (ULONG i = 0; i < out; i++) {
        ULONGLONG pos = (ULONGLONG)i * Rate * 256 / 44100;
        ULONG k = (ULONG)(pos >> 8), f = (ULONG)(pos & 255);
        ULONG k2 = MIN(k + 1, b->N - 1);
        for (int c = 0; c < 2; c++) o[i * 2 + c] = (SHORT)((b->S[k * 2 + c] * (LONG)(256 - f) + b->S[k2 * 2 + c] * (LONG)f) >> 8);
    }
    ExFreePool(b->S);
    m->Pcm = o;
    m->PcmFrames = out;
}

BOOLEAN MediaPcm(MEDIA *m)
{
    if (m->PcmTried) return m->Pcm != NULL;
    m->PcmTried = TRUE;
    if (!m->HasAudio || !m->Data) return FALSE;
    ShFpuEnable();
    PCMBUF b = { 0 };
    ULONG rate = 0;
    PSHORT buf = OfcAlloc(1152 * 2 * 2 * 4);                    /* (not on the stack: it's small) */
    if (!buf) return FALSE;
    if (m->Kind == MK_VIDEO && m->IsAvi) {
        APX_AVI *a = AviOpen(m->Data, m->Size);
        if (a) {
            rate = AviInfo(a)->AudioRate;
            ULONG at = 0, n;
            while ((n = AviAudio(a, at, buf, 2048)) > 0 && Append(&b, buf, n, 2)) at += n;
            AviClose(a);
        }
    } else if (m->Kind == MK_VIDEO) {
        int w, h, fms, r, audio, dur;
        ApxMpeg *mp = ApxMpegOpen(m->Data, (int)m->Size, &w, &h, &fms, &r, &audio, &dur);
        if (mp) {
            rate = (ULONG)r;
            int n;
            while ((n = ApxMpegNextAudio(mp, buf)) > 0 && Append(&b, buf, (ULONG)n, 2)) { }
            ApxMpegClose(mp);
        }
    } else if (m->Size > 12 && !memcmp(m->Data, "RIFF", 4)) {
        PUCHAR p = m->Data;
        ULONG off = 12, ch = 0, bits = 0, len = 0;
        PUCHAR pcm = NULL;
        while (off + 8 <= m->Size) {
            ULONG l = *(PULONG)(p + off + 4);
            if (!memcmp(p + off, "fmt ", 4) && l >= 16) { ch = *(PUSHORT)(p + off + 10); rate = *(PULONG)(p + off + 12); bits = *(PUSHORT)(p + off + 22); }
            else if (!memcmp(p + off, "data", 4)) { pcm = p + off + 8; len = MIN(l, m->Size - off - 8); break; }
            off += 8 + ALIGN_UP(l, 2);
        }
        if (pcm && (ch == 1 || ch == 2) && (bits == 16 || bits == 8)) {
            ULONG frames = len / (ch * bits / 8);
            for (ULONG f = 0; f < frames; ) {
                ULONG k = MIN(frames - f, 2048u);
                for (ULONG i = 0; i < k * ch; i++) buf[i] = bits == 16 ? ((PSHORT)pcm)[(SIZE_T)f * ch + i] : (SHORT)((pcm[(SIZE_T)f * ch + i] - 128) << 8);
                if (!Append(&b, buf, k, ch)) break;
                f += k;
            }
        }
    } else {
        int r, ch, total;
        ApxMp3 *mp = ApxMp3Open(m->Data, (int)m->Size, &r, &ch, &total);
        if (mp) {
            rate = (ULONG)r;
            int n;
            while ((n = ApxMp3Decode(mp, buf, 1152)) > 0 && Append(&b, buf, (ULONG)n, (ULONG)ch)) { }
            ApxMp3Close(mp);
        }
    }
    ExFreePool(buf);
    Resample(m, &b, rate);
    return m->Pcm != NULL;
}

/* ------------------------------------------------------------ pictures from videos */
static VOID CloseDec(VDEC *d)
{
    if (d->Dec) {
        if (Media[d->Media].IsAvi) AviClose(d->Dec); else ApxMpegClose(d->Dec);
    }
    if (d->Frame) ExFreePool(d->Frame);
    memset(d, 0, sizeof(*d));
    d->Media = -1;
}

VOID DecodersFree(DECODERS *Ds) { for (int i = 0; i < 4; i++) if (Ds->D[i].Dec || Ds->D[i].Frame) CloseDec(&Ds->D[i]); }

PULONG VideoFrame(DECODERS *Ds, int Mi, LONG Ms)
{
    if (Mi < 0 || (ULONG)Mi >= MediaCount || Media[Mi].Kind != MK_VIDEO || !Media[Mi].Data) return NULL;
    MEDIA *m = &Media[Mi];
    VDEC *d = NULL, *lru = &Ds->D[0];
    for (int i = 0; i < 4; i++) {
        if (Ds->D[i].Dec && Ds->D[i].Media == Mi) { d = &Ds->D[i]; break; }
        if (!Ds->D[i].Dec) { lru = &Ds->D[i]; lru->Used = 0; }
        else if (Ds->D[i].Used < lru->Used) lru = &Ds->D[i];
    }
    ShFpuEnable();
    if (!d) {
        d = lru;
        if (d->Dec || d->Frame) CloseDec(d);
        d->Media = Mi;
        d->Frame = OfcAlloc((ULONG)(m->W * m->H * 4));
        if (!d->Frame) return NULL;
        if (m->IsAvi) d->Dec = AviOpen(m->Data, m->Size);
        else { int w, h, fms, r, a, dur; d->Dec = ApxMpegOpen(m->Data, (int)m->Size, &w, &h, &fms, &r, &a, &dur); }
        if (!d->Dec) { CloseDec(d); return NULL; }
        d->FrameT = -100000;
        d->NextT = 0;
        d->AviIndex = (ULONG)-1;
    }
    d->Used = KeQueryTickCount();
    Ms = CLAMP(Ms, 0, MAX(m->DurMs - 1, 0));
    if (m->IsAvi) {
        const APX_AVI_INFO *in = AviInfo(d->Dec);
        ULONG k = MIN((ULONG)((ULONGLONG)Ms * 1000 / in->FrameUs), in->FrameCount - 1);
        if (k != d->AviIndex && AviFrame(d->Dec, k, d->Frame)) d->AviIndex = k;
        return d->AviIndex != (ULONG)-1 ? d->Frame : NULL;
    }
    /* MPEG: forward from where it is, or jump */
    if (Ms < d->FrameT || Ms > d->NextT + 1500) {
        int t;
        if (ApxMpegSeek(d->Dec, (int)Ms, (unsigned int *)d->Frame, &t)) { d->FrameT = t; d->NextT = t + m->FrameMs; }
    }
    int guard = 0;
    while (Ms >= d->NextT && guard++ < 120) {
        int t;
        if (!ApxMpegNextVideo(d->Dec, (unsigned int *)d->Frame, &t)) { d->NextT = 0x7FFFFFFF; break; }
        d->FrameT = t;
        d->NextT = t + m->FrameMs;
    }
    return d->FrameT > -100000 ? d->Frame : NULL;
}
