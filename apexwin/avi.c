/*
 * avi.c - reading AVI films (Milestone 32): Motion JPEG pictures with PCM sound, the kind Apex
 * Film Editor saves (and many cameras made). Apex Media Center plays them, and Apex Film
 * Editor takes them back in. The pictures are JPEGs, decoded one at a time; the sound is
 * 16-bit (or 8-bit) PCM, handed out as 16-bit stereo.
 */
#include "shell.h"

#define FCC(a, b, c, d) ((ULONG)(a) | ((ULONG)(b) << 8) | ((ULONG)(c) << 16) | ((ULONG)(d) << 24))

struct _APX_AVI {
    PUCHAR Data;
    ULONG Size;
    APX_AVI_INFO Info;
    PULONG Frames;              /* each picture: its offset (of the data) and length */
    PULONG FrameLen;
    ULONG FrameCap;
    /* the sound, as chunks */
    PULONG Audio, AudioLen;
    ULONG AudioCount, AudioCap;
    ULONG AudioBits, AudioCh;
    ULONG VideoStream, AudioStream;
};

static ULONG Get32(PUCHAR p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((ULONG)p[3] << 24); }
static USHORT Get16(PUCHAR p) { return (USHORT)(p[0] | (p[1] << 8)); }

static BOOLEAN Push(PULONG *Off, PULONG *Len, PULONG Count, PULONG Cap, ULONG O, ULONG L)
{
    if (*Count == *Cap) {
        ULONG cap = *Cap ? *Cap * 2 : 256;
        PULONG no = ExAllocatePoolWithTag(NonPagedPool, cap * 4, 'ivAA'), nl = ExAllocatePoolWithTag(NonPagedPool, cap * 4, 'ivAA');
        if (!no || !nl) { if (no) ExFreePool(no); if (nl) ExFreePool(nl); return FALSE; }
        if (*Off) { memcpy(no, *Off, *Count * 4); memcpy(nl, *Len, *Count * 4); ExFreePool(*Off); ExFreePool(*Len); }
        *Off = no; *Len = nl; *Cap = cap;
    }
    (*Off)[*Count] = O;
    (*Len)[*Count] = L;
    (*Count)++;
    return TRUE;
}

/* the chunks of the 'movi' list (and lists inside it, as some writers nest 'rec ') */
static VOID Movi(APX_AVI *a, ULONG Off, ULONG End)
{
    while (Off + 8 <= End) {
        ULONG id = Get32(a->Data + Off), len = Get32(a->Data + Off + 4);
        if (len > End - Off - 8) break;
        if (id == FCC('L', 'I', 'S', 'T')) Movi(a, Off + 12, Off + 8 + len);
        else {
            UCHAR s0 = (UCHAR)id, s1 = (UCHAR)(id >> 8);
            ULONG stream = (s0 - '0') * 10 + (s1 - '0');
            UCHAR t0 = (UCHAR)(id >> 16), t1 = (UCHAR)(id >> 24);
            if (stream == a->VideoStream && t0 == 'd' && (t1 == 'c' || t1 == 'b') && len)
                Push(&a->Frames, &a->FrameLen, &a->Info.FrameCount, &a->FrameCap, Off + 8, len);
            else if (stream == a->AudioStream && t0 == 'w' && t1 == 'b' && len)
                Push(&a->Audio, &a->AudioLen, &a->AudioCount, &a->AudioCap, Off + 8, len);
        }
        Off += 8 + ALIGN_UP(len, 2);
    }
}

/* one stream's headers ('strl'): what it is, its rate and its format */
static VOID Strl(APX_AVI *a, ULONG o, ULONG e, ULONG Stream, PBOOLEAN Mjpeg)
{
    PUCHAR d = a->Data;
    ULONG type = 0;
    while (o + 8 <= e) {
        ULONG id = Get32(d + o), l = Get32(d + o + 4);
        if (l > e - o - 8) break;
        if (id == FCC('s', 't', 'r', 'h') && l >= 36) {
            type = Get32(d + o + 8);
            ULONG scale = Get32(d + o + 8 + 20), rate = Get32(d + o + 8 + 24);
            if (type == FCC('v', 'i', 'd', 's') && a->VideoStream == 99) {
                a->VideoStream = Stream;
                if ((Get32(d + o + 12) | 0x20202020) == FCC('m', 'j', 'p', 'g')) *Mjpeg = TRUE;
                if (rate) a->Info.FrameUs = (ULONG)((ULONGLONG)scale * 1000000 / rate);
            } else if (type == FCC('a', 'u', 'd', 's') && a->AudioStream == 99) a->AudioStream = Stream;
        } else if (id == FCC('s', 't', 'r', 'f')) {
            if (type == FCC('v', 'i', 'd', 's') && l >= 40 && Stream == a->VideoStream) {
                a->Info.Width = (LONG)Get32(d + o + 8 + 4);
                LONG h = (LONG)Get32(d + o + 8 + 8);
                a->Info.Height = h < 0 ? -h : h;
                if ((Get32(d + o + 8 + 16) | 0x20202020) == FCC('m', 'j', 'p', 'g')) *Mjpeg = TRUE;
            } else if (type == FCC('a', 'u', 'd', 's') && l >= 16 && Stream == a->AudioStream && Get16(d + o + 8) == 1) {
                a->AudioCh = Get16(d + o + 10);
                a->Info.AudioRate = Get32(d + o + 12);
                a->AudioBits = Get16(d + o + 22);
            }
        }
        o += 8 + ALIGN_UP(l, 2);
    }
}

APX_AVI *AviOpen(PVOID Data, ULONG Size)
{
    PUCHAR d = Data;
    if (Size < 64 || Get32(d) != FCC('R', 'I', 'F', 'F') || Get32(d + 8) != FCC('A', 'V', 'I', ' ')) return NULL;
    APX_AVI *a = ExAllocatePoolWithTag(NonPagedPool, sizeof(*a), 'ivAA');
    if (!a) return NULL;
    memset(a, 0, sizeof(*a));
    a->Data = d;
    a->Size = Size;
    a->VideoStream = a->AudioStream = 99;
    ULONG end = MIN(Size, Get32(d + 4) + 8), off = 12, stream = 0, movi = 0, moviEnd = 0;
    BOOLEAN mjpeg = FALSE;
    while (off + 8 <= end) {
        ULONG id = Get32(d + off), len = Get32(d + off + 4);
        if (len > end - off - 8) len = end - off - 8;
        if (id == FCC('L', 'I', 'S', 'T') && len >= 4) {
            ULONG kind = Get32(d + off + 8);
            if (kind == FCC('m', 'o', 'v', 'i')) { movi = off + 12; moviEnd = off + 8 + len; }
            else if (kind == FCC('h', 'd', 'r', 'l')) {
                ULONG o = off + 12, e = off + 8 + len;
                while (o + 8 <= e) {
                    ULONG cid = Get32(d + o), cl = Get32(d + o + 4);
                    if (cl > e - o - 8) break;
                    if (cid == FCC('a', 'v', 'i', 'h') && cl >= 40 && !a->Info.FrameUs) a->Info.FrameUs = Get32(d + o + 8);
                    else if (cid == FCC('L', 'I', 'S', 'T') && cl >= 4 && Get32(d + o + 8) == FCC('s', 't', 'r', 'l')) Strl(a, o + 12, o + 8 + cl, stream++, &mjpeg);
                    o += 8 + ALIGN_UP(cl, 2);
                }
            }
        }
        off += 8 + ALIGN_UP(len, 2);
    }
    if (!movi || !mjpeg || a->Info.Width <= 0 || a->Info.Height <= 0 || a->Info.Width > 4096 || a->Info.Height > 4096) { AviClose(a); return NULL; }
    if (!a->Info.FrameUs) a->Info.FrameUs = 40000;
    Movi(a, movi, moviEnd);
    if (!a->Info.FrameCount) { AviClose(a); return NULL; }
    if (a->AudioCount && a->Info.AudioRate && (a->AudioBits == 16 || a->AudioBits == 8) && (a->AudioCh == 1 || a->AudioCh == 2)) {
        ULONG bytes = 0;
        for (ULONG i = 0; i < a->AudioCount; i++) bytes += a->AudioLen[i];
        a->Info.AudioFrames = bytes / (a->AudioBits / 8 * a->AudioCh);
    } else a->Info.AudioRate = 0;
    a->Info.DurationMs = (ULONG)((ULONGLONG)a->Info.FrameCount * a->Info.FrameUs / 1000);
    return a;
}

const APX_AVI_INFO *AviInfo(APX_AVI *A) { return &A->Info; }

BOOLEAN AviFrame(APX_AVI *A, ULONG Index, PULONG Argb)
{
    if (Index >= A->Info.FrameCount) return FALSE;
    ApxImageInfo img;
    memset(&img, 0, sizeof(img));
    ShFpuEnable();
    if (!ShDecodePictureData(A->Data + A->Frames[Index], A->FrameLen[Index], &img) || !img.Pixels) return FALSE;
    LONG w = A->Info.Width, h = A->Info.Height;
    if (img.Width == w && img.Height == h) memcpy(Argb, img.Pixels, (SIZE_T)w * h * 4);
    else for (LONG y = 0; y < h; y++) for (LONG x = 0; x < w; x++) Argb[y * w + x] = img.Pixels[(y * img.Height / h) * img.Width + x * img.Width / w];
    ShCodecFree(img.Pixels);
    if (img.Delays) ShCodecFree(img.Delays);
    return TRUE;
}

ULONG AviAudio(APX_AVI *A, ULONG From, PSHORT Out, ULONG Frames)
{
    if (!A->Info.AudioRate || From >= A->Info.AudioFrames) return 0;
    ULONG bpf = A->AudioBits / 8 * A->AudioCh, skip = From * bpf, n = 0;
    for (ULONG i = 0; i < A->AudioCount && n < Frames; i++) {
        ULONG len = A->AudioLen[i];
        if (skip >= len) { skip -= len; continue; }
        PUCHAR p = A->Data + A->Audio[i] + skip;
        ULONG avail = (len - skip) / bpf;
        skip = 0;
        for (ULONG k = 0; k < avail && n < Frames; k++, n++) {
            SHORT l, r;
            if (A->AudioBits == 16) { l = (SHORT)Get16(p); r = A->AudioCh == 2 ? (SHORT)Get16(p + 2) : l; }
            else { l = (SHORT)((p[0] - 128) << 8); r = A->AudioCh == 2 ? (SHORT)((p[1] - 128) << 8) : l; }
            Out[n * 2] = l;
            Out[n * 2 + 1] = r;
            p += bpf;
        }
    }
    return n;
}

VOID AviClose(APX_AVI *A)
{
    if (!A) return;
    if (A->Frames) ExFreePool(A->Frames);
    if (A->FrameLen) ExFreePool(A->FrameLen);
    if (A->Audio) ExFreePool(A->Audio);
    if (A->AudioLen) ExFreePool(A->AudioLen);
    ExFreePool(A);
}
