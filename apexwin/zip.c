/*
 * zip.c - .zip archives (Milestone 33), for ApexZIP and File Explorer's compressed folders.
 *
 *  - Reading: the central directory (ZIP64 too), entries stored or deflated, CRC-checked;
 *    extracting a file, or everything under a folder, with the folders made on the way.
 *  - Writing: a new archive written as it goes - each file deflated in 1 MB pieces with a
 *    32 KB window carried across (so big files never need to fit in memory), entries copied
 *    unchanged from another archive (adding to or deleting from an archive rebuilds it).
 *  - The deflater (RFC 1951) is ApexOS's own: hash chains with one-step lazy matching, and for
 *    each block whichever of dynamic Huffman, fixed Huffman or stored is smallest.
 */
#include "shell.h"
#include "inflate.h"

#define ZTAG 'piZA'
static PVOID ZAlloc(SIZE_T n) { return ExAllocatePoolWithTag(NonPagedPool, n, ZTAG); }

/* ================================================================ CRC-32 */
static ULONG CrcTable[256];
ULONG ApxCrc32(ULONG Crc, const VOID *Data, ULONG Length)
{
    if (!CrcTable[1]) {
        for (ULONG i = 0; i < 256; i++) {
            ULONG c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            CrcTable[i] = c;
        }
    }
    const UCHAR *p = Data;
    Crc = ~Crc;
    while (Length--) Crc = CrcTable[(Crc ^ *p++) & 0xFF] ^ (Crc >> 8);
    return ~Crc;
}

ULONG ShUtf8ToUtf16(PWCHAR Out, ULONG OutChars, PCSTR In, ULONG InBytes)
{
    ULONG n = 0, i = 0;
    const UCHAR *s = (const UCHAR *)In;
    while (i < InBytes && s[i] && n + 1 < OutChars) {
        ULONG c = s[i], extra = 0;
        if (c >= 0xF0 && i + 3 < InBytes + 1) { c &= 7; extra = 3; }
        else if (c >= 0xE0) { c &= 15; extra = 2; }
        else if (c >= 0xC0) { c &= 31; extra = 1; }
        else if (c >= 0x80) { c = 0xFFFD; }
        i++;
        while (extra && i < InBytes && (s[i] & 0xC0) == 0x80) { c = (c << 6) | (s[i] & 63); i++; extra--; }
        if (extra) c = 0xFFFD;
        if (c >= 0x10000) {
            if (n + 2 >= OutChars) break;
            c -= 0x10000;
            Out[n++] = (WCHAR)(0xD800 + (c >> 10));
            Out[n++] = (WCHAR)(0xDC00 + (c & 1023));
        } else Out[n++] = (WCHAR)c;
    }
    if (OutChars) Out[n] = 0;
    return n;
}

/* ================================================================ the deflater */
#define WSIZE       32768
#define WMASK       (WSIZE - 1)
#define HSIZE       32768
#define MIN_MATCH   3
#define MAX_MATCH   258
#define MAX_DIST    (WSIZE - MAX_MATCH - 4)
#define SYM_MAX     16384
#define CHUNK       (1024 * 1024)

static const USHORT LenBase[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
static const UCHAR LenExtra[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
static const USHORT DistBase[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073,
                                     4097, 6145, 8193, 12289, 16385, 24577 };
static const UCHAR DistExtra[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };
static const UCHAR ClOrder[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };

static UCHAR LenCode[MAX_MATCH + 1];                 /* match length -> 0..28 */
static int DistCode(ULONG d) { int c = 0; while (c < 29 && DistBase[c + 1] <= d) c++; return c; }

typedef struct _DEFL {
    /* the input: [history (up to WSIZE) | this piece] */
    PUCHAR Buf;
    ULONG BufLen;                   /* bytes in Buf */
    ULONG Base;                     /* the stream position of Buf[0] */
    ULONG Head[HSIZE];              /* stream position + 1 of the latest string with this hash */
    ULONG Prev[WSIZE];
    ULONG Chain, Nice;
    /* the block being gathered */
    USHORT Lit[SYM_MAX];            /* a byte, or 256 + match length */
    USHORT Dist[SYM_MAX];           /* 0 for a byte */
    ULONG Syms;
    ULONG BlockFrom;                /* the stream position the block starts at */
    /* the output */
    ULONGLONG BitBuf;
    ULONG BitCount;
    PUCHAR Out;
    ULONG OutLen, OutCap;
    BOOLEAN Failed;
} DEFL;

static VOID OutByte(DEFL *d, UCHAR b)
{
    if (d->OutLen == d->OutCap) {
        ULONG cap = d->OutCap ? d->OutCap * 2 : 65536;
        PUCHAR n = ZAlloc(cap);
        if (!n) { d->Failed = TRUE; return; }
        if (d->Out) { memcpy(n, d->Out, d->OutLen); ExFreePool(d->Out); }
        d->Out = n;
        d->OutCap = cap;
    }
    d->Out[d->OutLen++] = b;
}
static VOID PutBits(DEFL *d, ULONG Value, ULONG Count)
{
    d->BitBuf |= (ULONGLONG)Value << d->BitCount;
    d->BitCount += Count;
    while (d->BitCount >= 8) { OutByte(d, (UCHAR)d->BitBuf); d->BitBuf >>= 8; d->BitCount -= 8; }
}
static VOID AlignByte(DEFL *d) { if (d->BitCount) PutBits(d, 0, 8 - d->BitCount); }

/* code lengths for Freq (n symbols), none longer than Limit, and a complete code (at least 2 used) */
static VOID BuildLengths(ULONG *Freq, ULONG n, ULONG Limit, UCHAR *Len)
{
    ULONG used = 0;
    for (ULONG i = 0; i < n; i++) if (Freq[i]) used++;
    if (used < 2) { for (ULONG i = 0; i < n && used < 2; i++) if (!Freq[i]) { Freq[i] = 1; used++; } }
    /* Huffman: repeatedly join the two lightest */
    static ULONG w[640];
    static SHORT parent[640];
    static UCHAR live[640];
    ULONG nodes = n;
    for (ULONG i = 0; i < n; i++) { w[i] = Freq[i]; parent[i] = -1; live[i] = Freq[i] != 0; }
    for (;;) {
        LONG a = -1, b = -1;
        for (ULONG i = 0; i < nodes; i++) {
            if (!live[i]) continue;
            if (a < 0 || w[i] < w[a]) { b = a; a = (LONG)i; }
            else if (b < 0 || w[i] < w[b]) b = (LONG)i;
        }
        if (b < 0) break;
        w[nodes] = w[a] + w[b];
        parent[nodes] = -1;
        live[nodes] = 1;
        parent[a] = parent[b] = (SHORT)nodes;
        live[a] = live[b] = 0;
        nodes++;
    }
    for (ULONG i = 0; i < n; i++) {
        Len[i] = 0;
        if (!Freq[i]) continue;
        ULONG depth = 0;
        for (LONG k = (LONG)i; parent[k] >= 0; k = parent[k]) depth++;
        Len[i] = (UCHAR)MIN(depth, 255u);
    }
    /* too long: clamp, then lengthen the longest short codes until the code fits */
    ULONG full = 1u << Limit, kraft = 0;
    for (ULONG i = 0; i < n; i++) if (Len[i]) { if (Len[i] > Limit) Len[i] = (UCHAR)Limit; kraft += 1u << (Limit - Len[i]); }
    while (kraft > full) {
        LONG pick = -1;
        for (ULONG i = 0; i < n; i++) if (Len[i] && Len[i] < Limit && (pick < 0 || Len[i] > Len[pick])) pick = (LONG)i;
        if (pick < 0) break;
        kraft -= 1u << (Limit - Len[pick] - 1);
        Len[pick]++;
    }
    while (kraft < full) {                              /* and use up what's left, so the code is complete */
        LONG pick = -1;
        for (ULONG i = 0; i < n; i++)
            if (Len[i] > 1 && kraft + (1u << (Limit - Len[i])) <= full && (pick < 0 || Len[i] > Len[pick])) pick = (LONG)i;
        if (pick < 0) break;
        kraft += 1u << (Limit - Len[pick]);
        Len[pick]--;
    }
}

/* canonical codes, bit-reversed for writing */
static VOID MakeCodes(const UCHAR *Len, ULONG n, USHORT *Code)
{
    USHORT count[16] = { 0 }, next[16];
    for (ULONG i = 0; i < n; i++) count[Len[i]]++;
    count[0] = 0;
    USHORT c = 0;
    for (int b = 1; b < 16; b++) { c = (USHORT)((c + count[b - 1]) << 1); next[b] = c; }
    for (ULONG i = 0; i < n; i++) {
        if (!Len[i]) { Code[i] = 0; continue; }
        USHORT v = next[Len[i]]++, r = 0;
        for (int k = 0; k < Len[i]; k++) { r = (USHORT)((r << 1) | (v & 1)); v >>= 1; }
        Code[i] = r;
    }
}

static VOID FixedLengths(UCHAR *Lit, UCHAR *Dst)
{
    for (int i = 0; i < 288; i++) Lit[i] = (UCHAR)(i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8);
    for (int i = 0; i < 30; i++) Dst[i] = 5;
}

/* the run-length coding of the code lengths: (symbol, extra) pairs */
static ULONG RleLengths(const UCHAR *L, ULONG n, UCHAR *Sym, UCHAR *Extra)
{
    ULONG out = 0;
    for (ULONG i = 0; i < n;) {
        UCHAR v = L[i];
        ULONG run = 1;
        while (i + run < n && L[i + run] == v) run++;
        if (v == 0 && run >= 3) {
            ULONG r = MIN(run, 138u);
            if (r >= 11) { Sym[out] = 18; Extra[out++] = (UCHAR)(r - 11); }
            else { Sym[out] = 17; Extra[out++] = (UCHAR)(r - 3); }
            i += r;
        } else if (v != 0 && run >= 4) {
            Sym[out] = v; Extra[out++] = 0;
            ULONG r = MIN(run - 1, 6u);
            Sym[out] = 16; Extra[out++] = (UCHAR)(r - 3);
            i += 1 + r;
        } else { Sym[out] = v; Extra[out++] = 0; i++; }
    }
    return out;
}

static VOID WriteSymbols(DEFL *d, const UCHAR *LL, const USHORT *LC, const UCHAR *DL, const USHORT *DC)
{
    for (ULONG i = 0; i < d->Syms; i++) {
        USHORT s = d->Lit[i];
        if (!d->Dist[i]) { PutBits(d, LC[s], LL[s]); continue; }
        ULONG len = s - 256, lc = LenCode[len], dist = d->Dist[i];
        PutBits(d, LC[257 + lc], LL[257 + lc]);
        if (LenExtra[lc]) PutBits(d, len - LenBase[lc], LenExtra[lc]);
        int dc = DistCode(dist);
        PutBits(d, DC[dc], DL[dc]);
        if (DistExtra[dc]) PutBits(d, dist - DistBase[dc], DistExtra[dc]);
    }
    PutBits(d, LC[256], LL[256]);
}

/* the gathered symbols as one block, in whichever form is smallest; Upto: the stream position it ends at */
static VOID FlushBlock(DEFL *d, ULONG Upto, BOOLEAN Last)
{
    ULONG lf[286] = { 0 }, df[30] = { 0 };
    for (ULONG i = 0; i < d->Syms; i++) {
        if (!d->Dist[i]) lf[d->Lit[i]]++;
        else { lf[257 + LenCode[d->Lit[i] - 256]]++; df[DistCode(d->Dist[i])]++; }
    }
    lf[256] = 1;
    /* dynamic */
    UCHAR ll[286], dl[30], cl[19], rs[316], re[316];
    BuildLengths(lf, 286, 15, ll);
    BuildLengths(df, 30, 15, dl);
    ULONG hlit = 286, hdist = 30;
    while (hlit > 257 && !ll[hlit - 1]) hlit--;
    while (hdist > 1 && !dl[hdist - 1]) hdist--;
    UCHAR all[316];
    memcpy(all, ll, hlit);
    memcpy(all + hlit, dl, hdist);
    ULONG rn = RleLengths(all, hlit + hdist, rs, re);
    ULONG cf[19] = { 0 };
    for (ULONG i = 0; i < rn; i++) cf[rs[i]]++;
    BuildLengths(cf, 19, 7, cl);
    ULONG hclen = 19;
    while (hclen > 4 && !cl[ClOrder[hclen - 1]]) hclen--;
    /* sizes in bits */
    ULONGLONG dyn = 3 + 5 + 5 + 4 + hclen * 3, fix = 3;
    for (ULONG i = 0; i < rn; i++) dyn += cl[rs[i]] + (rs[i] == 16 ? 2 : rs[i] == 17 ? 3 : rs[i] == 18 ? 7 : 0);
    UCHAR fl[288], fd[30];
    FixedLengths(fl, fd);
    for (ULONG i = 0; i < 286; i++) if (lf[i]) {
        ULONG extra = i >= 257 ? LenExtra[i - 257] : 0;
        dyn += (ULONGLONG)lf[i] * (ll[i] + extra);
        fix += (ULONGLONG)lf[i] * (fl[i] + extra);
    }
    for (ULONG i = 0; i < 30; i++) if (df[i]) { dyn += (ULONGLONG)df[i] * (dl[i] + DistExtra[i]); fix += (ULONGLONG)df[i] * (5 + DistExtra[i]); }
    ULONG rawLen = Upto - d->BlockFrom;
    ULONGLONG stored = ((ULONGLONG)rawLen + (rawLen / 65535 + 1) * 5) * 8 + 8;
    BOOLEAN canStore = d->BlockFrom >= d->Base;                       /* the bytes are still in the buffer */
    if (canStore && stored <= dyn && stored <= fix) {
        PUCHAR p = d->Buf + (d->BlockFrom - d->Base);
        do {
            ULONG n = MIN(rawLen, 65535u);
            rawLen -= n;
            PutBits(d, (Last && !rawLen) ? 1 : 0, 1);
            PutBits(d, 0, 2);
            AlignByte(d);
            OutByte(d, (UCHAR)n); OutByte(d, (UCHAR)(n >> 8));
            OutByte(d, (UCHAR)~n); OutByte(d, (UCHAR)(~n >> 8));
            for (ULONG i = 0; i < n; i++) OutByte(d, p[i]);
            p += n;
        } while (rawLen);
    } else if (fix <= dyn) {
        USHORT fc[288], dc[30];
        MakeCodes(fl, 288, fc);
        MakeCodes(fd, 30, dc);
        PutBits(d, Last, 1);
        PutBits(d, 1, 2);
        WriteSymbols(d, fl, fc, fd, dc);
    } else {
        USHORT lc[286], dc[30], cc[19];
        MakeCodes(ll, 286, lc);
        MakeCodes(dl, 30, dc);
        MakeCodes(cl, 19, cc);
        PutBits(d, Last, 1);
        PutBits(d, 2, 2);
        PutBits(d, hlit - 257, 5);
        PutBits(d, hdist - 1, 5);
        PutBits(d, hclen - 4, 4);
        for (ULONG i = 0; i < hclen; i++) PutBits(d, cl[ClOrder[i]], 3);
        for (ULONG i = 0; i < rn; i++) {
            PutBits(d, cc[rs[i]], cl[rs[i]]);
            if (rs[i] == 16) PutBits(d, re[i], 2);
            else if (rs[i] == 17) PutBits(d, re[i], 3);
            else if (rs[i] == 18) PutBits(d, re[i], 7);
        }
        WriteSymbols(d, ll, lc, dl, dc);
    }
    d->Syms = 0;
    d->BlockFrom = Upto;
}

static DEFL *DeflNew(int Level)
{
    if (!LenCode[3]) for (int c = 0; c < 29; c++) for (int l = LenBase[c]; l < (c < 28 ? LenBase[c + 1] : 259); l++) LenCode[l] = (UCHAR)c;
    LenCode[258] = 28;
    DEFL *d = ExAllocatePoolZero(NonPagedPool, sizeof(DEFL), ZTAG);
    if (!d) return NULL;
    d->Buf = ZAlloc(WSIZE + CHUNK);
    if (!d->Buf) { ExFreePool(d); return NULL; }
    static const USHORT chains[10] = { 0, 4, 8, 16, 32, 64, 128, 256, 512, 2048 };
    static const USHORT nices[10] = { 0, 16, 32, 64, 96, 128, 160, 200, 258, 258 };
    if (Level < 1) Level = 1;
    if (Level > 9) Level = 9;
    d->Chain = chains[Level];
    d->Nice = nices[Level];
    return d;
}

static VOID DeflFree(DEFL *d)
{
    if (!d) return;
    if (d->Buf) ExFreePool(d->Buf);
    if (d->Out) ExFreePool(d->Out);
    ExFreePool(d);
}

static __inline ULONG Hash3(const UCHAR *p) { return (((ULONG)p[0] << 10) ^ ((ULONG)p[1] << 5) ^ p[2]) & (HSIZE - 1); }

static VOID Insert(DEFL *d, ULONG Pos)               /* stream position; needs 3 bytes there */
{
    ULONG h = Hash3(d->Buf + (Pos - d->Base));
    d->Prev[Pos & WMASK] = d->Head[h];
    d->Head[h] = Pos + 1;
}

static ULONG LongestMatch(DEFL *d, ULONG Pos, ULONG End, ULONG Have, PULONG Dist)
{
    PUCHAR buf = d->Buf - d->Base;                    /* indexed by stream position */
    ULONG maxLen = MIN(End - Pos, (ULONG)MAX_MATCH), best = Have, chain = d->Chain;
    if (maxLen < MIN_MATCH) return 0;
    ULONG cand = d->Prev[Pos & WMASK];
    if (Have >= d->Nice) chain >>= 2;
    while (cand && chain--) {
        ULONG c = cand - 1;
        if (c >= Pos || Pos - c > MAX_DIST || c < d->Base) break;
        if (buf[c + best] == buf[Pos + best] && buf[c] == buf[Pos] && buf[c + 1] == buf[Pos + 1]) {
            ULONG l = 2;
            while (l < maxLen && buf[c + l] == buf[Pos + l]) l++;
            if (l > best) { best = l; *Dist = Pos - c; if (l >= d->Nice || l >= maxLen) break; }
        }
        ULONG nx = d->Prev[c & WMASK];
        if (nx && nx - 1 >= c) break;                  /* stale: wrapped round the window */
        cand = nx;
    }
    return best > Have ? best : 0;
}

static VOID Sym(DEFL *d, ULONG Lit, ULONG Dist, ULONG Pos)
{
    d->Lit[d->Syms] = (USHORT)Lit;
    d->Dist[d->Syms] = (USHORT)Dist;
    if (++d->Syms == SYM_MAX) FlushBlock(d, Pos, FALSE);
}

/* the bytes Buf[From - Base .. BufLen) are new: compress them (Last: nothing comes after) */
static VOID DeflRun(DEFL *d, ULONG From, BOOLEAN Last)
{
    ULONG end = d->Base + d->BufLen;
    PUCHAR buf = d->Buf - d->Base;
    ULONG pos = From, prevLen = 0, prevDist = 0;
    BOOLEAN pending = FALSE;
    while (pos < end) {
        ULONG len = 0, dist = 0;
        if (pos + MIN_MATCH <= end) {
            Insert(d, pos);
            if (prevLen < d->Nice) len = LongestMatch(d, pos, end, prevLen >= MIN_MATCH ? prevLen : MIN_MATCH - 1, &dist);
            if (len == MIN_MATCH && dist > 4096) len = 0;               /* a far 3-byte match costs more than it saves */
        }
        if (pending && prevLen >= MIN_MATCH && len <= prevLen) {
            /* the match found at pos - 1 is the better one */
            ULONG start = pos - 1, stop = start + prevLen;
            Sym(d, 256 + prevLen, prevDist, start);
            for (ULONG p = pos + 1; p < stop; p++) if (p + MIN_MATCH <= end) Insert(d, p);
            pos = stop;
            pending = FALSE;
            prevLen = 0;
            continue;
        }
        if (pending) Sym(d, buf[pos - 1], 0, pos - 1);
        pending = TRUE;
        prevLen = len;
        prevDist = dist;
        pos++;
    }
    if (pending) {
        if (prevLen >= MIN_MATCH) Sym(d, 256 + prevLen, prevDist, end - 1);
        else Sym(d, buf[end - 1], 0, end - 1);
    }
    FlushBlock(d, end, Last);
    if (Last) AlignByte(d);
}

/* make room for the next piece: keep the last WSIZE bytes as history */
static VOID DeflSlide(DEFL *d)
{
    if (d->BufLen <= WSIZE) return;
    ULONG drop = d->BufLen - WSIZE;
    memmove(d->Buf, d->Buf + drop, WSIZE);
    d->Base += drop;
    d->BufLen = WSIZE;
}

PUCHAR ApxDeflate(const UCHAR *Data, ULONG Length, int Level, PULONG OutLength)
{
    DEFL *d = DeflNew(Level);
    if (!d) return NULL;
    ULONG done = 0;
    do {
        DeflSlide(d);
        ULONG n = MIN(Length - done, (ULONG)CHUNK);
        memcpy(d->Buf + d->BufLen, Data + done, n);
        ULONG from = d->Base + d->BufLen;
        d->BufLen += n;
        done += n;
        DeflRun(d, from, done == Length);
    } while (done < Length && !d->Failed);
    PUCHAR out = d->Failed ? NULL : d->Out;
    *OutLength = d->OutLen;
    if (out) d->Out = NULL;
    DeflFree(d);
    return out;
}

/* ================================================================ reading archives */
static USHORT G16(const UCHAR *p) { return (USHORT)(p[0] | p[1] << 8); }
static ULONG G32(const UCHAR *p) { return p[0] | p[1] << 8 | p[2] << 16 | (ULONG)p[3] << 24; }
static ULONGLONG G64(const UCHAR *p) { return G32(p) | (ULONGLONG)G32(p + 4) << 32; }

static NTSTATUS ReadAt(HANDLE h, ULONGLONG Off, PVOID Buf, ULONG Len)
{
    LARGE_INTEGER at = { .QuadPart = (LONGLONG)Off };
    ULONG got = 0;
    NTSTATUS st = ZwReadFile(h, Buf, Len, &at, &got);
    if (NT_SUCCESS(st) && got != Len) st = STATUS_END_OF_FILE;
    return st;
}

static VOID DosToTime(USHORT Time, USHORT Date, PLARGE_INTEGER Out)
{
    TIME_FIELDS t = { 0 };
    t.Year = (SHORT)(1980 + (Date >> 9));
    t.Month = (SHORT)MAX((Date >> 5) & 15, 1);
    t.Day = (SHORT)MAX(Date & 31, 1);
    t.Hour = (SHORT)(Time >> 11);
    t.Minute = (SHORT)((Time >> 5) & 63);
    t.Second = (SHORT)((Time & 31) * 2);
    if (!RtlTimeFieldsToTime(&t, Out)) Out->QuadPart = 0;
}

static VOID TimeToDos(PLARGE_INTEGER In, PUSHORT Time, PUSHORT Date)
{
    TIME_FIELDS t;
    LARGE_INTEGER now;
    if (!In || !In->QuadPart) { KeQuerySystemTime(&now); In = &now; }
    RtlTimeToTimeFields(In, &t);
    if (t.Year < 1980) { t.Year = 1980; t.Month = 1; t.Day = 1; }
    *Time = (USHORT)(t.Hour << 11 | t.Minute << 5 | t.Second / 2);
    *Date = (USHORT)((t.Year - 1980) << 9 | t.Month << 5 | t.Day);
}

/* names in old archives are in the DOS code page: the common accented letters, as UTF-8 */
static VOID Cp437ToUtf8(const UCHAR *In, ULONG Len, PCHAR Out, ULONG Size)
{
    static const USHORT hi[128] = {
        0xC7, 0xFC, 0xE9, 0xE2, 0xE4, 0xE0, 0xE5, 0xE7, 0xEA, 0xEB, 0xE8, 0xEF, 0xEE, 0xEC, 0xC4, 0xC5,
        0xC9, 0xE6, 0xC6, 0xF4, 0xF6, 0xF2, 0xFB, 0xF9, 0xFF, 0xD6, 0xDC, 0xA2, 0xA3, 0xA5, 0x20A7, 0x192,
        0xE1, 0xED, 0xF3, 0xFA, 0xF1, 0xD1, 0xAA, 0xBA, 0xBF, 0x2310, 0xAC, 0xBD, 0xBC, 0xA1, 0xAB, 0xBB };
    ULONG o = 0;
    for (ULONG i = 0; i < Len && o + 4 < Size; i++) {
        ULONG c = In[i];
        if (c >= 0x80) c = hi[c - 0x80] ? hi[c - 0x80] : '_';
        if (c < 0x80) Out[o++] = (CHAR)c;
        else if (c < 0x800) { Out[o++] = (CHAR)(0xC0 | c >> 6); Out[o++] = (CHAR)(0x80 | (c & 63)); }
        else { Out[o++] = (CHAR)(0xE0 | c >> 12); Out[o++] = (CHAR)(0x80 | ((c >> 6) & 63)); Out[o++] = (CHAR)(0x80 | (c & 63)); }
    }
    Out[o] = 0;
}

VOID ZipClose(PAPX_ZIP Zip)
{
    if (!Zip) return;
    if (Zip->File) ZwClose(Zip->File);
    if (Zip->Entries) ExFreePool(Zip->Entries);
    ExFreePool(Zip);
}

NTSTATUS ZipOpen(PCWSTR Path, PAPX_ZIP *Out)
{
    *Out = NULL;
    PAPX_ZIP z = ExAllocatePoolZero(NonPagedPool, sizeof(APX_ZIP), ZTAG);
    if (!z) return STATUS_NO_MEMORY;
    wcsncpy(z->Path, Path, 259);
    NTSTATUS st = ZwOpenFile(&z->File, Path, FILE_NON_DIRECTORY_FILE);
    if (!NT_SUCCESS(st)) { z->File = NULL; ZipClose(z); return st; }
    FILE_STANDARD_INFORMATION si;
    st = ZwQueryInformationFile(z->File, &si, sizeof(si), FileStandardInformation);
    if (!NT_SUCCESS(st)) { ZipClose(z); return st; }
    z->FileSize = (ULONGLONG)si.EndOfFile.QuadPart;
    if (z->FileSize < 22) { ZipClose(z); return STATUS_FILE_CORRUPT_ERROR; }
    /* the end record is in the last 64 KB + 22 bytes (after the comment) */
    ULONG tail = (ULONG)MIN(z->FileSize, 65557ull);
    PUCHAR t = ZAlloc(tail);
    if (!t) { ZipClose(z); return STATUS_NO_MEMORY; }
    st = ReadAt(z->File, z->FileSize - tail, t, tail);
    LONG e = -1;
    if (NT_SUCCESS(st)) for (LONG i = (LONG)tail - 22; i >= 0; i--) if (G32(t + i) == 0x06054B50) { e = i; break; }
    if (e < 0) { ExFreePool(t); ZipClose(z); return NT_SUCCESS(st) ? STATUS_FILE_CORRUPT_ERROR : st; }
    ULONGLONG count = G16(t + e + 10), cdSize = G32(t + e + 12), cdOff = G32(t + e + 16);
    ULONG clen = MIN((ULONG)G16(t + e + 20), (ULONG)(tail - e - 22));
    clen = MIN(clen, (ULONG)sizeof(z->Comment) - 1);
    memcpy(z->Comment, t + e + 22, clen);
    z->Comment[clen] = 0;
    ULONGLONG endAt = z->FileSize - tail + (ULONG)e;
    /* ZIP64: the locator sits just in front */
    if ((count == 0xFFFF || cdOff == 0xFFFFFFFF || cdSize == 0xFFFFFFFF) && e >= 20 && G32(t + e - 20) == 0x07064B50) {
        UCHAR r[56];
        ULONGLONG at = G64(t + e - 20 + 8);
        if (NT_SUCCESS(ReadAt(z->File, at, r, sizeof(r))) && G32(r) == 0x06064B50) {
            count = G64(r + 32); cdSize = G64(r + 40); cdOff = G64(r + 48);
            endAt = at;
        }
    }
    ExFreePool(t);
    /* a self-extractor or something in front: the directory is where it says, shifted */
    ULONGLONG shift = endAt >= cdOff + cdSize ? endAt - cdOff - cdSize : 0;
    cdOff += shift;
    if (cdSize > 64ull * 1024 * 1024 || count > 65535 * 16 || cdOff + cdSize > z->FileSize) { ZipClose(z); return STATUS_FILE_CORRUPT_ERROR; }
    PUCHAR cd = ZAlloc((SIZE_T)cdSize + 1);
    z->Entries = ExAllocatePoolZero(NonPagedPool, sizeof(APX_ZIP_ENTRY) * (SIZE_T)MAX(count, 1ull), ZTAG);
    if (!cd || !z->Entries) { if (cd) ExFreePool(cd); ZipClose(z); return STATUS_NO_MEMORY; }
    st = ReadAt(z->File, cdOff, cd, (ULONG)cdSize);
    if (!NT_SUCCESS(st)) { ExFreePool(cd); ZipClose(z); return st; }
    ULONG p = 0;
    for (ULONGLONG i = 0; i < count && p + 46 <= cdSize; i++) {
        const UCHAR *h = cd + p;
        if (G32(h) != 0x02014B50) break;
        APX_ZIP_ENTRY *en = &z->Entries[z->Count];
        en->Flags = G16(h + 8);
        en->Method = G16(h + 10);
        en->DosTime = G16(h + 12);
        en->DosDate = G16(h + 14);
        DosToTime(en->DosTime, en->DosDate, &en->Mtime);
        en->Crc = G32(h + 16);
        en->Packed = G32(h + 20);
        en->Size = G32(h + 24);
        ULONG nl = G16(h + 28), xl = G16(h + 30), cl = G16(h + 32);
        ULONG attr = G32(h + 38);
        en->Offset = G32(h + 42);
        if (p + 46 + nl + xl + cl > cdSize) break;
        if (en->Flags & 0x800) {
            ULONG n = MIN(nl, (ULONG)sizeof(en->Name) - 1);
            memcpy(en->Name, h + 46, n);
            en->Name[n] = 0;
        } else Cp437ToUtf8(h + 46, nl, en->Name, sizeof(en->Name));
        for (PCHAR c = en->Name; *c; c++) if (*c == '\\') *c = '/';
        /* ZIP64 sizes and offset, in the extra field, for the ones that didn't fit */
        for (ULONG x = 0; x + 4 <= xl;) {
            const UCHAR *f = h + 46 + nl + x;
            ULONG id = G16(f), sz = G16(f + 2), q = 4;
            if (id == 1) {
                if (en->Size == 0xFFFFFFFF && q + 8 <= sz + 4) { en->Size = G64(f + q); q += 8; }
                if (en->Packed == 0xFFFFFFFF && q + 8 <= sz + 4) { en->Packed = G64(f + q); q += 8; }
                if (en->Offset == 0xFFFFFFFF && q + 8 <= sz + 4) { en->Offset = G64(f + q); q += 8; }
            }
            x += 4 + sz;
        }
        en->Offset += shift;
        ULONG n = (ULONG)strlen(en->Name);
        en->Dir = (n && en->Name[n - 1] == '/') || (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (en->Dir && n && en->Name[n - 1] != '/' && n + 1 < sizeof(en->Name)) { en->Name[n] = '/'; en->Name[n + 1] = 0; }
        if (en->Name[0]) z->Count++;
        p += 46 + nl + xl + cl;
    }
    ExFreePool(cd);
    *Out = z;
    return STATUS_SUCCESS;
}

PCSTR ZipMethodName(USHORT Method)
{
    switch (Method) {
    case 0: return "Stored";
    case 8: return "Deflated";
    case 9: return "Deflate64";
    case 12: return "BZip2";
    case 14: return "LZMA";
    case 93: return "Zstandard";
    case 95: return "XZ";
    case 99: return "AES";
    default: return "Unknown";
    }
}

BOOLEAN ZipCanRead(const APX_ZIP_ENTRY *e) { return !(e->Flags & 1) && (e->Method == 0 || e->Method == 8); }

int ZipFind(PAPX_ZIP Zip, PCSTR Name)
{
    for (ULONG i = 0; i < Zip->Count; i++) if (!_stricmp(Zip->Entries[i].Name, Name)) return (int)i;
    return -1;
}

/* where the entry's data starts (after its local header) */
static NTSTATUS DataOffset(PAPX_ZIP Zip, const APX_ZIP_ENTRY *e, PULONGLONG At)
{
    UCHAR lh[30];
    NTSTATUS st = ReadAt(Zip->File, e->Offset, lh, 30);
    if (!NT_SUCCESS(st)) return st;
    if (G32(lh) != 0x04034B50) return STATUS_FILE_CORRUPT_ERROR;
    *At = e->Offset + 30 + G16(lh + 26) + G16(lh + 28);
    if (*At + e->Packed > Zip->FileSize) return STATUS_FILE_CORRUPT_ERROR;
    return STATUS_SUCCESS;
}

static NTSTATUS Unsupported(const APX_ZIP_ENTRY *e)
{
    if (e->Flags & 1) return STATUS_ACCESS_DENIED;                         /* has a password */
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS ZipReadEntry(PAPX_ZIP Zip, ULONG Index, PUCHAR *Data, PULONG Size)
{
    *Data = NULL;
    *Size = 0;
    if (Index >= Zip->Count) return STATUS_INVALID_PARAMETER;
    const APX_ZIP_ENTRY *e = &Zip->Entries[Index];
    if (!ZipCanRead(e)) return Unsupported(e);
    if (e->Size > 0x40000000ull || e->Packed > 0x40000000ull) return STATUS_NO_MEMORY;
    ULONGLONG at;
    NTSTATUS st = DataOffset(Zip, e, &at);
    if (!NT_SUCCESS(st)) return st;
    PUCHAR packed = ZAlloc((SIZE_T)e->Packed + 1);
    if (!packed) return STATUS_NO_MEMORY;
    st = e->Packed ? ReadAt(Zip->File, at, packed, (ULONG)e->Packed) : STATUS_SUCCESS;
    if (!NT_SUCCESS(st)) { ExFreePool(packed); return st; }
    PUCHAR out;
    ULONG n;
    if (e->Method == 0) { out = packed; n = (ULONG)e->Packed; }
    else {
        out = ApxInflate(packed, (ULONG)e->Packed, INFLATE_RAW, (ULONG)e->Size + 1, &n);
        ExFreePool(packed);
        if (!out) return e->Size ? STATUS_FILE_CORRUPT_ERROR : STATUS_SUCCESS;
    }
    if (n != e->Size || ApxCrc32(0, out, n) != e->Crc) { ExFreePool(out); return STATUS_CRC_ERROR; }
    *Data = out;
    *Size = n;
    return STATUS_SUCCESS;
}

/* "folder/sub/name.txt" -> "Dir\folder\sub\name.txt", made safe: no "..", no drive, no odd characters */
static BOOLEAN SafeTarget(PCWSTR Dir, PCSTR Name, PWCHAR Out, ULONG Chars)
{
    WCHAR rel[260];
    ULONG n = 0;
    PCSTR p = Name;
    while (*p == '/') p++;
    while (*p && n + 2 < ARRAYSIZE(rel)) {
        PCSTR seg = p;
        while (*p && *p != '/') p++;
        ULONG len = (ULONG)(p - seg);
        if (*p) p++;
        if (!len || (len == 1 && seg[0] == '.') || (len == 2 && seg[0] == '.' && seg[1] == '.')) continue;
        WCHAR w[200];
        ULONG wn = ShUtf8ToUtf16(w, ARRAYSIZE(w), seg, len);
        if (n) rel[n++] = '\\';
        for (ULONG i = 0; i < wn && n + 1 < ARRAYSIZE(rel); i++) {
            WCHAR c = w[i];
            if (c < 32 || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|' || c == '\\') c = '_';
            rel[n++] = c;
        }
        while (n && (rel[n - 1] == ' ' || rel[n - 1] == '.')) n--;      /* Windows trims these */
    }
    rel[n] = 0;
    if (!n) return FALSE;
    ShJoinPath(Out, Chars, Dir, rel);
    return wcslen(Out) < Chars - 1;
}

NTSTATUS ZipMakeFolders(PCWSTR Path, BOOLEAN IncludeLast)
{
    WCHAR p[260];
    wcsncpy(p, Path, 259);
    p[259] = 0;
    SIZE_T n = wcslen(p);
    NTSTATUS st = STATUS_SUCCESS;
    for (SIZE_T i = 3; i <= n; i++) {
        if (p[i] != '\\' && (p[i] || !IncludeLast)) continue;
        WCHAR keep = p[i];
        p[i] = 0;
        HANDLE h;
        st = ZwCreateFile(&h, p, FILE_OPEN_IF, FILE_DIRECTORY_FILE, FILE_ATTRIBUTE_DIRECTORY, NULL);
        if (NT_SUCCESS(st)) ZwClose(h);
        p[i] = keep;
        if (!NT_SUCCESS(st)) return st;
    }
    return st;
}

static VOID SetTime(PCWSTR Path, PLARGE_INTEGER Mtime)
{
    if (!Mtime->QuadPart) return;
    HANDLE h;
    if (!NT_SUCCESS(ZwOpenFile(&h, Path, 0))) return;
    FILE_BASIC_INFORMATION bi;
    if (NT_SUCCESS(ZwQueryInformationFile(h, &bi, sizeof(bi), FileBasicInformation))) {
        bi.LastWriteTime = *Mtime;
        ZwSetInformationFile(h, &bi, sizeof(bi), FileBasicInformation);
    }
    ZwClose(h);
}

NTSTATUS ZipExtractTo(PAPX_ZIP Zip, ULONG Index, PCWSTR Target, ZIP_PROGRESS Progress, PVOID Ctx)
{
    if (Index >= Zip->Count) return STATUS_INVALID_PARAMETER;
    APX_ZIP_ENTRY *e = &Zip->Entries[Index];
    if (e->Dir) return ZipMakeFolders(Target, TRUE);
    if (!ZipCanRead(e)) return Unsupported(e);
    NTSTATUS st = ZipMakeFolders(Target, FALSE);
    if (!NT_SUCCESS(st)) return st;
    HANDLE f;
    st = ZwCreateFile(&f, Target, FILE_OVERWRITE_IF, FILE_NON_DIRECTORY_FILE, FILE_ATTRIBUTE_ARCHIVE, NULL);
    if (!NT_SUCCESS(st)) return st;
    LARGE_INTEGER w = { .QuadPart = 0 };
    ULONG put;
    if (e->Method == 0) {
        /* stored: copied across in pieces, checked as it goes */
        ULONGLONG at;
        st = DataOffset(Zip, e, &at);
        PUCHAR buf = NT_SUCCESS(st) ? ZAlloc(65536) : NULL;
        if (NT_SUCCESS(st) && !buf) st = STATUS_NO_MEMORY;
        ULONG crc = 0;
        for (ULONGLONG done = 0; NT_SUCCESS(st) && done < e->Packed;) {
            ULONG n = (ULONG)MIN(e->Packed - done, 65536ull);
            st = ReadAt(Zip->File, at + done, buf, n);
            if (NT_SUCCESS(st)) st = ZwWriteFile(f, buf, n, &w, &put);
            if (NT_SUCCESS(st) && put != n) st = STATUS_DISK_FULL;
            crc = ApxCrc32(crc, buf, n);
            w.QuadPart += n;
            done += n;
            if (Progress && !Progress(Ctx, n)) st = STATUS_CANCELLED;
        }
        if (NT_SUCCESS(st) && crc != e->Crc) st = STATUS_CRC_ERROR;
        if (buf) ExFreePool(buf);
    } else {
        PUCHAR data;
        ULONG size;
        st = ZipReadEntry(Zip, Index, &data, &size);
        if (NT_SUCCESS(st) && size) {
            st = ZwWriteFile(f, data, size, &w, &put);
            if (NT_SUCCESS(st) && put != size) st = STATUS_DISK_FULL;
        }
        if (data) ExFreePool(data);
        if (Progress && !Progress(Ctx, e->Size)) st = STATUS_CANCELLED;
    }
    ZwClose(f);
    if (!NT_SUCCESS(st)) ZwDeleteFile(Target);
    else SetTime(Target, &e->Mtime);
    return st;
}

BOOLEAN ZipTargetPath(PCWSTR Dir, PCSTR Name, PCSTR StripPrefix, PWCHAR Out, ULONG Chars)
{
    SIZE_T sl = StripPrefix ? strlen(StripPrefix) : 0;
    if (sl && !_strnicmp(Name, StripPrefix, sl)) Name += sl;
    return SafeTarget(Dir, Name, Out, Chars);
}

/* ================================================================ writing archives */
typedef struct _APX_ZIP_WRITER {
    HANDLE File;
    WCHAR Path[260];
    ULONGLONG At;                   /* where the next entry goes */
    PUCHAR Cd;                      /* the central directory, built as entries are added */
    ULONG CdLen, CdCap;
    ULONG Count;
    NTSTATUS Status;                /* the first failure */
    DEFL *D;                        /* reused from one file to the next */
    int DLevel;
} APX_ZIP_WRITER;

static NTSTATUS WriteAt(PAPX_ZIP_WRITER w, ULONGLONG Off, const VOID *Data, ULONG Len)
{
    if (!Len) return STATUS_SUCCESS;
    LARGE_INTEGER at = { .QuadPart = (LONGLONG)Off };
    ULONG put = 0;
    NTSTATUS st = ZwWriteFile(w->File, (PVOID)Data, Len, &at, &put);
    if (NT_SUCCESS(st) && put != Len) st = STATUS_DISK_FULL;
    return st;
}

static VOID P16(PUCHAR p, ULONG v) { p[0] = (UCHAR)v; p[1] = (UCHAR)(v >> 8); }
static VOID P32(PUCHAR p, ULONG v) { p[0] = (UCHAR)v; p[1] = (UCHAR)(v >> 8); p[2] = (UCHAR)(v >> 16); p[3] = (UCHAR)(v >> 24); }

NTSTATUS ZipCreate(PCWSTR Path, PAPX_ZIP_WRITER *Out)
{
    *Out = NULL;
    PAPX_ZIP_WRITER w = ExAllocatePoolZero(NonPagedPool, sizeof(APX_ZIP_WRITER), ZTAG);
    if (!w) return STATUS_NO_MEMORY;
    wcsncpy(w->Path, Path, 259);
    NTSTATUS st = ZwCreateFile(&w->File, Path, FILE_OVERWRITE_IF, FILE_NON_DIRECTORY_FILE, FILE_ATTRIBUTE_ARCHIVE, NULL);
    if (!NT_SUCCESS(st)) { ExFreePool(w); return st; }
    *Out = w;
    return STATUS_SUCCESS;
}

static BOOLEAN IsAscii(PCSTR s) { for (; *s; s++) if ((UCHAR)*s >= 0x80) return FALSE; return TRUE; }

/* the local header now (sizes filled in later if they aren't known), the central record when done */
static VOID LocalHeader(PUCHAR h, PCSTR Name, USHORT Method, USHORT Time, USHORT Date, ULONG Crc, ULONG Packed, ULONG Size)
{
    memset(h, 0, 30);
    P32(h, 0x04034B50);
    P16(h + 4, 20);
    P16(h + 6, IsAscii(Name) ? 0 : 0x800);
    P16(h + 8, Method);
    P16(h + 10, Time); P16(h + 12, Date);
    P32(h + 14, Crc); P32(h + 18, Packed); P32(h + 22, Size);
    P16(h + 26, (ULONG)strlen(Name));
}

static NTSTATUS AddCentral(PAPX_ZIP_WRITER w, PCSTR Name, USHORT Method, USHORT Time, USHORT Date, ULONG Crc,
                           ULONGLONG Packed, ULONGLONG Size, BOOLEAN Dir, ULONGLONG Offset)
{
    ULONG nl = (ULONG)strlen(Name);
    if (Packed >= 0xFFFFFFFF || Size >= 0xFFFFFFFF || Offset >= 0xFFFFFFFF || w->Count >= 65535) return STATUS_FILE_TOO_LARGE;
    if (w->CdLen + 46 + nl > w->CdCap) {
        ULONG cap = MAX(w->CdCap * 2, w->CdLen + 46 + nl + 8192);
        PUCHAR n = ZAlloc(cap);
        if (!n) return STATUS_NO_MEMORY;
        if (w->Cd) { memcpy(n, w->Cd, w->CdLen); ExFreePool(w->Cd); }
        w->Cd = n;
        w->CdCap = cap;
    }
    PUCHAR h = w->Cd + w->CdLen;
    memset(h, 0, 46);
    P32(h, 0x02014B50);
    P16(h + 4, 20);                               /* made by: DOS/Windows, 2.0 */
    P16(h + 6, 20);
    P16(h + 8, IsAscii(Name) ? 0 : 0x800);
    P16(h + 10, Method);
    P16(h + 12, Time); P16(h + 14, Date);
    P32(h + 16, Crc); P32(h + 20, (ULONG)Packed); P32(h + 24, (ULONG)Size);
    P16(h + 28, nl);
    P32(h + 38, Dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_ARCHIVE);
    P32(h + 42, (ULONG)Offset);
    memcpy(h + 46, Name, nl);
    w->CdLen += 46 + nl;
    w->Count++;
    return STATUS_SUCCESS;
}

NTSTATUS ZipAddFolder(PAPX_ZIP_WRITER w, PCSTR Name, PLARGE_INTEGER Mtime)
{
    if (!NT_SUCCESS(w->Status)) return w->Status;
    CHAR n[260];
    _snprintf(n, sizeof(n), "%s%s", Name, Name[0] && Name[strlen(Name) - 1] == '/' ? "" : "/");
    USHORT t, d;
    TimeToDos(Mtime, &t, &d);
    UCHAR h[30 + 260];
    LocalHeader(h, n, 0, t, d, 0, 0, 0);
    ULONG nl = (ULONG)strlen(n);
    memcpy(h + 30, n, nl);
    NTSTATUS st = WriteAt(w, w->At, h, 30 + nl);
    if (NT_SUCCESS(st)) st = AddCentral(w, n, 0, t, d, 0, 0, 0, TRUE, w->At);
    if (NT_SUCCESS(st)) w->At += 30 + nl;
    else w->Status = st;
    return st;
}

/* a file from Read (called for each piece until it gives 0): stored at Level 0, deflated otherwise */
typedef ULONG (*ZIP_READER)(PVOID Ctx, PUCHAR Buf, ULONG Max);

static NTSTATUS AddStream(PAPX_ZIP_WRITER w, PCSTR Name, PLARGE_INTEGER Mtime, int Level, ZIP_READER Read, PVOID RCtx,
                          ZIP_PROGRESS Progress, PVOID PCtx)
{
    if (!NT_SUCCESS(w->Status)) return w->Status;
    USHORT t, dd;
    TimeToDos(Mtime, &t, &dd);
    ULONG nl = (ULONG)strlen(Name);
    if (!nl || nl >= 260) return STATUS_OBJECT_NAME_INVALID;
    ULONGLONG start = w->At, dataAt = start + 30 + nl, size = 0, packed = 0;
    ULONG crc = 0;
    NTSTATUS st = STATUS_SUCCESS;
    USHORT method = Level > 0 ? 8 : 0;
    if (method == 8 && (!w->D || w->DLevel != Level)) {
        DeflFree(w->D);
        w->D = DeflNew(Level);
        w->DLevel = Level;
        if (!w->D) { w->Status = STATUS_NO_MEMORY; return w->Status; }
    }
    DEFL *d = w->D;
    if (method == 8) {
        /* a fresh start for this file (the big buffers are kept) */
        memset(d->Head, 0, sizeof(d->Head));
        d->BufLen = d->Base = d->Syms = d->BlockFrom = d->BitCount = d->OutLen = 0;
        d->BitBuf = 0;
        d->Failed = FALSE;
        BOOLEAN last = FALSE, first = TRUE;
        while (!last && NT_SUCCESS(st)) {
            DeflSlide(d);
            ULONG got = 0, want = CHUNK;
            while (got < want) { ULONG n = Read(RCtx, d->Buf + d->BufLen + got, want - got); if (!n) break; got += n; }
            last = got < want;                         /* a piece that fills it exactly: an empty last one follows */
            crc = ApxCrc32(crc, d->Buf + d->BufLen, got);
            size += got;
            /* small and won't shrink: store it instead */
            if (first && last && got < 64) { method = 0; packed = got; st = WriteAt(w, dataAt, d->Buf, got); break; }
            ULONG from = d->Base + d->BufLen;
            d->BufLen += got;
            DeflRun(d, from, last);
            if (d->Failed) { st = STATUS_NO_MEMORY; break; }
            /* hand over the whole bytes written so far */
            st = WriteAt(w, dataAt + packed, d->Out, d->OutLen);
            packed += d->OutLen;
            d->OutLen = 0;
            first = FALSE;
            if (Progress && !Progress(PCtx, got)) st = STATUS_CANCELLED;
        }
    } else {
        PUCHAR buf = ZAlloc(65536);
        if (!buf) st = STATUS_NO_MEMORY;
        while (NT_SUCCESS(st)) {
            ULONG n = Read(RCtx, buf, 65536);
            if (!n) break;
            crc = ApxCrc32(crc, buf, n);
            st = WriteAt(w, dataAt + size, buf, n);
            size += n;
            if (Progress && !Progress(PCtx, n)) st = STATUS_CANCELLED;
        }
        packed = size;
        if (buf) ExFreePool(buf);
    }
    if (NT_SUCCESS(st)) {
        UCHAR h[30 + 260];
        LocalHeader(h, Name, method, t, dd, crc, (ULONG)packed, (ULONG)size);
        memcpy(h + 30, Name, nl);
        st = WriteAt(w, start, h, 30 + nl);
    }
    if (NT_SUCCESS(st)) st = AddCentral(w, Name, method, t, dd, crc, packed, size, FALSE, start);
    if (NT_SUCCESS(st)) w->At = dataAt + packed;
    else if (st != STATUS_CANCELLED) w->Status = st;
    return st;
}

typedef struct { const UCHAR *P; ULONG Left; } MEMREAD;
static ULONG ReadMem(PVOID Ctx, PUCHAR Buf, ULONG Max)
{
    MEMREAD *m = Ctx;
    ULONG n = MIN(m->Left, Max);
    memcpy(Buf, m->P, n);
    m->P += n;
    m->Left -= n;
    return n;
}

NTSTATUS ZipAddData(PAPX_ZIP_WRITER w, PCSTR Name, const VOID *Data, ULONG Size, PLARGE_INTEGER Mtime, int Level)
{
    MEMREAD m = { Data, Size };
    return AddStream(w, Name, Mtime, Level, ReadMem, &m, NULL, NULL);
}

typedef struct { HANDLE H; ULONGLONG At; NTSTATUS St; } FILEREAD;
static ULONG ReadFilePiece(PVOID Ctx, PUCHAR Buf, ULONG Max)
{
    FILEREAD *f = Ctx;
    if (!NT_SUCCESS(f->St)) return 0;
    LARGE_INTEGER at = { .QuadPart = (LONGLONG)f->At };
    ULONG got = 0;
    NTSTATUS st = ZwReadFile(f->H, Buf, Max, &at, &got);
    if (st == STATUS_END_OF_FILE) return 0;
    if (!NT_SUCCESS(st)) { f->St = st; return 0; }
    f->At += got;
    return got;
}

NTSTATUS ZipAddFile(PAPX_ZIP_WRITER w, PCSTR Name, PCWSTR Path, int Level, ZIP_PROGRESS Progress, PVOID Ctx)
{
    FILEREAD f = { NULL, 0, STATUS_SUCCESS };
    NTSTATUS st = ZwOpenFile(&f.H, Path, FILE_NON_DIRECTORY_FILE);
    if (!NT_SUCCESS(st)) return st;
    FILE_BASIC_INFORMATION bi;
    LARGE_INTEGER mt = { .QuadPart = 0 };
    if (NT_SUCCESS(ZwQueryInformationFile(f.H, &bi, sizeof(bi), FileBasicInformation))) mt = bi.LastWriteTime;
    st = AddStream(w, Name, &mt, Level, ReadFilePiece, &f, Progress, Ctx);
    ZwClose(f.H);
    if (NT_SUCCESS(st) && !NT_SUCCESS(f.St)) st = f.St;
    return st;
}

/* an entry of another archive, as it is (no unpacking) */
NTSTATUS ZipCopyEntry(PAPX_ZIP_WRITER w, PAPX_ZIP From, ULONG Index, PCSTR NewName)
{
    if (!NT_SUCCESS(w->Status)) return w->Status;
    if (Index >= From->Count) return STATUS_INVALID_PARAMETER;
    APX_ZIP_ENTRY *e = &From->Entries[Index];
    PCSTR name = NewName ? NewName : e->Name;
    ULONG nl = (ULONG)strlen(name);
    if (!nl || nl >= 260) return STATUS_OBJECT_NAME_INVALID;
    ULONGLONG at;
    NTSTATUS st = DataOffset(From, e, &at);
    if (!NT_SUCCESS(st)) return st;
    UCHAR h[30 + 260];
    LocalHeader(h, name, e->Method, e->DosTime, e->DosDate, e->Crc, (ULONG)e->Packed, (ULONG)e->Size);
    P16(h + 6, (e->Flags & 1) | (IsAscii(name) ? 0 : 0x800));
    memcpy(h + 30, name, nl);
    st = WriteAt(w, w->At, h, 30 + nl);
    PUCHAR buf = NT_SUCCESS(st) ? ZAlloc(65536) : NULL;
    if (NT_SUCCESS(st) && !buf) st = STATUS_NO_MEMORY;
    for (ULONGLONG done = 0; NT_SUCCESS(st) && done < e->Packed;) {
        ULONG n = (ULONG)MIN(e->Packed - done, 65536ull);
        st = ReadAt(From->File, at + done, buf, n);
        if (NT_SUCCESS(st)) st = WriteAt(w, w->At + 30 + nl + done, buf, n);
        done += n;
    }
    if (buf) ExFreePool(buf);
    if (NT_SUCCESS(st)) {
        ULONG before = w->CdLen;
        st = AddCentral(w, name, e->Method, e->DosTime, e->DosDate, e->Crc, e->Packed, e->Size, e->Dir, w->At);
        if (NT_SUCCESS(st)) P16(w->Cd + before + 8, (e->Flags & 1) | (IsAscii(name) ? 0 : 0x800));
    }
    if (NT_SUCCESS(st)) w->At += 30 + nl + e->Packed;
    else w->Status = st;
    return st;
}

NTSTATUS ZipFinish(PAPX_ZIP_WRITER w, BOOLEAN Keep)
{
    NTSTATUS st = w->Status;
    if (Keep && NT_SUCCESS(st)) {
        UCHAR e[22];
        memset(e, 0, sizeof(e));
        P32(e, 0x06054B50);
        P16(e + 8, w->Count); P16(e + 10, w->Count);
        P32(e + 12, w->CdLen); P32(e + 16, (ULONG)w->At);
        st = WriteAt(w, w->At, w->Cd, w->CdLen);
        if (NT_SUCCESS(st)) st = WriteAt(w, w->At + w->CdLen, e, 22);
        if (NT_SUCCESS(st)) {
            FILE_END_OF_FILE_INFORMATION eof = { .EndOfFile.QuadPart = (LONGLONG)(w->At + w->CdLen + 22) };
            ZwSetInformationFile(w->File, &eof, sizeof(eof), FileEndOfFileInformation);
        }
    }
    ZwClose(w->File);
    if (!Keep || !NT_SUCCESS(st)) ZwDeleteFile(w->Path);
    if (w->Cd) ExFreePool(w->Cd);
    DeflFree(w->D);
    ExFreePool(w);
    return Keep ? st : STATUS_CANCELLED;
}

ULONG ZipWriterCount(PAPX_ZIP_WRITER w) { return w->Count; }
