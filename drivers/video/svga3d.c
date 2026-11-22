/*
 * svga3d.c - the desktop on VirtualBox's 3D acceleration (experimental).
 *
 * With "Enable 3D Acceleration" ticked for a VMSVGA or VBoxSVGA adapter, VirtualBox
 * runs SVGA3D commands (a Direct3D 9-like command set) on the host's graphics card.
 * When the desktop is accelerated:
 *
 *   - every frame the shell draws goes to the GPU: the changed part of the frame
 *     buffer is copied into a desktop surface (SURFACE_DMA) and shown with PRESENT;
 *   - window animations are drawn by the GPU: the screen without the window and the
 *     window's picture become textures, and each frame is a copy plus one textured,
 *     alpha-blended quad, with the GPU's own filtering.
 *
 * Before switching on, a self-test draws a known pattern with the same commands
 * and reads it back; if the host draws anything else, the desktop stays on the 2D
 * path. Uploads go through a staging area in video memory after the screen
 * (SVGA_GMR_FRAMEBUFFER), so no guest memory regions are needed.
 */
#include "../../kernel/inc/apex.h"

#define SVGA_3D_CMD_SURFACE_DEFINE      1040
#define SVGA_3D_CMD_SURFACE_DESTROY     1041
#define SVGA_3D_CMD_SURFACE_COPY        1042
#define SVGA_3D_CMD_SURFACE_STRETCHBLT  1043
#define SVGA_3D_CMD_SURFACE_DMA         1044
#define SVGA_3D_CMD_CONTEXT_DEFINE      1045
#define SVGA_3D_CMD_CONTEXT_DESTROY     1046
#define SVGA_3D_CMD_SETTRANSFORM        1047
#define SVGA_3D_CMD_SETZRANGE           1048
#define SVGA_3D_CMD_SETRENDERSTATE      1049
#define SVGA_3D_CMD_SETRENDERTARGET     1050
#define SVGA_3D_CMD_SETTEXTURESTATE     1051
#define SVGA_3D_CMD_SETVIEWPORT         1055
#define SVGA_3D_CMD_CLEAR               1057
#define SVGA_3D_CMD_PRESENT             1058
#define SVGA_3D_CMD_DRAW_PRIMITIVES     1063

#define SVGA_GMR_FRAMEBUFFER            0xFFFFFFFE
#define SVGA3D_INVALID_ID               0xFFFFFFFF

#define SVGA3D_X8R8G8B8                 1
#define SVGA3D_A8R8G8B8                 2
#define SVGA3D_BUFFER                   36
#define SVGA3D_SURFACE_HINT_VERTEXBUFFER (1 << 4)
#define SVGA3D_SURFACE_HINT_TEXTURE     (1 << 5)
#define SVGA3D_SURFACE_HINT_RENDERTARGET (1 << 6)
#define SVGA3D_WRITE_HOST_VRAM          1
#define SVGA3D_READ_HOST_VRAM           2
#define SVGA3D_RT_COLOR0                2
#define SVGA3D_CLEAR_COLOR              1

/* render states */
#define RS_ZENABLE          1
#define RS_ZWRITEENABLE     2
#define RS_ALPHATESTENABLE  3
#define RS_BLENDENABLE      5
#define RS_FOGENABLE        6
#define RS_STENCILENABLE    8
#define RS_LIGHTINGENABLE   9
#define RS_SHADEMODE        30
#define RS_SRCBLEND         32
#define RS_DSTBLEND         33
#define RS_BLENDEQUATION    34
#define RS_CULLMODE         35
#define BLEND_ONE           2
#define BLEND_INVSRCALPHA   6
#define BLENDEQ_ADD         1
#define CULL_NONE           1
/* texture states */
#define TS_BIND_TEXTURE     1
#define TS_COLOROP          2
#define TS_COLORARG1        3
#define TS_COLORARG2        4
#define TS_ALPHAOP          5
#define TS_ALPHAARG1        6
#define TS_ALPHAARG2        7
#define TS_ADDRESSU         8
#define TS_ADDRESSV         9
#define TS_MIPFILTER        10
#define TS_MAGFILTER        11
#define TS_MINFILTER        12
#define TC_DISABLE          1
#define TC_MODULATE         4
#define TA_DIFFUSE          3
#define TA_TEXTURE          4
#define TADDR_CLAMP         3
#define TFILTER_NONE        0
#define TFILTER_NEAREST     1
#define TFILTER_LINEAR      2
/* vertex declarations */
#define DECLTYPE_FLOAT2     1
#define DECLTYPE_FLOAT4     3
#define DECLTYPE_D3DCOLOR   4
#define DECLUSAGE_TEXCOORD  5
#define DECLUSAGE_POSITIONT 9
#define DECLUSAGE_COLOR     10
#define PRIM_TRIANGLESTRIP  5

#pragma pack(push, 4)
typedef struct { ULONG Id, Size; } CMDHDR;
typedef struct { ULONG Sid, Face, Mipmap; } IMAGEID;
typedef struct { ULONG X, Y, Z, W, H, D, SrcX, SrcY, SrcZ; } COPYBOX;
typedef struct { ULONG X, Y, Z, W, H, D; } BOX3;
typedef struct { ULONG X, Y, W, H; } RECT3;
typedef struct { ULONG X, Y, SrcX, SrcY, W, H; } COPYRECT;
typedef struct { ULONG Type, Method, Usage, UsageIndex; ULONG Surface, Offset, Stride; ULONG First, Last; } VERTEXDECL;
typedef struct { ULONG PrimType, PrimitiveCount; ULONG IndexSurface, IndexOffset, IndexStride; ULONG IndexWidth; LONG IndexBias; } PRIMRANGE;
typedef struct { ULONG X, Y, Z, Rhw; ULONG Color; ULONG U, V; } VERTEX;   /* floats, as bits (no FPU here) */
#pragma pack(pop)

enum { SID_DESK = 0x4150, SID_BACK, SID_WIN, SID_VB, SID_TEST_TEX, SID_TEST_RT };
#define CID 0x4150

static BOOLEAN On;                     /* the desktop goes through the GPU */
static BOOLEAN Prepared;                  /* context and surfaces exist */
static ULONG ScreenW, ScreenH, WinW, WinH;
static BOOLEAN WinDefined, BackDefined;
static PUCHAR Vram;
static ULONG StageOffset, StageBytes;  /* where uploads are staged in video memory */
static ULONG StageHalf;                /* which half is in use (double-buffered) */
static ULONG StageFence[2];
static CHAR Status[192] = "Off";

PCSTR Svga3dStatus(VOID) { return Status; }
BOOLEAN Svga3dDesktopActive(VOID) { return On; }

#define F_0     0x00000000
#define F_HALF  0x3F000000
#define F_1     0x3F800000

/* Num / 2 as an IEEE single, without floating-point code (the kernel is built without it) */
static ULONG HalfToFloat(LONG Num)
{
    if (!Num) return 0;
    ULONG sign = Num < 0 ? 0x80000000 : 0, m = (ULONG)(Num < 0 ? -Num : Num);
    int top = 31 - __builtin_clz(m);                   /* value = m * 2^-1, m < 2^(top+1) */
    LONG exp = top - 1 + 127;
    ULONG mant = top >= 23 ? (m >> (top - 23)) : (m << (23 - top));
    return sign | ((ULONG)exp << 23) | (mant & 0x7FFFFF);
}

/* ------------------------------------------------------------ commands */
static PVOID Cmd(ULONG Id, ULONG BodyBytes)
{
    CMDHDR *h = SvgaFifoReserve(sizeof(CMDHDR) + BodyBytes);
    if (!h) return NULL;
    h->Id = Id;
    h->Size = BodyBytes;
    return h + 1;
}
static VOID Commit(ULONG BodyBytes) { SvgaFifoCommit(sizeof(CMDHDR) + BodyBytes); }

static VOID DefineSurface(ULONG Sid, ULONG Flags, ULONG Format, ULONG W, ULONG H)
{
    ULONG body = 4 * (3 + 6) + 12;
    PULONG p = Cmd(SVGA_3D_CMD_SURFACE_DEFINE, body);
    if (!p) return;
    memset(p, 0, body);
    p[0] = Sid;
    p[1] = Flags;
    p[2] = Format;
    p[3] = 1;                                          /* face 0: one mip level; faces 1..5 none */
    p[9] = W;
    p[10] = H;
    p[11] = 1;
    Commit(body);
}

static VOID DestroySurface(ULONG Sid)
{
    PULONG p = Cmd(SVGA_3D_CMD_SURFACE_DESTROY, 4);
    if (!p) return;
    p[0] = Sid;
    Commit(4);
}

/* a DMA between the staging area (Offset into video memory, Pitch bytes a row) and a surface */
static VOID Dma(ULONG Sid, BOOLEAN ToHost, ULONG Offset, ULONG Pitch, ULONG X, ULONG Y, ULONG W, ULONG H, ULONG SrcX, ULONG SrcY)
{
    ULONG body = 4 * 3 + sizeof(IMAGEID) + 4 + sizeof(COPYBOX) + 12;
    PULONG p = Cmd(SVGA_3D_CMD_SURFACE_DMA, body);
    if (!p) return;
    p[0] = SVGA_GMR_FRAMEBUFFER;
    p[1] = Offset;
    p[2] = Pitch;
    IMAGEID *img = (IMAGEID *)(p + 3);
    img->Sid = Sid; img->Face = 0; img->Mipmap = 0;
    p[6] = ToHost ? SVGA3D_WRITE_HOST_VRAM : SVGA3D_READ_HOST_VRAM;
    COPYBOX *b = (COPYBOX *)(p + 7);
    b->X = X; b->Y = Y; b->Z = 0; b->W = W; b->H = H; b->D = 1; b->SrcX = SrcX; b->SrcY = SrcY; b->SrcZ = 0;
    PULONG suffix = (PULONG)(b + 1);
    suffix[0] = 12;                                    /* suffix size */
    suffix[1] = SvgaVramSize();                        /* maximum offset */
    suffix[2] = 0;                                     /* flags */
    Commit(body);
}

static VOID CopySurface(ULONG Src, ULONG Dst, ULONG X, ULONG Y, ULONG W, ULONG H)
{
    ULONG body = 2 * sizeof(IMAGEID) + sizeof(COPYBOX);
    PULONG p = Cmd(SVGA_3D_CMD_SURFACE_COPY, body);
    if (!p) return;
    IMAGEID *s = (IMAGEID *)p, *d = s + 1;
    s->Sid = Src; s->Face = s->Mipmap = 0;
    d->Sid = Dst; d->Face = d->Mipmap = 0;
    COPYBOX *b = (COPYBOX *)(d + 1);
    b->X = X; b->Y = Y; b->Z = 0; b->W = W; b->H = H; b->D = 1; b->SrcX = X; b->SrcY = Y; b->SrcZ = 0;
    Commit(body);
}

static VOID Present(ULONG Sid, ULONG X, ULONG Y, ULONG W, ULONG H)
{
    ULONG body = 4 + sizeof(COPYRECT);
    PULONG p = Cmd(SVGA_3D_CMD_PRESENT, body);
    if (!p) return;
    p[0] = Sid;
    COPYRECT *r = (COPYRECT *)(p + 1);
    r->X = X; r->Y = Y; r->SrcX = X; r->SrcY = Y; r->W = W; r->H = H;
    Commit(body);
}

static VOID ContextDefine(VOID)
{
    PULONG p = Cmd(SVGA_3D_CMD_CONTEXT_DEFINE, 4);
    if (p) { p[0] = CID; Commit(4); }
}

static VOID ContextDestroy(VOID)
{
    PULONG p = Cmd(SVGA_3D_CMD_CONTEXT_DESTROY, 4);
    if (p) { p[0] = CID; Commit(4); }
}

static VOID RenderTarget(ULONG Sid, ULONG W, ULONG H)
{
    PULONG p = Cmd(SVGA_3D_CMD_SETRENDERTARGET, 4 + 4 + sizeof(IMAGEID));
    if (!p) return;
    p[0] = CID;
    p[1] = SVGA3D_RT_COLOR0;
    p[2] = Sid; p[3] = 0; p[4] = 0;
    Commit(20);
    p = Cmd(SVGA_3D_CMD_SETVIEWPORT, 4 + sizeof(RECT3));
    if (!p) return;
    p[0] = CID;
    p[1] = 0; p[2] = 0; p[3] = W; p[4] = H;
    Commit(20);
    p = Cmd(SVGA_3D_CMD_SETZRANGE, 12);
    if (!p) return;
    p[0] = CID;
    p[1] = F_0;
    p[2] = F_1;
    Commit(12);
}

static VOID States(VOID)
{
    static const ULONG rs[][2] = {
        { RS_ZENABLE, 0 }, { RS_ZWRITEENABLE, 0 }, { RS_ALPHATESTENABLE, 0 }, { RS_FOGENABLE, 0 },
        { RS_STENCILENABLE, 0 }, { RS_LIGHTINGENABLE, 0 }, { RS_CULLMODE, CULL_NONE }, { RS_BLENDENABLE, 1 },
        { RS_SRCBLEND, BLEND_ONE }, { RS_DSTBLEND, BLEND_INVSRCALPHA }, { RS_BLENDEQUATION, BLENDEQ_ADD },
    };
    ULONG body = 4 + sizeof(rs);
    PULONG p = Cmd(SVGA_3D_CMD_SETRENDERSTATE, body);
    if (!p) return;
    p[0] = CID;
    memcpy(p + 1, rs, sizeof(rs));
    Commit(body);
}

static VOID TextureStates(ULONG Sid, BOOLEAN Linear)
{
    ULONG ts[][3] = {
        { 0, TS_BIND_TEXTURE, Sid }, { 0, TS_COLOROP, TC_MODULATE }, { 0, TS_COLORARG1, TA_TEXTURE },
        { 0, TS_COLORARG2, TA_DIFFUSE }, { 0, TS_ALPHAOP, TC_MODULATE }, { 0, TS_ALPHAARG1, TA_TEXTURE },
        { 0, TS_ALPHAARG2, TA_DIFFUSE }, { 0, TS_ADDRESSU, TADDR_CLAMP }, { 0, TS_ADDRESSV, TADDR_CLAMP },
        { 0, TS_MAGFILTER, Linear ? TFILTER_LINEAR : TFILTER_NEAREST },
        { 0, TS_MINFILTER, Linear ? TFILTER_LINEAR : TFILTER_NEAREST }, { 0, TS_MIPFILTER, TFILTER_NONE },
        { 1, TS_COLOROP, TC_DISABLE }, { 1, TS_ALPHAOP, TC_DISABLE },
    };
    ULONG body = 4 + sizeof(ts);
    PULONG p = Cmd(SVGA_3D_CMD_SETTEXTURESTATE, body);
    if (!p) return;
    p[0] = CID;
    memcpy(p + 1, ts, sizeof(ts));
    Commit(body);
}

static VOID Clear(ULONG Color, ULONG W, ULONG H)
{
    ULONG body = 4 * 5 + sizeof(RECT3);
    PULONG p = Cmd(SVGA_3D_CMD_CLEAR, body);
    if (!p) return;
    p[0] = CID;
    p[1] = SVGA3D_CLEAR_COLOR;
    p[2] = Color;
    p[3] = F_1;
    p[4] = 0;
    p[5] = 0; p[6] = 0; p[7] = W; p[8] = H;
    Commit(body);
}

/* ------------------------------------------------------------ staging uploads */
static PUCHAR Stage(ULONG *Offset)
{
    /* two halves: wait for the GPU to have read the one we're about to reuse */
    StageHalf ^= 1;
    if (StageFence[StageHalf]) { SvgaWaitFence(StageFence[StageHalf]); StageFence[StageHalf] = 0; }
    *Offset = StageOffset + StageHalf * (StageBytes / 2);
    return Vram + *Offset;
}

/* rows of 32-bit pixels into a surface, through the staging area */
static VOID Upload(ULONG Sid, const ULONG *Bits, ULONG Stride, ULONG X, ULONG Y, ULONG W, ULONG H, ULONG DstX, ULONG DstY)
{
    ULONG half = StageBytes / 2, rowBytes = W * 4;
    if (!rowBytes || rowBytes > half) return;
    ULONG rowsPer = half / rowBytes;
    for (ULONG done = 0; done < H;) {
        ULONG n = MIN(rowsPer, H - done), off;
        PUCHAR dst = Stage(&off);
        for (ULONG r = 0; r < n; r++) memcpy(dst + r * rowBytes, Bits + (Y + done + r) * Stride + X, rowBytes);
        Dma(Sid, TRUE, off, rowBytes, DstX, DstY + done, W, n, 0, 0);
        StageFence[StageHalf] = SvgaFence();
        done += n;
    }
}

/* the quad: Dst on the render target, the whole texture, Alpha 0..255 */
static VOID DrawQuad(ULONG TexSid, LONG X0, LONG Y0, LONG X1, LONG Y1, ULONG Alpha, BOOLEAN Linear)
{
    ULONG off;
    VERTEX *v = (VERTEX *)Stage(&off);
    ULONG c = (Alpha << 24) | (Alpha << 16) | (Alpha << 8) | Alpha;     /* premultiplied: scale everything */
    /* pixel centres are at whole numbers (Direct3D 9), so the edges sit half a pixel before */
    ULONG x0 = HalfToFloat(2 * X0 - 1), y0 = HalfToFloat(2 * Y0 - 1), x1 = HalfToFloat(2 * X1 - 1), y1 = HalfToFloat(2 * Y1 - 1);
    VERTEX q[4] = {
        { x0, y0, F_HALF, F_1, c, F_0, F_0 }, { x1, y0, F_HALF, F_1, c, F_1, F_0 },
        { x0, y1, F_HALF, F_1, c, F_0, F_1 }, { x1, y1, F_HALF, F_1, c, F_1, F_1 },
    };
    memcpy(v, q, sizeof(q));
    Dma(SID_VB, TRUE, off, sizeof(q), 0, 0, sizeof(q), 1, 0, 0);
    StageFence[StageHalf] = SvgaFence();
    TextureStates(TexSid, Linear);
    ULONG body = 4 * 3 + 3 * sizeof(VERTEXDECL) + sizeof(PRIMRANGE);
    PULONG p = Cmd(SVGA_3D_CMD_DRAW_PRIMITIVES, body);
    if (!p) return;
    p[0] = CID;
    p[1] = 3;
    p[2] = 1;
    VERTEXDECL *d = (VERTEXDECL *)(p + 3);
    VERTEXDECL decl[3] = {
        { DECLTYPE_FLOAT4, 0, DECLUSAGE_POSITIONT, 0, SID_VB, 0, sizeof(VERTEX), 0, 3 },
        { DECLTYPE_D3DCOLOR, 0, DECLUSAGE_COLOR, 0, SID_VB, 16, sizeof(VERTEX), 0, 3 },
        { DECLTYPE_FLOAT2, 0, DECLUSAGE_TEXCOORD, 0, SID_VB, 20, sizeof(VERTEX), 0, 3 },
    };
    memcpy(d, decl, sizeof(decl));
    PRIMRANGE *r = (PRIMRANGE *)(d + 3);
    r->PrimType = PRIM_TRIANGLESTRIP;
    r->PrimitiveCount = 2;
    r->IndexSurface = SVGA3D_INVALID_ID;
    r->IndexOffset = 0;
    r->IndexStride = 0;
    r->IndexWidth = 0;
    r->IndexBias = 0;
    Commit(body);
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

static CHAR TestWhy[120];
BOOLEAN Svga3dDx11Only;                /* the self-test found VirtualBox's DX11-only back end */
static BOOLEAN SelfTest(VOID)
{
    /* a 2 x 2 texture: opaque red, clear, half green (premultiplied), opaque white */
    static const ULONG tex[4] = { 0xFFFF0000, 0x00000000, 0x80008000, 0xFFFFFFFF };
    DefineSurface(SID_TEST_TEX, SVGA3D_SURFACE_HINT_TEXTURE, SVGA3D_A8R8G8B8, 2, 2);
    DefineSurface(SID_TEST_RT, SVGA3D_SURFACE_HINT_RENDERTARGET | SVGA3D_SURFACE_HINT_TEXTURE, SVGA3D_A8R8G8B8, 8, 8);
    Upload(SID_TEST_TEX, tex, 2, 0, 0, 2, 2, 0, 0);
    RenderTarget(SID_TEST_RT, 8, 8);
    States();
    Clear(0xFF0000FF, 8, 8);                           /* blue */
    DrawQuad(SID_TEST_TEX, 0, 0, 8, 8, 255, FALSE);
    ULONG off;
    PULONG out = (PULONG)Stage(&off);
    memset(out, 0x55, 8 * 8 * 4);
    Dma(SID_TEST_RT, FALSE, off, 8 * 4, 0, 0, 8, 8, 0, 0);
    ULONG f = SvgaFence();
    SvgaWaitFence(f);
    SvgaSync();
    ULONG want[4] = { 0xFF0000, 0x0000FF, 0x00807F, 0xFFFFFF };
    ULONG got[4] = { out[1 * 8 + 1], out[1 * 8 + 6], out[6 * 8 + 1], out[6 * 8 + 6] };
    BOOLEAN ok = TRUE;
    for (int i = 0; i < 4; i++) if (!Near(got[i] & 0xFFFFFF, want[i])) ok = FALSE;
    BOOLEAN untouched = (got[0] & 0xFFFFFF) == 0x555555 && (got[3] & 0xFFFFFF) == 0x555555;
    /* all black: the surface came back as it was made - neither the clear nor the draw ran.
       That is VirtualBox 7's DirectX 11 back end (the one on Windows hosts), which takes only
       the newer DX command set and quietly skips these (DevVGA-SVGA3d-dx-dx11.cpp) */
    BOOLEAN dx11 = !(got[0] & 0xFFFFFF) && !(got[1] & 0xFFFFFF) && !(got[2] & 0xFFFFFF) && !(got[3] & 0xFFFFFF);
    Svga3dDx11Only = !ok && dx11;
    if (!ok && dx11) _snprintf(TestWhy, sizeof(TestWhy), "VirtualBox's DirectX 11 3D back end doesn't run the SVGA3D drawing commands it uses");
    else if (!ok) _snprintf(TestWhy, sizeof(TestWhy), untouched ? "the host didn't send the test picture back" :
                       "the host drew %06x %06x %06x %06x instead of %06x %06x %06x %06x",
                       got[0] & 0xFFFFFF, got[1] & 0xFFFFFF, got[2] & 0xFFFFFF, got[3] & 0xFFFFFF, want[0], want[1], want[2], want[3]);
    DbgPrint("Svga3d: self-test %s (got %06x %06x %06x %06x, want %06x %06x %06x %06x)\n", ok ? "passed" : "FAILED",
             got[0] & 0xFFFFFF, got[1] & 0xFFFFFF, got[2] & 0xFFFFFF, got[3] & 0xFFFFFF, want[0], want[1], want[2], want[3]);
    DestroySurface(SID_TEST_TEX);
    DestroySurface(SID_TEST_RT);
    return ok;
}

/* ------------------------------------------------------------ switching on and off */
static VOID Teardown(VOID)
{
    if (!Prepared) return;
    SvgaSync();
    DestroySurface(SID_DESK);
    if (BackDefined) DestroySurface(SID_BACK);
    if (WinDefined) DestroySurface(SID_WIN);
    DestroySurface(SID_VB);
    ContextDestroy();
    SvgaSync();
    Prepared = BackDefined = WinDefined = FALSE;
}

static BOOLEAN Setup(ULONG W, ULONG H)
{
    ULONG vramSize, screenBytes;
    Vram = SvgaVram(&vramSize, &screenBytes);
    StageOffset = ALIGN_UP(screenBytes, 65536);
    if (StageOffset + 512 * 1024 > vramSize) {
        _snprintf(Status, sizeof(Status), "Off: not enough video memory (give the VM more)");
        return FALSE;
    }
    StageBytes = MIN(vramSize - StageOffset, 4u * 1024 * 1024) & ~65535u;
    StageFence[0] = StageFence[1] = 0;
    ScreenW = W;
    ScreenH = H;
    ContextDefine();
    DefineSurface(SID_VB, SVGA3D_SURFACE_HINT_VERTEXBUFFER, SVGA3D_BUFFER, 4096, 1);
    DefineSurface(SID_DESK, SVGA3D_SURFACE_HINT_RENDERTARGET | SVGA3D_SURFACE_HINT_TEXTURE, SVGA3D_X8R8G8B8, W, H);
    Prepared = TRUE;
    return TRUE;
}

/* turn the accelerated desktop on (TRUE when it passed its test) or off */
BOOLEAN Svga3dEnableDesktop(BOOLEAN Enable, ULONG W, ULONG H)
{
    if (!Enable) {
        On = FALSE;
        Teardown();
        strcpy(Status, "Off");
        if (SvgaActive()) SvgaUpdate(0, 0, (LONG)W, (LONG)H);
        return TRUE;
    }
    if (!SvgaHas3d()) {
        if (SvgaActive()) strcpy(Status, "Off: VirtualBox doesn't offer 3D to this VM (tick Enable 3D Acceleration)");
        else _snprintf(Status, sizeof(Status), "Off: no SVGA display: %s", SvgaStatusText());
        return FALSE;
    }
    if (KeHasBootOption("/NO3D") || KeHasBootOption("/SAFEMODE")) { strcpy(Status, "Off: turned off at startup"); return FALSE; }
    Teardown();
    if (!Setup(W, H)) return FALSE;
    if (!SelfTest()) {
        Teardown();
        if (Svga3dDx11Only) _snprintf(Status, sizeof(Status), "Off: %s, so the desktop stays 2D", TestWhy);
        else _snprintf(Status, sizeof(Status), "Off: the 3D self-test failed (%s), so the desktop stays 2D", TestWhy);
        return FALSE;
    }
    RenderTarget(SID_DESK, W, H);
    States();
    On = TRUE;
    _snprintf(Status, sizeof(Status), "On: the desktop is drawn by the host's graphics card");
    Svga3dPresentFrame(0, 0, (LONG)W, (LONG)H);
    DbgPrint("Svga3d: desktop accelerated (%ux%u, %u KB staging)\n", W, H, StageBytes >> 10);
    return TRUE;
}

/* the screen changed size: start again */
VOID Svga3dModeChanged(ULONG W, ULONG H)
{
    if (!On) return;
    if (!Svga3dEnableDesktop(TRUE, W, H)) On = FALSE;
}

/* ------------------------------------------------------------ frames */
/* a rectangle of the frame buffer changed: copy it to the desktop surface and show it */
VOID Svga3dPresentFrame(LONG X, LONG Y, LONG W, LONG H)
{
    if (!On || W <= 0 || H <= 0) return;
    ULONG fbOff = (ULONG)(SvgaFrameBuffer() - Vram), pitch = SvgaPitch();
    /* the frame buffer is already in video memory: one DMA from it, no staging */
    Dma(SID_DESK, TRUE, fbOff, pitch, (ULONG)X, (ULONG)Y, (ULONG)W, (ULONG)H, (ULONG)X, (ULONG)Y);
    Present(SID_DESK, (ULONG)X, (ULONG)Y, (ULONG)W, (ULONG)H);
}

/* window animations on the GPU */
BOOLEAN Svga3dAnimBegin(const ULONG *Img, ULONG ImgW, ULONG ImgH)
{
    if (!On) return FALSE;
    if (!BackDefined) { DefineSurface(SID_BACK, SVGA3D_SURFACE_HINT_TEXTURE, SVGA3D_X8R8G8B8, ScreenW, ScreenH); BackDefined = TRUE; }
    if (!WinDefined || WinW != ImgW || WinH != ImgH) {
        if (WinDefined) DestroySurface(SID_WIN);
        DefineSurface(SID_WIN, SVGA3D_SURFACE_HINT_TEXTURE, SVGA3D_A8R8G8B8, ImgW, ImgH);
        WinDefined = TRUE;
        WinW = ImgW;
        WinH = ImgH;
    }
    /* the background is what's on screen right now: copied on the GPU, nothing uploaded */
    CopySurface(SID_DESK, SID_BACK, 0, 0, ScreenW, ScreenH);
    Upload(SID_WIN, Img, ImgW, 0, 0, ImgW, ImgH, 0, 0);
    return TRUE;
}

/* one frame: the background over Region, the window into Dst at Alpha (0..256) */
VOID Svga3dAnimFrame(LONG RX, LONG RY, LONG RW, LONG RH, LONG DX0, LONG DY0, LONG DX1, LONG DY1, ULONG Alpha)
{
    if (!On || RW <= 0 || RH <= 0) return;
    CopySurface(SID_BACK, SID_DESK, (ULONG)RX, (ULONG)RY, (ULONG)RW, (ULONG)RH);
    DrawQuad(SID_WIN, DX0, DY0, DX1, DY1, MIN(Alpha, 255u), TRUE);
    Present(SID_DESK, (ULONG)RX, (ULONG)RY, (ULONG)RW, (ULONG)RH);
}
