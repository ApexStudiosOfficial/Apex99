/*
 * paint.c - Apex Paint, in the spirit of Windows' Paint: pencil, brush,
 * airbrush, eraser, fill, colour picker, line, rectangle, ellipse and
 * rounded rectangle; two colours from a palette (left click the primary,
 * right click the secondary), undo and redo, flips and inverting, a
 * resizable canvas, and PNG, JPEG, GIF and BMP files (codec.c).
 */
#include "shell.h"

SHWINDOW PaintWindow;

#define BAR_H       22
#define TOOLS_W     58
#define PAL_H       52
#define STATUS_H    22
#define MAX_UNDO    12
#define DEF_W       640
#define DEF_H       420

typedef enum { T_PENCIL, T_BRUSH, T_AIR, T_ERASER, T_FILL, T_PICK, T_LINE, T_RECT, T_ELLIPSE, T_ROUND, T_COUNT } TOOL;
static const PCSTR ToolNames[T_COUNT] = { "Pencil", "Brush", "Airbrush", "Eraser", "Fill with colour", "Pick colour",
                                          "Line", "Rectangle", "Ellipse", "Rounded rectangle" };
enum {
    PT_MENU = EL_FIRST, PT_TOOL = 20, PT_SIZE = 40, PT_MODE = 45, PT_COLOR = 50, PT_CANVAS = 100, PT_HANDLE,
};
enum {
    CMD_NEW = 1, CMD_OPEN, CMD_SAVE, CMD_SAVEAS, CMD_EXIT, CMD_UNDO, CMD_REDO, CMD_CLEAR, CMD_FLIPH, CMD_FLIPV,
    CMD_INVERT, CMD_SIZE1, CMD_SIZE2, CMD_SIZE3, CMD_ABOUT,
};

static const ULONG Palette[28] = {
    RGB(0, 0, 0), RGB(128, 128, 128), RGB(128, 0, 0), RGB(128, 128, 0), RGB(0, 128, 0), RGB(0, 128, 128), RGB(0, 0, 128),
    RGB(128, 0, 128), RGB(128, 128, 64), RGB(0, 64, 64), RGB(0, 128, 255), RGB(0, 64, 128), RGB(128, 0, 255), RGB(128, 64, 0),
    RGB(255, 255, 255), RGB(192, 192, 192), RGB(255, 0, 0), RGB(255, 255, 0), RGB(0, 255, 0), RGB(0, 255, 255), RGB(0, 0, 255),
    RGB(255, 0, 255), RGB(255, 255, 128), RGB(0, 255, 128), RGB(128, 255, 255), RGB(128, 128, 255), RGB(255, 0, 128), RGB(255, 128, 64),
};
static const LONG Sizes[4] = { 1, 3, 5, 9 };

static PSURFACE Canvas;
static PSURFACE Undo[MAX_UNDO], Redo[MAX_UNDO];
static ULONG UndoCount, RedoCount;
static TOOL Tool = T_PENCIL;
static ULONG SizeIdx = 1, Mode;          /* Mode: 0 outline, 1 outline + fill, 2 fill */
static ULONG Fore = RGB(0, 0, 0), Back = RGB(255, 255, 255);
static BOOLEAN Modified;
static WCHAR Path[260];
static CHAR TitleBuf[300];
static LONG ScrollX, ScrollY;
static BOOLEAN Drawing;
static LONG StartX, StartY, LastX, LastY;          /* canvas coordinates */
static LONG MouseCX = -1, MouseCY = -1;
static ULONG Seed = 12345;
static LONG ResizeW, ResizeH;

/* ------------------------------------------------------------ layout */
static RECT MenuRect(RECT c, int i)
{
    static const LONG xs[] = { 0, 40, 80, 130, 170 };
    return MakeRect(c.left + 4 + xs[i], c.top + 1, xs[i + 1] - xs[i], BAR_H - 2);
}
static PCSTR const MenuNames[] = { "File", "Edit", "Image", "Help" };
static RECT ToolRect(RECT c, int i) { return MakeRect(c.left + 5 + (i % 2) * 25, c.top + BAR_H + 6 + (i / 2) * 25, 24, 24); }
static RECT SizeRect(RECT c, int i) { return MakeRect(c.left + 6, c.top + BAR_H + 140 + i * 18, 46, 16); }
static RECT ModeRect(RECT c, int i) { return MakeRect(c.left + 6, c.top + BAR_H + 222 + i * 22, 46, 20); }
static RECT View(RECT c) { return (RECT){ c.left + TOOLS_W, c.top + BAR_H, c.right, c.bottom - PAL_H - STATUS_H }; }
static RECT ColorRect(RECT c, int i)
{
    LONG y = c.bottom - STATUS_H - PAL_H + 8;
    return MakeRect(c.left + 56 + (i % 14) * 18, y + (i / 14) * 18, 16, 16);
}
static RECT CanvasScreen(RECT c)
{
    RECT v = View(c);
    return MakeRect(v.left + 8 - ScrollX, v.top + 8 - ScrollY, Canvas ? Canvas->Width : 0, Canvas ? Canvas->Height : 0);
}
static RECT HandleRect(RECT c) { RECT k = CanvasScreen(c); return MakeRect(k.right, k.bottom, 6, 6); }

/* ------------------------------------------------------------ the canvas */
static PSURFACE Clone(PSURFACE s)
{
    PSURFACE n = GdiCreateSurface(s->Width, s->Height);
    if (n) GdiCopySurface(n, s, MakeRect(0, 0, s->Width, s->Height));
    return n;
}

static VOID ClearStack(PSURFACE *Stack, PULONG Count)
{
    while (*Count) GdiFreeSurface(Stack[--*Count]);
}

static VOID Push(PSURFACE *Stack, PULONG Count, PSURFACE s)
{
    if (!s) return;
    if (*Count == MAX_UNDO) {                      /* the oldest step falls off */
        GdiFreeSurface(Stack[0]);
        memmove(Stack, Stack + 1, sizeof(PSURFACE) * (MAX_UNDO - 1));
        (*Count)--;
    }
    Stack[(*Count)++] = s;
}

static VOID Remember(VOID)                          /* before every change */
{
    Push(Undo, &UndoCount, Clone(Canvas));
    ClearStack(Redo, &RedoCount);
}

static VOID SetTitle(VOID)
{
    CHAR n[200] = "Untitled";
    if (Path[0]) { PCWSTR leaf = ShLeafName(Path); ShUtf16ToUtf8(n, sizeof(n), leaf, (ULONG)wcslen(leaf)); }
    _snprintf(TitleBuf, sizeof(TitleBuf), "%s - Apex Paint", n);
    PaintWindow.Title = TitleBuf;
    ShInvalidateWindow(&PaintWindow);
    ShInvalidateTaskbar();
}

static VOID NewCanvas(LONG W, LONG H)
{
    if (Canvas) GdiFreeSurface(Canvas);
    Canvas = GdiCreateSurface(W, H);
    if (Canvas) GdiFillRect(Canvas, MakeRect(0, 0, W, H), RGB(255, 255, 255));
    ClearStack(Undo, &UndoCount);
    ClearStack(Redo, &RedoCount);
    ScrollX = ScrollY = 0;
    Modified = FALSE;
}

static VOID Plot(LONG x, LONG y, ULONG c)
{
    if (x >= 0 && y >= 0 && x < Canvas->Width && y < Canvas->Height) Canvas->Bits[y * Canvas->Stride + x] = c | 0xFF000000;
}
static ULONG Get(LONG x, LONG y) { return Canvas->Bits[y * Canvas->Stride + x] | 0xFF000000; }

static VOID FillSpan(LONG x0, LONG x1, LONG y, ULONG c)
{
    if (y < 0 || y >= Canvas->Height) return;
    if (x0 > x1) { LONG t = x0; x0 = x1; x1 = t; }
    x0 = MAX(x0, 0); x1 = MIN(x1, Canvas->Width - 1);
    for (LONG x = x0; x <= x1; x++) Canvas->Bits[y * Canvas->Stride + x] = c | 0xFF000000;
}

/* a round dab of radius r (r 0 = one pixel) */
static VOID Dab(LONG x, LONG y, LONG r, ULONG c)
{
    if (r <= 0) { Plot(x, y, c); return; }
    for (LONG dy = -r; dy <= r; dy++) {
        LONG w = 0;
        while ((w + 1) * (w + 1) + dy * dy <= r * r + r) w++;
        FillSpan(x - w, x + w, y + dy, c);
    }
}
static VOID Square(LONG x, LONG y, LONG r, ULONG c) { for (LONG dy = -r; dy <= r; dy++) FillSpan(x - r, x + r, y + dy, c); }

/* Bresenham, dabbing as it goes */
static VOID Stroke(LONG x0, LONG y0, LONG x1, LONG y1, LONG r, ULONG c, BOOLEAN Sq)
{
    LONG dx = x1 > x0 ? x1 - x0 : x0 - x1, dy = y1 > y0 ? y0 - y1 : y1 - y0;
    LONG sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, err = dx + dy;
    for (int guard = 0; guard < 20000; guard++) {
        if (Sq) Square(x0, y0, r, c); else Dab(x0, y0, r, c);
        if (x0 == x1 && y0 == y1) break;
        LONG e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

static ULONG Rand(VOID) { Seed = Seed * 1103515245 + 12345; return (Seed >> 16) & 0x7FFF; }

static VOID Spray(LONG x, LONG y)
{
    LONG r = Sizes[SizeIdx] * 2 + 4;
    for (int i = 0; i < r * 2; i++) {
        LONG dx = (LONG)(Rand() % (2 * r + 1)) - r, dy = (LONG)(Rand() % (2 * r + 1)) - r;
        if (dx * dx + dy * dy <= r * r) Plot(x + dx, y + dy, Fore);
    }
}

/* scanline flood fill */
static VOID Flood(LONG x, LONG y, ULONG c)
{
    if (x < 0 || y < 0 || x >= Canvas->Width || y >= Canvas->Height) return;
    ULONG target = Get(x, y);
    c |= 0xFF000000;
    if (target == c) return;
    ULONG cap = 65536;
    LONG *stack = ExAllocatePoolWithTag(NonPagedPool, cap * 2 * sizeof(LONG), 'tniP');
    if (!stack) return;
    ULONG n = 0;
    stack[n++] = x; stack[n++] = y;
    while (n) {
        LONG py = stack[--n], px = stack[--n];
        if (Get(px, py) != target) continue;
        LONG l = px, r = px;
        while (l > 0 && Get(l - 1, py) == target) l--;
        while (r < Canvas->Width - 1 && Get(r + 1, py) == target) r++;
        FillSpan(l, r, py, c);
        for (int d = -1; d <= 1; d += 2) {
            LONG ny = py + d;
            if (ny < 0 || ny >= Canvas->Height) continue;
            BOOLEAN run = FALSE;
            for (LONG i = l; i <= r; i++) {
                BOOLEAN t = Get(i, ny) == target;
                if (t && !run && n + 2 <= cap * 2) { stack[n++] = i; stack[n++] = ny; }
                run = t;
            }
        }
    }
    ExFreePool(stack);
}

/* shapes: outline thickness t; fill and outline colours */
static VOID Ellipse(LONG x0, LONG y0, LONG x1, LONG y1, BOOLEAN Outline, BOOLEAN Fill, ULONG Oc, ULONG Fc, LONG t)
{
    if (x0 > x1) { LONG k = x0; x0 = x1; x1 = k; }
    if (y0 > y1) { LONG k = y0; y0 = y1; y1 = k; }
    LONG cx2 = x0 + x1, cy2 = y0 + y1;                    /* doubled centre */
    LONG a = x1 - x0, b = y1 - y0;                        /* doubled radii */
    if (a < 1 || b < 1) { Stroke(x0, y0, x1, y1, t / 2, Oc, FALSE); return; }
    LONG ia = MAX(a - 2 * t, 0), ib = MAX(b - 2 * t, 0);
    for (LONG y = y0; y <= y1; y++) {
        LONGLONG dy = 2 * y - cy2;                         /* doubled */
        /* outer half width (doubled): a * sqrt(1 - dy^2/b^2) */
        LONGLONG q = (LONGLONG)b * b - dy * dy;
        if (q < 0) continue;
        LONG ow = 0;
        { LONGLONG lo = 0, hi = a; while (lo < hi) { LONGLONG m = (lo + hi + 1) / 2; if (m * m * b * b <= q * a * a) lo = m; else hi = m - 1; } ow = (LONG)lo; }
        LONG ox0 = (LONG)((cx2 - ow) / 2), ox1 = (LONG)((cx2 + ow) / 2);
        LONG iw = -1;
        LONGLONG iq = (LONGLONG)ib * ib - dy * dy;
        if (ib > 0 && ia > 0 && iq > 0) {
            LONGLONG lo = 0, hi = ia; while (lo < hi) { LONGLONG m = (lo + hi + 1) / 2; if (m * m * ib * ib <= iq * ia * ia) lo = m; else hi = m - 1; }
            iw = (LONG)lo;
        }
        if (iw < 0) { FillSpan(ox0, ox1, y, Outline ? Oc : Fc); continue; }
        LONG ix0 = (LONG)((cx2 - iw) / 2), ix1 = (LONG)((cx2 + iw) / 2);
        if (Fill) FillSpan(ix0, ix1, y, Fc);
        if (Outline) { FillSpan(ox0, ix0 - 1, y, Oc); FillSpan(ix1 + 1, ox1, y, Oc); }
        else if (Fill) FillSpan(ox0, ox1, y, Fc);
    }
}

static LONG Inset(LONG y, LONG Top, LONG Bottom, LONG r)
{
    if (r <= 0) return 0;
    LONG d = y < Top + r ? Top + r - y : y > Bottom - r ? y - (Bottom - r) : 0;
    if (!d) return 0;
    LONG w = 0;
    while ((w + 1) * (w + 1) + d * d <= r * r) w++;
    return r - w;
}

static VOID Rect(LONG x0, LONG y0, LONG x1, LONG y1, BOOLEAN Outline, BOOLEAN Fill, ULONG Oc, ULONG Fc, LONG t, LONG Radius)
{
    if (x0 > x1) { LONG k = x0; x0 = x1; x1 = k; }
    if (y0 > y1) { LONG k = y0; y0 = y1; y1 = k; }
    LONG r = MIN(Radius, MIN(x1 - x0, y1 - y0) / 2), ri = MAX(r - t, 0);
    for (LONG y = y0; y <= y1; y++) {
        LONG oin = Inset(y, y0, y1, r);
        BOOLEAN inner = y >= y0 + t && y <= y1 - t && x1 - x0 >= 2 * t;
        if (!inner || !Outline) { FillSpan(x0 + oin, x1 - oin, y, Outline ? Oc : Fc); continue; }
        LONG iin = Inset(y, y0 + t, y1 - t, ri);
        LONG lx = x0 + t + iin, rx = x1 - t - iin;
        FillSpan(x0 + oin, lx - 1, y, Oc);
        FillSpan(rx + 1, x1 - oin, y, Oc);
        if (Fill) FillSpan(lx, rx, y, Fc);
    }
}

static VOID DrawShape(LONG x1, LONG y1)
{
    LONG t = Sizes[SizeIdx];
    BOOLEAN outline = Mode != 2, fill = Mode != 0;
    ULONG oc = Fore, fc = Mode == 2 ? Fore : Back;
    switch (Tool) {
    case T_LINE: Stroke(StartX, StartY, x1, y1, t / 2, Fore, FALSE); break;
    case T_RECT: Rect(StartX, StartY, x1, y1, outline, fill, oc, fc, t, 0); break;
    case T_ROUND: Rect(StartX, StartY, x1, y1, outline, fill, oc, fc, t, 14); break;
    case T_ELLIPSE: Ellipse(StartX, StartY, x1, y1, outline, fill, oc, fc, t); break;
    default: break;
    }
}

static BOOLEAN IsShape(VOID) { return Tool == T_LINE || Tool == T_RECT || Tool == T_ELLIPSE || Tool == T_ROUND; }

/* ------------------------------------------------------------ painting the window */
static VOID ToolGlyph(PSURFACE s, RECT r, int t, ULONG c)
{
    LONG x = r.left + 4, y = r.top + 4;
    switch (t) {
    case T_PENCIL: GdiLine(s, x + 2, y + 14, x + 13, y + 3, c); GdiLine(s, x + 3, y + 14, x + 14, y + 3, c); GdiLine(s, x + 1, y + 15, x + 3, y + 15, c); break;
    case T_BRUSH:
        GdiLine(s, x + 6, y + 9, x + 14, y + 1, RGB(140, 90, 40)); GdiLine(s, x + 7, y + 10, x + 15, y + 2, RGB(140, 90, 40));
        GdiRoundRect(s, MakeRect(x + 1, y + 9, 7, 7), 3, c, c); break;
    case T_AIR:
        GdiRoundRect(s, MakeRect(x + 7, y + 6, 8, 10), 2, RGB(90, 110, 140), RGB(60, 80, 110));
        for (int i = 0; i < 6; i++) GdiFillRect(s, MakeRect(x + 1 + (i * 7) % 6, y + 1 + (i * 5) % 7, 1, 1), c);
        break;
    case T_ERASER:
        GdiRoundRect(s, MakeRect(x + 2, y + 5, 12, 8), 2, RGB(255, 200, 210), RGB(240, 150, 170));
        GdiRoundFrame(s, MakeRect(x + 2, y + 5, 12, 8), 2, RGB(140, 60, 80)); break;
    case T_FILL:
        GdiRoundRect(s, MakeRect(x + 2, y + 5, 10, 10), 1, RGB(200, 210, 225), RGB(150, 165, 185));
        GdiRoundFrame(s, MakeRect(x + 2, y + 5, 10, 10), 1, RGB(60, 70, 90));
        GdiRoundRect(s, MakeRect(x + 11, y + 9, 4, 6), 2, c, c); break;
    case T_PICK:
        GdiLine(s, x + 2, y + 14, x + 10, y + 6, c); GdiLine(s, x + 3, y + 14, x + 11, y + 6, c);
        GdiRoundRect(s, MakeRect(x + 9, y + 1, 6, 6), 3, RGB(60, 70, 90), RGB(60, 70, 90)); break;
    case T_LINE: GdiLine(s, x + 1, y + 14, x + 14, y + 1, c); GdiLine(s, x + 2, y + 14, x + 15, y + 1, c); break;
    case T_RECT: GdiRoundFrame(s, MakeRect(x + 1, y + 3, 14, 10), 0, c); break;
    case T_ELLIPSE: GdiRoundFrame(s, MakeRect(x + 1, y + 2, 14, 12), 6, c); break;
    case T_ROUND: GdiRoundFrame(s, MakeRect(x + 1, y + 3, 14, 10), 4, c); break;
    }
}

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    if (!Canvas) NewCanvas(DEF_W, DEF_H);
    /* menu bar */
    GdiFillRect(s, MakeRect(c.left, c.top, c.right - c.left, BAR_H), RGB(245, 246, 248));
    GdiFillRect(s, MakeRect(c.left, c.top + BAR_H - 1, c.right - c.left, 1), RGB(220, 222, 228));
    for (int i = 0; i < 4; i++) {
        RECT r = MenuRect(c, i);
        if (w->Hot == PT_MENU + i) ShDrawSelection(s, r, FALSE, TRUE);
        LONG tw = FontMeasure(Apxw.FontUi, MenuNames[i]);
        FontDraw(s, Apxw.FontUi, r.left + (r.right - r.left - tw) / 2, r.top + 14, MenuNames[i], RGB(20, 20, 20));
    }
    /* the workspace and the canvas */
    RECT v = View(c), clip = s->Clip, vc;
    GdiFillRect(s, v, RGB(171, 182, 198));
    if (IntersectRect(&vc, &clip, &v)) {
        GdiSetClip(s, &vc);
        RECT k = CanvasScreen(c);
        GdiFillRect(s, MakeRect(k.left + 3, k.top + 3, k.right - k.left, k.bottom - k.top), ARGB(70, 0, 0, 0));
        GdiBlit(s, k.left, k.top, Canvas);
        RECT h = HandleRect(c);
        GdiFillRect(s, h, RGB(255, 255, 255));
        GdiRoundFrame(s, h, 0, RGB(60, 70, 90));
        if (w->Pressed == PT_HANDLE && ResizeW) {              /* the new size, dotted */
            RECT n = MakeRect(k.left, k.top, ResizeW, ResizeH);
            for (LONG x = n.left; x < n.right; x += 4) { GdiFillRect(s, MakeRect(x, n.top, 2, 1), RGB(0, 0, 0)); GdiFillRect(s, MakeRect(x, n.bottom, 2, 1), RGB(0, 0, 0)); }
            for (LONG y = n.top; y < n.bottom; y += 4) { GdiFillRect(s, MakeRect(n.left, y, 1, 2), RGB(0, 0, 0)); GdiFillRect(s, MakeRect(n.right, y, 1, 2), RGB(0, 0, 0)); }
        }
        GdiSetClip(s, &clip);
    }
    /* the tool box */
    RECT tb = { c.left, c.top + BAR_H, c.left + TOOLS_W, c.bottom - PAL_H - STATUS_H };
    GdiGradientRect(s, tb, RGB(242, 244, 248), RGB(226, 231, 238));
    GdiFillRect(s, MakeRect(tb.right - 1, tb.top, 1, tb.bottom - tb.top), RGB(196, 202, 212));
    for (int i = 0; i < T_COUNT; i++) {
        RECT r = ToolRect(c, i);
        ShDrawSelection(s, r, Tool == (TOOL)i, w->Hot == PT_TOOL + i);
        ToolGlyph(s, r, i, RGB(30, 30, 40));
    }
    GdiFillRect(s, MakeRect(c.left + 6, c.top + BAR_H + 134, 46, 1), RGB(196, 202, 212));
    for (int i = 0; i < 4; i++) {
        RECT r = SizeRect(c, i);
        ShDrawSelection(s, r, SizeIdx == (ULONG)i, w->Hot == PT_SIZE + i);
        LONG th = Sizes[i];
        GdiFillRect(s, MakeRect(r.left + 6, r.top + 8 - th / 2, 34, th), RGB(20, 20, 20));
    }
    GdiFillRect(s, MakeRect(c.left + 6, c.top + BAR_H + 216, 46, 1), RGB(196, 202, 212));
    for (int i = 0; i < 3; i++) {
        RECT r = ModeRect(c, i);
        ShDrawSelection(s, r, Mode == (ULONG)i, w->Hot == PT_MODE + i);
        RECT b = MakeRect(r.left + 9, r.top + 4, 28, 12);
        if (i) GdiFillRect(s, b, i == 2 ? RGB(60, 70, 90) : RGB(170, 180, 196));
        if (i != 2) GdiRoundFrame(s, b, 0, RGB(30, 30, 40));
    }
    /* the palette */
    RECT pb = { c.left, c.bottom - STATUS_H - PAL_H, c.right, c.bottom - STATUS_H };
    GdiGradientRect(s, pb, RGB(238, 241, 246), RGB(224, 229, 236));
    GdiFillRect(s, MakeRect(pb.left, pb.top, pb.right - pb.left, 1), RGB(196, 202, 212));
    RECT bk = MakeRect(c.left + 22, pb.top + 18, 22, 22), fr = MakeRect(c.left + 10, pb.top + 8, 22, 22);
    GdiFillRect(s, bk, Back); GdiRoundFrame(s, bk, 0, RGB(60, 60, 70));
    GdiFillRect(s, fr, Fore); GdiRoundFrame(s, fr, 0, RGB(60, 60, 70));
    for (int i = 0; i < 28; i++) {
        RECT r = ColorRect(c, i);
        GdiFillRect(s, r, Palette[i]);
        GdiRoundFrame(s, r, 0, w->Hot == PT_COLOR + i ? RGB(255, 255, 255) : RGB(110, 116, 128));
    }
    FontDrawFit(s, Apxw.FontSmall, c.left + 320, pb.top + 22, "Left-click a colour to draw with it, right-click for the background colour.",
                RGB(90, 100, 115), c.right - c.left - 330);
    /* status bar */
    RECT sb = { c.left, c.bottom - STATUS_H, c.right, c.bottom };
    GdiFillRect(s, sb, RGB(241, 243, 247));
    GdiFillRect(s, MakeRect(sb.left, sb.top, sb.right - sb.left, 1), RGB(214, 218, 226));
    CHAR t[96];
    if (MouseCX >= 0) _snprintf(t, sizeof(t), "%d, %dpx", MouseCX, MouseCY); else t[0] = 0;
    FontDraw(s, Apxw.FontUi, c.left + 10, sb.top + 16, t, RGB(60, 70, 85));
    _snprintf(t, sizeof(t), "%d x %dpx", w->Pressed == PT_HANDLE && ResizeW ? ResizeW : Canvas->Width,
              w->Pressed == PT_HANDLE && ResizeW ? ResizeH : Canvas->Height);
    FontDraw(s, Apxw.FontUi, c.left + 140, sb.top + 16, t, RGB(60, 70, 85));
    FontDraw(s, Apxw.FontUi, c.left + 270, sb.top + 16, ToolNames[Tool], RGB(60, 70, 85));
}

static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    RECT r;
    for (int i = 0; i < 4; i++) { r = MenuRect(c, i); if (PtInRect(&r, x, y)) return PT_MENU + i; }
    for (int i = 0; i < T_COUNT; i++) { r = ToolRect(c, i); if (PtInRect(&r, x, y)) return PT_TOOL + i; }
    for (int i = 0; i < 4; i++) { r = SizeRect(c, i); if (PtInRect(&r, x, y)) return PT_SIZE + i; }
    if (IsShape() && Tool != T_LINE) for (int i = 0; i < 3; i++) { r = ModeRect(c, i); if (PtInRect(&r, x, y)) return PT_MODE + i; }
    for (int i = 0; i < 28; i++) { r = ColorRect(c, i); if (PtInRect(&r, x, y)) return PT_COLOR + i; }
    RECT v = View(c);
    if (!PtInRect(&v, x, y)) return 0;
    r = InflateRectR(HandleRect(c), 3); if (PtInRect(&r, x, y)) return PT_HANDLE;
    return PT_CANVAS;
}

/* ------------------------------------------------------------ drawing with the mouse */
static VOID ToCanvas(LONG x, LONG y, PLONG cx, PLONG cy)
{
    RECT k = CanvasScreen(ShClientRect(&PaintWindow));
    *cx = x - k.left;
    *cy = y - k.top;
}

static VOID InvalidateCanvas(VOID)
{
    RECT c = ShClientRect(&PaintWindow);
    ShInvalidate(View(c));
    ShInvalidate(MakeRect(c.left, c.bottom - STATUS_H, c.right - c.left, STATUS_H));
}

static VOID Drag(PSHWINDOW w, int id, LONG x, LONG y, DRAG_PHASE Phase)
{
    RECT c = ShClientRect(w);
    if (id == PT_HANDLE) {
        RECT k = CanvasScreen(c);
        ResizeW = CLAMP(x - k.left, 1, 2000);
        ResizeH = CLAMP(y - k.top, 1, 2000);
        if (Phase == DRAG_END && (ResizeW != Canvas->Width || ResizeH != Canvas->Height)) {
            PSURFACE n = GdiCreateSurface(ResizeW, ResizeH);
            if (n) {
                Push(Undo, &UndoCount, Canvas);
                ClearStack(Redo, &RedoCount);
                GdiFillRect(n, MakeRect(0, 0, ResizeW, ResizeH), Back | 0xFF000000);
                GdiCopySurface(n, Canvas, MakeRect(0, 0, MIN(ResizeW, Canvas->Width), MIN(ResizeH, Canvas->Height)));
                Canvas = n;
                Modified = TRUE;
            }
        }
        if (Phase == DRAG_END) ResizeW = ResizeH = 0;
        InvalidateCanvas();
        return;
    }
    if (id != PT_CANVAS) return;
    LONG cx, cy;
    ToCanvas(x, y, &cx, &cy);
    MouseCX = cx; MouseCY = cy;
    LONG r = Sizes[SizeIdx] / 2;
    if (Phase == DRAG_BEGIN) {
        if (Tool == T_PICK) {
            if (cx >= 0 && cy >= 0 && cx < Canvas->Width && cy < Canvas->Height) { Fore = Get(cx, cy); ShInvalidateWindow(w); }
            return;
        }
        Remember();
        Modified = TRUE;
        Drawing = TRUE;
        StartX = LastX = cx;
        StartY = LastY = cy;
        switch (Tool) {
        case T_FILL: Flood(cx, cy, Fore); Drawing = FALSE; break;
        case T_PENCIL: Plot(cx, cy, Fore); break;
        case T_BRUSH: Dab(cx, cy, r + 1, Fore); break;
        case T_ERASER: Square(cx, cy, Sizes[SizeIdx] + 2, Back); break;
        case T_AIR: Spray(cx, cy); break;
        default: break;
        }
    } else if (Drawing) {
        switch (Tool) {
        case T_PENCIL: Stroke(LastX, LastY, cx, cy, 0, Fore, FALSE); break;
        case T_BRUSH: Stroke(LastX, LastY, cx, cy, r + 1, Fore, FALSE); break;
        case T_ERASER: Stroke(LastX, LastY, cx, cy, Sizes[SizeIdx] + 2, Back, TRUE); break;
        case T_AIR: Spray(cx, cy); break;
        default:
            if (IsShape() && UndoCount) {               /* redraw from the copy taken at the start */
                GdiCopySurface(Canvas, Undo[UndoCount - 1], MakeRect(0, 0, Canvas->Width, Canvas->Height));
                DrawShape(cx, cy);
            }
            break;
        }
        LastX = cx; LastY = cy;
        if (Phase == DRAG_END) Drawing = FALSE;
    }
    InvalidateCanvas();
}

static VOID Tick(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    static ULONGLONG last;
    if (!Drawing || Tool != T_AIR) return;
    ULONGLONG now = KeQueryTickCount();
    if (now - last < 40) return;
    last = now;
    Spray(LastX, LastY);                              /* keeps spraying while the button is held */
    InvalidateCanvas();
}

/* ------------------------------------------------------------ files */
/* PNG, JPEG, GIF or BMP, by the name's extension (codec.c) */
static BOOLEAN WritePicture(PCWSTR P)
{
    NTSTATUS st = ShMayWrite(&PaintWindow, P) ? ShSavePicture(P, Canvas) : STATUS_ACCESS_DENIED;
    if (!NT_SUCCESS(st)) {
        CHAR m[240], why[96];
        ShStatusText(st, why, sizeof(why));
        _snprintf(m, sizeof(m), "Apex Paint couldn't save this picture.\n\n%s", why);
        ShErrorBox(&PaintWindow, "Apex Paint", m);
        return FALSE;
    }
    wcsncpy(Path, P, 259);
    Modified = FALSE;
    SetTitle();
    ShFilesChanged();
    DbgPrint("Paint: saved %S (%u x %u)\n", P, Canvas->Width, Canvas->Height);
    return TRUE;
}

static BOOLEAN LoadPicture(PCWSTR P)
{
    ApxImageInfo im;
    PSURFACE img = NULL;
    if (ShDecodePictureFile(P, &im)) {
        if (im.Width > 0 && im.Height > 0 && im.Width <= 6000 && im.Height <= 6000 && (img = GdiCreateSurface(im.Width, im.Height))) {
            /* the first frame, over white where it's transparent */
            for (LONG y = 0; y < im.Height; y++)
                for (LONG x = 0; x < im.Width; x++) {
                    ULONG c = im.Pixels[y * im.Width + x], a = GetA(c);
                    ULONG r = (GetR(c) * a + 255 * (255 - a)) / 255, g = (GetG(c) * a + 255 * (255 - a)) / 255, b = (GetB(c) * a + 255 * (255 - a)) / 255;
                    img->Bits[y * img->Stride + x] = RGB(r, g, b);
                }
        }
        ShFreePicture(&im);
    }
    if (!img) {
        ShErrorBox(&PaintWindow, "Apex Paint", "Apex Paint can't read this file.\n\nIt opens PNG, JPEG, GIF and BMP pictures.");
        return FALSE;
    }
    NewCanvas(1, 1);
    GdiFreeSurface(Canvas);
    Canvas = img;
    wcsncpy(Path, P, 259);
    SetTitle();
    DbgPrint("Paint: opened %S (%u x %u)\n", P, img->Width, img->Height);
    return TRUE;
}

/* "Save changes?" before New, Open and closing */
enum { PA_NONE, PA_NEW, PA_OPEN, PA_OPENPATH, PA_CLOSE };
static int Pending;
static WCHAR PendingPath[260];
static BOOLEAN ContinueAfterSave;

static VOID OpenDone(PVOID Ctx, PCWSTR P) { UNREFERENCED_PARAMETER(Ctx); if (P) LoadPicture(P); InvalidateCanvas(); }

static VOID Folder(PWCHAR Out)
{
    Out[0] = 0;
    if (Path[0]) {
        wcscpy(Out, Path);
        SIZE_T n = wcslen(Out);
        while (n && Out[n - 1] != '\\') n--;
        Out[n] = 0;
    } else ShGetUserFolder(L"Pictures", Out, 260, TRUE);
}

static VOID RunPending(VOID)
{
    int pa = Pending;
    Pending = PA_NONE;
    WCHAR f[260];
    switch (pa) {
    case PA_NEW: NewCanvas(DEF_W, DEF_H); Path[0] = 0; SetTitle(); break;
    case PA_OPEN: Folder(f); ShFileDialog(&PaintWindow, FALSE, "Open", f, NULL, OpenDone, NULL); break;
    case PA_OPENPATH: LoadPicture(PendingPath); break;
    case PA_CLOSE: NewCanvas(DEF_W, DEF_H); Path[0] = 0; SetTitle(); ShCloseWindow(&PaintWindow); break;
    }
    ShInvalidateWindow(&PaintWindow);
}

static VOID SaveAsDone(PVOID Ctx, PCWSTR P)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (!P) { Pending = PA_NONE; return; }
    WCHAR p[260];
    wcsncpy(p, P, 250);
    p[250] = 0;
    if (!ShIsPictureFileName(p)) wcscat(p, L".png");          /* no known extension: PNG, like Windows 7 Paint */
    if (WritePicture(p) && ContinueAfterSave) RunPending();
    else Pending = PA_NONE;
}

static VOID SaveAs(BOOLEAN Continue)
{
    ContinueAfterSave = Continue;
    WCHAR f[260];
    Folder(f);
    ShFileDialogEx(&PaintWindow, TRUE, "Save As", f, Path[0] ? ShLeafName(Path) : L"Untitled.png", L".png",
                   "PNG (.png), JPEG (.jpg), GIF (.gif) or BMP (.bmp): the extension picks the type", SaveAsDone, NULL);
}

static VOID Save(BOOLEAN Continue)
{
    if (!Path[0]) { SaveAs(Continue); return; }
    if (WritePicture(Path)) { if (Continue) RunPending(); }
    else Pending = PA_NONE;
}

static VOID SaveAnswer(PVOID Ctx, int Button)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (Button == 0) Save(TRUE);
    else if (Button == 1) RunPending();
    else Pending = PA_NONE;
}

static VOID AskThen(int Action)
{
    Pending = Action;
    if (!Modified) { RunPending(); return; }
    CHAR m[240], n[160] = "Untitled";
    if (Path[0]) { PCWSTR leaf = ShLeafName(Path); ShUtf16ToUtf8(n, sizeof(n), leaf, (ULONG)wcslen(leaf)); }
    _snprintf(m, sizeof(m), "Do you want to save changes to %s?", n);
    static PCSTR const b[] = { "Save", "Don't Save", "Cancel" };
    ShMessageBox(&PaintWindow, "Apex Paint", m, MB_ICON_NONE, b, 3, 0, 2, SaveAnswer, NULL);
}

VOID PaintOpenFile(PCWSTR P)
{
    ShOpenWindow(&PaintWindow);
    wcsncpy(PendingPath, P, 259);
    AskThen(PA_OPENPATH);
}

/* ------------------------------------------------------------ commands */
static VOID Image(int Cmd)
{
    Remember();
    Modified = TRUE;
    LONG w = Canvas->Width, h = Canvas->Height;
    PULONG b = Canvas->Bits;
    LONG st = Canvas->Stride;
    switch (Cmd) {
    case CMD_FLIPH: for (LONG y = 0; y < h; y++) for (LONG x = 0; x < w / 2; x++) { ULONG t = b[y * st + x]; b[y * st + x] = b[y * st + w - 1 - x]; b[y * st + w - 1 - x] = t; } break;
    case CMD_FLIPV: for (LONG y = 0; y < h / 2; y++) for (LONG x = 0; x < w; x++) { ULONG t = b[y * st + x]; b[y * st + x] = b[(h - 1 - y) * st + x]; b[(h - 1 - y) * st + x] = t; } break;
    case CMD_INVERT: for (LONG y = 0; y < h; y++) for (LONG x = 0; x < w; x++) b[y * st + x] = (b[y * st + x] ^ 0x00FFFFFF) | 0xFF000000; break;
    case CMD_CLEAR: GdiFillRect(Canvas, MakeRect(0, 0, w, h), Back | 0xFF000000); break;
    }
}

static VOID Resize(LONG W, LONG H)
{
    PSURFACE n = GdiCreateSurface(W, H);
    if (!n) return;
    Push(Undo, &UndoCount, Canvas);
    ClearStack(Redo, &RedoCount);
    GdiFillRect(n, MakeRect(0, 0, W, H), Back | 0xFF000000);
    GdiCopySurface(n, Canvas, MakeRect(0, 0, MIN(W, Canvas->Width), MIN(H, Canvas->Height)));
    Canvas = n;
    Modified = TRUE;
    ScrollX = ScrollY = 0;
}

static VOID Command(int Cmd)
{
    switch (Cmd) {
    case CMD_NEW: AskThen(PA_NEW); break;
    case CMD_OPEN: AskThen(PA_OPEN); break;
    case CMD_SAVE: Save(FALSE); break;
    case CMD_SAVEAS: SaveAs(FALSE); break;
    case CMD_EXIT: ShRequestClose(&PaintWindow); break;
    case CMD_UNDO: if (UndoCount) { Push(Redo, &RedoCount, Canvas); Canvas = Undo[--UndoCount]; Modified = TRUE; } break;
    case CMD_REDO: if (RedoCount) { Push(Undo, &UndoCount, Canvas); Canvas = Redo[--RedoCount]; Modified = TRUE; } break;
    case CMD_CLEAR: case CMD_FLIPH: case CMD_FLIPV: case CMD_INVERT: Image(Cmd); break;
    case CMD_SIZE1: Resize(320, 240); break;
    case CMD_SIZE2: Resize(640, 480); break;
    case CMD_SIZE3: Resize(800, 600); break;
    case CMD_ABOUT: {
        static PCSTR const ok[] = { "OK" };
        ShMessageBox(&PaintWindow, "About Apex Paint", "Apex Paint\nApexOS Milestone " APEX_MILESTONE_STR "\n\n"
                     "Draw with the tools on the left. Apex Paint opens and saves PNG, JPEG, GIF and BMP pictures: the file name's extension picks the format.", MB_ICON_INFO, ok, 1, 0, 0, NULL, NULL);
        break;
    }
    }
    ShInvalidateWindow(&PaintWindow);
}

static VOID ShowMenu(PSHWINDOW w, int i)
{
    RECT c = ShClientRect(w), r = MenuRect(c, i);
    static SH_MENU_ITEM m[8];
    ULONG n = 0;
    switch (i) {
    case 0:
        m[n++] = (SH_MENU_ITEM){ "New\tCtrl+N", CMD_NEW };
        m[n++] = (SH_MENU_ITEM){ "Open...\tCtrl+O", CMD_OPEN };
        m[n++] = (SH_MENU_ITEM){ "Save\tCtrl+S", CMD_SAVE };
        m[n++] = (SH_MENU_ITEM){ "Save As...\tF12", CMD_SAVEAS };
        m[n++] = (SH_MENU_ITEM){ NULL, 0 };
        m[n++] = (SH_MENU_ITEM){ "Exit", CMD_EXIT };
        break;
    case 1:
        m[n++] = (SH_MENU_ITEM){ "Undo\tCtrl+Z", CMD_UNDO, UndoCount == 0 };
        m[n++] = (SH_MENU_ITEM){ "Redo\tCtrl+Y", CMD_REDO, RedoCount == 0 };
        m[n++] = (SH_MENU_ITEM){ NULL, 0 };
        m[n++] = (SH_MENU_ITEM){ "Clear Image\tCtrl+Shift+N", CMD_CLEAR };
        break;
    case 2:
        m[n++] = (SH_MENU_ITEM){ "Flip Horizontal", CMD_FLIPH };
        m[n++] = (SH_MENU_ITEM){ "Flip Vertical", CMD_FLIPV };
        m[n++] = (SH_MENU_ITEM){ "Invert Colours\tCtrl+I", CMD_INVERT };
        m[n++] = (SH_MENU_ITEM){ NULL, 0 };
        m[n++] = (SH_MENU_ITEM){ "Canvas 320 x 240", CMD_SIZE1 };
        m[n++] = (SH_MENU_ITEM){ "Canvas 640 x 480", CMD_SIZE2 };
        m[n++] = (SH_MENU_ITEM){ "Canvas 800 x 600", CMD_SIZE3 };
        break;
    default:
        m[n++] = (SH_MENU_ITEM){ "About Apex Paint", CMD_ABOUT };
        break;
    }
    ShShowPopupMenu(w, m, n, r.left, r.bottom);
}

static VOID MenuCommand(PSHWINDOW w, int Cmd) { UNREFERENCED_PARAMETER(w); Command(Cmd); }

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl);
    if (id >= PT_MENU && id < PT_MENU + 4) { ShowMenu(w, id - PT_MENU); return; }
    if (id >= PT_TOOL && id < PT_TOOL + T_COUNT) Tool = (TOOL)(id - PT_TOOL);
    else if (id >= PT_SIZE && id < PT_SIZE + 4) SizeIdx = (ULONG)(id - PT_SIZE);
    else if (id >= PT_MODE && id < PT_MODE + 3) Mode = (ULONG)(id - PT_MODE);
    else if (id >= PT_COLOR && id < PT_COLOR + 28) Fore = Palette[id - PT_COLOR];
    ShInvalidateWindow(w);
}

static VOID ContextMenu(PSHWINDOW w, int id, LONG x, LONG y)
{
    UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y);
    if (id >= PT_COLOR && id < PT_COLOR + 28) { Back = Palette[id - PT_COLOR]; ShInvalidateWindow(w); }
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Ctrl && !k->E0) {
        switch (k->Code) {
        case 0x31: Command(k->Shift ? CMD_CLEAR : CMD_NEW); return;
        case 0x18: Command(CMD_OPEN); return;
        case 0x1F: Command(CMD_SAVE); return;
        case 0x2C: Command(CMD_UNDO); return;
        case 0x15: Command(CMD_REDO); return;
        case 0x17: Command(CMD_INVERT); return;
        }
    }
    if (k->Code == 0x58 && !k->E0) { Command(CMD_SAVEAS); return; }        /* F12: Save As */
    static const struct { CHAR Ch; TOOL T; } keys[] = { { 'p', T_PENCIL }, { 'b', T_BRUSH }, { 'a', T_AIR }, { 'e', T_ERASER },
                                                        { 'f', T_FILL }, { 'k', T_PICK }, { 'l', T_LINE }, { 'r', T_RECT },
                                                        { 'o', T_ELLIPSE } };
    for (ULONG i = 0; i < ARRAYSIZE(keys); i++) if (k->Ch == keys[i].Ch) { Tool = keys[i].T; ShInvalidateWindow(w); return; }
}

static VOID Wheel(PSHWINDOW w, LONG Delta)
{
    RECT v = View(ShClientRect(w));
    LONG maxY = MAX(0, Canvas->Height + 24 - (v.bottom - v.top)), maxX = MAX(0, Canvas->Width + 24 - (v.right - v.left));
    if (maxY == 0) ScrollX = CLAMP(ScrollX - Delta / 2, 0, maxX);
    else ScrollY = CLAMP(ScrollY - Delta / 2, 0, maxY);
    InvalidateCanvas();
}

static BOOLEAN QueryClose(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    if (Modified) { AskThen(PA_CLOSE); return FALSE; }
    NewCanvas(DEF_W, DEF_H);
    Path[0] = 0;
    SetTitle();
    return TRUE;
}

VOID PaintInitialize(VOID)
{
    SHWINDOW *w = &PaintWindow;
    strcpy(TitleBuf, "Untitled - Apex Paint");
    w->Title = TitleBuf;
    w->Icon = ShIcons.Paint16;
    w->Rect = MakeRect(110, 50, 800 + 2 * FRAME, 600 + TITLE_H + FRAME);
    w->MinW = 420;
    w->MinH = 380;
    w->Paint = Paint;
    w->HitTest = HitTest;
    w->Click = Click;
    w->Drag = Drag;
    w->Key = Key;
    w->Wheel = Wheel;
    w->Tick = Tick;
    w->ContextMenu = ContextMenu;
    w->MenuCommand = MenuCommand;
    w->QueryClose = QueryClose;
}
