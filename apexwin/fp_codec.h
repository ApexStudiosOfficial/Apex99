/*
 * fp_codec.h - the plain-C interface between the shell and the bundled codecs
 * (fp_image.c, fp_mp3.c). No kernel headers here: the codec files build with
 * their own small libc shims.
 */
#ifndef _FP_CODEC_H_
#define _FP_CODEC_H_
#include <stddef.h>
void *ShCodecAlloc(size_t n);
void *ShCodecRealloc(void *p, size_t oldn, size_t n);
void  ShCodecFree(void *p);
void  ShFpuEnable(void);

typedef struct {
    int Width, Height, Frames;      /* frames are stacked: Height rows each */
    unsigned int *Pixels;           /* 0xAARRGGBB, straight alpha */
    int *Delays;                    /* ms per frame (animated GIFs), or 0 */
} ApxImageInfo;
int  ApxDecodeImage(const unsigned char *Data, int Size, ApxImageInfo *Out);   /* PNG, JPEG, GIF, BMP, WebP, SVG */
/* Milestone 31: WebP (fp_webp.c) and SVG (fp_vector.c); an SVG at Width x Height (0 = its own size) */
int  ApxIsWebp(const unsigned char *Data, int Size);
int  ApxDecodeWebp(const unsigned char *Data, int Size, ApxImageInfo *Out);
int  ApxIsSvg(const unsigned char *Data, int Size);
int  ApxDecodeSvg(const unsigned char *Data, int Size, int Width, int Height, ApxImageInfo *Out);
void ApxFreeImage(ApxImageInfo *I);
const char *ApxImageError(void);
unsigned char *ApxEncodePng(const unsigned int *Argb, int W, int H, int *Len);     /* free with ShCodecFree */
unsigned char *ApxEncodeJpg(const unsigned int *Argb, int W, int H, int Quality, int *Len);

/* OpenType and TrueType fonts (fp_otf.c, stb_truetype) */
typedef struct ApxOtf ApxOtf;
ApxOtf *ApxOtfOpen(const unsigned char *Data, int Size);
void    ApxOtfClose(ApxOtf *F);
int     ApxOtfIsCff(ApxOtf *F);
void    ApxOtfName(ApxOtf *F, int Id, char *Out, int Size);
void    ApxOtfMetrics(ApxOtf *F, int PixelHeight, int *Ascent, int *Descent);
unsigned char *ApxOtfGlyph(ApxOtf *F, int Codepoint, int Next, int PixelHeight, int *W, int *H, int *XOff, int *YOff, int *Advance64);

/* MP3 */
typedef struct ApxMp3 ApxMp3;
ApxMp3 *ApxMp3Open(const unsigned char *Data, int Size, int *Rate, int *Channels, int *TotalFrames);
int     ApxMp3Decode(ApxMp3 *M, short *Out, int MaxFrames);   /* PCM frames written, 0 at the end */
void    ApxMp3Close(ApxMp3 *M);

/* MPEG-1 video (fp_mpeg.c, pl_mpeg) */
typedef struct ApxMpeg ApxMpeg;
/* no floating point here: the kernel's own code is built without it */
ApxMpeg *ApxMpegOpen(const unsigned char *Data, int Size, int *W, int *H, int *FrameMs, int *Rate, int *HasAudio, int *DurationMs);
int      ApxMpegNextVideo(ApxMpeg *M, unsigned int *Argb, int *TimeMs);
int      ApxMpegNextAudio(ApxMpeg *M, short *Out);                   /* up to 1152 stereo frames */
int      ApxMpegSeek(ApxMpeg *M, int Ms, unsigned int *Argb, int *TimeMs);   /* the picture at Ms; NextVideo goes on from it */
void     ApxMpegClose(ApxMpeg *M);
#endif
