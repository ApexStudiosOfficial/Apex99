/*
 * w32acm.c - msacm32 (the Audio Compression Manager) and dsound.
 *
 * The ACM here knows one codec: plain PCM. It converts between 8 and 16 bits and between
 * mono and stereo (same sample rate), which is what programs ask it for when a WAV file is
 * already PCM. Compressed formats (ADPCM, GSM, MP3) report "not possible", the answer a
 * Windows PC gives when the codec isn't installed.
 *
 * DirectSound reports no device, so programs use waveOut, which ApexOS plays.
 */
#include "w32.h"

#define MMSYSERR_NOERROR        0
#define MMSYSERR_INVALHANDLE    5
#define MMSYSERR_NOMEM          7
#define MMSYSERR_NOTSUPPORTED   8
#define MMSYSERR_INVALFLAG      10
#define MMSYSERR_INVALPARAM     11
#define ACMERR_NOTPOSSIBLE      512
#define ACMERR_CANCELED         515
#define WAVE_FORMAT_PCM         1
#define ACM_STREAMOPENF_QUERY   0x00000001
#define ACMSTREAMHEADER_STATUSF_DONE     0x00010000
#define ACMSTREAMHEADER_STATUSF_PREPARED 0x00020000
#define ACM_STREAMSIZEF_SOURCE  0
#define ACM_FORMATSUGGESTF_WFORMATTAG 0x00010000
#define ACM_FORMATSUGGESTF_NCHANNELS  0x00020000
#define ACM_FORMATSUGGESTF_NSAMPLESPERSEC 0x00040000
#define ACM_FORMATSUGGESTF_WBITSPERSAMPLE 0x00080000
#define ACM_FORMATTAGDETAILSF_FORMATTAG 0x00010000
#define ACM_FORMATDETAILSF_FORMAT 0x00000001

#pragma pack(push, 1)
typedef struct { WORD wFormatTag, nChannels; DWORD nSamplesPerSec, nAvgBytesPerSec; WORD nBlockAlign, wBitsPerSample, cbSize; } WAVEFORMATEX;
#pragma pack(pop)
typedef struct {
    DWORD cbStruct, fdwStatus;
    DWORD_PTR dwUser;
    LPBYTE pbSrc;
    DWORD cbSrcLength, cbSrcLengthUsed;
    DWORD_PTR dwSrcUser;
    LPBYTE pbDst;
    DWORD cbDstLength, cbDstLengthUsed;
    DWORD_PTR dwDstUser;
    DWORD dwReservedDriver[10];
} ACMSTREAMHEADER;

#define ACM_MAGIC 0x41434D53
typedef struct { ULONG Magic; WAVEFORMATEX Src, Dst; } ACMSTREAM;

static BOOLEAN PcmOk(const WAVEFORMATEX *f)
{
    return f && f->wFormatTag == WAVE_FORMAT_PCM && (f->nChannels == 1 || f->nChannels == 2) &&
           (f->wBitsPerSample == 8 || f->wBitsPerSample == 16) && f->nSamplesPerSec;
}
static ULONG Frame(const WAVEFORMATEX *f) { return f->nChannels * (f->wBitsPerSample / 8u); }

UINT WINAPI msacm32_acmStreamOpen(HANDLE *Out, HANDLE Drv, WAVEFORMATEX *Src, WAVEFORMATEX *Dst, PVOID Filter, DWORD_PTR Cb, DWORD_PTR Inst, DWORD Flags)
{
    UNREFERENCED_PARAMETER(Drv); UNREFERENCED_PARAMETER(Filter); UNREFERENCED_PARAMETER(Cb); UNREFERENCED_PARAMETER(Inst);
    if (!Src || !Dst) return MMSYSERR_INVALPARAM;
    if (!PcmOk(Src) || !PcmOk(Dst) || Src->nSamplesPerSec != Dst->nSamplesPerSec) return ACMERR_NOTPOSSIBLE;
    if (Flags & ACM_STREAMOPENF_QUERY) return MMSYSERR_NOERROR;
    if (!Out) return MMSYSERR_INVALPARAM;
    ACMSTREAM *s = ExAllocatePoolZero(NonPagedPool, sizeof(ACMSTREAM), 'mA23');
    if (!s) return MMSYSERR_NOMEM;
    s->Magic = ACM_MAGIC;
    s->Src = *Src; s->Src.cbSize = 0;
    s->Dst = *Dst; s->Dst.cbSize = 0;
    *Out = (HANDLE)s;
    return MMSYSERR_NOERROR;
}
static ACMSTREAM *AS(HANDLE h) { ACMSTREAM *s = h; return s && s->Magic == ACM_MAGIC ? s : NULL; }
UINT WINAPI msacm32_acmStreamClose(HANDLE h, DWORD f) { UNREFERENCED_PARAMETER(f); ACMSTREAM *s = AS(h); if (!s) return MMSYSERR_INVALHANDLE; s->Magic = 0; ExFreePool(s); return 0; }
UINT WINAPI msacm32_acmStreamSize(HANDLE h, DWORD In, LPDWORD Out, DWORD Flags)
{
    ACMSTREAM *s = AS(h);
    if (!s || !Out) return s ? MMSYSERR_INVALPARAM : MMSYSERR_INVALHANDLE;
    ULONG fs = Frame(&s->Src), fd = Frame(&s->Dst);
    *Out = (Flags & 1) ? In / fd * fs : In / fs * fd;        /* ACM_STREAMSIZEF_DESTINATION is 1 */
    return 0;
}
UINT WINAPI msacm32_acmStreamPrepareHeader(HANDLE h, ACMSTREAMHEADER *x, DWORD f) { UNREFERENCED_PARAMETER(f); if (!AS(h) || !x) return MMSYSERR_INVALPARAM; x->fdwStatus |= ACMSTREAMHEADER_STATUSF_PREPARED; return 0; }
UINT WINAPI msacm32_acmStreamUnprepareHeader(HANDLE h, ACMSTREAMHEADER *x, DWORD f) { UNREFERENCED_PARAMETER(f); if (!AS(h) || !x) return MMSYSERR_INVALPARAM; x->fdwStatus &= ~ACMSTREAMHEADER_STATUSF_PREPARED; return 0; }
UINT WINAPI msacm32_acmStreamReset(HANDLE h, DWORD f) { UNREFERENCED_PARAMETER(f); return AS(h) ? 0 : MMSYSERR_INVALHANDLE; }

UINT WINAPI msacm32_acmStreamConvert(HANDLE h, ACMSTREAMHEADER *x, DWORD Flags)
{
    UNREFERENCED_PARAMETER(Flags);
    ACMSTREAM *s = AS(h);
    if (!s) return MMSYSERR_INVALHANDLE;
    if (!x || !x->pbSrc || !x->pbDst) return MMSYSERR_INVALPARAM;
    ULONG fs = Frame(&s->Src), fd = Frame(&s->Dst);
    ULONG frames = MIN(x->cbSrcLength / fs, x->cbDstLength / fd);
    for (ULONG i = 0; i < frames; i++) {
        LONG v[2];
        for (ULONG c = 0; c < s->Src.nChannels; c++) {
            const BYTE *p = x->pbSrc + i * fs + c * (s->Src.wBitsPerSample / 8u);
            v[c] = s->Src.wBitsPerSample == 8 ? ((LONG)*p - 128) << 8 : *(const SHORT *)p;
        }
        if (s->Src.nChannels == 1) v[1] = v[0];
        if (s->Dst.nChannels == 1) v[0] = (v[0] + v[1]) / 2;
        for (ULONG c = 0; c < s->Dst.nChannels; c++) {
            BYTE *q = x->pbDst + i * fd + c * (s->Dst.wBitsPerSample / 8u);
            if (s->Dst.wBitsPerSample == 8) *q = (BYTE)((v[c] >> 8) + 128); else *(SHORT *)q = (SHORT)v[c];
        }
    }
    x->cbSrcLengthUsed = frames * fs;
    x->cbDstLengthUsed = frames * fd;
    x->fdwStatus |= ACMSTREAMHEADER_STATUSF_DONE;
    return 0;
}

UINT WINAPI msacm32_acmFormatSuggest(HANDLE Drv, WAVEFORMATEX *Src, WAVEFORMATEX *Dst, DWORD cb, DWORD Flags)
{
    UNREFERENCED_PARAMETER(Drv);
    if (!Src || !Dst || cb < 16) return MMSYSERR_INVALPARAM;
    if (Src->wFormatTag != WAVE_FORMAT_PCM) return ACMERR_NOTPOSSIBLE;   /* no decoders */
    WAVEFORMATEX r = *Src;
    if (Flags & ACM_FORMATSUGGESTF_WFORMATTAG && Dst->wFormatTag != WAVE_FORMAT_PCM) return ACMERR_NOTPOSSIBLE;
    if (Flags & ACM_FORMATSUGGESTF_NCHANNELS) r.nChannels = Dst->nChannels;
    if (Flags & ACM_FORMATSUGGESTF_NSAMPLESPERSEC) { if (Dst->nSamplesPerSec != Src->nSamplesPerSec) return ACMERR_NOTPOSSIBLE; }
    if (Flags & ACM_FORMATSUGGESTF_WBITSPERSAMPLE) r.wBitsPerSample = Dst->wBitsPerSample;
    r.wFormatTag = WAVE_FORMAT_PCM;
    r.nBlockAlign = (WORD)(r.nChannels * r.wBitsPerSample / 8);
    r.nAvgBytesPerSec = r.nSamplesPerSec * r.nBlockAlign;
    r.cbSize = 0;
    if (!PcmOk(&r)) return ACMERR_NOTPOSSIBLE;
    memcpy(Dst, &r, MIN(cb, (DWORD)sizeof(r)));
    return 0;
}

typedef struct { DWORD cbStruct, dwFormatTagIndex, dwFormatTag, cbFormatSize, fdwSupport, cFormats; CHAR szFormatTag[48]; } ACMFORMATTAGDETAILSA;
typedef struct { DWORD cbStruct, dwFormatIndex, dwFormatTag, fdwSupport; WAVEFORMATEX *pwfx; DWORD cbwfx; CHAR szFormat[128]; } ACMFORMATDETAILSA;
UINT WINAPI msacm32_acmFormatTagDetailsA(HANDLE Drv, ACMFORMATTAGDETAILSA *d, DWORD Flags)
{
    UNREFERENCED_PARAMETER(Drv);
    if (!d) return MMSYSERR_INVALPARAM;
    if ((Flags & ACM_FORMATTAGDETAILSF_FORMATTAG) && d->dwFormatTag != WAVE_FORMAT_PCM) return ACMERR_NOTPOSSIBLE;
    d->dwFormatTag = WAVE_FORMAT_PCM;
    d->cbFormatSize = sizeof(WAVEFORMATEX) - 2;
    d->fdwSupport = 0x4;                                        /* ACMDRIVERDETAILS_SUPPORTF_CONVERTER */
    d->cFormats = 4;
    strcpy(d->szFormatTag, "PCM");
    return 0;
}
UINT WINAPI msacm32_acmFormatDetailsA(HANDLE Drv, ACMFORMATDETAILSA *d, DWORD Flags)
{
    UNREFERENCED_PARAMETER(Drv); UNREFERENCED_PARAMETER(Flags);
    if (!d || !d->pwfx) return MMSYSERR_INVALPARAM;
    if (d->pwfx->wFormatTag != WAVE_FORMAT_PCM) return ACMERR_NOTPOSSIBLE;
    _snprintf(d->szFormat, sizeof(d->szFormat), "%u.%03u kHz, %u Bit, %s", d->pwfx->nSamplesPerSec / 1000, d->pwfx->nSamplesPerSec % 1000,
              d->pwfx->wBitsPerSample, d->pwfx->nChannels == 2 ? "Stereo" : "Mono");
    d->dwFormatTag = WAVE_FORMAT_PCM;
    return 0;
}
UINT WINAPI msacm32_acmFormatChooseA(PVOID c) { UNREFERENCED_PARAMETER(c); return ACMERR_CANCELED; }
UINT WINAPI msacm32_acmFormatChooseW(PVOID c) { UNREFERENCED_PARAMETER(c); return ACMERR_CANCELED; }
UINT WINAPI msacm32_acmMetrics(HANDLE o, UINT m, PVOID out)
{
    UNREFERENCED_PARAMETER(o);
    if (!out) return MMSYSERR_INVALPARAM;
    switch (m) {
    case 50: *(LPDWORD)out = 40; return 0;                      /* ACM_METRIC_MAX_SIZE_FORMAT */
    case 1: case 2: case 3: *(LPDWORD)out = m == 1 ? 1 : 0; return 0;   /* drivers */
    default: return MMSYSERR_NOTSUPPORTED;
    }
}
UINT WINAPI msacm32_acmDriverEnum(PVOID cb, DWORD_PTR inst, DWORD f) { UNREFERENCED_PARAMETER(cb); UNREFERENCED_PARAMETER(inst); UNREFERENCED_PARAMETER(f); return 0; }
UINT WINAPI msacm32_acmFormatEnumA(HANDLE d, PVOID det, PVOID cb, DWORD_PTR inst, DWORD f) { UNREFERENCED_PARAMETER(d); UNREFERENCED_PARAMETER(det); UNREFERENCED_PARAMETER(cb); UNREFERENCED_PARAMETER(inst); UNREFERENCED_PARAMETER(f); return 0; }
UINT WINAPI msacm32_acmFormatTagEnumA(HANDLE d, PVOID det, PVOID cb, DWORD_PTR inst, DWORD f) { UNREFERENCED_PARAMETER(d); UNREFERENCED_PARAMETER(det); UNREFERENCED_PARAMETER(cb); UNREFERENCED_PARAMETER(inst); UNREFERENCED_PARAMETER(f); return 0; }
DWORD WINAPI msacm32_acmGetVersion(VOID) { return 0x04000000; }

/* ================================================================ dsound */
#define DSERR_NODRIVER 0x88780078
HRESULT WINAPI dsound_DirectSoundCreate(const VOID *g, PVOID *out, PVOID outer) { UNREFERENCED_PARAMETER(g); UNREFERENCED_PARAMETER(outer); if (out) *out = NULL; return (HRESULT)DSERR_NODRIVER; }
HRESULT WINAPI dsound_DirectSoundCreate8(const VOID *g, PVOID *out, PVOID outer) { return dsound_DirectSoundCreate(g, out, outer); }
HRESULT WINAPI dsound_DirectSoundEnumerateA(PVOID cb, PVOID ctx) { UNREFERENCED_PARAMETER(cb); UNREFERENCED_PARAMETER(ctx); return 0; }
HRESULT WINAPI dsound_DirectSoundEnumerateW(PVOID cb, PVOID ctx) { UNREFERENCED_PARAMETER(cb); UNREFERENCED_PARAMETER(ctx); return 0; }
HRESULT WINAPI dsound_DirectSoundCaptureCreate(const VOID *g, PVOID *out, PVOID outer) { return dsound_DirectSoundCreate(g, out, outer); }
HRESULT WINAPI dsound_DirectSoundCaptureCreate8(const VOID *g, PVOID *out, PVOID outer) { return dsound_DirectSoundCreate(g, out, outer); }
HRESULT WINAPI dsound_DirectSoundCaptureEnumerateA(PVOID cb, PVOID ctx) { UNREFERENCED_PARAMETER(cb); UNREFERENCED_PARAMETER(ctx); return 0; }
HRESULT WINAPI dsound_DirectSoundCaptureEnumerateW(PVOID cb, PVOID ctx) { UNREFERENCED_PARAMETER(cb); UNREFERENCED_PARAMETER(ctx); return 0; }
HRESULT WINAPI dsound_DllCanUnloadNow(VOID) { return 1; }
