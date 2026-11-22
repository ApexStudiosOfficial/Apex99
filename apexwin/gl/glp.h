/*
 * glp.h - Apex GL's insides: the context and the pipeline (glraster.c).
 */
#pragma once
#ifdef APEXGL_HOST
#include "glhost.h"                             /* tools/gltest: the pipeline built for Linux, to test it */
#else
#include "../shell.h"
double exp(double); double sin(double); double cos(double);   /* apexwin/fp_math.c */
#endif
#include "apexgl.h"

#define GL_MAX_TEX      4096
#define GL_MAX_BUF      4096
#define GL_STACK        32
#define GL_TEX_LIMIT    4096

typedef struct { float m[16]; } GLMAT;          /* column-major, like OpenGL */

typedef struct _GLTEX {
    LONG W, H;
    ULONG *Px;                                  /* 0xAARRGGBB */
    LONG WMask, HMask;                          /* W-1, H-1 when a power of two, else -1 */
    GLenum MinFilter, MagFilter, WrapS, WrapT;
} GLTEX;

typedef struct _GLBUF {
    UCHAR *Data;
    LONG Size;
} GLBUF;

typedef struct _GLARRAY {
    BOOLEAN On;
    GLint Size;
    GLenum Type;
    GLsizei Stride;
    const UCHAR *Ptr;                           /* or an offset into Buffer */
    GLuint Buffer;
} GLARRAY;

/* a vertex after the transform (clip space) */
typedef struct _GLVTX {
    float X, Y, Z, W;
    float R, G, B, A;                           /* 0..255 */
    float U, V;
    float F;                                    /* fog: 1 = none, 0 = all fog */
} GLVTX;

typedef struct _GLCTX {
    int Window;
    LONG Width, Height;
    ULONG *Color;                               /* 0x00RRGGBB, top row first */
    float *Depth;
    /* state */
    LONG VpX, VpY, VpW, VpH;
    float DepthNear, DepthFar;
    LONG ScX, ScY, ScW, ScH;
    BOOLEAN DepthTest, Blend, AlphaTest, Cull, Texture2D, Fog, Scissor, PolyOffset;
    GLenum DepthFunc, AlphaFunc, BlendSrc, BlendDst, CullMode, FrontFace, TexEnv, FogMode, ShadeModel;
    BOOLEAN DepthMask, MaskR, MaskG, MaskB;
    float AlphaRef;
    float ClearR, ClearG, ClearB, ClearA, ClearDepth;
    float FogStart, FogEnd, FogDensity, FogColor[4];
    float OffsetFactor, OffsetUnits;
    /* matrices */
    GLenum MatrixMode;
    GLMAT Stack[3][GL_STACK];
    int Top[3];
    GLMAT Mvp;
    BOOLEAN MvpDirty, TexIdentity;
    /* arrays */
    GLARRAY VertexArr, ColorArr, TexArr;
    GLuint ArrayBuffer, ElementBuffer;
    GLBUF *Buffers[GL_MAX_BUF];
    /* textures */
    GLTEX *Textures[GL_MAX_TEX];
    GLuint BoundTex;
    GLint UnpackRowLength, UnpackAlignment;
    /* immediate mode */
    GLenum ImmMode;
    BOOLEAN InBegin;
    float CurR, CurG, CurB, CurA, CurU, CurV;
    float *Imm;                                 /* x y z r g b a u v */
    LONG ImmCount, ImmCap;
    /* scratch */
    GLVTX *Xf;
    LONG XfCap;
    GLenum Error;
} GLCTX;

GLCTX *GlCurrent(VOID);
VOID   GlSetError(GLCTX *c, GLenum e);
GLMAT *GlTopMatrix(GLCTX *c, int Which);
/* glraster.c */
VOID   GlDraw(GLCTX *c, GLenum Mode, LONG First, LONG Count, GLenum IndexType, const VOID *Indices);
VOID   GlDrawImmediate(GLCTX *c);
VOID   GlClearBuffers(GLCTX *c, GLbitfield Mask);
