/*
 * virgl.c - the desktop on QEMU's 3D acceleration (experimental): VirGL through
 * virtio-gpu (-device virtio-vga-gl with -display sdl,gl=on or gtk,gl=on).
 *
 * VirGL carries Gallium3D commands to the host, where virglrenderer runs them with
 * OpenGL (on Windows through ANGLE and Direct3D). ApexOS uses a small part:
 *
 *   - the screen becomes a 3D resource whose backing store is the frame buffer the
 *     shell draws into; a changed rectangle goes up with TRANSFER_TO_HOST_3D and
 *     out with RESOURCE_FLUSH, like the 2D path;
 *   - window animations are drawn by the host's GPU: the screen without the window
 *     is copied into a texture on the GPU, the window's picture is uploaded once,
 *     and each frame is a copy plus one textured, alpha-blended quad (a TGSI vertex
 *     shader that passes things through, and a fragment shader that samples the
 *     picture and scales it by the frame's opacity).
 *
 * A self-test draws a known pattern and reads it back first; it also finds out
 * which way up the host renders. If anything comes back wrong, the desktop stays 2D.
 */
#include "../../kernel/inc/apex.h"

/* virtio-gpu 3D commands */
#define CMD_RESOURCE_UNREF          0x0102
#define CMD_SET_SCANOUT             0x0103
#define CMD_RESOURCE_FLUSH          0x0104
#define CMD_RESOURCE_ATTACH_BACKING 0x0106
#define CMD_RESOURCE_DETACH_BACKING 0x0107
#define CMD_CTX_CREATE              0x0200
#define CMD_CTX_DESTROY             0x0201
#define CMD_CTX_ATTACH_RESOURCE     0x0202
#define CMD_RESOURCE_CREATE_3D      0x0204
#define CMD_TRANSFER_TO_HOST_3D     0x0205
#define CMD_TRANSFER_FROM_HOST_3D   0x0206
#define CMD_SUBMIT_3D               0x0207
#define RESP_OK_NODATA              0x1100
#define RESOURCE_Y_0_TOP            1

/* VirGL command stream */
#define VIRGL_CMD0(cmd, obj, len)   ((cmd) | ((obj) << 8) | ((len) << 16))
#define CCMD_CREATE_OBJECT          1
#define CCMD_BIND_OBJECT            2
#define CCMD_DESTROY_OBJECT         3
#define CCMD_SET_VIEWPORT_STATE     4
#define CCMD_SET_FRAMEBUFFER_STATE  5
#define CCMD_SET_VERTEX_BUFFERS     6
#define CCMD_CLEAR                  7
#define CCMD_DRAW_VBO               8
#define CCMD_RESOURCE_INLINE_WRITE  9
#define CCMD_SET_SAMPLER_VIEWS      10
#define CCMD_SET_CONSTANT_BUFFER    12
#define CCMD_RESOURCE_COPY_REGION   17
#define CCMD_BIND_SAMPLER_STATES    18
#define CCMD_BIND_SHADER            31
#define OBJ_BLEND                   1
#define OBJ_RASTERIZER              2
#define OBJ_DSA                     3
#define OBJ_SHADER                  4
#define OBJ_VERTEX_ELEMENTS         5
#define OBJ_SAMPLER_VIEW            6
#define OBJ_SAMPLER_STATE           7
#define OBJ_SURFACE                 8

#define FMT_B8G8R8A8_UNORM          1
#define FMT_B8G8R8X8_UNORM          2
#define FMT_R32G32B32A32_FLOAT      31
#define FMT_R8_UNORM                64
#define TARGET_BUFFER               0
#define TARGET_2D                   2
#define BIND_RENDER_TARGET          (1 << 1)
#define BIND_SAMPLER_VIEW           (1 << 3)
#define BIND_VERTEX_BUFFER          (1 << 4)
#define SHADER_VERTEX               0
#define SHADER_FRAGMENT             1
#define PRIM_TRIANGLE_STRIP         5
#define CLEAR_COLOR0                (1 << 2)
#define BLENDFACTOR_ONE             0x01
#define BLENDFACTOR_INV_SRC_ALPHA   0x13
#define WRAP_CLAMP_TO_EDGE          2
#define FILTER_NEAREST              0
#define FILTER_LINEAR               1
#define MIPFILTER_NONE              2

#define CTX 1
enum { H_BLEND = 1, H_RAST, H_DSA, H_VS, H_FS, H_VE, H_SAMP_POINT, H_SAMP_LINEAR,
       H_SURF_DESK = 20, H_SURF_TEST, H_VIEW_WIN = 30, H_VIEW_TEST };

/* floats as bits: the kernel has no floating point */
#define F_0     0x00000000
#define F_HALF  0x3F000000
#define F_1     0x3F800000
#define F_M1    0xBF800000

static BOOLEAN On, Prepared, FlipY;
static ULONG ScreenW, ScreenH;
static ULONG ResDesk, ResBack, ResWin, ResVb, ResTestTex, ResTestRt;
static PUCHAR WinMem, TestMem;
static ULONG WinMemBytes, WinW, WinH;
static CHAR Status[192] = "Off";
static ULONG Stream[4096];               /* the command stream being built */
static ULONG StreamLen;
static ULONG NextRes = 0x5000;

PCSTR VirglStatus(VOID) { return Status; }
BOOLEAN VirglDesktopActive(VOID) { return On; }

/* Num / Den as an IEEE single (both small, Den > 0) */
static ULONG FracToFloat(LONG Num, LONG Den)
{
    if (!Num) return 0;
    ULONG sign = 0;
    if (Num < 0) { sign = 0x80000000; Num = -Num; }
    /* scale so the quotient has 24 significant bits */
    ULONGLONG q = ((ULONGLONG)(ULONG)Num << 32) / (ULONG)Den;      /* value * 2^32 */
    if (!q) return 0;
    int top = 63 - __builtin_clzll(q);
    LONG exp = top - 32 + 127;
    ULONG mant = top >= 23 ? (ULONG)(q >> (top - 23)) : (ULONG)(q << (23 - top));
    return sign | ((ULONG)exp << 23) | (mant & 0x7FFFFF);
}

/* ------------------------------------------------------------ virtio-gpu commands */
static VOID Header(PULONG c, ULONG Type, ULONG Ctx)
{
    memset(c, 0, 24);
    c[0] = Type;
    c[4] = Ctx;
}

static ULONG Simple(const ULONG *Req, ULONG Len)
{
    ULONG slot;
    PULONG p = VgpuBeginCommand(Len, &slot);
    if (!p) return 0;
    memcpy(p, Req, Len);
    return VgpuEndCommand(slot, Len, TRUE, NULL, 24);
}

static ULONG CreateResource(ULONG Target, ULONG Format, ULONG Bind, ULONG W, ULONG H)
{
    ULONG id = NextRes++, c[18];
    Header(c, CMD_RESOURCE_CREATE_3D, 0);
    c[6] = id; c[7] = Target; c[8] = Format; c[9] = Bind;
    c[10] = W; c[11] = H; c[12] = 1; c[13] = 1;          /* depth, array size */
    c[14] = 0; c[15] = 0;                                /* last level, samples */
    c[16] = Target == TARGET_2D ? RESOURCE_Y_0_TOP : 0;  /* row 0 is the top, like the frame buffer (QEMU shows it that way up) */
    c[17] = 0;
    if (Simple(c, sizeof(c)) != RESP_OK_NODATA) { DbgPrint("Virgl: resource %ux%u format %u refused\n", W, H, Format); return 0; }
    Header(c, CMD_CTX_ATTACH_RESOURCE, CTX);
    c[6] = id; c[7] = 0;
    Simple(c, 32);
    return id;
}

static BOOLEAN Backing(ULONG Res, PUCHAR Mem, ULONG Bytes)
{
    ULONG req[8 + 4 * 64], n = 0;
    Header(req, CMD_RESOURCE_ATTACH_BACKING, 0);
    req[6] = Res;
    PULONG e = req + 8;
    for (ULONG off = 0; off < Bytes;) {
        ULONG pa = (ULONG)MmGetPhysicalAddress(Mem + off), len = MIN(PAGE_SIZE - (pa & (PAGE_SIZE - 1)), Bytes - off);
        if (n && e[(n - 1) * 4] + e[(n - 1) * 4 + 2] == pa) e[(n - 1) * 4 + 2] += len;
        else { if (n == 64) return FALSE; e[n * 4] = pa; e[n * 4 + 1] = 0; e[n * 4 + 2] = len; e[n * 4 + 3] = 0; n++; }
        off += len;
    }
    req[7] = n;
    return Simple(req, 32 + n * 16) == RESP_OK_NODATA;
}

static VOID Unref(ULONG Res)
{
    if (!Res) return;
    ULONG c[8];
    Header(c, CMD_RESOURCE_DETACH_BACKING, 0);
    c[6] = Res;
    Simple(c, 32);
    Header(c, CMD_RESOURCE_UNREF, 0);
    c[6] = Res;
    Simple(c, 32);
}

static VOID Transfer(ULONG Type, ULONG Res, ULONG X, ULONG Y, ULONG W, ULONG H, ULONG Stride, BOOLEAN Wait)
{
    ULONG c[18], slot;
    Header(c, Type, CTX);
    c[6] = X; c[7] = Y; c[8] = 0; c[9] = W; c[10] = H; c[11] = 1;
    c[12] = Y * Stride + X * 4; c[13] = 0;              /* offset in the backing */
    c[14] = Res; c[15] = 0; c[16] = Stride; c[17] = 0;
    PULONG p = VgpuBeginCommand(sizeof(c), &slot);
    if (!p) return;
    memcpy(p, c, sizeof(c));
    VgpuEndCommand(slot, sizeof(c), Wait, NULL, 24);
}

static VOID Flush(ULONG Res, ULONG X, ULONG Y, ULONG W, ULONG H)
{
    ULONG c[12], slot;
    Header(c, CMD_RESOURCE_FLUSH, 0);
    c[6] = X; c[7] = Y; c[8] = W; c[9] = H; c[10] = Res; c[11] = 0;
    PULONG p = VgpuBeginCommand(sizeof(c), &slot);
    if (!p) return;
    memcpy(p, c, sizeof(c));
    VgpuEndCommand(slot, sizeof(c), FALSE, NULL, 24);
}

/* ------------------------------------------------------------ the command stream */
static VOID S(ULONG v) { if (StreamLen < ARRAYSIZE(Stream)) Stream[StreamLen++] = v; }
static VOID Cmd(ULONG Cmd, ULONG Obj, ULONG Len) { S(VIRGL_CMD0(Cmd, Obj, Len)); }

static ULONG Submit(BOOLEAN Wait)
{
    if (!StreamLen) return RESP_OK_NODATA;
    ULONG bytes = 32 + StreamLen * 4, slot;
    PULONG p = VgpuBeginCommand(bytes, &slot);
    if (!p) { StreamLen = 0; return 0; }
    Header(p, CMD_SUBMIT_3D, CTX);
    p[6] = StreamLen * 4;
    p[7] = 0;
    memcpy(p + 8, Stream, StreamLen * 4);
    StreamLen = 0;
    return VgpuEndCommand(slot, bytes, Wait, NULL, 24);
}

static VOID Shader(ULONG Handle, ULONG Type, PCSTR Text)
{
    ULONG len = (ULONG)strlen(Text) + 1, words = (len + 3) / 4;
    Cmd(CCMD_CREATE_OBJECT, OBJ_SHADER, 5 + words);
    S(Handle);
    S(Type);
    S(len);                                             /* offlen: the whole text in this command */
    S(300);                                             /* tokens to make room for */
    S(0);                                               /* no stream output */
    for (ULONG i = 0; i < words; i++) {
        ULONG w = 0;
        for (ULONG b = 0; b < 4; b++) if (i * 4 + b < len - 1) w |= (ULONG)(UCHAR)Text[i * 4 + b] << (8 * b);
        S(w);
    }
    Cmd(CCMD_BIND_SHADER, 0, 2);
    S(Handle);
    S(Type);
}

static VOID SurfaceObject(ULONG Handle, ULONG Res, ULONG Format)
{
    Cmd(CCMD_CREATE_OBJECT, OBJ_SURFACE, 5);
    S(Handle); S(Res); S(Format); S(0); S(0);           /* level 0, layers 0..0 */
}

static VOID SamplerView(ULONG Handle, ULONG Res, ULONG Format)
{
    Cmd(CCMD_CREATE_OBJECT, OBJ_SAMPLER_VIEW, 6);
    S(Handle); S(Res);
    S(Format | (TARGET_2D << 24));
    S(0);                                               /* levels 0..0 */
    S(0);                                               /* layers 0..0 */
    S(0 | (1 << 3) | (2 << 6) | (3 << 9));              /* swizzle: R G B A */
}

static VOID Framebuffer(ULONG Surface)
{
    Cmd(CCMD_SET_FRAMEBUFFER_STATE, 0, 3);
    S(1);                                               /* one colour buffer */
    S(0);                                               /* no depth */
    S(Surface);
}

static VOID Viewport(ULONG W, ULONG H)
{
    /* NDC -1..1 onto 0..W, 0..H; y down unless the host turned out to render upside down */
    Cmd(CCMD_SET_VIEWPORT_STATE, 0, 7);
    S(0);
    S(FracToFloat((LONG)W, 2)); S(FlipY ? FracToFloat(-(LONG)H, 2) : FracToFloat((LONG)H, 2)); S(F_HALF);
    S(FracToFloat((LONG)W, 2)); S(FracToFloat((LONG)H, 2)); S(F_HALF);
}

static VOID Clear(ULONG R, ULONG G, ULONG B, ULONG A)
{
    Cmd(CCMD_CLEAR, 0, 8);
    S(CLEAR_COLOR0);
    S(R); S(G); S(B); S(A);
    S(0); S(0x3FF00000);                                /* depth 1.0 as a double */
    S(0);                                               /* stencil */
}

/* the quad from pixel X0,Y0 to X1,Y1 on a W x H target, the texture in View, at Alpha (0..255) */
static VOID Quad(ULONG View, BOOLEAN Linear, LONG X0, LONG Y0, LONG X1, LONG Y1, ULONG W, ULONG H, ULONG Alpha)
{
    /* the vertices go in with the commands: x, y, z, w, then u, v, 0, 1 */
    ULONG nx0 = FracToFloat(2 * X0 - (LONG)W, (LONG)W), nx1 = FracToFloat(2 * X1 - (LONG)W, (LONG)W);
    ULONG ny0 = FracToFloat(2 * Y0 - (LONG)H, (LONG)H), ny1 = FracToFloat(2 * Y1 - (LONG)H, (LONG)H);
    ULONG v[32] = {
        nx0, ny0, F_0, F_1,  F_0, F_0, F_0, F_1,
        nx1, ny0, F_0, F_1,  F_1, F_0, F_0, F_1,
        nx0, ny1, F_0, F_1,  F_0, F_1, F_0, F_1,
        nx1, ny1, F_0, F_1,  F_1, F_1, F_0, F_1,
    };
    Cmd(CCMD_RESOURCE_INLINE_WRITE, 0, 11 + 32);
    S(ResVb); S(0); S(0);                               /* resource, level, usage */
    S(0); S(0);                                         /* stride, layer stride */
    S(0); S(0); S(0); S(sizeof(v)); S(1); S(1);         /* box */
    for (int i = 0; i < 32; i++) S(v[i]);
    Cmd(CCMD_SET_VERTEX_BUFFERS, 0, 3);
    S(32); S(0); S(ResVb);                              /* stride, offset, resource */
    Cmd(CCMD_SET_SAMPLER_VIEWS, 0, 3);
    S(SHADER_FRAGMENT); S(0); S(View);
    Cmd(CCMD_BIND_SAMPLER_STATES, 0, 3);
    S(SHADER_FRAGMENT); S(0); S(Linear ? H_SAMP_LINEAR : H_SAMP_POINT);
    ULONG a = FracToFloat((LONG)Alpha, 255);
    Cmd(CCMD_SET_CONSTANT_BUFFER, 0, 6);
    S(SHADER_FRAGMENT); S(0);
    S(a); S(a); S(a); S(a);                             /* premultiplied: scale everything */
    Cmd(CCMD_DRAW_VBO, 0, 12);
    S(0); S(4); S(PRIM_TRIANGLE_STRIP); S(0);           /* start, count, mode, not indexed */
    S(1); S(0); S(0); S(0); S(0); S(0); S(3); S(0);     /* instances, bias, start instance, restart..., min, max, so */
}

/* the state that doesn't change */
static VOID Objects(VOID)
{
    static const CHAR vs[] =
        "VERT\n"
        "DCL IN[0]\n"
        "DCL IN[1]\n"
        "DCL OUT[0], POSITION\n"
        "DCL OUT[1], GENERIC[0]\n"
        "  0: MOV OUT[0], IN[0]\n"
        "  1: MOV OUT[1], IN[1]\n"
        "  2: END\n";
    static const CHAR fs[] =
        "FRAG\n"
        "PROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\n"
        "DCL IN[0], GENERIC[0], LINEAR\n"
        "DCL OUT[0], COLOR\n"
        "DCL SAMP[0]\n"
        "DCL SVIEW[0], 2D, FLOAT\n"
        "DCL CONST[0]\n"
        "DCL TEMP[0]\n"
        "  0: TEX TEMP[0], IN[0], SAMP[0], 2D\n"
        "  1: MUL OUT[0], TEMP[0], CONST[0]\n"
        "  2: END\n";
    /* blend: premultiplied alpha, ONE and INV_SRC_ALPHA, all channels */
    Cmd(CCMD_CREATE_OBJECT, OBJ_BLEND, 11);
    S(H_BLEND); S(0); S(0);
    S(1 | (0 << 1) | (BLENDFACTOR_ONE << 4) | (BLENDFACTOR_INV_SRC_ALPHA << 9) |
      (0 << 14) | (BLENDFACTOR_ONE << 17) | (BLENDFACTOR_INV_SRC_ALPHA << 22) | (0xFu << 27));
    for (int i = 1; i < 8; i++) S(0);
    Cmd(CCMD_BIND_OBJECT, OBJ_BLEND, 1); S(H_BLEND);
    /* rasterizer: depth clip, half-pixel centres, no culling */
    Cmd(CCMD_CREATE_OBJECT, OBJ_RASTERIZER, 9);
    S(H_RAST); S((1 << 1) | (1 << 29)); S(F_1); S(0); S(0); S(F_1); S(0); S(0); S(0);
    Cmd(CCMD_BIND_OBJECT, OBJ_RASTERIZER, 1); S(H_RAST);
    /* no depth, stencil or alpha test */
    Cmd(CCMD_CREATE_OBJECT, OBJ_DSA, 5);
    S(H_DSA); S(0); S(0); S(0); S(0);
    Cmd(CCMD_BIND_OBJECT, OBJ_DSA, 1); S(H_DSA);
    Shader(H_VS, SHADER_VERTEX, vs);
    Shader(H_FS, SHADER_FRAGMENT, fs);
    /* vertices: position and texture coordinate, 4 floats each */
    Cmd(CCMD_CREATE_OBJECT, OBJ_VERTEX_ELEMENTS, 9);
    S(H_VE);
    S(0); S(0); S(0); S(FMT_R32G32B32A32_FLOAT);
    S(16); S(0); S(0); S(FMT_R32G32B32A32_FLOAT);
    Cmd(CCMD_BIND_OBJECT, OBJ_VERTEX_ELEMENTS, 1); S(H_VE);
    /* samplers: clamped, nearest or linear */
    for (int k = 0; k < 2; k++) {
        ULONG f = k ? FILTER_LINEAR : FILTER_NEAREST;
        Cmd(CCMD_CREATE_OBJECT, OBJ_SAMPLER_STATE, 9);
        S(k ? H_SAMP_LINEAR : H_SAMP_POINT);
        S(WRAP_CLAMP_TO_EDGE | (WRAP_CLAMP_TO_EDGE << 3) | (WRAP_CLAMP_TO_EDGE << 6) | (f << 9) | (MIPFILTER_NONE << 11) | (f << 13));
        S(0); S(0); S(0); S(0); S(0); S(0); S(0);       /* lod bias, min/max lod, border colour */
    }
}

/* ------------------------------------------------------------ the self-test */
static BOOLEAN Near(ULONG Got, ULONG Want)
{
    for (int s = 0; s < 24; s += 8) {
        LONG d = (LONG)((Got >> s) & 255) - (LONG)((Want >> s) & 255);
        if (d < -12 || d > 12) return FALSE;
    }
    return TRUE;
}

static BOOLEAN RunTest(PULONG Got)
{
    PULONG tex = (PULONG)TestMem, rt = (PULONG)(TestMem + 4096);
    memset(rt, 0x55, 8 * 8 * 4);
    Framebuffer(H_SURF_TEST);
    Viewport(8, 8);
    Clear(F_0, F_0, F_1, F_1);                          /* blue */
    Quad(H_VIEW_TEST, FALSE, 0, 0, 8, 8, 8, 8, 255);
    if (Submit(TRUE) != RESP_OK_NODATA) return FALSE;
    Transfer(CMD_TRANSFER_FROM_HOST_3D, ResTestRt, 0, 0, 8, 8, 8 * 4, TRUE);
    VgpuFlushQueue();
    Got[0] = rt[1 * 8 + 1] & 0xFFFFFF; Got[1] = rt[1 * 8 + 6] & 0xFFFFFF;
    Got[2] = rt[6 * 8 + 1] & 0xFFFFFF; Got[3] = rt[6 * 8 + 6] & 0xFFFFFF;
    UNREFERENCED_PARAMETER(tex);
    return TRUE;
}

static BOOLEAN SelfTest(VOID)
{
    /* a 2 x 2 texture: opaque red, clear, half green (premultiplied), opaque white */
    PULONG tex = (PULONG)TestMem;
    tex[0] = 0xFFFF0000; tex[1] = 0x00000000; tex[2] = 0x80008000; tex[3] = 0xFFFFFFFF;
    ResTestTex = CreateResource(TARGET_2D, FMT_B8G8R8A8_UNORM, BIND_SAMPLER_VIEW, 2, 2);
    ResTestRt = CreateResource(TARGET_2D, FMT_B8G8R8A8_UNORM, BIND_RENDER_TARGET | BIND_SAMPLER_VIEW, 8, 8);
    if (!ResTestTex || !ResTestRt || !Backing(ResTestTex, TestMem, 16) || !Backing(ResTestRt, TestMem + 4096, 8 * 8 * 4)) {
        strcpy(Status, "Off: the host refused the test resources");
        return FALSE;
    }
    Transfer(CMD_TRANSFER_TO_HOST_3D, ResTestTex, 0, 0, 2, 2, 8, TRUE);
    SamplerView(H_VIEW_TEST, ResTestTex, FMT_B8G8R8A8_UNORM);
    SurfaceObject(H_SURF_TEST, ResTestRt, FMT_B8G8R8A8_UNORM);
    ULONG got[4], want[4] = { 0xFF0000, 0x0000FF, 0x00807F, 0xFFFFFF };
    BOOLEAN ok = FALSE;
    for (int pass = 0; pass < 2 && !ok; pass++) {
        FlipY = pass == 1;
        if (!RunTest(got)) break;
        ok = TRUE;
        for (int i = 0; i < 4; i++) if (!Near(got[i], want[i])) ok = FALSE;
        DbgPrint("Virgl: self-test%s %s (got %06x %06x %06x %06x, want %06x %06x %06x %06x)\n", FlipY ? " (flipped)" : "",
                 ok ? "passed" : "failed", got[0], got[1], got[2], got[3], want[0], want[1], want[2], want[3]);
    }
    Cmd(CCMD_DESTROY_OBJECT, OBJ_SAMPLER_VIEW, 1); S(H_VIEW_TEST);
    Cmd(CCMD_DESTROY_OBJECT, OBJ_SURFACE, 1); S(H_SURF_TEST);
    Submit(TRUE);
    Unref(ResTestTex);
    Unref(ResTestRt);
    ResTestTex = ResTestRt = 0;
    if (!ok) _snprintf(Status, sizeof(Status), "Off: the 3D self-test failed (got %06x %06x %06x %06x), so the desktop stays 2D",
                       got[0], got[1], got[2], got[3]);
    return ok;
}

/* ------------------------------------------------------------ switching on and off */
static VOID Teardown(VOID)
{
    if (!Prepared) return;
    /* back to the 2D screen resource */
    ULONG c[12];
    Header(c, CMD_SET_SCANOUT, 0);
    c[6] = 0; c[7] = 0; c[8] = ScreenW; c[9] = ScreenH; c[10] = 0; c[11] = VgpuScreenResource();
    Simple(c, sizeof(c));
    Unref(ResDesk); Unref(ResBack); Unref(ResWin); Unref(ResVb);
    ResDesk = ResBack = ResWin = ResVb = 0;
    Header(c, CMD_CTX_DESTROY, CTX);
    Simple(c, 24);
    Prepared = FALSE;
}

static BOOLEAN Setup(ULONG W, ULONG H)
{
    ULONG c[6 + 2 + 16];
    Header(c, CMD_CTX_CREATE, CTX);
    c[6] = 6; c[7] = 0;                                 /* name length, context_init */
    memcpy(c + 8, "ApexOS", 6);
    if (Simple(c, sizeof(c)) != RESP_OK_NODATA) { strcpy(Status, "Off: the host refused a 3D context"); return FALSE; }
    Prepared = TRUE;
    ScreenW = W;
    ScreenH = H;
    if (!TestMem) TestMem = MmAllocateContiguousMemory(2 * PAGE_SIZE, 0xFFFFFFFF);
    ResVb = CreateResource(TARGET_BUFFER, FMT_R8_UNORM, BIND_VERTEX_BUFFER, 4096, 1);
    if (!TestMem || !ResVb) { strcpy(Status, "Off: the host refused a vertex buffer"); return FALSE; }
    Objects();
    if (Submit(TRUE) != RESP_OK_NODATA) { strcpy(Status, "Off: the host refused the 3D state"); return FALSE; }
    return TRUE;
}

BOOLEAN VirglEnableDesktop(BOOLEAN Enable, ULONG W, ULONG H)
{
    if (!Enable) {
        BOOLEAN was = On;
        On = FALSE;
        Teardown();
        strcpy(Status, "Off");
        if (was) VgpuUpdate(0, 0, (LONG)W, (LONG)H);
        return TRUE;
    }
    if (!VgpuHasVirgl()) {
        if (VgpuActive()) strcpy(Status, "Off: QEMU doesn't offer 3D here (use -device virtio-vga-gl with gl=on or gl=es)");
        else _snprintf(Status, sizeof(Status), "Off: no virtio-gpu: %s", VgpuStatusText());
        return FALSE;
    }
    if (KeHasBootOption("/NO3D") || KeHasBootOption("/SAFEMODE")) { strcpy(Status, "Off: turned off at startup"); return FALSE; }
    On = FALSE;
    Teardown();
    if (!Setup(W, H) || !SelfTest()) { Teardown(); return FALSE; }
    /* the screen: a 3D resource backed by the frame buffer the shell draws into */
    ResDesk = CreateResource(TARGET_2D, FMT_B8G8R8X8_UNORM, BIND_RENDER_TARGET | BIND_SAMPLER_VIEW, W, H);
    ResBack = CreateResource(TARGET_2D, FMT_B8G8R8X8_UNORM, BIND_SAMPLER_VIEW | BIND_RENDER_TARGET, W, H);
    if (!ResDesk || !ResBack || !Backing(ResDesk, VgpuFrameBuffer(), W * H * 4)) {
        strcpy(Status, "Off: the host refused the screen resource");
        Teardown();
        return FALSE;
    }
    SurfaceObject(H_SURF_DESK, ResDesk, FMT_B8G8R8X8_UNORM);
    Submit(TRUE);
    Transfer(CMD_TRANSFER_TO_HOST_3D, ResDesk, 0, 0, W, H, W * 4, TRUE);
    ULONG c[12];
    Header(c, CMD_SET_SCANOUT, 0);
    c[6] = 0; c[7] = 0; c[8] = W; c[9] = H; c[10] = 0; c[11] = ResDesk;
    if (Simple(c, sizeof(c)) != RESP_OK_NODATA) {
        strcpy(Status, "Off: QEMU wouldn't show a 3D resource");
        Teardown();
        return FALSE;
    }
    On = TRUE;
    _snprintf(Status, sizeof(Status), "On: the desktop is drawn by the host's graphics card (VirGL%s)", FlipY ? ", flipped" : "");
    Flush(ResDesk, 0, 0, W, H);
    DbgPrint("Virgl: desktop accelerated (%ux%u), screen at %p\n", W, H, VgpuFrameBuffer());
    return TRUE;
}

VOID VirglModeChanged(ULONG W, ULONG H)
{
    if (!On) return;
    if (!VirglEnableDesktop(TRUE, W, H)) On = FALSE;
}

/* a rectangle of the frame buffer changed */
VOID VirglPresentFrame(LONG X, LONG Y, LONG W, LONG H)
{
    if (!On || W <= 0 || H <= 0) return;
    Transfer(CMD_TRANSFER_TO_HOST_3D, ResDesk, (ULONG)X, (ULONG)Y, (ULONG)W, (ULONG)H, ScreenW * 4, FALSE);
    Flush(ResDesk, (ULONG)X, (ULONG)Y, (ULONG)W, (ULONG)H);
}

/* ------------------------------------------------------------ window animations */
BOOLEAN VirglAnimBegin(const ULONG *Img, ULONG ImgW, ULONG ImgH)
{
    if (!On) return FALSE;
    if (!ResWin || ImgW != WinW || ImgH != WinH) {
        if (ResWin) {
            Cmd(CCMD_DESTROY_OBJECT, OBJ_SAMPLER_VIEW, 1); S(H_VIEW_WIN);
            Submit(TRUE);
            Unref(ResWin);
            ResWin = 0;
        }
        ULONG bytes = ALIGN_UP(ImgW * ImgH * 4, PAGE_SIZE);
        if (bytes > WinMemBytes) {
            if (WinMem) MmFreeContiguousMemory(WinMem, WinMemBytes);
            WinMem = MmAllocateContiguousMemory(bytes, 0xFFFFFFFF);
            WinMemBytes = WinMem ? bytes : 0;
        }
        if (!WinMem) return FALSE;
        ResWin = CreateResource(TARGET_2D, FMT_B8G8R8A8_UNORM, BIND_SAMPLER_VIEW, ImgW, ImgH);
        if (!ResWin || !Backing(ResWin, WinMem, ImgW * ImgH * 4)) return FALSE;
        SamplerView(H_VIEW_WIN, ResWin, FMT_B8G8R8A8_UNORM);
        WinW = ImgW;
        WinH = ImgH;
    }
    memcpy(WinMem, Img, ImgW * ImgH * 4);
    Transfer(CMD_TRANSFER_TO_HOST_3D, ResWin, 0, 0, ImgW, ImgH, ImgW * 4, FALSE);
    /* the screen as shown, without the window, is the background: copied on the GPU */
    Cmd(CCMD_RESOURCE_COPY_REGION, 0, 13);
    S(ResBack); S(0); S(0); S(0); S(0);
    S(ResDesk); S(0); S(0); S(0); S(0); S(ScreenW); S(ScreenH); S(1);
    Submit(FALSE);
    return TRUE;
}

VOID VirglAnimFrame(LONG RX, LONG RY, LONG RW, LONG RH, LONG DX0, LONG DY0, LONG DX1, LONG DY1, ULONG Alpha)
{
    if (!On || RW <= 0 || RH <= 0) return;
    Cmd(CCMD_RESOURCE_COPY_REGION, 0, 13);
    S(ResDesk); S(0); S((ULONG)RX); S((ULONG)RY); S(0);
    S(ResBack); S(0); S((ULONG)RX); S((ULONG)RY); S(0); S((ULONG)RW); S((ULONG)RH); S(1);
    Framebuffer(H_SURF_DESK);
    Viewport(ScreenW, ScreenH);
    Quad(H_VIEW_WIN, TRUE, DX0, DY0, DX1, DY1, ScreenW, ScreenH, MIN(Alpha, 255u));
    Submit(FALSE);
    Flush(ResDesk, (ULONG)RX, (ULONG)RY, (ULONG)RW, (ULONG)RH);
}
