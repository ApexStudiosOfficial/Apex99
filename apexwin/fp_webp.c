/*
 * fp_webp.c - WebP pictures, lossy (VP8) and lossless (VP8L), with Miku AuahDark's SimpleWebP
 * (apexwin/ext/simplewebp.h, a BSD-licensed single-file port of Google's libwebp decoder; see
 * docs/licenses). Milestone 31. Built with the codecs' small libc (fp_codec.h).
 */
#define SIMPLEWEBP_DISABLE_STDIO
#define SIMPLEWEBP_IMPLEMENTATION
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
/* SimpleWebP calls allocator.free(...), which a function-like free() macro would catch */
#undef malloc
#undef free
static void *malloc(size_t n) { return ShCodecAlloc(n); }
static void free(void *p) { ShCodecFree(p); }
#include "ext/simplewebp.h"
#include "fp_codec.h"

int ApxIsWebp(const unsigned char *Data, int Size)
{
    return Size > 16 && !memcmp(Data, "RIFF", 4) && !memcmp(Data + 8, "WEBP", 4);
}

int ApxDecodeWebp(const unsigned char *Data, int Size, ApxImageInfo *Out)
{
    simplewebp *w = 0;
    Out->Pixels = 0; Out->Delays = 0; Out->Frames = 0;
    if (simplewebp_load_from_memory((void *)Data, (size_t)Size, 0, &w) != SIMPLEWEBP_NO_ERROR || !w) return 0;
    size_t W, H;
    simplewebp_get_dimensions(w, &W, &H);
    if (!W || !H || W > 16384 || H > 16384 || W * H > 40u * 1024 * 1024) { simplewebp_unload(w); return 0; }
    unsigned char *px = ShCodecAlloc(W * H * 4);
    if (!px) { simplewebp_unload(w); return 0; }
    if (simplewebp_decode(w, px, 0) != SIMPLEWEBP_NO_ERROR) { ShCodecFree(px); simplewebp_unload(w); return 0; }
    simplewebp_unload(w);
    unsigned int *o = (unsigned int *)px;
    for (size_t i = 0; i < W * H; i++) {
        unsigned char r = px[i * 4], g = px[i * 4 + 1], b = px[i * 4 + 2], a = px[i * 4 + 3];
        o[i] = ((unsigned int)a << 24) | ((unsigned int)r << 16) | ((unsigned int)g << 8) | b;
    }
    Out->Width = (int)W; Out->Height = (int)H; Out->Frames = 1;
    Out->Pixels = o;
    return 1;
}
