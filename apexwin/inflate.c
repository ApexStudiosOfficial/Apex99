/*
 * inflate.c - DEFLATE decompression (RFC 1951) with gzip (RFC 1952) and zlib (RFC 1950) wrappers, for
 * web pages sent with Content-Encoding: gzip or deflate (Milestone 31). Integer only, so it runs on
 * the browser's worker threads.
 */
#include "apxwin.h"
#include "inflate.h"

typedef struct {
    const UCHAR *In, *InEnd;
    ULONG Bits, Count;
    PUCHAR Out;
    ULONG OutLen, OutCap, OutMax;
    BOOLEAN Bad;
} INF;

typedef struct {
    USHORT Counts[16];      /* codes of each length */
    USHORT Symbols[320];    /* symbols in code order */
} HUFF;

static ULONG Bits(INF *s, ULONG n)
{
    while (s->Count < n) {
        if (s->In >= s->InEnd) { s->Bad = TRUE; return 0; }
        s->Bits |= (ULONG)*s->In++ << s->Count;
        s->Count += 8;
    }
    ULONG v = s->Bits & ((1u << n) - 1);
    s->Bits >>= n;
    s->Count -= n;
    return v;
}

static BOOLEAN Put(INF *s, UCHAR c)
{
    if (s->OutLen >= s->OutCap) {
        ULONG cap = s->OutCap ? s->OutCap * 2 : 65536;
        if (cap > s->OutMax) cap = s->OutMax;
        if (s->OutLen >= cap) { s->Bad = TRUE; return FALSE; }
        PUCHAR n = ExAllocatePoolWithTag(NonPagedPool, cap + 1, 'lfnI');
        if (!n) { s->Bad = TRUE; return FALSE; }
        if (s->Out) { memcpy(n, s->Out, s->OutLen); ExFreePool(s->Out); }
        s->Out = n;
        s->OutCap = cap;
    }
    s->Out[s->OutLen++] = c;
    return TRUE;
}

static BOOLEAN Build(HUFF *h, const UCHAR *Lengths, ULONG n)
{
    USHORT offs[16];
    memset(h->Counts, 0, sizeof(h->Counts));
    for (ULONG i = 0; i < n; i++) h->Counts[Lengths[i]]++;
    h->Counts[0] = 0;
    offs[1] = 0;
    for (int i = 1; i < 15; i++) offs[i + 1] = offs[i] + h->Counts[i];
    for (ULONG i = 0; i < n; i++) if (Lengths[i]) h->Symbols[offs[Lengths[i]]++] = (USHORT)i;
    return TRUE;
}

static int Decode(INF *s, const HUFF *h)
{
    int code = 0, first = 0, index = 0;
    for (int len = 1; len < 16; len++) {
        code |= (int)Bits(s, 1);
        if (s->Bad) return -1;
        int count = h->Counts[len];
        if (code - count < first) return h->Symbols[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    s->Bad = TRUE;
    return -1;
}

static const USHORT LenBase[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
static const UCHAR LenExtra[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
static const USHORT DistBase[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073,
                                     4097, 6145, 8193, 12289, 16385, 24577 };
static const UCHAR DistExtra[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };

static BOOLEAN Codes(INF *s, const HUFF *lit, const HUFF *dist)
{
    for (;;) {
        int sym = Decode(s, lit);
        if (sym < 0) return FALSE;
        if (sym < 256) { if (!Put(s, (UCHAR)sym)) return FALSE; continue; }
        if (sym == 256) return TRUE;
        sym -= 257;
        if (sym >= 29) return FALSE;
        ULONG len = LenBase[sym] + Bits(s, LenExtra[sym]);
        int ds = Decode(s, dist);
        if (ds < 0 || ds >= 30) return FALSE;
        ULONG d = DistBase[ds] + Bits(s, DistExtra[ds]);
        if (s->Bad || d > s->OutLen) return FALSE;
        for (ULONG i = 0; i < len; i++) if (!Put(s, s->Out[s->OutLen - d])) return FALSE;
    }
}

static BOOLEAN Fixed(INF *s)
{
    static HUFF lit, dist;
    static BOOLEAN ready;
    if (!ready) {
        UCHAR l[288];
        ULONG i = 0;
        for (; i < 144; i++) l[i] = 8;
        for (; i < 256; i++) l[i] = 9;
        for (; i < 280; i++) l[i] = 7;
        for (; i < 288; i++) l[i] = 8;
        Build(&lit, l, 288);
        for (i = 0; i < 30; i++) l[i] = 5;
        Build(&dist, l, 30);
        ready = TRUE;
    }
    return Codes(s, &lit, &dist);
}

static BOOLEAN Dynamic(INF *s)
{
    static const UCHAR order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
    ULONG nlen = Bits(s, 5) + 257, ndist = Bits(s, 5) + 1, ncode = Bits(s, 4) + 4;
    if (s->Bad || nlen > 286 || ndist > 30) return FALSE;
    UCHAR lengths[320];
    memset(lengths, 0, sizeof(lengths));
    for (ULONG i = 0; i < ncode; i++) lengths[order[i]] = (UCHAR)Bits(s, 3);
    HUFF lencode, lit, dist;
    Build(&lencode, lengths, 19);
    ULONG idx = 0;
    while (idx < nlen + ndist) {
        int sym = Decode(s, &lencode);
        if (sym < 0) return FALSE;
        if (sym < 16) { lengths[idx++] = (UCHAR)sym; continue; }
        UCHAR v = 0;
        ULONG rep;
        if (sym == 16) { if (!idx) return FALSE; v = lengths[idx - 1]; rep = 3 + Bits(s, 2); }
        else if (sym == 17) rep = 3 + Bits(s, 3);
        else rep = 11 + Bits(s, 7);
        if (idx + rep > nlen + ndist) return FALSE;
        while (rep--) lengths[idx++] = v;
    }
    Build(&lit, lengths, nlen);
    Build(&dist, lengths + nlen, ndist);
    return Codes(s, &lit, &dist);
}

static BOOLEAN Raw(INF *s)
{
    ULONG last;
    do {
        last = Bits(s, 1);
        ULONG type = Bits(s, 2);
        if (s->Bad) return FALSE;
        if (type == 0) {
            s->Bits = 0; s->Count = 0;               /* to a byte boundary */
            if (s->InEnd - s->In < 4) return FALSE;
            ULONG len = s->In[0] | (s->In[1] << 8);
            s->In += 4;
            if ((ULONG)(s->InEnd - s->In) < len) return FALSE;
            for (ULONG i = 0; i < len; i++) if (!Put(s, s->In[i])) return FALSE;
            s->In += len;
        } else if (type == 1) { if (!Fixed(s)) return FALSE; }
        else if (type == 2) { if (!Dynamic(s)) return FALSE; }
        else return FALSE;
    } while (!last);
    return TRUE;
}

PUCHAR ApxInflate(const UCHAR *Data, ULONG Length, ULONG Kind, ULONG Max, PULONG OutLen)
{
    *OutLen = 0;
    const UCHAR *p = Data, *e = Data + Length;
    if (Kind == INFLATE_AUTO) {
        if (Length >= 2 && p[0] == 0x1F && p[1] == 0x8B) Kind = INFLATE_GZIP;
        else if (Length >= 2 && (p[0] & 15) == 8 && ((p[0] << 8) | p[1]) % 31 == 0) Kind = INFLATE_ZLIB;
        else Kind = INFLATE_RAW;
    }
    if (Kind == INFLATE_GZIP) {
        if (Length < 18 || p[0] != 0x1F || p[1] != 0x8B || p[2] != 8) return NULL;
        UCHAR flg = p[3];
        p += 10;
        if (flg & 4) { if (e - p < 2) return NULL; ULONG x = p[0] | (p[1] << 8); p += 2 + x; }
        if (flg & 8) { while (p < e && *p) p++; p++; }
        if (flg & 16) { while (p < e && *p) p++; p++; }
        if (flg & 2) p += 2;
        if (p >= e) return NULL;
    } else if (Kind == INFLATE_ZLIB) {
        if (Length < 2) return NULL;
        p += 2;
    }
    INF s;
    memset(&s, 0, sizeof(s));
    s.In = p; s.InEnd = e;
    s.OutMax = Max;
    BOOLEAN ok = Raw(&s);
    if (!ok && !s.OutLen) { if (s.Out) ExFreePool(s.Out); return NULL; }
    /* a cut-off stream still gives what came */
    if (!s.Out) { s.Out = ExAllocatePoolWithTag(NonPagedPool, 1, 'lfnI'); if (!s.Out) return NULL; }
    s.Out[s.OutLen] = 0;
    *OutLen = s.OutLen;
    return s.Out;
}
