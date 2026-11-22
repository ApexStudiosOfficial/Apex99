/*
 * export.c - saving the film (Apex Film Editor, Milestone 32): an AVI of JPEG pictures (Motion
 * JPEG) and 16-bit stereo sound at 44.1 kHz - what Apex Media Center plays, and players
 * everywhere open. Written as it goes, on a thread of its own; the headers' counts are filled
 * in at the end, then the index.
 */
#include "fe.h"

EXPORT Ex;

typedef struct { PUCHAR B; ULONG N, Cap; } BYTES;
static BOOLEAN Need(BYTES *b, ULONG More)
{
    if (b->N + More <= b->Cap) return TRUE;
    ULONG cap = MAX(b->Cap * 2, b->N + More + 4096);
    PUCHAR n = OfcAlloc(cap);
    if (!n) return FALSE;
    if (b->B) { memcpy(n, b->B, b->N); ExFreePool(b->B); }
    b->B = n;
    b->Cap = cap;
    return TRUE;
}
static VOID P32(BYTES *b, ULONG v) { if (Need(b, 4)) { b->B[b->N++] = (UCHAR)v; b->B[b->N++] = (UCHAR)(v >> 8); b->B[b->N++] = (UCHAR)(v >> 16); b->B[b->N++] = (UCHAR)(v >> 24); } }
static VOID P16(BYTES *b, USHORT v) { if (Need(b, 2)) { b->B[b->N++] = (UCHAR)v; b->B[b->N++] = (UCHAR)(v >> 8); } }
static VOID P4(BYTES *b, PCSTR s) { if (Need(b, 4)) { memcpy(b->B + b->N, s, 4); b->N += 4; } }
static VOID Set32(BYTES *b, ULONG At, ULONG v) { b->B[At] = (UCHAR)v; b->B[At + 1] = (UCHAR)(v >> 8); b->B[At + 2] = (UCHAR)(v >> 16); b->B[At + 3] = (UCHAR)(v >> 24); }

/* the headers, with the counts known so far (Frames, Samples) */
static VOID Headers(BYTES *h, ULONG Frames, ULONG Samples, ULONG MoviBytes, ULONG IdxBytes, ULONG MaxChunk)
{
    h->N = 0;
    LONG W = Ex.W, H = Ex.H;
    P4(h, "RIFF"); ULONG riffLen = h->N; P32(h, 0); P4(h, "AVI ");
    P4(h, "LIST"); ULONG hdrlLen = h->N; P32(h, 0); P4(h, "hdrl");
    P4(h, "avih"); P32(h, 56);
    P32(h, 1000000 / (ULONG)Ex.Fps); P32(h, (ULONG)(MaxChunk * Ex.Fps + 176400)); P32(h, 0); P32(h, 0x10 | 0x100);   /* has an index, interleaved */
    P32(h, Frames); P32(h, 0); P32(h, 2); P32(h, MaxChunk + 8);
    P32(h, (ULONG)W); P32(h, (ULONG)H); P32(h, 0); P32(h, 0); P32(h, 0); P32(h, 0);
    /* the pictures */
    P4(h, "LIST"); ULONG v = h->N; P32(h, 0); P4(h, "strl");
    P4(h, "strh"); P32(h, 56);
    P4(h, "vids"); P4(h, "MJPG"); P32(h, 0); P16(h, 0); P16(h, 0); P32(h, 0);
    P32(h, 1); P32(h, (ULONG)Ex.Fps); P32(h, 0); P32(h, Frames); P32(h, MaxChunk); P32(h, 0xFFFFFFFF); P32(h, 0);
    P16(h, 0); P16(h, 0); P16(h, (USHORT)W); P16(h, (USHORT)H);
    P4(h, "strf"); P32(h, 40);
    P32(h, 40); P32(h, (ULONG)W); P32(h, (ULONG)H); P16(h, 1); P16(h, 24); P4(h, "MJPG"); P32(h, (ULONG)(W * H * 3)); P32(h, 0); P32(h, 0); P32(h, 0); P32(h, 0);
    Set32(h, v, h->N - v - 4);
    /* the sound */
    P4(h, "LIST"); ULONG a = h->N; P32(h, 0); P4(h, "strl");
    P4(h, "strh"); P32(h, 56);
    P4(h, "auds"); P32(h, 0); P32(h, 0); P16(h, 0); P16(h, 0); P32(h, 0);
    P32(h, 1); P32(h, 44100); P32(h, 0); P32(h, Samples); P32(h, 44100 / (ULONG)Ex.Fps * 4 + 16); P32(h, 0xFFFFFFFF); P32(h, 4);
    P16(h, 0); P16(h, 0); P16(h, 0); P16(h, 0);
    P4(h, "strf"); P32(h, 18);
    P16(h, 1); P16(h, 2); P32(h, 44100); P32(h, 176400); P16(h, 4); P16(h, 16); P16(h, 0);
    Set32(h, a, h->N - a - 4);
    Set32(h, hdrlLen, h->N - hdrlLen - 4);
    /* a JUNK pad keeps 'movi' at a fixed place (2048), whatever the counts */
    ULONG pad = 2048 - 12 - h->N - 8;
    P4(h, "JUNK"); P32(h, pad);
    if (Need(h, pad)) { memset(h->B + h->N, 0, pad); h->N += pad; }
    P4(h, "LIST"); P32(h, MoviBytes + 4); P4(h, "movi");
    Set32(h, riffLen, 2048 + MoviBytes + 8 + IdxBytes - 8);
}

static NTSTATUS Write(HANDLE f, PVOID d, ULONG n, PLARGE_INTEGER At)
{
    ULONG put = 0;
    NTSTATUS st = ZwWriteFile(f, d, n, At, &put);
    if (NT_SUCCESS(st) && put != n) st = STATUS_DISK_FULL;
    At->QuadPart += n;
    return st;
}

static VOID ExportThread(PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    ShFpuEnable();
    DECODERS ds;
    memset(&ds, 0, sizeof(ds));
    for (int i = 0; i < 4; i++) ds.D[i].Media = -1;
    BYTES hdr = { 0 }, idx = { 0 };
    PSURFACE s = GdiCreateSurface(Ex.W, Ex.H);
    PULONG px = OfcAlloc((ULONG)(Ex.W * Ex.H * 4));
    PSHORT pcm = OfcAlloc(44100 / 10 * 4 + 64);
    HANDLE f = NULL;
    NTSTATUS st = STATUS_NO_MEMORY;
    if (!s || !px || !pcm) goto done;
    st = ZwCreateFile(&f, Ex.Path, FILE_OVERWRITE_IF, FILE_NON_DIRECTORY_FILE, FILE_ATTRIBUTE_ARCHIVE, NULL);
    if (!NT_SUCCESS(st)) { f = NULL; goto done; }
    Headers(&hdr, 0, 0, 0, 0, 0);
    LARGE_INTEGER at = { .QuadPart = 0 };
    st = Write(f, hdr.B, hdr.N, &at);
    ULONG movi = 4, maxChunk = 0, samples = 0;                       /* offsets in idx1 count from 'movi' */
    for (LONG k = 0; k < Ex.Total && NT_SUCCESS(st) && !Ex.Cancel; k++) {
        LONG t = (LONG)((LONGLONG)k * 1000 / Ex.Fps);
        RenderFrame(&ds, s, t, FALSE);
        for (LONG y = 0; y < Ex.H; y++) memcpy(px + y * Ex.W, s->Bits + y * s->Stride, Ex.W * 4);
        int len = 0;
        unsigned char *jpg = ApxEncodeJpg((unsigned int *)px, Ex.W, Ex.H, (int)Ex.Quality, &len);
        if (!jpg) { st = STATUS_NO_MEMORY; break; }
        UCHAR head[8] = { '0', '0', 'd', 'c' };
        *(PULONG)(head + 4) = (ULONG)len;
        P4(&idx, "00dc"); P32(&idx, 0x10); P32(&idx, movi); P32(&idx, (ULONG)len);
        st = Write(f, head, 8, &at);
        if (NT_SUCCESS(st)) st = Write(f, jpg, (ULONG)len, &at);
        static UCHAR zero[2];
        if (NT_SUCCESS(st) && (len & 1)) st = Write(f, zero, 1, &at);
        movi += 8 + ALIGN_UP((ULONG)len, 2);
        maxChunk = MAX(maxChunk, (ULONG)len);
        ShCodecFree(jpg);
        /* this picture's share of the sound */
        LONG s0 = (LONG)((LONGLONG)k * 44100 / Ex.Fps), s1 = (LONG)((LONGLONG)(k + 1) * 44100 / Ex.Fps);
        ULONG n = (ULONG)(s1 - s0);
        MixAudio(s0, pcm, n);
        UCHAR ah[8] = { '0', '1', 'w', 'b' };
        *(PULONG)(ah + 4) = n * 4;
        P4(&idx, "01wb"); P32(&idx, 0x10); P32(&idx, movi); P32(&idx, n * 4);
        if (NT_SUCCESS(st)) st = Write(f, ah, 8, &at);
        if (NT_SUCCESS(st)) st = Write(f, pcm, n * 4, &at);
        movi += 8 + n * 4;
        samples += n;
        Ex.Done = k + 1;
    }
    if (NT_SUCCESS(st) && !Ex.Cancel) {
        /* the index, then the headers again with the real counts */
        UCHAR ih[8] = { 'i', 'd', 'x', '1' };
        *(PULONG)(ih + 4) = idx.N;
        st = Write(f, ih, 8, &at);
        if (NT_SUCCESS(st) && idx.N) st = Write(f, idx.B, idx.N, &at);
        Headers(&hdr, (ULONG)Ex.Done, samples, movi - 4, idx.N + 8, maxChunk);
        LARGE_INTEGER zero = { .QuadPart = 0 };
        if (NT_SUCCESS(st)) st = Write(f, hdr.B, hdr.N, &zero);
    }
done:
    if (f) ZwClose(f);
    if (Ex.Cancel && f) OfcDeleteFile(Ex.Path);
    if (!NT_SUCCESS(st) && !Ex.Cancel) {
        Ex.Failed = TRUE;
        _snprintf(Ex.Error, sizeof(Ex.Error), st == STATUS_DISK_FULL ? "The disk is full." : "The film couldn't be written (error %08lx).", st);
        if (f) OfcDeleteFile(Ex.Path);
    }
    if (s) GdiFreeSurface(s);
    if (px) ExFreePool(px);
    if (pcm) ExFreePool(pcm);
    if (hdr.B) ExFreePool(hdr.B);
    if (idx.B) ExFreePool(idx.B);
    DecodersFree(&ds);
    if (ds.Scratch) GdiFreeSurface(ds.Scratch);
    Ex.Finished = !Ex.Cancel && !Ex.Failed;
    Ex.Running = FALSE;
    PsTerminateSystemThread(STATUS_SUCCESS);
}

VOID ExportStart(VOID)
{
    /* the sound is decoded first, here: the thread only reads it */
    for (ULONG i = 0; i < MediaCount; i++) if (Media[i].HasAudio) MediaPcm(&Media[i]);
    Ex.Total = (LONG)((LONGLONG)FilmLen() * Ex.Fps / 1000);
    Ex.Done = 0;
    Ex.Cancel = Ex.Failed = Ex.Finished = FALSE;
    Ex.Error[0] = 0;
    Ex.Running = TRUE;
    Ex.Started = KeQueryTickCount();
    if (!NT_SUCCESS(PsCreateSystemThread(NULL, ExportThread, NULL, 8, "FilmExport"))) { Ex.Running = FALSE; Ex.Failed = TRUE; strcpy(Ex.Error, "The film couldn't be started."); }
}
