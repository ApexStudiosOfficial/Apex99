/*
 * GL/gl.h - OpenGL for ApexOS programs: Apex GL, a software OpenGL 1.5 (the
 * fixed-function pipeline). Functions come from apexos.dll.
 */
#ifndef __gl_h_
#define __gl_h_
#define GL_VERSION_1_1 1
#define GL_VERSION_1_5 1
#ifdef __cplusplus
extern "C" {
#endif
typedef unsigned int GLenum;
typedef unsigned char GLboolean;
typedef unsigned int GLbitfield;
typedef void GLvoid;
typedef signed char GLbyte;
typedef short GLshort;
typedef int GLint;
typedef int GLsizei;
typedef unsigned char GLubyte;
typedef unsigned short GLushort;
typedef unsigned int GLuint;
typedef float GLfloat;
typedef float GLclampf;
typedef double GLdouble;
typedef double GLclampd;
typedef long GLintptr;
typedef long GLsizeiptr;

#define GL_FALSE                         0
#define GL_TRUE                          1
#define GL_POINTS                        0x0000
#define GL_LINES                         0x0001
#define GL_LINE_LOOP                     0x0002
#define GL_LINE_STRIP                    0x0003
#define GL_TRIANGLES                     0x0004
#define GL_TRIANGLE_STRIP                0x0005
#define GL_TRIANGLE_FAN                  0x0006
#define GL_QUADS                         0x0007
#define GL_QUAD_STRIP                    0x0008
#define GL_POLYGON                       0x0009
#define GL_NEVER                         0x0200
#define GL_LESS                          0x0201
#define GL_EQUAL                         0x0202
#define GL_LEQUAL                        0x0203
#define GL_GREATER                       0x0204
#define GL_NOTEQUAL                      0x0205
#define GL_GEQUAL                        0x0206
#define GL_ALWAYS                        0x0207
#define GL_ZERO                          0
#define GL_ONE                           1
#define GL_SRC_COLOR                     0x0300
#define GL_ONE_MINUS_SRC_COLOR           0x0301
#define GL_SRC_ALPHA                     0x0302
#define GL_ONE_MINUS_SRC_ALPHA           0x0303
#define GL_DST_ALPHA                     0x0304
#define GL_ONE_MINUS_DST_ALPHA           0x0305
#define GL_DST_COLOR                     0x0306
#define GL_ONE_MINUS_DST_COLOR           0x0307
#define GL_SRC_ALPHA_SATURATE            0x0308
#define GL_FRONT                         0x0404
#define GL_BACK                          0x0405
#define GL_FRONT_AND_BACK                0x0408
#define GL_CW                            0x0900
#define GL_CCW                           0x0901
#define GL_POINT_SMOOTH                  0x0B10
#define GL_LINE_SMOOTH                   0x0B20
#define GL_CULL_FACE                     0x0B44
#define GL_LIGHTING                      0x0B50
#define GL_SHADE_MODEL                   0x0B54
#define GL_COLOR_MATERIAL                0x0B57
#define GL_FOG                           0x0B60
#define GL_FOG_DENSITY                   0x0B62
#define GL_FOG_START                     0x0B63
#define GL_FOG_END                       0x0B64
#define GL_FOG_MODE                      0x0B65
#define GL_FOG_COLOR                     0x0B66
#define GL_DEPTH_RANGE                   0x0B70
#define GL_DEPTH_TEST                    0x0B71
#define GL_DEPTH_WRITEMASK               0x0B72
#define GL_DEPTH_CLEAR_VALUE             0x0B73
#define GL_DEPTH_FUNC                    0x0B74
#define GL_MATRIX_MODE                   0x0BA0
#define GL_NORMALIZE                     0x0BA1
#define GL_VIEWPORT                      0x0BA2
#define GL_MODELVIEW_MATRIX              0x0BA6
#define GL_PROJECTION_MATRIX             0x0BA7
#define GL_TEXTURE_MATRIX                0x0BA8
#define GL_ALPHA_TEST                    0x0BC0
#define GL_ALPHA_TEST_FUNC               0x0BC1
#define GL_ALPHA_TEST_REF                0x0BC2
#define GL_DITHER                        0x0BD0
#define GL_BLEND                         0x0BE2
#define GL_SCISSOR_BOX                   0x0C10
#define GL_SCISSOR_TEST                  0x0C11
#define GL_COLOR_CLEAR_VALUE             0x0C22
#define GL_COLOR_WRITEMASK               0x0C23
#define GL_PERSPECTIVE_CORRECTION_HINT   0x0C50
#define GL_POINT_SMOOTH_HINT             0x0C51
#define GL_LINE_SMOOTH_HINT              0x0C52
#define GL_FOG_HINT                      0x0C54
#define GL_UNPACK_ROW_LENGTH             0x0CF2
#define GL_UNPACK_SKIP_ROWS              0x0CF3
#define GL_UNPACK_SKIP_PIXELS            0x0CF4
#define GL_UNPACK_ALIGNMENT              0x0CF5
#define GL_PACK_ROW_LENGTH               0x0D02
#define GL_PACK_ALIGNMENT                0x0D05
#define GL_MAX_TEXTURE_SIZE              0x0D33
#define GL_MAX_VIEWPORT_DIMS             0x0D3A
#define GL_RED_BITS                      0x0D52
#define GL_GREEN_BITS                    0x0D53
#define GL_BLUE_BITS                     0x0D54
#define GL_ALPHA_BITS                    0x0D55
#define GL_DEPTH_BITS                    0x0D56
#define GL_STENCIL_BITS                  0x0D57
#define GL_TEXTURE_2D                    0x0DE1
#define GL_DONT_CARE                     0x1100
#define GL_FASTEST                       0x1101
#define GL_NICEST                        0x1102
#define GL_BYTE                          0x1400
#define GL_UNSIGNED_BYTE                 0x1401
#define GL_SHORT                         0x1402
#define GL_UNSIGNED_SHORT                0x1403
#define GL_INT                           0x1404
#define GL_UNSIGNED_INT                  0x1405
#define GL_FLOAT                         0x1406
#define GL_DOUBLE                        0x140A
#define GL_MODELVIEW                     0x1700
#define GL_PROJECTION                    0x1701
#define GL_TEXTURE                       0x1702
#define GL_ALPHA                         0x1906
#define GL_RGB                           0x1907
#define GL_RGBA                          0x1908
#define GL_LUMINANCE                     0x1909
#define GL_LUMINANCE_ALPHA               0x190A
#define GL_FLAT                          0x1D00
#define GL_SMOOTH                        0x1D01
#define GL_VENDOR                        0x1F00
#define GL_RENDERER                      0x1F01
#define GL_VERSION                       0x1F02
#define GL_EXTENSIONS                    0x1F03
#define GL_MODULATE                      0x2100
#define GL_DECAL                         0x2101
#define GL_ADD                           0x0104
#define GL_REPLACE                       0x1E01
#define GL_TEXTURE_ENV_MODE              0x2200
#define GL_TEXTURE_ENV_COLOR             0x2201
#define GL_TEXTURE_ENV                   0x2300
#define GL_EXP                           0x0800
#define GL_EXP2                          0x0801
#define GL_NEAREST                       0x2600
#define GL_LINEAR                        0x2601
#define GL_NEAREST_MIPMAP_NEAREST        0x2700
#define GL_LINEAR_MIPMAP_NEAREST         0x2701
#define GL_NEAREST_MIPMAP_LINEAR         0x2702
#define GL_LINEAR_MIPMAP_LINEAR          0x2703
#define GL_TEXTURE_MAG_FILTER            0x2800
#define GL_TEXTURE_MIN_FILTER            0x2801
#define GL_TEXTURE_WRAP_S                0x2802
#define GL_TEXTURE_WRAP_T                0x2803
#define GL_CLAMP                         0x2900
#define GL_REPEAT                        0x2901
#define GL_CLAMP_TO_EDGE                 0x812F
#define GL_TEXTURE_MAX_LEVEL             0x813D
#define GL_GENERATE_MIPMAP               0x8191
#define GL_POLYGON_OFFSET_FILL           0x8037
#define GL_VERTEX_ARRAY                  0x8074
#define GL_NORMAL_ARRAY                  0x8075
#define GL_COLOR_ARRAY                   0x8076
#define GL_TEXTURE_COORD_ARRAY           0x8078
#define GL_BGR                           0x80E0
#define GL_BGRA                          0x80E1
#define GL_BGRA_EXT                      0x80E1
#define GL_UNSIGNED_INT_8_8_8_8          0x8035
#define GL_UNSIGNED_INT_8_8_8_8_REV      0x8367
#define GL_UNSIGNED_SHORT_5_6_5          0x8363
#define GL_ARRAY_BUFFER                  0x8892
#define GL_ELEMENT_ARRAY_BUFFER          0x8893
#define GL_STREAM_DRAW                   0x88E0
#define GL_STATIC_DRAW                   0x88E4
#define GL_DYNAMIC_DRAW                  0x88E8
#define GL_DEPTH_BUFFER_BIT              0x00000100
#define GL_STENCIL_BUFFER_BIT            0x00000400
#define GL_COLOR_BUFFER_BIT              0x00004000
#define GL_NO_ERROR                      0
#define GL_INVALID_ENUM                  0x0500
#define GL_INVALID_VALUE                 0x0501
#define GL_INVALID_OPERATION             0x0502
#define GL_STACK_OVERFLOW                0x0503
#define GL_STACK_UNDERFLOW               0x0504
#define GL_OUT_OF_MEMORY                 0x0505
void glAlphaFunc(GLenum func, GLclampf ref);
void glBegin(GLenum mode);
void glBindTexture(GLenum target, GLuint texture);
void glBlendFunc(GLenum sfactor, GLenum dfactor);
void glClear(GLbitfield mask);
void glClearColor(GLclampf red, GLclampf green, GLclampf blue, GLclampf alpha);
void glClearDepth(GLclampd depth);
void glClearDepthf(GLclampf depth);
void glColor3f(GLfloat red, GLfloat green, GLfloat blue);
void glColor4f(GLfloat red, GLfloat green, GLfloat blue, GLfloat alpha);
void glColor3ub(GLubyte red, GLubyte green, GLubyte blue);
void glColor4ub(GLubyte red, GLubyte green, GLubyte blue, GLubyte alpha);
void glColor4fv(const GLfloat *v);
void glColorMask(GLboolean red, GLboolean green, GLboolean blue, GLboolean alpha);
void glColorPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *pointer);
void glCullFace(GLenum mode);
void glDeleteTextures(GLsizei n, const GLuint *textures);
void glDepthFunc(GLenum func);
void glDepthMask(GLboolean flag);
void glDepthRange(GLclampd zNear, GLclampd zFar);
void glDisable(GLenum cap);
void glDisableClientState(GLenum array);
void glDrawArrays(GLenum mode, GLint first, GLsizei count);
void glDrawElements(GLenum mode, GLsizei count, GLenum type, const GLvoid *indices);
void glEnable(GLenum cap);
void glEnableClientState(GLenum array);
void glEnd(void);
void glFinish(void);
void glFlush(void);
void glFogf(GLenum pname, GLfloat param);
void glFogfv(GLenum pname, const GLfloat *params);
void glFogi(GLenum pname, GLint param);
void glFrontFace(GLenum mode);
void glFrustum(GLdouble left, GLdouble right, GLdouble bottom, GLdouble top, GLdouble zNear, GLdouble zFar);
void glGenTextures(GLsizei n, GLuint *textures);
GLenum glGetError(void);
void glGetFloatv(GLenum pname, GLfloat *params);
void glGetIntegerv(GLenum pname, GLint *params);
void glGetBooleanv(GLenum pname, GLboolean *params);
const GLubyte *glGetString(GLenum name);
void glHint(GLenum target, GLenum mode);
GLboolean glIsEnabled(GLenum cap);
GLboolean glIsTexture(GLuint texture);
void glLineWidth(GLfloat width);
void glLoadIdentity(void);
void glLoadMatrixf(const GLfloat *m);
void glMatrixMode(GLenum mode);
void glMultMatrixf(const GLfloat *m);
void glNormal3f(GLfloat nx, GLfloat ny, GLfloat nz);
void glOrtho(GLdouble left, GLdouble right, GLdouble bottom, GLdouble top, GLdouble zNear, GLdouble zFar);
void glPixelStorei(GLenum pname, GLint param);
void glPolygonOffset(GLfloat factor, GLfloat units);
void glPopMatrix(void);
void glPushMatrix(void);
void glReadPixels(GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, GLvoid *pixels);
void glRotatef(GLfloat angle, GLfloat x, GLfloat y, GLfloat z);
void glScalef(GLfloat x, GLfloat y, GLfloat z);
void glScissor(GLint x, GLint y, GLsizei width, GLsizei height);
void glShadeModel(GLenum mode);
void glTexCoord2f(GLfloat s, GLfloat t);
void glTexCoordPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *pointer);
void glTexEnvf(GLenum target, GLenum pname, GLfloat param);
void glTexEnvi(GLenum target, GLenum pname, GLint param);
void glTexImage2D(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height, GLint border, GLenum format, GLenum type, const GLvoid *pixels);
void glTexParameterf(GLenum target, GLenum pname, GLfloat param);
void glTexParameteri(GLenum target, GLenum pname, GLint param);
void glTexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width, GLsizei height, GLenum format, GLenum type, const GLvoid *pixels);
void glTranslatef(GLfloat x, GLfloat y, GLfloat z);
void glVertex2f(GLfloat x, GLfloat y);
void glVertex3f(GLfloat x, GLfloat y, GLfloat z);
void glVertex3fv(const GLfloat *v);
void glVertexPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *pointer);
void glViewport(GLint x, GLint y, GLsizei width, GLsizei height);
void glBindBuffer(GLenum target, GLuint buffer);
void glBufferData(GLenum target, GLsizeiptr size, const GLvoid *data, GLenum usage);
void glBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const GLvoid *data);
void glDeleteBuffers(GLsizei n, const GLuint *buffers);
void glGenBuffers(GLsizei n, GLuint *buffers);
GLboolean glIsBuffer(GLuint buffer);

/* ApexOS's window-system part (like WGL): a context draws into a window from ApexWinCreate */
void *ApexGlCreateContext(int Window);
int   ApexGlMakeCurrent(void *Context);                 /* NULL: none */
void  ApexGlDeleteContext(void *Context);
void  ApexGlSwapBuffers(void *Context);                 /* shows the frame; follows the window's size */
void *ApexGlGetProcAddress(const char *Name);

#ifdef __cplusplus
}
#endif
#endif
