/*
 * glraster.c - Apex GL's pipeline: fetching vertices from arrays, transforming
 * them, assembling primitives, clipping, and drawing triangles and lines into the
 * color and depth buffers with texturing, fog, alpha test and blending.
 *
 * Built with SSE (the per-thread FPU state makes that safe in the kernel); the
 * per-pixel work is a perspective-correct scanline loop with the attributes'
 * gradients worked out once per triangle.
 */
#include "glp.h"

/* ------------------------------------------------------------ clearing */
VOID GlClearBuffers(GLCTX *c, GLbitfield Mask)
{
    LONG x0 = 0, y0 = 0, x1 = c->Width, y1 = c->Height;
    if (c->Scissor) {
        x0 = MAX(c->ScX, 0); x1 = MIN(c->ScX + c->ScW, c->Width);
        y1 = MIN(c->Height - c->ScY, c->Height); y0 = MAX(c->Height - (c->ScY + c->ScH), 0);
    }
    if (x0 >= x1 || y0 >= y1) return;
    if (Mask & GL_COLOR_BUFFER_BIT) {
        ULONG r = (ULONG)(CLAMP(c->ClearR, 0.0f, 1.0f) * 255 + 0.5f), g = (ULONG)(CLAMP(c->ClearG, 0.0f, 1.0f) * 255 + 0.5f),
              b = (ULONG)(CLAMP(c->ClearB, 0.0f, 1.0f) * 255 + 0.5f);
        ULONG v = r << 16 | g << 8 | b;
        for (LONG y = y0; y < y1; y++) {
            ULONG *p = c->Color + y * c->Width;
            for (LONG x = x0; x < x1; x++) p[x] = v;
        }
    }
    if ((Mask & GL_DEPTH_BUFFER_BIT) && c->DepthMask) {
        float d = CLAMP(c->ClearDepth, 0.0f, 1.0f);
        for (LONG y = y0; y < y1; y++) {
            float *p = c->Depth + y * c->Width;
            for (LONG x = x0; x < x1; x++) p[x] = d;
        }
    }
}

/* ------------------------------------------------------------ vertices */
static int TypeSize(GLenum t)
{
    switch (t) {
    case GL_BYTE: case GL_UNSIGNED_BYTE: return 1;
    case GL_SHORT: case GL_UNSIGNED_SHORT: return 2;
    case GL_DOUBLE: return 8;
    default: return 4;
    }
}

static const UCHAR *ArrayBase(GLCTX *c, GLARRAY *a, LONG *Stride)
{
    *Stride = a->Stride ? a->Stride : a->Size * TypeSize(a->Type);
    if (a->Buffer) {
        GLBUF *b = a->Buffer < GL_MAX_BUF ? c->Buffers[a->Buffer] : NULL;
        return b && b->Data ? b->Data + (ULONG_PTR)a->Ptr : NULL;
    }
    return a->Ptr;
}

static inline float Comp(const UCHAR *p, GLenum t, int i)
{
    switch (t) {
    case GL_FLOAT: return ((const float *)p)[i];
    case GL_SHORT: return ((const SHORT *)p)[i];
    case GL_UNSIGNED_SHORT: return ((const USHORT *)p)[i];
    case GL_INT: return (float)((const LONG *)p)[i];
    case GL_UNSIGNED_INT: return (float)((const ULONG *)p)[i];
    case GL_BYTE: return ((const CHAR *)p)[i];
    case GL_UNSIGNED_BYTE: return p[i];
    case GL_DOUBLE: return (float)((const double *)p)[i];
    }
    return 0;
}

static VOID UpdateMvp(GLCTX *c)
{
    if (!c->MvpDirty) return;
    const GLMAT *p = GlTopMatrix(c, 1), *m = GlTopMatrix(c, 0);
    for (int col = 0; col < 4; col++)
        for (int row = 0; row < 4; row++) {
            float s = 0;
            for (int k = 0; k < 4; k++) s += p->m[k * 4 + row] * m->m[col * 4 + k];
            c->Mvp.m[col * 4 + row] = s;
        }
    c->MvpDirty = FALSE;
}

static BOOLEAN Reserve(GLCTX *c, LONG n)
{
    if (n <= c->XfCap) return TRUE;
    LONG cap = MAX(n, c->XfCap * 2);
    GLVTX *x = ExAllocatePoolWithTag(NonPagedPool, (SIZE_T)cap * sizeof(GLVTX), 'xLGA');
    if (!x) { GlSetError(c, GL_OUT_OF_MEMORY); return FALSE; }
    if (c->Xf) ExFreePool(c->Xf);
    c->Xf = x;
    c->XfCap = cap;
    return TRUE;
}

static inline float FogFactor(GLCTX *c, float EyeZ)
{
    float d = EyeZ < 0 ? -EyeZ : EyeZ, f;
    if (c->FogMode == GL_LINEAR) f = c->FogEnd != c->FogStart ? (c->FogEnd - d) / (c->FogEnd - c->FogStart) : 1.0f;
    else if (c->FogMode == GL_EXP2) { float t = c->FogDensity * d; f = (float)exp(-(double)(t * t)); }
    else f = (float)exp(-(double)(c->FogDensity * d));
    return f < 0 ? 0 : f > 1 ? 1 : f;
}

/* transform one vertex: position, colour, texture coordinates and fog */
static VOID Xform(GLCTX *c, GLVTX *o, float x, float y, float z, float w)
{
    const float *m = c->Mvp.m;
    o->X = m[0] * x + m[4] * y + m[8] * z + m[12] * w;
    o->Y = m[1] * x + m[5] * y + m[9] * z + m[13] * w;
    o->Z = m[2] * x + m[6] * y + m[10] * z + m[14] * w;
    o->W = m[3] * x + m[7] * y + m[11] * z + m[15] * w;
    if (c->Fog) {
        const float *mv = GlTopMatrix(c, 0)->m;
        o->F = FogFactor(c, mv[2] * x + mv[6] * y + mv[10] * z + mv[14] * w);
    } else o->F = 1.0f;
    if (!c->TexIdentity) {
        const float *t = GlTopMatrix(c, 2)->m;
        float u = o->U, v = o->V;
        o->U = t[0] * u + t[4] * v + t[12];
        o->V = t[1] * u + t[5] * v + t[13];
    }
}

static BOOLEAN FetchRange(GLCTX *c, LONG Lo, LONG Hi)
{
    if (!Reserve(c, Hi - Lo + 1)) return FALSE;
    LONG vs, cs = 0, ts = 0;
    const UCHAR *vp = ArrayBase(c, &c->VertexArr, &vs);
    if (!c->VertexArr.On || !vp) return FALSE;
    const UCHAR *cp = c->ColorArr.On ? ArrayBase(c, &c->ColorArr, &cs) : NULL;
    const UCHAR *tp = c->TexArr.On ? ArrayBase(c, &c->TexArr, &ts) : NULL;
    int vn = c->VertexArr.Size, cn = c->ColorArr.Size;
    GLenum vt = c->VertexArr.Type, ct = c->ColorArr.Type, tt = c->TexArr.Type;
    float cscale = ct == GL_UNSIGNED_BYTE ? 1.0f : ct == GL_FLOAT || ct == GL_DOUBLE ? 255.0f : 255.0f / 32767.0f;
    for (LONG i = Lo; i <= Hi; i++) {
        GLVTX *o = &c->Xf[i - Lo];
        const UCHAR *v = vp + i * vs;
        float x, y, z = 0, w = 1;
        if (vt == GL_FLOAT && vn == 3) { const float *f = (const float *)v; x = f[0]; y = f[1]; z = f[2]; }
        else {
            x = Comp(v, vt, 0); y = Comp(v, vt, 1);
            if (vn > 2) z = Comp(v, vt, 2);
            if (vn > 3) w = Comp(v, vt, 3);
        }
        if (cp) {
            const UCHAR *q = cp + i * cs;
            if (ct == GL_UNSIGNED_BYTE) { o->R = q[0]; o->G = q[1]; o->B = q[2]; o->A = cn > 3 ? q[3] : 255.0f; }
            else { o->R = Comp(q, ct, 0) * cscale; o->G = Comp(q, ct, 1) * cscale; o->B = Comp(q, ct, 2) * cscale; o->A = cn > 3 ? Comp(q, ct, 3) * cscale : 255.0f; }
        } else { o->R = c->CurR; o->G = c->CurG; o->B = c->CurB; o->A = c->CurA; }
        if (tp) {
            const UCHAR *q = tp + i * ts;
            if (tt == GL_FLOAT) { o->U = ((const float *)q)[0]; o->V = ((const float *)q)[1]; }
            else { o->U = Comp(q, tt, 0); o->V = Comp(q, tt, 1); }
        } else { o->U = c->CurU; o->V = c->CurV; }
        Xform(c, o, x, y, z, w);
    }
    return TRUE;
}

/* ------------------------------------------------------------ fragments */
typedef struct _RSTATE {
    GLCTX *C;
    GLTEX *Tex;                     /* NULL: no texturing */
    BOOLEAN Linear;
    BOOLEAN Blend, AlphaTest, DepthTest, DepthWrite, Fog;
    GLenum DepthFunc, AlphaFunc, TexEnv, BlendSrc, BlendDst;
    float AlphaRef;
    LONG FogR, FogG, FogB;
    LONG ClipX0, ClipY0, ClipX1, ClipY1;
    ULONG WriteMask;                /* the colour bits written */
    float ZOffset;
} RSTATE;

static inline BOOLEAN Compare(GLenum f, float a, float b)
{
    switch (f) {
    case GL_LESS: return a < b;
    case GL_LEQUAL: return a <= b;
    case GL_GREATER: return a > b;
    case GL_GEQUAL: return a >= b;
    case GL_EQUAL: return a == b;
    case GL_NOTEQUAL: return a != b;
    case GL_NEVER: return FALSE;
    }
    return TRUE;
}

static inline LONG ifloor(float x) { LONG i = (LONG)x; return i - (x < (float)i); }

static inline ULONG Fetch(GLTEX *t, LONG x, LONG y)
{
    if (t->WMask >= 0 && t->WrapS == GL_REPEAT) x &= t->WMask;
    else if (t->WrapS == GL_REPEAT) { x %= t->W; if (x < 0) x += t->W; }
    else x = x < 0 ? 0 : x >= t->W ? t->W - 1 : x;
    if (t->HMask >= 0 && t->WrapT == GL_REPEAT) y &= t->HMask;
    else if (t->WrapT == GL_REPEAT) { y %= t->H; if (y < 0) y += t->H; }
    else y = y < 0 ? 0 : y >= t->H ? t->H - 1 : y;
    return t->Px[y * t->W + x];
}

static inline ULONG Sample(RSTATE *s, float u, float v)
{
    GLTEX *t = s->Tex;
    float fx = u * t->W, fy = v * t->H;
    if (!s->Linear) return Fetch(t, ifloor(fx), ifloor(fy));
    fx -= 0.5f; fy -= 0.5f;
    LONG x0 = ifloor(fx), y0 = ifloor(fy);
    ULONG ax = (ULONG)((fx - x0) * 256), ay = (ULONG)((fy - y0) * 256);
    ULONG c00 = Fetch(t, x0, y0), c10 = Fetch(t, x0 + 1, y0), c01 = Fetch(t, x0, y0 + 1), c11 = Fetch(t, x0 + 1, y0 + 1);
    ULONG out = 0;
    for (int sh = 0; sh < 32; sh += 8) {
        ULONG a = (c00 >> sh) & 255, b = (c10 >> sh) & 255, cc = (c01 >> sh) & 255, d = (c11 >> sh) & 255;
        ULONG top = a * (256 - ax) + b * ax, bot = cc * (256 - ax) + d * ax;
        out |= ((top * (256 - ay) + bot * ay) >> 16) << sh;
    }
    return out;
}

static inline LONG Factor(GLenum f, LONG sc, LONG sa, LONG dc)
{
    switch (f) {
    case GL_ZERO: return 0;
    case GL_ONE: return 256;
    case GL_SRC_ALPHA: return sa + (sa >> 7);
    case GL_ONE_MINUS_SRC_ALPHA: return 256 - (sa + (sa >> 7));
    case GL_SRC_COLOR: return sc + (sc >> 7);
    case GL_ONE_MINUS_SRC_COLOR: return 256 - (sc + (sc >> 7));
    case GL_DST_COLOR: return dc + (dc >> 7);
    case GL_ONE_MINUS_DST_COLOR: return 256 - (dc + (dc >> 7));
    case GL_DST_ALPHA: return 256;
    case GL_ONE_MINUS_DST_ALPHA: return 0;
    }
    return 256;
}

/* one fragment: colour (0..255 each), depth already passed */
static inline VOID Shade(RSTATE *s, ULONG *dst, float *zp, float z, LONG r, LONG g, LONG b, LONG a, float u, float v, float f)
{
    if (s->Tex) {
        ULONG t = Sample(s, u, v);
        LONG tr = (t >> 16) & 255, tg = (t >> 8) & 255, tb = t & 255, ta = t >> 24;
        switch (s->TexEnv) {
        case GL_REPLACE: r = tr; g = tg; b = tb; a = ta; break;
        case GL_DECAL: r = (r * (255 - ta) + tr * ta) / 255; g = (g * (255 - ta) + tg * ta) / 255; b = (b * (255 - ta) + tb * ta) / 255; break;
        case GL_ADD: r = MIN(r + tr, 255); g = MIN(g + tg, 255); b = MIN(b + tb, 255); a = a * ta / 255; break;
        default: r = r * tr / 255; g = g * tg / 255; b = b * tb / 255; a = a * ta / 255; break;
        }
    }
    if (s->AlphaTest && !Compare(s->AlphaFunc, (float)a, s->AlphaRef)) return;
    if (s->Fog) {
        LONG fi = (LONG)(f * 256);
        r = (r * fi + s->FogR * (256 - fi)) >> 8;
        g = (g * fi + s->FogG * (256 - fi)) >> 8;
        b = (b * fi + s->FogB * (256 - fi)) >> 8;
    }
    ULONG d = *dst;
    if (s->Blend) {
        LONG dr = (d >> 16) & 255, dg = (d >> 8) & 255, db = d & 255;
        LONG sfr = Factor(s->BlendSrc, r, a, dr), sfg = Factor(s->BlendSrc, g, a, dg), sfb = Factor(s->BlendSrc, b, a, db);
        LONG dfr = Factor(s->BlendDst, r, a, dr), dfg = Factor(s->BlendDst, g, a, dg), dfb = Factor(s->BlendDst, b, a, db);
        r = (r * sfr + dr * dfr) >> 8; g = (g * sfg + dg * dfg) >> 8; b = (b * sfb + db * dfb) >> 8;
        r = MIN(r, 255); g = MIN(g, 255); b = MIN(b, 255);
    }
    ULONG col = (ULONG)r << 16 | (ULONG)g << 8 | (ULONG)b;
    *dst = (d & ~s->WriteMask) | (col & s->WriteMask);
    if (s->DepthWrite) *zp = z;
}

/* ------------------------------------------------------------ triangles */
#define NA 9    /* z, 1/w, u/w, v/w, r, g, b, a, fog */
typedef struct { float X, Y; float A[NA]; } SVTX;

static VOID Triangle(RSTATE *s, const SVTX *v0, const SVTX *v1, const SVTX *v2)
{
    GLCTX *c = s->C;
    float x0 = v0->X, y0 = v0->Y, x1 = v1->X, y1 = v1->Y, x2 = v2->X, y2 = v2->Y;
    float area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0);
    if (area == 0 || area != area) return;
    float ia = 1.0f / area;
    float dx[NA], dy[NA];
    for (int k = 0; k < NA; k++) {
        float a1 = v1->A[k] - v0->A[k], a2 = v2->A[k] - v0->A[k];
        dx[k] = (a1 * (y2 - y0) - a2 * (y1 - y0)) * ia;
        dy[k] = (a2 * (x1 - x0) - a1 * (x2 - x0)) * ia;
    }
    /* sort by y: a top, b middle, cc bottom */
    const SVTX *a = v0, *b = v1, *cc = v2, *t;
    if (b->Y < a->Y) { t = a; a = b; b = t; }
    if (cc->Y < b->Y) { t = b; b = cc; cc = t; }
    if (b->Y < a->Y) { t = a; a = b; b = t; }
    LONG ys = MAX(ifloor(a->Y - 0.5f) + 1, s->ClipY0);
    LONG ye = MIN(ifloor(cc->Y - 0.5f) + 1, s->ClipY1);
    if (ys >= ye) return;
    float longDx = (cc->X - a->X) / (cc->Y - a->Y);
    float zoff = s->ZOffset;
    LONG W = c->Width;
    for (LONG y = ys; y < ye; y++) {
        float yc = y + 0.5f;
        float xl = a->X + (yc - a->Y) * longDx, xr;
        if (yc < b->Y) xr = b->Y != a->Y ? a->X + (yc - a->Y) * (b->X - a->X) / (b->Y - a->Y) : b->X;
        else xr = cc->Y != b->Y ? b->X + (yc - b->Y) * (cc->X - b->X) / (cc->Y - b->Y) : b->X;
        if (xl > xr) { float q = xl; xl = xr; xr = q; }
        LONG xs = MAX(ifloor(xl - 0.5f) + 1, s->ClipX0), xe = MIN(ifloor(xr - 0.5f) + 1, s->ClipX1);
        if (xs >= xe) continue;
        float ox = xs + 0.5f - x0, oy = yc - y0;
        float z = v0->A[0] + dx[0] * ox + dy[0] * oy + zoff;
        float iw = v0->A[1] + dx[1] * ox + dy[1] * oy;
        float uw = v0->A[2] + dx[2] * ox + dy[2] * oy;
        float vw = v0->A[3] + dx[3] * ox + dy[3] * oy;
        float r = v0->A[4] + dx[4] * ox + dy[4] * oy;
        float g = v0->A[5] + dx[5] * ox + dy[5] * oy;
        float bb = v0->A[6] + dx[6] * ox + dy[6] * oy;
        float al = v0->A[7] + dx[7] * ox + dy[7] * oy;
        float f = v0->A[8] + dx[8] * ox + dy[8] * oy;
        ULONG *cp = c->Color + y * W + xs;
        float *zp = c->Depth + y * W + xs;
        for (LONG x = xs; x < xe; x++, cp++, zp++) {
            if (!s->DepthTest || Compare(s->DepthFunc, z, *zp)) {
                float u = 0, v = 0;
                if (s->Tex) { float w = 1.0f / iw; u = uw * w; v = vw * w; }
                LONG R = (LONG)r, G = (LONG)g, B = (LONG)bb, A = (LONG)al;
                R = R < 0 ? 0 : R > 255 ? 255 : R; G = G < 0 ? 0 : G > 255 ? 255 : G;
                B = B < 0 ? 0 : B > 255 ? 255 : B; A = A < 0 ? 0 : A > 255 ? 255 : A;
                Shade(s, cp, zp, z, R, G, B, A, u, v, f < 0 ? 0 : f > 1 ? 1 : f);
            }
            z += dx[0]; iw += dx[1]; uw += dx[2]; vw += dx[3];
            r += dx[4]; g += dx[5]; bb += dx[6]; al += dx[7]; f += dx[8];
        }
    }
}

/* ------------------------------------------------------------ clipping and projection */
static VOID Project(GLCTX *c, const GLVTX *v, SVTX *o)
{
    float iw = 1.0f / v->W;
    o->X = c->VpX + (v->X * iw + 1.0f) * 0.5f * c->VpW;
    o->Y = c->Height - (c->VpY + (v->Y * iw + 1.0f) * 0.5f * c->VpH);
    o->A[0] = c->DepthNear + (v->Z * iw + 1.0f) * 0.5f * (c->DepthFar - c->DepthNear);
    o->A[1] = iw;
    o->A[2] = v->U * iw;
    o->A[3] = v->V * iw;
    o->A[4] = v->R; o->A[5] = v->G; o->A[6] = v->B; o->A[7] = v->A;
    o->A[8] = v->F;
}

static inline ULONG Outcode(const GLVTX *v)
{
    ULONG o = 0;
    float g = v->W * 8.0f;          /* x and y get a guard band: only far-off points are clipped */
    if (v->X < -g) o |= 1;
    if (v->X > g) o |= 2;
    if (v->Y < -g) o |= 4;
    if (v->Y > g) o |= 8;
    if (v->Z < -v->W) o |= 16;
    if (v->Z > v->W) o |= 32;
    if (v->W <= 1e-6f) o |= 64;
    return o;
}

static inline float PlaneDist(const GLVTX *v, int p)
{
    switch (p) {
    case 0: return v->X + v->W * 8.0f;
    case 1: return v->W * 8.0f - v->X;
    case 2: return v->Y + v->W * 8.0f;
    case 3: return v->W * 8.0f - v->Y;
    case 4: return v->Z + v->W;
    case 5: return v->W - v->Z;
    default: return v->W - 1e-6f;
    }
}

static VOID Lerp(GLVTX *o, const GLVTX *a, const GLVTX *b, float t)
{
    const float *pa = &a->X, *pb = &b->X;
    float *po = &o->X;
    for (int i = 0; i < (int)(sizeof(GLVTX) / sizeof(float)); i++) po[i] = pa[i] + (pb[i] - pa[i]) * t;
}

static VOID PrepareState(GLCTX *c, RSTATE *s)
{
    memset(s, 0, sizeof(*s));
    s->C = c;
    GLTEX *t = c->Texture2D && c->BoundTex < GL_MAX_TEX ? c->Textures[c->BoundTex] : NULL;
    s->Tex = t && t->Px && t->W && t->H ? t : NULL;
    if (s->Tex) {
        /* the filter for minification usually decides; magnification is the same unless both say otherwise */
        GLenum f = s->Tex->MagFilter;
        GLenum m = s->Tex->MinFilter;
        BOOLEAN minLinear = m == GL_LINEAR || m == GL_LINEAR_MIPMAP_NEAREST || m == GL_LINEAR_MIPMAP_LINEAR;
        s->Linear = f == GL_LINEAR && minLinear;
    }
    s->Blend = c->Blend && !(c->BlendSrc == GL_ONE && c->BlendDst == GL_ZERO);
    s->AlphaTest = c->AlphaTest && c->AlphaFunc != GL_ALWAYS;
    s->DepthTest = c->DepthTest;
    s->DepthWrite = c->DepthTest && c->DepthMask;
    s->Fog = c->Fog;
    s->DepthFunc = c->DepthFunc;
    s->AlphaFunc = c->AlphaFunc;
    s->AlphaRef = c->AlphaRef;
    s->TexEnv = c->TexEnv;
    s->BlendSrc = c->BlendSrc;
    s->BlendDst = c->BlendDst;
    s->FogR = (LONG)(CLAMP(c->FogColor[0], 0.0f, 1.0f) * 255);
    s->FogG = (LONG)(CLAMP(c->FogColor[1], 0.0f, 1.0f) * 255);
    s->FogB = (LONG)(CLAMP(c->FogColor[2], 0.0f, 1.0f) * 255);
    s->WriteMask = (c->MaskR ? 0xFF0000u : 0) | (c->MaskG ? 0xFF00u : 0) | (c->MaskB ? 0xFFu : 0);
    s->ClipX0 = 0; s->ClipY0 = 0; s->ClipX1 = c->Width; s->ClipY1 = c->Height;
    if (c->Scissor) {
        s->ClipX0 = MAX(c->ScX, 0); s->ClipX1 = MIN(c->ScX + c->ScW, c->Width);
        s->ClipY0 = MAX(c->Height - (c->ScY + c->ScH), 0); s->ClipY1 = MIN(c->Height - c->ScY, c->Height);
    }
    s->ZOffset = c->PolyOffset ? -c->OffsetUnits * (1.0f / 65536.0f) : 0;
}

static BOOLEAN Culled(GLCTX *c, const SVTX *a, const SVTX *b, const SVTX *d)
{
    if (!c->Cull) return FALSE;
    if (c->CullMode == GL_FRONT_AND_BACK) return TRUE;
    /* screen y grows downward, so counter-clockwise in GL terms is negative area here */
    float area = (b->X - a->X) * (d->Y - a->Y) - (d->X - a->X) * (b->Y - a->Y);
    BOOLEAN ccw = area < 0;
    BOOLEAN front = c->FrontFace == GL_CCW ? ccw : !ccw;
    return c->CullMode == GL_BACK ? !front : front;
}

static VOID ClipTriangle(RSTATE *s, const GLVTX *v0, const GLVTX *v1, const GLVTX *v2)
{
    GLCTX *c = s->C;
    ULONG o0 = Outcode(v0), o1 = Outcode(v1), o2 = Outcode(v2);
    if (o0 & o1 & o2) return;
    SVTX p[12];
    if (!(o0 | o1 | o2)) {
        Project(c, v0, &p[0]); Project(c, v1, &p[1]); Project(c, v2, &p[2]);
        if (!Culled(c, &p[0], &p[1], &p[2])) Triangle(s, &p[0], &p[1], &p[2]);
        return;
    }
    GLVTX buf[2][12];
    int n = 3, cur = 0;
    buf[0][0] = *v0; buf[0][1] = *v1; buf[0][2] = *v2;
    ULONG any = o0 | o1 | o2;
    for (int pl = 0; pl < 7 && n >= 3; pl++) {
        if (!(any & (1u << pl))) continue;
        GLVTX *in = buf[cur], *out = buf[cur ^ 1];
        int m = 0;
        for (int i = 0; i < n && m < 11; i++) {
            const GLVTX *a = &in[i], *b = &in[(i + 1) % n];
            float da = PlaneDist(a, pl), db = PlaneDist(b, pl);
            if (da >= 0) out[m++] = *a;
            if ((da >= 0) != (db >= 0) && m < 11) Lerp(&out[m++], a, b, da / (da - db));
        }
        n = m;
        cur ^= 1;
    }
    if (n < 3) return;
    for (int i = 0; i < n; i++) Project(c, &buf[cur][i], &p[i]);
    if (Culled(c, &p[0], &p[1], &p[2])) return;
    for (int i = 1; i + 1 < n; i++) Triangle(s, &p[0], &p[i], &p[i + 1]);
}

/* ------------------------------------------------------------ lines and points */
static VOID Line(RSTATE *s, const GLVTX *a0, const GLVTX *b0)
{
    GLCTX *c = s->C;
    GLVTX a = *a0, b = *b0;
    /* clip to the near and far planes */
    for (int pl = 4; pl < 7; pl++) {
        float da = PlaneDist(&a, pl), db = PlaneDist(&b, pl);
        if (da < 0 && db < 0) return;
        if (da < 0) Lerp(&a, &a, &b, da / (da - db));
        else if (db < 0) Lerp(&b, &a, &b, da / (da - db));
    }
    SVTX p, q;
    Project(c, &a, &p);
    Project(c, &b, &q);
    float dx = q.X - p.X, dy = q.Y - p.Y;
    float len = MAX(dx < 0 ? -dx : dx, dy < 0 ? -dy : dy);
    LONG n = (LONG)len + 1;
    if (n > 8192) return;
    RSTATE ls = *s;
    ls.Tex = NULL;
    for (LONG i = 0; i <= n; i++) {
        float t = (float)i / n;
        LONG x = ifloor(p.X + dx * t), y = ifloor(p.Y + dy * t);
        if (x < ls.ClipX0 || x >= ls.ClipX1 || y < ls.ClipY0 || y >= ls.ClipY1) continue;
        float z = p.A[0] + (q.A[0] - p.A[0]) * t;
        float *zp = c->Depth + y * c->Width + x;
        if (ls.DepthTest && !Compare(ls.DepthFunc, z, *zp)) continue;
        LONG R = (LONG)(p.A[4] + (q.A[4] - p.A[4]) * t), G = (LONG)(p.A[5] + (q.A[5] - p.A[5]) * t);
        LONG B = (LONG)(p.A[6] + (q.A[6] - p.A[6]) * t), A = (LONG)(p.A[7] + (q.A[7] - p.A[7]) * t);
        Shade(&ls, c->Color + y * c->Width + x, zp, z, CLAMP(R, 0, 255), CLAMP(G, 0, 255), CLAMP(B, 0, 255), CLAMP(A, 0, 255), 0, 0, 1);
    }
}

/* ------------------------------------------------------------ assembly */
static inline LONG Index(GLenum Type, const VOID *Ind, LONG i, LONG First)
{
    if (!Ind) return First + i;
    switch (Type) {
    case GL_UNSIGNED_SHORT: return ((const USHORT *)Ind)[i];
    case GL_UNSIGNED_INT: return (LONG)((const ULONG *)Ind)[i];
    default: return ((const UCHAR *)Ind)[i];
    }
}

static VOID Assemble(GLCTX *c, RSTATE *s, GLenum Mode, LONG Count, GLenum Type, const VOID *Ind, LONG First, LONG Lo)
{
    GLVTX *X = c->Xf;
#define V(i) (&X[Index(Type, Ind, (i), First) - Lo])
    switch (Mode) {
    case GL_TRIANGLES:
        for (LONG i = 0; i + 2 < Count; i += 3) ClipTriangle(s, V(i), V(i + 1), V(i + 2));
        break;
    case GL_QUADS:
        for (LONG i = 0; i + 3 < Count; i += 4) { ClipTriangle(s, V(i), V(i + 1), V(i + 2)); ClipTriangle(s, V(i), V(i + 2), V(i + 3)); }
        break;
    case GL_TRIANGLE_STRIP:
    case GL_QUAD_STRIP:
        for (LONG i = 0; i + 2 < Count; i++) {
            if (i & 1) ClipTriangle(s, V(i + 1), V(i), V(i + 2));
            else ClipTriangle(s, V(i), V(i + 1), V(i + 2));
        }
        break;
    case GL_TRIANGLE_FAN:
    case GL_POLYGON:
        for (LONG i = 1; i + 1 < Count; i++) ClipTriangle(s, V(0), V(i), V(i + 1));
        break;
    case GL_LINES:
        for (LONG i = 0; i + 1 < Count; i += 2) Line(s, V(i), V(i + 1));
        break;
    case GL_LINE_STRIP:
    case GL_LINE_LOOP:
        for (LONG i = 0; i + 1 < Count; i++) Line(s, V(i), V(i + 1));
        if (Mode == GL_LINE_LOOP && Count > 2) Line(s, V(Count - 1), V(0));
        break;
    case GL_POINTS:
        for (LONG i = 0; i < Count; i++) Line(s, V(i), V(i));
        break;
    }
#undef V
}

VOID GlDraw(GLCTX *c, GLenum Mode, LONG First, LONG Count, GLenum IndexType, const VOID *Indices)
{
    const VOID *ind = Indices;
    if (Indices || IndexType) {
        if (c->ElementBuffer) {
            GLBUF *b = c->ElementBuffer < GL_MAX_BUF ? c->Buffers[c->ElementBuffer] : NULL;
            if (!b || !b->Data) return;
            ind = b->Data + (ULONG_PTR)Indices;
        }
        if (!ind) return;
    }
    LONG lo = First, hi = First + Count - 1;
    if (ind) {
        lo = 0x7FFFFFFF; hi = -1;
        for (LONG i = 0; i < Count; i++) { LONG k = Index(IndexType, ind, i, 0); if (k < lo) lo = k; if (k > hi) hi = k; }
        if (hi < lo) return;
    }
    UpdateMvp(c);
    if (!FetchRange(c, lo, hi)) return;
    RSTATE s;
    PrepareState(c, &s);
    Assemble(c, &s, Mode, Count, IndexType, ind, First, lo);
}

VOID GlDrawImmediate(GLCTX *c)
{
    LONG n = c->ImmCount;
    if (n <= 0 || !Reserve(c, n)) return;
    UpdateMvp(c);
    for (LONG i = 0; i < n; i++) {
        const float *v = c->Imm + i * 9;
        GLVTX *o = &c->Xf[i];
        o->R = v[3]; o->G = v[4]; o->B = v[5]; o->A = v[6];
        o->U = v[7]; o->V = v[8];
        Xform(c, o, v[0], v[1], v[2], 1.0f);
    }
    RSTATE s;
    PrepareState(c, &s);
    Assemble(c, &s, c->ImmMode, n, 0, NULL, 0, 0);
}
