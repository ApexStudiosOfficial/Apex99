/*
 * image.c - image loading: APXI (premultiplied ARGB) and Windows BMP
 */
#include "apxwin.h"
#include "fp_codec.h"
BOOLEAN ShDecodePictureData(PVOID Data, ULONG Size, ApxImageInfo *Out);

PAPXIMAGE ImgFromBuffer(PVOID Data, ULONG size)
{
    PUCHAR d = Data;
    if (!d || size < 12 || memcmp(d, "APXI", 4)) return NULL;
    PAPXIMAGE img = ExAllocatePoolZero(NonPagedPool, sizeof(APXIMAGE), 'gmIA');
    if (!img) return NULL;
    img->Width = *(PUSHORT)(d + 4);
    img->Height = *(PUSHORT)(d + 6);
    img->HotX = *(PSHORT)(d + 8);
    img->HotY = *(PSHORT)(d + 10);
    if (12 + (ULONG)img->Width * img->Height * 4 > size) { ExFreePool(img); return NULL; }
    img->Bits = (PULONG)(d + 12);             /* BGRA in memory == 0xAARRGGBB little-endian */
    return img;
}

PAPXIMAGE ImgLoad(PCSTR ModuleName)
{
    ULONG size;
    PVOID d = KeFindBootModule(ModuleName, &size);
    PAPXIMAGE img = ImgFromBuffer(d, size);
    if (!img) DbgPrint("ApexWin: image %s missing\n", ModuleName);
    return img;
}

#pragma pack(push, 1)
typedef struct { USHORT Type; ULONG Size; USHORT R1, R2; ULONG Offset; } BMP_FILE;
typedef struct { ULONG Size; LONG Width, Height; USHORT Planes, Bpp; ULONG Compression; } BMP_INFO;
#pragma pack(pop)

/* Load a 24/32-bit BMP and scale it (bilinear) to the requested size. */
PSURFACE ImgLoadBitmapScaled(PCSTR ModuleName, LONG W, LONG H)
{
    ULONG size;
    PVOID d = KeFindBootModule(ModuleName, &size);
    return d ? ImgDecodeBitmapScaled(d, size, W, H) : NULL;
}

static PSURFACE DecodeScaled(PVOID Data, ULONG size, LONG W, LONG H, BOOLEAN Cover);

PSURFACE ImgDecodeBitmapScaled(PVOID Data, ULONG size, LONG W, LONG H) { return DecodeScaled(Data, size, W, H, FALSE); }

/* scaled to fill W x H without stretching: the middle of the picture, cropped to the screen's shape
   (the Welcome screen's background fits 4:3, 16:10 and 16:9 screens alike) */
PSURFACE ImgDecodePictureCover(PVOID Data, ULONG size, LONG W, LONG H) { return DecodeScaled(Data, size, W, H, TRUE); }

static PSURFACE DecodeScaled(PVOID Data, ULONG size, LONG W, LONG H, BOOLEAN Cover)
{
    PUCHAR d = Data;
    if (!d || size < 16) return NULL;
    BMP_FILE *bf = (BMP_FILE *)d;
    BMP_INFO *bi = (BMP_INFO *)(d + sizeof(BMP_FILE));
    LONG sw, sh;
    BOOLEAN bottomUp;
    ULONG bpp, stride;
    PUCHAR px;
    ApxImageInfo pic = { 0 };
    if (size >= sizeof(BMP_FILE) + sizeof(BMP_INFO) && bf->Type == 0x4D42 && (bi->Bpp == 24 || bi->Bpp == 32) &&
        bi->Compression == 0) {
        sw = bi->Width; sh = bi->Height < 0 ? -bi->Height : bi->Height;
        bottomUp = bi->Height > 0;
        bpp = bi->Bpp / 8;
        stride = ALIGN_UP(sw * bpp, 4);
        px = d + bf->Offset;
    } else {
        /* PNG, JPEG, GIF or another kind of BMP: the codecs (desktop thread only: they use the FPU) */
        if (!ShDecodePictureData(Data, size, &pic) || !pic.Pixels || pic.Width <= 0 || pic.Height <= 0) return NULL;
        sw = pic.Width; sh = pic.Height;                /* the first frame of an animation */
        bottomUp = FALSE;
        bpp = 4;                                        /* 0xAARRGGBB is B,G,R,A in memory, like a 32-bit BMP */
        stride = sw * 4;
        px = (PUCHAR)pic.Pixels;
    }

    PSURFACE s = GdiCreateSurface(W, H);
    if (!s) { if (pic.Pixels) ApxFreeImage(&pic); return NULL; }
    /* the part of the picture shown: all of it, or (Cover) the middle part with the screen's shape */
    LONG ox = 0, oy = 0, cw = sw, chh = sh;
    if (Cover) {
        if ((LONGLONG)sw * H > (LONGLONG)sh * W) { cw = (LONG)((LONGLONG)sh * W / H); ox = (sw - cw) / 2; }
        else { chh = (LONG)((LONGLONG)sw * H / W); oy = (sh - chh) / 2; }
        if (cw < 1) cw = 1;
        if (chh < 1) chh = 1;
    }
    for (LONG y = 0; y < H; y++) {
        LONG fy = (LONG)(((ULONGLONG)(y * 2 + 1) * chh * 128) / H) - 128 + oy * 256;
        if (fy < 0) fy = 0;
        LONG y0 = fy >> 8, ty = fy & 0xFF;
        LONG y1 = MIN(y0 + 1, sh - 1);
        PUCHAR r0 = px + (bottomUp ? sh - 1 - y0 : y0) * stride;
        PUCHAR r1 = px + (bottomUp ? sh - 1 - y1 : y1) * stride;
        PULONG out = s->Bits + y * s->Stride;
        for (LONG x = 0; x < W; x++) {
            LONG fx = (LONG)(((ULONGLONG)(x * 2 + 1) * cw * 128) / W) - 128 + ox * 256;
            if (fx < 0) fx = 0;
            LONG x0 = fx >> 8, tx = fx & 0xFF;
            LONG x1 = MIN(x0 + 1, sw - 1);
            ULONG c = 0xFF000000;
            for (int ch = 0; ch < 3; ch++) {
                ULONG a = r0[x0 * bpp + ch], b = r0[x1 * bpp + ch];
                ULONG e = r1[x0 * bpp + ch], f = r1[x1 * bpp + ch];
                ULONG top = a * (256 - tx) + b * tx, bot = e * (256 - tx) + f * tx;
                ULONG v = (top * (256 - ty) + bot * ty) >> 16;
                c |= MIN(v, 255u) << (ch * 8);
            }
            out[x] = c;
        }
    }
    if (pic.Pixels) ApxFreeImage(&pic);
    return s;
}

/* bilinear resample of a premultiplied image into a new image */
PAPXIMAGE ImgScale(PAPXIMAGE Src, LONG W, LONG H)
{
    if (!Src || W <= 0 || H <= 0) return NULL;
    PAPXIMAGE img = ExAllocatePoolZero(NonPagedPool, sizeof(APXIMAGE) + W * H * 4, 'gmIA');
    if (!img) return NULL;
    img->Width = W;
    img->Height = H;
    img->Bits = (PULONG)(img + 1);
    for (LONG y = 0; y < H; y++) {
        LONG sy = (y * 2 + 1) * Src->Height * 128 / H - 128;
        if (sy < 0) sy = 0;
        LONG y0 = sy >> 8, fy = sy & 0xFF, y1 = MIN(y0 + 1, Src->Height - 1);
        for (LONG x = 0; x < W; x++) {
            LONG sx = (x * 2 + 1) * Src->Width * 128 / W - 128;
            if (sx < 0) sx = 0;
            LONG x0 = sx >> 8, fx = sx & 0xFF, x1 = MIN(x0 + 1, Src->Width - 1);
            ULONG p00 = Src->Bits[y0 * Src->Width + x0], p01 = Src->Bits[y0 * Src->Width + x1];
            ULONG p10 = Src->Bits[y1 * Src->Width + x0], p11 = Src->Bits[y1 * Src->Width + x1];
            ULONG out = 0;
            for (int sh = 0; sh < 32; sh += 8) {
                ULONG top = ((p00 >> sh) & 0xFF) * (256 - fx) + ((p01 >> sh) & 0xFF) * fx;
                ULONG bot = ((p10 >> sh) & 0xFF) * (256 - fx) + ((p11 >> sh) & 0xFF) * fx;
                out |= MIN((top * (256 - fy) + bot * fy) >> 16, 255u) << sh;
            }
            img->Bits[y * W + x] = out;
        }
    }
    return img;
}

/* the size of a BMP image, or FALSE when it isn't a BMP ApexOS can show (24/32-bit, uncompressed) */
BOOLEAN ImgBitmapSize(PVOID Data, ULONG Size, PLONG W, PLONG H)
{
    PUCHAR d = Data;
    if (!d || Size < 16) return FALSE;
    BMP_FILE *bf = (BMP_FILE *)d;
    BMP_INFO *bi = (BMP_INFO *)(d + sizeof(BMP_FILE));
    if (Size < sizeof(BMP_FILE) + sizeof(BMP_INFO) || bf->Type != 0x4D42 || (bi->Bpp != 24 && bi->Bpp != 32) ||
        bi->Compression != 0) {
        ApxImageInfo pic = { 0 };
        if (!ShDecodePictureData(Data, Size, &pic) || pic.Width <= 0 || pic.Height <= 0) {
            if (pic.Pixels) ApxFreeImage(&pic);
            return FALSE;
        }
        *W = pic.Width;
        *H = pic.Height;
        ApxFreeImage(&pic);
        return TRUE;
    }
    LONG w = bi->Width, h = bi->Height < 0 ? -bi->Height : bi->Height;
    if (w <= 0 || h <= 0) return FALSE;
    ULONG stride = ALIGN_UP((ULONG)w * (bi->Bpp / 8), 4);
    if (bf->Offset + (ULONGLONG)stride * h > Size) return FALSE;
    *W = w;
    *H = h;
    return TRUE;
}
