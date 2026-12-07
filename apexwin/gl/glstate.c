/*
 * glstate.c - Apex GL: contexts and OpenGL's state (everything but drawing,
 * which is glraster.c).
 */
#include "glp.h"

/* ------------------------------------------------------------ contexts */
GLCTX *GlCurrent(VOID) { return (GLCTX *)KeGetCurrentThread()->GlContext; }

VOID GlSetError(GLCTX *c, GLenum e) { if (c && !c->Error) c->Error = e; }

#define CTX(ret) GLCTX *c = GlCurrent(); if (!c) return ret

static VOID Identity(GLMAT *m) { memset(m, 0, sizeof(*m)); m->m[0] = m->m[5] = m->m[10] = m->m[15] = 1.0f; }

static BOOLEAN Resize(GLCTX *c, LONG W, LONG H)
{
    if (W < 1) W = 1;
    if (H < 1) H = 1;
    if (W == c->Width && H == c->Height && c->Color) return TRUE;
    ULONG *col = ExAllocatePoolWithTag(NonPagedPool, (SIZE_T)W * H * 4, 'cLGA');
    float *dep = ExAllocatePoolWithTag(NonPagedPool, (SIZE_T)W * H * 4, 'dLGA');
    if (!col || !dep) { if (col) ExFreePool(col); if (dep) ExFreePool(dep); return FALSE; }
    memset(col, 0, (SIZE_T)W * H * 4);
    for (LONG i = 0; i < W * H; i++) dep[i] = 1.0f;
    if (c->Color) ExFreePool(c->Color);
    if (c->Depth) ExFreePool(c->Depth);
    c->Color = col;
    c->Depth = dep;
    c->Width = W;
    c->Height = H;
    return TRUE;
}

void *ApexGlCreateContext(int Window)
{
    GLCTX *c = ExAllocatePoolZero(NonPagedPool, sizeof(GLCTX), 'xLGA');
    if (!c) return NULL;
    int w = 640, h = 480;
    if (Window) ApexWinGetSize(Window, &w, &h);
    c->Window = Window;
    if (!Resize(c, w, h)) { ExFreePool(c); return NULL; }
    c->VpW = c->ScW = w;
    c->VpH = c->ScH = h;
    c->DepthNear = 0.0f;
    c->DepthFar = 1.0f;
    c->DepthFunc = GL_LESS;
    c->AlphaFunc = GL_ALWAYS;
    c->BlendSrc = GL_ONE;
    c->BlendDst = GL_ZERO;
    c->CullMode = GL_BACK;
    c->FrontFace = GL_CCW;
    c->TexEnv = GL_MODULATE;
    c->FogMode = GL_EXP;
    c->FogEnd = 1.0f;
    c->FogDensity = 1.0f;
    c->ShadeModel = GL_SMOOTH;
    c->DepthMask = c->MaskR = c->MaskG = c->MaskB = TRUE;
    c->ClearDepth = 1.0f;
    c->MatrixMode = GL_MODELVIEW;
    for (int i = 0; i < 3; i++) Identity(&c->Stack[i][0]);
    c->MvpDirty = TRUE;
    c->TexIdentity = TRUE;
    c->CurR = c->CurG = c->CurB = c->CurA = 255.0f;
    c->UnpackAlignment = 4;
    c->VertexArr.Size = 4; c->VertexArr.Type = GL_FLOAT;
    c->ColorArr.Size = 4; c->ColorArr.Type = GL_FLOAT;
    c->TexArr.Size = 4; c->TexArr.Type = GL_FLOAT;
    DbgPrint("ApexGL: context %p for window %d, %dx%d\n", c, Window, w, h);
    return c;
}

int ApexGlMakeCurrent(void *Context)
{
    KeGetCurrentThread()->GlContext = Context;
    return 1;
}

void ApexGlDeleteContext(void *Context)
{
    GLCTX *c = Context;
    if (!c) return;
    if (GlCurrent() == c) KeGetCurrentThread()->GlContext = NULL;
    for (int i = 0; i < GL_MAX_TEX; i++) if (c->Textures[i]) { if (c->Textures[i]->Px) ExFreePool(c->Textures[i]->Px); ExFreePool(c->Textures[i]); }
    for (int i = 0; i < GL_MAX_BUF; i++) if (c->Buffers[i]) { if (c->Buffers[i]->Data) ExFreePool(c->Buffers[i]->Data); ExFreePool(c->Buffers[i]); }
    if (c->Color) ExFreePool(c->Color);
    if (c->Depth) ExFreePool(c->Depth);
    if (c->Imm) ExFreePool(c->Imm);
    if (c->Xf) ExFreePool(c->Xf);
    ExFreePool(c);
}

void ApexGlSwapBuffers(void *Context)
{
    GLCTX *c = Context ? (GLCTX *)Context : GlCurrent();
    if (!c) return;
    if (c->Window) {
        ApexWinPresent(c->Window, (const uint32_t *)c->Color, c->Width, c->Height, c->Width);
        int w, h;
        ApexWinGetSize(c->Window, &w, &h);
        if (w > 0 && h > 0 && (w != c->Width || h != c->Height)) Resize(c, w, h);
    }
}

/* ------------------------------------------------------------ errors and queries */
GLenum glGetError(void) { CTX(GL_NO_ERROR); GLenum e = c->Error; c->Error = GL_NO_ERROR; return e; }

const GLubyte *glGetString(GLenum name)
{
    switch (name) {
    case GL_VENDOR: return (const GLubyte *)"Apex99";
    case GL_RENDERER: return (const GLubyte *)"Apex GL (software)";
    case GL_VERSION: return (const GLubyte *)"1.5 Apex GL";
    case GL_EXTENSIONS: return (const GLubyte *)"GL_ARB_vertex_buffer_object GL_EXT_bgra GL_EXT_texture_format_BGRA8888 GL_EXT_packed_pixels";
    }
    return (const GLubyte *)"";
}

static BOOLEAN *Cap(GLCTX *c, GLenum cap)
{
    switch (cap) {
    case GL_DEPTH_TEST: return &c->DepthTest;
    case GL_BLEND: return &c->Blend;
    case GL_ALPHA_TEST: return &c->AlphaTest;
    case GL_CULL_FACE: return &c->Cull;
    case GL_TEXTURE_2D: return &c->Texture2D;
    case GL_FOG: return &c->Fog;
    case GL_SCISSOR_TEST: return &c->Scissor;
    case GL_POLYGON_OFFSET_FILL: return &c->PolyOffset;
    }
    return NULL;
}

void glEnable(GLenum cap) { CTX(); BOOLEAN *b = Cap(c, cap); if (b) *b = TRUE; }
void glDisable(GLenum cap) { CTX(); BOOLEAN *b = Cap(c, cap); if (b) *b = FALSE; }
GLboolean glIsEnabled(GLenum cap)
{
    CTX(0);
    switch (cap) {
    case GL_VERTEX_ARRAY: return c->VertexArr.On;
    case GL_COLOR_ARRAY: return c->ColorArr.On;
    case GL_TEXTURE_COORD_ARRAY: return c->TexArr.On;
    }
    BOOLEAN *b = Cap(c, cap);
    return b ? *b : 0;
}

void glGetIntegerv(GLenum pname, GLint *p)
{
    CTX();
    switch (pname) {
    case GL_VIEWPORT: p[0] = c->VpX; p[1] = c->VpY; p[2] = c->VpW; p[3] = c->VpH; break;
    case GL_SCISSOR_BOX: p[0] = c->ScX; p[1] = c->ScY; p[2] = c->ScW; p[3] = c->ScH; break;
    case GL_MAX_TEXTURE_SIZE: p[0] = GL_TEX_LIMIT; break;
    case GL_MAX_VIEWPORT_DIMS: p[0] = p[1] = 4096; break;
    case GL_DEPTH_BITS: p[0] = 24; break;
    case GL_RED_BITS: case GL_GREEN_BITS: case GL_BLUE_BITS: case GL_ALPHA_BITS: p[0] = 8; break;
    case GL_STENCIL_BITS: p[0] = 0; break;
    case GL_MATRIX_MODE: p[0] = (GLint)c->MatrixMode; break;
    case GL_DEPTH_FUNC: p[0] = (GLint)c->DepthFunc; break;
    case GL_UNPACK_ALIGNMENT: p[0] = c->UnpackAlignment; break;
    case GL_PACK_ALIGNMENT: p[0] = 4; break;
    default: p[0] = 0; break;
    }
}

void glGetBooleanv(GLenum pname, GLboolean *p)
{
    CTX();
    if (pname == GL_DEPTH_WRITEMASK) { p[0] = c->DepthMask; return; }
    if (pname == GL_COLOR_WRITEMASK) { p[0] = c->MaskR; p[1] = c->MaskG; p[2] = c->MaskB; p[3] = 1; return; }
    p[0] = glIsEnabled(pname);
}

void glGetFloatv(GLenum pname, GLfloat *p)
{
    CTX();
    switch (pname) {
    case GL_MODELVIEW_MATRIX: memcpy(p, GlTopMatrix(c, 0)->m, 64); return;
    case GL_PROJECTION_MATRIX: memcpy(p, GlTopMatrix(c, 1)->m, 64); return;
    case GL_TEXTURE_MATRIX: memcpy(p, GlTopMatrix(c, 2)->m, 64); return;
    case GL_COLOR_CLEAR_VALUE: p[0] = c->ClearR; p[1] = c->ClearG; p[2] = c->ClearB; p[3] = c->ClearA; return;
    case GL_DEPTH_CLEAR_VALUE: p[0] = c->ClearDepth; return;
    }
    GLint i[4] = { 0 };
    glGetIntegerv(pname, i);
    for (int k = 0; k < 4; k++) p[k] = (float)i[k];
}

void glHint(GLenum target, GLenum mode) { (void)target; (void)mode; }
void glFinish(void) {}
void glFlush(void) {}
void glLineWidth(GLfloat width) { (void)width; }
void glShadeModel(GLenum mode) { CTX(); c->ShadeModel = mode; }
void glNormal3f(GLfloat nx, GLfloat ny, GLfloat nz) { (void)nx; (void)ny; (void)nz; }

/* ------------------------------------------------------------ fragment state */
void glAlphaFunc(GLenum func, GLclampf ref) { CTX(); c->AlphaFunc = func; c->AlphaRef = ref < 0 ? 0 : ref > 1 ? 255.0f : ref * 255.0f; }
void glBlendFunc(GLenum s, GLenum d) { CTX(); c->BlendSrc = s; c->BlendDst = d; }
void glDepthFunc(GLenum func) { CTX(); c->DepthFunc = func; }
void glDepthMask(GLboolean flag) { CTX(); c->DepthMask = flag != 0; }
void glDepthRange(GLclampd n, GLclampd f) { CTX(); c->DepthNear = (float)n; c->DepthFar = (float)f; }
void glColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a) { CTX(); (void)a; c->MaskR = r != 0; c->MaskG = g != 0; c->MaskB = b != 0; }
void glCullFace(GLenum mode) { CTX(); c->CullMode = mode; }
void glFrontFace(GLenum mode) { CTX(); c->FrontFace = mode; }
void glPolygonOffset(GLfloat factor, GLfloat units) { CTX(); c->OffsetFactor = factor; c->OffsetUnits = units; }
void glViewport(GLint x, GLint y, GLsizei w, GLsizei h) { CTX(); c->VpX = x; c->VpY = y; c->VpW = w; c->VpH = h; }
void glScissor(GLint x, GLint y, GLsizei w, GLsizei h) { CTX(); c->ScX = x; c->ScY = y; c->ScW = w; c->ScH = h; }
void glClearColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a) { CTX(); c->ClearR = r; c->ClearG = g; c->ClearB = b; c->ClearA = a; }
void glClearDepth(GLclampd d) { CTX(); c->ClearDepth = (float)d; }
void glClearDepthf(GLclampf d) { CTX(); c->ClearDepth = d; }
void glClear(GLbitfield mask) { CTX(); GlClearBuffers(c, mask); }

void glFogf(GLenum pname, GLfloat v)
{
    CTX();
    switch (pname) {
    case GL_FOG_MODE: c->FogMode = (GLenum)v; break;
    case GL_FOG_DENSITY: c->FogDensity = v; break;
    case GL_FOG_START: c->FogStart = v; break;
    case GL_FOG_END: c->FogEnd = v; break;
    }
}
void glFogi(GLenum pname, GLint v) { if (pname == GL_FOG_MODE) { CTX(); c->FogMode = (GLenum)v; } else glFogf(pname, (float)v); }
void glFogfv(GLenum pname, const GLfloat *v)
{
    CTX();
    if (pname == GL_FOG_COLOR) { for (int i = 0; i < 4; i++) c->FogColor[i] = v[i]; }
    else glFogf(pname, v[0]);
}

void glTexEnvi(GLenum target, GLenum pname, GLint v) { CTX(); if (target == GL_TEXTURE_ENV && pname == GL_TEXTURE_ENV_MODE) c->TexEnv = (GLenum)v; }
void glTexEnvf(GLenum target, GLenum pname, GLfloat v) { glTexEnvi(target, pname, (GLint)v); }

/* ------------------------------------------------------------ matrices */
GLMAT *GlTopMatrix(GLCTX *c, int Which) { return &c->Stack[Which][c->Top[Which]]; }

static int ModeIndex(GLenum m) { return m == GL_PROJECTION ? 1 : m == GL_TEXTURE ? 2 : 0; }
static GLMAT *Cur(GLCTX *c) { return GlTopMatrix(c, ModeIndex(c->MatrixMode)); }

static VOID Changed(GLCTX *c)
{
    c->MvpDirty = TRUE;
    GLMAT *t = GlTopMatrix(c, 2);
    c->TexIdentity = t->m[0] == 1 && t->m[5] == 1 && t->m[10] == 1 && t->m[15] == 1 && t->m[1] == 0 && t->m[2] == 0 &&
                     t->m[3] == 0 && t->m[4] == 0 && t->m[6] == 0 && t->m[7] == 0 && t->m[8] == 0 && t->m[9] == 0 &&
                     t->m[11] == 0 && t->m[12] == 0 && t->m[13] == 0 && t->m[14] == 0;
}

static VOID Mul(GLMAT *r, const GLMAT *a, const GLMAT *b)
{
    GLMAT t;
    for (int col = 0; col < 4; col++)
        for (int row = 0; row < 4; row++) {
            float s = 0;
            for (int k = 0; k < 4; k++) s += a->m[k * 4 + row] * b->m[col * 4 + k];
            t.m[col * 4 + row] = s;
        }
    *r = t;
}

void glMatrixMode(GLenum mode) { CTX(); c->MatrixMode = mode; }
void glLoadIdentity(void) { CTX(); Identity(Cur(c)); Changed(c); }
void glLoadMatrixf(const GLfloat *m) { CTX(); memcpy(Cur(c)->m, m, 64); Changed(c); }
void glMultMatrixf(const GLfloat *m) { CTX(); GLMAT b; memcpy(b.m, m, 64); Mul(Cur(c), Cur(c), &b); Changed(c); }

void glPushMatrix(void)
{
    CTX();
    int i = ModeIndex(c->MatrixMode);
    if (c->Top[i] + 1 >= GL_STACK) { GlSetError(c, GL_STACK_OVERFLOW); return; }
    c->Stack[i][c->Top[i] + 1] = c->Stack[i][c->Top[i]];
    c->Top[i]++;
}

void glPopMatrix(void)
{
    CTX();
    int i = ModeIndex(c->MatrixMode);
    if (!c->Top[i]) { GlSetError(c, GL_STACK_UNDERFLOW); return; }
    c->Top[i]--;
    Changed(c);
}

void glTranslatef(GLfloat x, GLfloat y, GLfloat z)
{
    GLMAT t;
    Identity(&t);
    t.m[12] = x; t.m[13] = y; t.m[14] = z;
    glMultMatrixf(t.m);
}

void glScalef(GLfloat x, GLfloat y, GLfloat z)
{
    GLMAT t;
    Identity(&t);
    t.m[0] = x; t.m[5] = y; t.m[10] = z;
    glMultMatrixf(t.m);
}

void glRotatef(GLfloat angle, GLfloat x, GLfloat y, GLfloat z)
{
    float len = __builtin_sqrtf(x * x + y * y + z * z);
    if (len == 0) return;
    x /= len; y /= len; z /= len;
    double a = angle * 3.14159265358979 / 180.0;
    float s = (float)sin(a), co = (float)cos(a), ic = 1 - co;
    GLMAT r;
    Identity(&r);
    r.m[0] = x * x * ic + co;     r.m[4] = x * y * ic - z * s; r.m[8] = x * z * ic + y * s;
    r.m[1] = y * x * ic + z * s;  r.m[5] = y * y * ic + co;    r.m[9] = y * z * ic - x * s;
    r.m[2] = x * z * ic - y * s;  r.m[6] = y * z * ic + x * s; r.m[10] = z * z * ic + co;
    glMultMatrixf(r.m);
}

void glOrtho(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f)
{
    GLMAT m;
    Identity(&m);
    m.m[0] = (float)(2 / (r - l));
    m.m[5] = (float)(2 / (t - b));
    m.m[10] = (float)(-2 / (f - n));
    m.m[12] = (float)(-(r + l) / (r - l));
    m.m[13] = (float)(-(t + b) / (t - b));
    m.m[14] = (float)(-(f + n) / (f - n));
    glMultMatrixf(m.m);
}

void glFrustum(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f)
{
    GLMAT m;
    memset(&m, 0, sizeof(m));
    m.m[0] = (float)(2 * n / (r - l));
    m.m[5] = (float)(2 * n / (t - b));
    m.m[8] = (float)((r + l) / (r - l));
    m.m[9] = (float)((t + b) / (t - b));
    m.m[10] = (float)(-(f + n) / (f - n));
    m.m[11] = -1;
    m.m[14] = (float)(-2 * f * n / (f - n));
    glMultMatrixf(m.m);
}

/* ------------------------------------------------------------ arrays and buffers */
static VOID SetArray(GLCTX *c, GLARRAY *a, GLint size, GLenum type, GLsizei stride, const GLvoid *p)
{
    a->Size = size;
    a->Type = type;
    a->Stride = stride;
    a->Ptr = p;
    a->Buffer = c->ArrayBuffer;
}
void glVertexPointer(GLint s, GLenum t, GLsizei st, const GLvoid *p) { CTX(); SetArray(c, &c->VertexArr, s, t, st, p); }
void glColorPointer(GLint s, GLenum t, GLsizei st, const GLvoid *p) { CTX(); SetArray(c, &c->ColorArr, s, t, st, p); }
void glTexCoordPointer(GLint s, GLenum t, GLsizei st, const GLvoid *p) { CTX(); SetArray(c, &c->TexArr, s, t, st, p); }

static GLARRAY *ClientArray(GLCTX *c, GLenum a)
{
    switch (a) {
    case GL_VERTEX_ARRAY: return &c->VertexArr;
    case GL_COLOR_ARRAY: return &c->ColorArr;
    case GL_TEXTURE_COORD_ARRAY: return &c->TexArr;
    }
    return NULL;
}
void glEnableClientState(GLenum a) { CTX(); GLARRAY *x = ClientArray(c, a); if (x) x->On = TRUE; }
void glDisableClientState(GLenum a) { CTX(); GLARRAY *x = ClientArray(c, a); if (x) x->On = FALSE; }

void glGenBuffers(GLsizei n, GLuint *out)
{
    CTX();
    for (GLsizei i = 0; i < n; i++) {
        out[i] = 0;
        for (int k = 1; k < GL_MAX_BUF; k++)
            if (!c->Buffers[k]) {
                c->Buffers[k] = ExAllocatePoolZero(NonPagedPool, sizeof(GLBUF), 'bLGA');
                if (c->Buffers[k]) out[i] = (GLuint)k;
                break;
            }
        if (!out[i]) GlSetError(c, GL_OUT_OF_MEMORY);
    }
}

void glDeleteBuffers(GLsizei n, const GLuint *ids)
{
    CTX();
    for (GLsizei i = 0; i < n; i++) {
        GLuint id = ids[i];
        if (!id || id >= GL_MAX_BUF || !c->Buffers[id]) continue;
        if (c->Buffers[id]->Data) ExFreePool(c->Buffers[id]->Data);
        ExFreePool(c->Buffers[id]);
        c->Buffers[id] = NULL;
        if (c->ArrayBuffer == id) c->ArrayBuffer = 0;
        if (c->ElementBuffer == id) c->ElementBuffer = 0;
    }
}

GLboolean glIsBuffer(GLuint id) { CTX(0); return id && id < GL_MAX_BUF && c->Buffers[id]; }

void glBindBuffer(GLenum target, GLuint id)
{
    CTX();
    if (id >= GL_MAX_BUF) { GlSetError(c, GL_INVALID_VALUE); return; }
    if (id && !c->Buffers[id]) c->Buffers[id] = ExAllocatePoolZero(NonPagedPool, sizeof(GLBUF), 'bLGA');
    if (target == GL_ARRAY_BUFFER) c->ArrayBuffer = id;
    else if (target == GL_ELEMENT_ARRAY_BUFFER) c->ElementBuffer = id;
}

static GLBUF *Bound(GLCTX *c, GLenum target)
{
    GLuint id = target == GL_ARRAY_BUFFER ? c->ArrayBuffer : target == GL_ELEMENT_ARRAY_BUFFER ? c->ElementBuffer : 0;
    return id ? c->Buffers[id] : NULL;
}

void glBufferData(GLenum target, GLsizeiptr size, const GLvoid *data, GLenum usage)
{
    CTX();
    (void)usage;
    GLBUF *b = Bound(c, target);
    if (!b) { GlSetError(c, GL_INVALID_OPERATION); return; }
    if (size != b->Size) {
        UCHAR *n = size > 0 ? ExAllocatePoolWithTag(NonPagedPool, (SIZE_T)size, 'dLGA') : NULL;
        if (size > 0 && !n) { GlSetError(c, GL_OUT_OF_MEMORY); return; }
        if (b->Data) ExFreePool(b->Data);
        b->Data = n;
        b->Size = (LONG)size;
    }
    if (data && size > 0) memcpy(b->Data, data, (SIZE_T)size);
}

void glBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const GLvoid *data)
{
    CTX();
    GLBUF *b = Bound(c, target);
    if (!b || offset < 0 || offset + size > b->Size) { GlSetError(c, GL_INVALID_VALUE); return; }
    memcpy(b->Data + offset, data, (SIZE_T)size);
}

/* ------------------------------------------------------------ textures */
void glGenTextures(GLsizei n, GLuint *out)
{
    CTX();
    for (GLsizei i = 0; i < n; i++) {
        out[i] = 0;
        for (int k = 1; k < GL_MAX_TEX; k++)
            if (!c->Textures[k]) {
                GLTEX *t = ExAllocatePoolZero(NonPagedPool, sizeof(GLTEX), 'tLGA');
                if (!t) break;
                t->MinFilter = GL_NEAREST_MIPMAP_LINEAR;
                t->MagFilter = GL_LINEAR;
                t->WrapS = t->WrapT = GL_REPEAT;
                c->Textures[k] = t;
                out[i] = (GLuint)k;
                break;
            }
        if (!out[i]) GlSetError(c, GL_OUT_OF_MEMORY);
    }
}

void glDeleteTextures(GLsizei n, const GLuint *ids)
{
    CTX();
    for (GLsizei i = 0; i < n; i++) {
        GLuint id = ids[i];
        if (!id || id >= GL_MAX_TEX || !c->Textures[id]) continue;
        if (c->Textures[id]->Px) ExFreePool(c->Textures[id]->Px);
        ExFreePool(c->Textures[id]);
        c->Textures[id] = NULL;
        if (c->BoundTex == id) c->BoundTex = 0;
    }
}

GLboolean glIsTexture(GLuint id) { CTX(0); return id && id < GL_MAX_TEX && c->Textures[id]; }

static GLTEX *BoundTexture(GLCTX *c, BOOLEAN Create)
{
    GLuint id = c->BoundTex;
    if (id >= GL_MAX_TEX) return NULL;
    if (!c->Textures[id] && Create) {
        GLTEX *t = ExAllocatePoolZero(NonPagedPool, sizeof(GLTEX), 'tLGA');
        if (!t) return NULL;
        t->MinFilter = GL_NEAREST_MIPMAP_LINEAR;
        t->MagFilter = GL_LINEAR;
        t->WrapS = t->WrapT = GL_REPEAT;
        c->Textures[id] = t;
    }
    return c->Textures[id];
}

void glBindTexture(GLenum target, GLuint id)
{
    CTX();
    (void)target;
    if (id >= GL_MAX_TEX) { GlSetError(c, GL_INVALID_VALUE); return; }
    c->BoundTex = id;
    if (id) BoundTexture(c, TRUE);
}

void glTexParameteri(GLenum target, GLenum pname, GLint v)
{
    CTX();
    (void)target;
    GLTEX *t = BoundTexture(c, TRUE);
    if (!t) return;
    switch (pname) {
    case GL_TEXTURE_MIN_FILTER: t->MinFilter = (GLenum)v; break;
    case GL_TEXTURE_MAG_FILTER: t->MagFilter = (GLenum)v; break;
    case GL_TEXTURE_WRAP_S: t->WrapS = (GLenum)v; break;
    case GL_TEXTURE_WRAP_T: t->WrapT = (GLenum)v; break;
    }
}
void glTexParameterf(GLenum target, GLenum pname, GLfloat v) { glTexParameteri(target, pname, (GLint)v); }

void glPixelStorei(GLenum pname, GLint v)
{
    CTX();
    if (pname == GL_UNPACK_ROW_LENGTH) c->UnpackRowLength = v;
    else if (pname == GL_UNPACK_ALIGNMENT) c->UnpackAlignment = v > 0 ? v : 4;
}

static int PixelSize(GLenum format, GLenum type)
{
    if (type == GL_UNSIGNED_INT_8_8_8_8_REV || type == GL_UNSIGNED_INT_8_8_8_8) return 4;
    if (type == GL_UNSIGNED_SHORT_5_6_5) return 2;
    switch (format) {
    case GL_RGBA: case GL_BGRA: return 4;
    case GL_RGB: case GL_BGR: return 3;
    case GL_LUMINANCE_ALPHA: return 2;
    default: return 1;
    }
}

/* one row of the program's pixels into 0xAARRGGBB */
static VOID ConvertRow(ULONG *Out, const UCHAR *In, LONG N, GLenum format, GLenum type)
{
    if ((format == GL_BGRA && (type == GL_UNSIGNED_BYTE || type == GL_UNSIGNED_INT_8_8_8_8_REV))) { memcpy(Out, In, (SIZE_T)N * 4); return; }
    for (LONG i = 0; i < N; i++) {
        ULONG r, g, b, a = 255;
        if (type == GL_UNSIGNED_SHORT_5_6_5) {
            USHORT v = ((const USHORT *)In)[i];
            r = (v >> 11) * 255 / 31; g = ((v >> 5) & 63) * 255 / 63; b = (v & 31) * 255 / 31;
        } else if (type == GL_UNSIGNED_INT_8_8_8_8_REV && format == GL_RGBA) {
            ULONG v = ((const ULONG *)In)[i];
            r = v & 255; g = (v >> 8) & 255; b = (v >> 16) & 255; a = v >> 24;
        } else {
            switch (format) {
            case GL_RGBA: r = In[i * 4]; g = In[i * 4 + 1]; b = In[i * 4 + 2]; a = In[i * 4 + 3]; break;
            case GL_RGB: r = In[i * 3]; g = In[i * 3 + 1]; b = In[i * 3 + 2]; break;
            case GL_BGR: b = In[i * 3]; g = In[i * 3 + 1]; r = In[i * 3 + 2]; break;
            case GL_BGRA: b = In[i * 4]; g = In[i * 4 + 1]; r = In[i * 4 + 2]; a = In[i * 4 + 3]; break;
            case GL_LUMINANCE: r = g = b = In[i]; break;
            case GL_LUMINANCE_ALPHA: r = g = b = In[i * 2]; a = In[i * 2 + 1]; break;
            case GL_ALPHA: r = g = b = 255; a = In[i]; break;
            default: r = g = b = In[i]; break;
            }
        }
        Out[i] = a << 24 | r << 16 | g << 8 | b;
    }
}

static LONG RowBytes(GLCTX *c, LONG Width, GLenum format, GLenum type)
{
    LONG n = (c->UnpackRowLength > 0 ? c->UnpackRowLength : Width) * PixelSize(format, type);
    LONG al = c->UnpackAlignment;
    return (n + al - 1) / al * al;
}

void glTexImage2D(GLenum target, GLint level, GLint internalformat, GLsizei w, GLsizei h, GLint border,
                  GLenum format, GLenum type, const GLvoid *pixels)
{
    CTX();
    (void)target; (void)internalformat; (void)border;
    if (level != 0) return;                     /* mipmaps aren't used: level 0 is drawn */
    if (w < 0 || h < 0 || w > GL_TEX_LIMIT || h > GL_TEX_LIMIT) { GlSetError(c, GL_INVALID_VALUE); return; }
    GLTEX *t = BoundTexture(c, TRUE);
    if (!t) return;
    ULONG *px = w && h ? ExAllocatePoolWithTag(NonPagedPool, (SIZE_T)w * h * 4, 'pLGA') : NULL;
    if (w && h && !px) { GlSetError(c, GL_OUT_OF_MEMORY); return; }
    if (t->Px) ExFreePool(t->Px);
    t->Px = px;
    t->W = w;
    t->H = h;
    t->WMask = (w & (w - 1)) ? -1 : w - 1;
    t->HMask = (h & (h - 1)) ? -1 : h - 1;
    if (!px) return;
    if (!pixels) { memset(px, 0, (SIZE_T)w * h * 4); return; }
    LONG rb = RowBytes(c, w, format, type);
    for (LONG y = 0; y < h; y++) ConvertRow(px + y * w, (const UCHAR *)pixels + y * rb, w, format, type);
}

void glTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, const GLvoid *pixels)
{
    CTX();
    (void)target;
    if (level != 0 || !pixels) return;
    GLTEX *t = BoundTexture(c, FALSE);
    if (!t || !t->Px || x < 0 || y < 0 || x + w > t->W || y + h > t->H) { GlSetError(c, GL_INVALID_VALUE); return; }
    LONG rb = RowBytes(c, w, format, type);
    for (LONG r = 0; r < h; r++) ConvertRow(t->Px + (y + r) * t->W + x, (const UCHAR *)pixels + r * rb, w, format, type);
}

void glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, GLvoid *pixels)
{
    CTX();
    (void)type;
    UCHAR *out = pixels;
    int ps = format == GL_RGB || format == GL_BGR ? 3 : 4;
    LONG rowb = (w * ps + 3) & ~3;
    for (LONG r = 0; r < h; r++) {
        LONG sy = c->Height - 1 - (y + r);              /* GL's rows go up */
        for (LONG i = 0; i < w; i++) {
            LONG sx = x + i;
            ULONG v = sy >= 0 && sy < c->Height && sx >= 0 && sx < c->Width ? c->Color[sy * c->Width + sx] : 0;
            UCHAR R = (UCHAR)(v >> 16), G = (UCHAR)(v >> 8), B = (UCHAR)v;
            UCHAR *o = out + r * rowb + i * ps;
            if (format == GL_BGRA || format == GL_BGR) { o[0] = B; o[1] = G; o[2] = R; }
            else { o[0] = R; o[1] = G; o[2] = B; }
            if (ps == 4) o[3] = 255;
        }
    }
}

/* ------------------------------------------------------------ immediate mode */
void glColor4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a) { CTX(); c->CurR = r * 255; c->CurG = g * 255; c->CurB = b * 255; c->CurA = a * 255; }
void glColor3f(GLfloat r, GLfloat g, GLfloat b) { glColor4f(r, g, b, 1.0f); }
void glColor4fv(const GLfloat *v) { glColor4f(v[0], v[1], v[2], v[3]); }
void glColor4ub(GLubyte r, GLubyte g, GLubyte b, GLubyte a) { CTX(); c->CurR = r; c->CurG = g; c->CurB = b; c->CurA = a; }
void glColor3ub(GLubyte r, GLubyte g, GLubyte b) { glColor4ub(r, g, b, 255); }
void glTexCoord2f(GLfloat s, GLfloat t) { CTX(); c->CurU = s; c->CurV = t; }

void glBegin(GLenum mode) { CTX(); c->InBegin = TRUE; c->ImmMode = mode; c->ImmCount = 0; }

void glVertex3f(GLfloat x, GLfloat y, GLfloat z)
{
    CTX();
    if (!c->InBegin) return;
    if (c->ImmCount >= c->ImmCap) {
        LONG cap = c->ImmCap ? c->ImmCap * 2 : 256;
        float *n = ExAllocatePoolWithTag(NonPagedPool, (SIZE_T)cap * 9 * 4, 'iLGA');
        if (!n) { GlSetError(c, GL_OUT_OF_MEMORY); return; }
        if (c->Imm) { memcpy(n, c->Imm, (SIZE_T)c->ImmCount * 9 * 4); ExFreePool(c->Imm); }
        c->Imm = n;
        c->ImmCap = cap;
    }
    float *v = c->Imm + c->ImmCount++ * 9;
    v[0] = x; v[1] = y; v[2] = z;
    v[3] = c->CurR; v[4] = c->CurG; v[5] = c->CurB; v[6] = c->CurA;
    v[7] = c->CurU; v[8] = c->CurV;
}
void glVertex2f(GLfloat x, GLfloat y) { glVertex3f(x, y, 0); }
void glVertex3fv(const GLfloat *v) { glVertex3f(v[0], v[1], v[2]); }

void glEnd(void)
{
    CTX();
    if (!c->InBegin) return;
    c->InBegin = FALSE;
    GlDrawImmediate(c);
}

void glDrawArrays(GLenum mode, GLint first, GLsizei count) { CTX(); if (count > 0) GlDraw(c, mode, first, count, 0, NULL); }
void glDrawElements(GLenum mode, GLsizei count, GLenum type, const GLvoid *indices) { CTX(); if (count > 0) GlDraw(c, mode, 0, count, type, indices); }

/* ------------------------------------------------------------ names */
#define F(n) { #n, (PVOID)n }
static const struct { PCSTR Name; PVOID Fn; } Procs[] = {
    F(glAlphaFunc), F(glBegin), F(glBindTexture), F(glBlendFunc), F(glClear), F(glClearColor), F(glClearDepth), F(glClearDepthf),
    F(glColor3f), F(glColor4f), F(glColor3ub), F(glColor4ub), F(glColor4fv), F(glColorMask), F(glColorPointer), F(glCullFace),
    F(glDeleteTextures), F(glDepthFunc), F(glDepthMask), F(glDepthRange), F(glDisable), F(glDisableClientState), F(glDrawArrays),
    F(glDrawElements), F(glEnable), F(glEnableClientState), F(glEnd), F(glFinish), F(glFlush), F(glFogf), F(glFogfv), F(glFogi),
    F(glFrontFace), F(glFrustum), F(glGenTextures), F(glGetError), F(glGetFloatv), F(glGetIntegerv), F(glGetBooleanv), F(glGetString),
    F(glHint), F(glIsEnabled), F(glIsTexture), F(glLineWidth), F(glLoadIdentity), F(glLoadMatrixf), F(glMatrixMode), F(glMultMatrixf),
    F(glNormal3f), F(glOrtho), F(glPixelStorei), F(glPolygonOffset), F(glPopMatrix), F(glPushMatrix), F(glReadPixels), F(glRotatef),
    F(glScalef), F(glScissor), F(glShadeModel), F(glTexCoord2f), F(glTexCoordPointer), F(glTexEnvf), F(glTexEnvi), F(glTexImage2D),
    F(glTexParameterf), F(glTexParameteri), F(glTexSubImage2D), F(glTranslatef), F(glVertex2f), F(glVertex3f), F(glVertex3fv),
    F(glVertexPointer), F(glViewport), F(glBindBuffer), F(glBufferData), F(glBufferSubData), F(glDeleteBuffers), F(glGenBuffers),
    F(glIsBuffer),
};

void *ApexGlGetProcAddress(const char *Name)
{
    if (!Name) return NULL;
    CHAR base[64];
    strncpy(base, Name, sizeof(base) - 1);
    base[sizeof(base) - 1] = 0;
    /* glBindBufferARB is glBindBuffer */
    SIZE_T n = strlen(base);
    if (n > 3 && !strcmp(base + n - 3, "ARB")) base[n - 3] = 0;
    else if (n > 3 && !strcmp(base + n - 3, "EXT")) base[n - 3] = 0;
    for (ULONG i = 0; i < ARRAYSIZE(Procs); i++) if (!strcmp(Procs[i].Name, base)) return Procs[i].Fn;
    return NULL;
}
