/*
 * symbols.c - the Apex Guard characters' pictures for SceneCraft's team skins (assets/scenecraft,
 * 256 x 256 JPEGs made from the originals), built into the program.
 */
#include "scenecraft.h"

#define SYM(n, f) __asm__(".section .rodata\n.balign 4\n.globl sc_sym_" #n "\nsc_sym_" #n ":\n.incbin \"assets/scenecraft/" f "\"\n" \
                          ".globl sc_sym_" #n "_end\nsc_sym_" #n "_end:\n.text\n"); \
                  extern const UCHAR Sym##n[] __asm__("sc_sym_" #n); extern const UCHAR Sym##n##End[] __asm__("sc_sym_" #n "_end");
SYM(0, "ALCHEMIS.JPG") SYM(1, "CRESCEND.JPG") SYM(2, "ECHOLOCA.JPG") SYM(3, "EMBERCLA.JPG") SYM(4, "ENERGON.JPG")
SYM(5, "GRAVITON.JPG") SYM(6, "JADEPAW.JPG") SYM(7, "MARROW.JPG") SYM(8, "NEXUS.JPG") SYM(9, "PULSE.JPG")
SYM(10, "RICOCHET.JPG") SYM(11, "SOLSTICE.JPG") SYM(12, "SYNAPSE.JPG") SYM(13, "VORTEX.JPG") SYM(14, "WARPDRIV.JPG")

static const UCHAR *const Start[15] = { Sym0, Sym1, Sym2, Sym3, Sym4, Sym5, Sym6, Sym7, Sym8, Sym9, Sym10, Sym11, Sym12, Sym13, Sym14 };
static const UCHAR *const End[15] = { Sym0End, Sym1End, Sym2End, Sym3End, Sym4End, Sym5End, Sym6End, Sym7End, Sym8End, Sym9End, Sym10End,
                                      Sym11End, Sym12End, Sym13End, Sym14End };

/* the picture, decoded (once) to Size x Size */
PSURFACE ScSymbol(int Index, LONG Size)
{
    static PSURFACE Cache[15];
    static LONG CacheSize[15];
    if (Index < 0 || Index >= 15) return NULL;
    if (Cache[Index] && CacheSize[Index] == Size) return Cache[Index];
    if (Cache[Index]) { GdiFreeSurface(Cache[Index]); Cache[Index] = NULL; }
    ApxImageInfo im;
    memset(&im, 0, sizeof(im));
    if (!ShDecodePictureData((PVOID)Start[Index], (ULONG)(End[Index] - Start[Index]), &im) || im.Width <= 0) return NULL;
    PSURFACE s = GdiCreateSurface(Size, Size);
    if (s) {
        /* box-filtered down to the size wanted */
        for (LONG y = 0; y < Size; y++)
            for (LONG x = 0; x < Size; x++) {
                LONG x0 = x * im.Width / Size, x1 = MAX(x0 + 1, (x + 1) * im.Width / Size), y0 = y * im.Height / Size, y1 = MAX(y0 + 1, (y + 1) * im.Height / Size);
                ULONG r = 0, g = 0, b = 0, n = 0;
                for (LONG sy = y0; sy < y1; sy++)
                    for (LONG sx = x0; sx < x1; sx++) { ULONG p = im.Pixels[sy * im.Width + sx]; r += GetR(p); g += GetG(p); b += GetB(p); n++; }
                s->Bits[y * s->Stride + x] = RGB(r / n * 115 / 256, g / n * 115 / 256, b / n * 115 / 256);   /* at 45% on black */
            }
    }
    ShFreePicture(&im);
    Cache[Index] = s;
    CacheSize[Index] = Size;
    return s;
}
