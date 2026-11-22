/*
 * inbv.c - boot video: direct framebuffer drawing with a built-in 8x16 font.
 * Used before the graphics subsystem is running and by the bugcheck screen,
 * so it must not depend on the pool, fonts or anything else.
 */
#include "../inc/apex.h"
#include "bootfont.h"

static PUCHAR InbvFb;
static ULONG InbvWidth, InbvHeight, InbvPitch, InbvBpp;

VOID InbvInitialize(PVOID FrameBufferVa)
{
    BOOT_FRAMEBUFFER *fb = &KeLoaderBlock->Framebuffer;
    InbvFb = FrameBufferVa;
    InbvWidth = fb->Width;
    InbvHeight = fb->Height;
    InbvPitch = fb->Pitch;
    InbvBpp = fb->BitsPerPixel / 8;
}

BOOLEAN InbvIsAvailable(VOID) { return InbvFb != NULL; }
ULONG InbvScreenWidth(VOID) { return InbvWidth; }
ULONG InbvScreenHeight(VOID) { return InbvHeight; }
PVOID InbvFrameBuffer(VOID) { return InbvFb; }
ULONG InbvScreenPitch(VOID) { return InbvPitch; }

/* the display driver changed the mode (Screen Resolution) */
VOID InbvSetMode(PVOID FrameBuffer, ULONG Width, ULONG Height, ULONG Pitch)
{
    InbvFb = FrameBuffer;
    InbvWidth = Width;
    InbvHeight = Height;
    InbvPitch = Pitch;
}

/* the stop screen's painter (apexwin/crashscreen.c) draws into a surface of its own and hands it over */
VOID InbvBltBuffer(const ULONG *Bits, ULONG Width, ULONG Height, ULONG Stride)
{
    if (!InbvFb || !Bits) return;
    Width = MIN(Width, InbvWidth);
    Height = MIN(Height, InbvHeight);
    for (ULONG y = 0; y < Height; y++) {
        const ULONG *s = Bits + y * Stride;
        PUCHAR d = InbvFb + y * InbvPitch;
        if (InbvBpp == 4) memcpy(d, s, Width * 4);
        else for (ULONG x = 0; x < Width; x++, d += InbvBpp) { d[0] = (UCHAR)s[x]; d[1] = (UCHAR)(s[x] >> 8); d[2] = (UCHAR)(s[x] >> 16); }
    }
}

static inline VOID PutPixel(ULONG x, ULONG y, ULONG rgb)
{
    PUCHAR p = InbvFb + y * InbvPitch + x * InbvBpp;
    if (InbvBpp == 4) *(PULONG)p = rgb;
    else { p[0] = rgb & 0xFF; p[1] = (rgb >> 8) & 0xFF; p[2] = (rgb >> 16) & 0xFF; }
}

VOID InbvSolidColorFill(ULONG Left, ULONG Top, ULONG Right, ULONG Bottom, ULONG Rgb)
{
    if (!InbvFb) return;
    Right = MIN(Right, InbvWidth);
    Bottom = MIN(Bottom, InbvHeight);
    for (ULONG y = Top; y < Bottom; y++)
        for (ULONG x = Left; x < Right; x++)
            PutPixel(x, y, Rgb);
}

VOID InbvDrawString(ULONG X, ULONG Y, PCSTR Text, ULONG Rgb, ULONG Scale)
{
    if (!InbvFb) return;
    if (!Scale) Scale = 1;
    ULONG x0 = X;
    for (; *Text; Text++) {
        CHAR c = *Text;
        if (c == '\n') { X = x0; Y += 18 * Scale; continue; }
        if (c < 32 || c > 126) c = '?';
        const UCHAR *g = InbvFont8x16[c - 32];
        for (ULONG gy = 0; gy < 16; gy++)
            for (ULONG gx = 0; gx < 8; gx++)
                if (g[gy] & (0x80 >> gx))
                    for (ULONG sy = 0; sy < Scale; sy++)
                        for (ULONG sx = 0; sx < Scale; sx++) {
                            ULONG px = X + gx * Scale + sx, py = Y + gy * Scale + sy;
                            if (px < InbvWidth && py < InbvHeight)
                                PutPixel(px, py, Rgb);
                        }
        X += 8 * Scale;
    }
}
