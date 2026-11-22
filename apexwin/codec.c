/*
 * codec.c - pictures and sound files for the apps: memory for the bundled
 * codecs, reading any picture (PNG, JPEG, GIF, BMP) and saving one by its
 * extension (PNG, JPEG, GIF, BMP). The GIF writer is ours: an adaptive
 * 256-colour palette (the most used colours) and LZW.
 */
#include "shell.h"
#include "fp_codec.h"

/* ------------------------------------------------------------ memory */
void *ShCodecAlloc(size_t n)
{
    if (!n) n = 1;
    return ExAllocatePoolWithTag(NonPagedPool, (SIZE_T)n, 'cedC');
}
void ShCodecFree(void *p) { if (p) ExFreePool(p); }
void *ShCodecRealloc(void *p, size_t oldn, size_t n)
{
    void *q = ShCodecAlloc(n);
    if (!q) return NULL;
    if (p) { memcpy(q, p, (SIZE_T)MIN(oldn, n)); ExFreePool(p); }
    return q;
}

/* ------------------------------------------------------------ reading */
BOOLEAN ShDecodePictureData(PVOID Data, ULONG Size, ApxImageInfo *Out)
{
    ShFpuEnable();
    return ApxDecodeImage(Data, (int)Size, Out) != 0;
}

BOOLEAN ShDecodePictureFile(PCWSTR Path, ApxImageInfo *Out)
{
    PVOID d;
    ULONG n;
    memset(Out, 0, sizeof(*Out));
    if (!NT_SUCCESS(IoReadWholeFile(Path, &d, &n))) return FALSE;
    BOOLEAN ok = ShDecodePictureData(d, n, Out);
    ExFreePool(d);
    if (!ok) DbgPrint("Codec: can't read %S (%s)\n", Path, ApxImageError());
    return ok;
}

VOID ShFreePicture(ApxImageInfo *I) { ApxFreeImage(I); }

BOOLEAN ShIsAudioFileName(PCWSTR Name)
{
    SIZE_T n = wcslen(Name);
    return n > 4 && (!_wcsicmp(Name + n - 4, L".wav") || !_wcsicmp(Name + n - 4, L".mp3"));
}

BOOLEAN ShIsPictureFileName(PCWSTR Name)
{
    static const PCWSTR ext[] = { L".bmp", L".png", L".jpg", L".jpeg", L".jpe", L".gif", L".webp", L".svg" };   /* WebP, SVG: Milestone 31 */
    SIZE_T n = wcslen(Name);
    for (ULONG i = 0; i < ARRAYSIZE(ext); i++) {
        SIZE_T e = wcslen(ext[i]);
        if (n > e && !_wcsicmp(Name + n - e, ext[i])) return TRUE;
    }
    return FALSE;
}

/* ------------------------------------------------------------ GIF writing */
typedef struct { PUCHAR Buf; ULONG Len, Cap; ULONG Bits, NBits; UCHAR Block[256]; ULONG BlockLen; } GIFW;

static VOID Put(GIFW *g, UCHAR b) { if (g->Len < g->Cap) g->Buf[g->Len] = b; g->Len++; }
static VOID FlushBlock(GIFW *g)
{
    if (!g->BlockLen) return;
    Put(g, (UCHAR)g->BlockLen);
    for (ULONG i = 0; i < g->BlockLen; i++) Put(g, g->Block[i]);
    g->BlockLen = 0;
}
static VOID PutCode(GIFW *g, ULONG Code, ULONG Size)
{
    g->Bits |= Code << g->NBits;
    g->NBits += Size;
    while (g->NBits >= 8) {
        g->Block[g->BlockLen++] = (UCHAR)g->Bits;
        if (g->BlockLen == 255) FlushBlock(g);
        g->Bits >>= 8;
        g->NBits -= 8;
    }
}

static PUCHAR EncodeGif(const ULONG *Argb, LONG W, LONG H, PULONG Len)
{
    PUCHAR idx = ExAllocatePoolWithTag(NonPagedPool, (SIZE_T)W * H, 'fiGC');
    /* LZW dictionary: (prefix code << 8 | byte) -> code, open addressing */
    const ULONG HS = 8192;
    PULONG keys = ExAllocatePoolWithTag(NonPagedPool, HS * 4, 'fiGC');
    PUSHORT vals = ExAllocatePoolWithTag(NonPagedPool, HS * 2, 'fiGC');
    GIFW g = { 0 };
    g.Cap = 1024 + (ULONG)(W * H) * 2;
    g.Buf = ExAllocatePoolWithTag(NonPagedPool, g.Cap, 'fiGC');
    if (!idx || !keys || !vals || !g.Buf) goto fail;
    /* an adaptive palette: the 256 most used colours (at 5 bits a channel), then the nearest for the rest */
    PULONG hist = ExAllocatePoolZero(NonPagedPool, 32768 * 4, 'fiGC');
    PUCHAR map = ExAllocatePoolWithTag(NonPagedPool, 32768, 'fiGC');
    ULONG pal[256], npal = 0;
    if (!hist || !map) { if (hist) ExFreePool(hist); if (map) ExFreePool(map); goto fail; }
    for (LONG i = 0; i < W * H; i++) { ULONG c = Argb[i]; hist[((GetR(c) >> 3) << 10) | ((GetG(c) >> 3) << 5) | (GetB(c) >> 3)]++; }
    while (npal < 256) {
        ULONG best = 0, bi = 0;
        for (ULONG i = 0; i < 32768; i++) if (hist[i] > best) { best = hist[i]; bi = i; }
        if (!best) break;
        pal[npal++] = bi;
        hist[bi] = 0;
        /* don't spend entries on near-duplicates */
        LONG r0 = (LONG)(bi >> 10), g0 = (LONG)((bi >> 5) & 31), b0 = (LONG)(bi & 31);
        for (LONG dr = -1; dr <= 1; dr++) for (LONG dg = -1; dg <= 1; dg++) for (LONG db = -1; db <= 1; db++) {
            LONG r = r0 + dr, g2 = g0 + dg, b2 = b0 + db;
            if (r >= 0 && r < 32 && g2 >= 0 && g2 < 32 && b2 >= 0 && b2 < 32 && npal > 64) hist[(r << 10) | (g2 << 5) | b2] = 0;
        }
    }
    if (!npal) pal[npal++] = 0;
    for (ULONG i = 0; i < 32768; i++) {
        LONG r = (LONG)(i >> 10), g2 = (LONG)((i >> 5) & 31), b2 = (LONG)(i & 31), bd = 0x7FFFFFFF;
        UCHAR bk = 0;
        for (ULONG k = 0; k < npal; k++) {
            LONG dr = r - (LONG)(pal[k] >> 10), dg = g2 - (LONG)((pal[k] >> 5) & 31), db = b2 - (LONG)(pal[k] & 31);
            LONG d = dr * dr * 3 + dg * dg * 4 + db * db * 2;
            if (d < bd) { bd = d; bk = (UCHAR)k; if (!d) break; }
        }
        map[i] = bk;
    }
    for (LONG i = 0; i < W * H; i++) { ULONG c = Argb[i]; idx[i] = map[((GetR(c) >> 3) << 10) | ((GetG(c) >> 3) << 5) | (GetB(c) >> 3)]; }
    ExFreePool(hist);
    ExFreePool(map);
    /* header, logical screen, palette */
    static const UCHAR hdr[] = "GIF89a";
    for (int i = 0; i < 6; i++) Put(&g, hdr[i]);
    Put(&g, (UCHAR)W); Put(&g, (UCHAR)(W >> 8)); Put(&g, (UCHAR)H); Put(&g, (UCHAR)(H >> 8));
    Put(&g, 0xF7); Put(&g, 0); Put(&g, 0);
    for (ULONG i = 0; i < 256; i++) {
        ULONG c = i < npal ? pal[i] : 0;
        Put(&g, (UCHAR)((c >> 10) * 255 / 31)); Put(&g, (UCHAR)(((c >> 5) & 31) * 255 / 31)); Put(&g, (UCHAR)((c & 31) * 255 / 31));
    }
    Put(&g, 0x2C); for (int i = 0; i < 4; i++) Put(&g, 0);
    Put(&g, (UCHAR)W); Put(&g, (UCHAR)(W >> 8)); Put(&g, (UCHAR)H); Put(&g, (UCHAR)(H >> 8));
    Put(&g, 0);
    Put(&g, 8);                                            /* LZW minimum code size */
    ULONG clear = 256, eoi = 257, next = 258, size = 9;
    memset(keys, 0xFF, HS * 4);
    PutCode(&g, clear, size);
    ULONG cur = idx[0];
    for (LONG i = 1; i < W * H; i++) {
        UCHAR k = idx[i];
        ULONG key = (cur << 8) | k, h = (key * 2654435761u) >> 19;
        while (keys[h] != 0xFFFFFFFF && keys[h] != key) h = (h + 1) & (HS - 1);
        if (keys[h] == key) { cur = vals[h]; continue; }
        PutCode(&g, cur, size);
        if (next < 4096) {
            keys[h] = key; vals[h] = (USHORT)next;
            if (next == (1u << size) && size < 12) size++;
            next++;
        } else {                                           /* the table is full: start again */
            PutCode(&g, clear, size);
            memset(keys, 0xFF, HS * 4);
            next = 258; size = 9;
        }
        cur = k;
    }
    PutCode(&g, cur, size);
    PutCode(&g, eoi, size);
    if (g.NBits) { g.Block[g.BlockLen++] = (UCHAR)g.Bits; g.NBits = 0; }
    FlushBlock(&g);
    Put(&g, 0);
    Put(&g, 0x3B);
    if (g.Len > g.Cap) goto fail;
    ExFreePool(idx); ExFreePool(keys); ExFreePool(vals);
    *Len = g.Len;
    return g.Buf;
fail:
    if (idx) ExFreePool(idx);
    if (keys) ExFreePool(keys);
    if (vals) ExFreePool(vals);
    if (g.Buf) ExFreePool(g.Buf);
    return NULL;
}

/* ------------------------------------------------------------ BMP writing */
static PUCHAR EncodeBmp(const ULONG *Argb, LONG W, LONG H, PULONG Len)
{
    ULONG stride = (ULONG)ALIGN_UP(W * 3, 4), size = 54 + stride * H;
    PUCHAR b = ExAllocatePoolZero(NonPagedPool, size, 'pmBC');
    if (!b) return NULL;
    b[0] = 'B'; b[1] = 'M';
    *(PULONG)(b + 2) = size; *(PULONG)(b + 10) = 54; *(PULONG)(b + 14) = 40;
    *(PLONG)(b + 18) = W; *(PLONG)(b + 22) = H; *(PUSHORT)(b + 26) = 1; *(PUSHORT)(b + 28) = 24;
    *(PULONG)(b + 34) = stride * H; *(PULONG)(b + 38) = 2835; *(PULONG)(b + 42) = 2835;
    for (LONG y = 0; y < H; y++) {
        PUCHAR row = b + 54 + (ULONG)(H - 1 - y) * stride;
        for (LONG x = 0; x < W; x++) { ULONG c = Argb[y * W + x]; row[x * 3] = (UCHAR)GetB(c); row[x * 3 + 1] = (UCHAR)GetG(c); row[x * 3 + 2] = (UCHAR)GetR(c); }
    }
    *Len = size;
    return b;
}

static BOOLEAN EndsWith(PCWSTR P, PCWSTR E) { SIZE_T n = wcslen(P), e = wcslen(E); return n > e && !_wcsicmp(P + n - e, E); }

/* save a surface; the file name's extension picks the format (anything else: PNG) */
NTSTATUS ShSavePicture(PCWSTR Path, PSURFACE S)
{
    LONG w = S->Width, h = S->Height;
    PULONG px = ExAllocatePoolWithTag(NonPagedPool, (SIZE_T)w * h * 4, 'xpSC');
    if (!px) return STATUS_INSUFFICIENT_RESOURCES;
    for (LONG y = 0; y < h; y++) memcpy(px + y * w, S->Bits + y * S->Stride, (SIZE_T)w * 4);
    PUCHAR out = NULL;
    ULONG len = 0;
    BOOLEAN ours = TRUE;
    ShFpuEnable();
    if (EndsWith(Path, L".bmp")) out = EncodeBmp(px, w, h, &len);
    else if (EndsWith(Path, L".gif")) out = EncodeGif(px, w, h, &len);
    else if (EndsWith(Path, L".jpg") || EndsWith(Path, L".jpeg") || EndsWith(Path, L".jpe")) {
        int l = 0; out = ApxEncodeJpg((const unsigned int *)px, w, h, 90, &l); len = (ULONG)l; ours = FALSE;
    } else { int l = 0; out = ApxEncodePng((const unsigned int *)px, w, h, &l); len = (ULONG)l; ours = FALSE; }
    ExFreePool(px);
    if (!out) return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS st = IoWriteWholeFile(Path, out, len);
    if (ours) ExFreePool(out); else ShCodecFree(out);
    return st;
}
