/*
 * apxlz.h - the compression Setup uses for the boot modules on a hard disk
 * (they have to fit in the gap in front of drive C:), and the loader undoes.
 *
 * A compressed module is "APXZ", the original size (32-bit), then an LZ4-style
 * block: each sequence is a token (high nibble literal count, low nibble match
 * length - 4; 15 means more length bytes follow, each adding up to 255), the
 * literals, then - unless the output is complete - a 16-bit match offset and
 * any extra match length bytes.
 *
 * Plain C with no library calls, so both the loader and the kernel can use it.
 */
#ifndef APXLZ_H
#define APXLZ_H

#define APXLZ_MAGIC      0x5A585041u        /* "APXZ" */
#define APXLZ_HASH_BITS  16
#define APXLZ_WORK_BYTES ((1u << APXLZ_HASH_BITS) * 4 + 65536 * 2)
#define APXLZ_BOUND(n)   ((n) + (n) / 255 + 64)

static inline unsigned apxlz_rd32(const unsigned char *p)
{
    return p[0] | (p[1] << 8) | (p[2] << 16) | ((unsigned)p[3] << 24);
}

static inline unsigned char *apxlz_len(unsigned char *o, unsigned n)
{
    while (n >= 255) { *o++ = 255; n -= 255; }
    *o++ = (unsigned char)n;
    return o;
}

/* returns the compressed size (header included). Out must hold APXLZ_BOUND(n) bytes,
   Work APXLZ_WORK_BYTES. Hash chains (up to 64 candidates) with one step of lazy matching. */
#define APXLZ_WINDOW 65535u
static inline unsigned apxlz_find(const unsigned char *in, unsigned n, unsigned i, const unsigned *head,
                                  const unsigned short *chain, unsigned *best_off)
{
    unsigned best = 0;
    if (i + 4 > n) return 0;
    unsigned v = apxlz_rd32(in + i);
    unsigned cand = head[(v * 2654435761u) >> (32 - APXLZ_HASH_BITS)];
    for (int depth = 0; depth < 64 && cand != 0xFFFFFFFFu && i - cand <= APXLZ_WINDOW && cand < i; depth++) {
        if (apxlz_rd32(in + cand) == v) {
            unsigned len = 4;
            while (i + len + 5 < n && in[cand + len] == in[i + len]) len++;
            if (len > best) { best = len; *best_off = i - cand; if (len > 1024) break; }
        }
        unsigned step = chain[cand & APXLZ_WINDOW];
        if (!step) break;
        cand -= step;
    }
    return best >= 4 && i + best + 5 <= n ? best : 0;
}

static inline unsigned apxlz_compress(const unsigned char *in, unsigned n, unsigned char *out, void *Work)
{
    unsigned *head = (unsigned *)Work;
    unsigned short *chain = (unsigned short *)(head + (1u << APXLZ_HASH_BITS));
    for (unsigned i = 0; i < (1u << APXLZ_HASH_BITS); i++) head[i] = 0xFFFFFFFFu;
    for (unsigned i = 0; i <= APXLZ_WINDOW; i++) chain[i] = 0;
    unsigned char *o = out;
    o[0] = 'A'; o[1] = 'P'; o[2] = 'X'; o[3] = 'Z';
    o[4] = (unsigned char)n; o[5] = (unsigned char)(n >> 8); o[6] = (unsigned char)(n >> 16); o[7] = (unsigned char)(n >> 24);
    o += 8;
    unsigned anchor = 0, i = 0, inserted = 0;
#define APXLZ_INSERT(upto) \
    while (inserted < (upto) && inserted + 4 <= n) { \
        unsigned h_ = (apxlz_rd32(in + inserted) * 2654435761u) >> (32 - APXLZ_HASH_BITS); \
        unsigned prev_ = head[h_]; \
        chain[inserted & APXLZ_WINDOW] = prev_ != 0xFFFFFFFFu && inserted - prev_ <= APXLZ_WINDOW ? (unsigned short)(inserted - prev_) : 0; \
        head[h_] = inserted++; \
    }
    while (n >= 12 && i + 12 <= n) {
        APXLZ_INSERT(i);
        unsigned off = 0, len = apxlz_find(in, n, i, head, chain, &off);
        if (!len) { i++; continue; }
        /* lazy: is a match one byte later better? */
        APXLZ_INSERT(i + 1);
        unsigned off2 = 0, len2 = apxlz_find(in, n, i + 1, head, chain, &off2);
        if (len2 > len + 1) { i++; continue; }
        unsigned lit = i - anchor;
        unsigned char *tok = o++;
        *tok = (unsigned char)((lit >= 15 ? 15 : lit) << 4);
        if (lit >= 15) o = apxlz_len(o, lit - 15);
        for (unsigned k = 0; k < lit; k++) *o++ = in[anchor + k];
        *o++ = (unsigned char)off;
        *o++ = (unsigned char)(off >> 8);
        unsigned ml = len - 4;
        *tok |= (unsigned char)(ml >= 15 ? 15 : ml);
        if (ml >= 15) o = apxlz_len(o, ml - 15);
        i += len;
        anchor = i;
    }
#undef APXLZ_INSERT
    unsigned lit = n - anchor;
    unsigned char *tok = o++;
    *tok = (unsigned char)((lit >= 15 ? 15 : lit) << 4);
    if (lit >= 15) o = apxlz_len(o, lit - 15);
    for (unsigned k = 0; k < lit; k++) *o++ = in[anchor + k];
    return (unsigned)(o - out);
}

/* the original size of a compressed module, 0 if Data isn't one */
static inline unsigned apxlz_size(const unsigned char *Data, unsigned Size)
{
    return Size >= 9 && apxlz_rd32(Data) == APXLZ_MAGIC ? apxlz_rd32(Data + 4) : 0;
}

/* returns the bytes written, or 0 when the data is damaged */
static inline unsigned apxlz_decompress(const unsigned char *in, unsigned Size, unsigned char *out, unsigned OutMax)
{
    unsigned total = apxlz_size(in, Size);
    if (!total || total > OutMax) return 0;
    const unsigned char *p = in + 8, *end = in + Size;
    unsigned o = 0;
    while (p < end) {
        unsigned tok = *p++, lit = tok >> 4;
        if (lit == 15) { unsigned b; do { if (p >= end) return 0; b = *p++; lit += b; } while (b == 255); }
        if (lit > total - o || lit > (unsigned)(end - p)) return 0;
        for (unsigned k = 0; k < lit; k++) out[o++] = *p++;
        if (o == total) break;
        if (end - p < 2) return 0;
        unsigned off = p[0] | (p[1] << 8);
        p += 2;
        unsigned ml = (tok & 15) + 4;
        if ((tok & 15) == 15) { unsigned b; do { if (p >= end) return 0; b = *p++; ml += b; } while (b == 255); }
        if (!off || off > o || ml > total - o) return 0;
        for (unsigned k = 0; k < ml; k++, o++) out[o] = out[o - off];
    }
    return o == total ? o : 0;
}

#endif
