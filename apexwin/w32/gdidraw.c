/*
 * gdidraw.c - gdi32: drawing. Lines, shapes, fills, bit-block transfers, text.
 *
 * Every primitive comes down to horizontal spans in the target surface, clipped to the DC's
 * rectangles and combined with what is there by the DC's ROP2 (or a blit's ROP3).
 * A DIB section's pixels are brought into its surface before drawing and written back after.
 */
#include "w32.h"

/* ------------------------------------------------------------ a drawing operation */
typedef struct {
    PGDI_DC Dc;
    PSURFACE S;
    POINT Off;                  /* device (0,0) in the surface */
    RECT *R;                    /* the clip, in surface coordinates */
    ULONG N;
    BOOLEAN Owned, Mono;
    PGDI_OBJ Dib;               /* a DIB section being drawn on */
    RECT Touched;               /* surface coordinates */
} DRAW;

ULONG GdiClipRects(PGDI_DC dc, PSURFACE *S, POINT *Off, RECT **Rects, BOOLEAN *Owned);
VOID GdiDibToSurface(PGDI_OBJ bo, const RECT *r);
VOID GdiSurfaceToDib(PGDI_OBJ bo, const RECT *r);
PSURFACE GdiBitmapSurface(PGDI_OBJ b);
POINT GdiLpToDp(PGDI_DC dc, LONG x, LONG y);
LONG GdiScaleX(PGDI_DC dc, LONG v);
LONG GdiScaleY(PGDI_DC dc, LONG v);

static BOOLEAN IsMonoDc(PGDI_DC dc) { return dc->Memory && dc->Bitmap && dc->Bitmap->Bitmap.Bpp == 1; }

static BOOLEAN Begin(DRAW *d, PGDI_DC dc)
{
    memset(d, 0, sizeof(*d));
    d->Dc = dc;
    d->N = GdiClipRects(dc, &d->S, &d->Off, &d->R, &d->Owned);
    d->Mono = IsMonoDc(dc);
    if (dc->Memory && dc->Bitmap && dc->Bitmap->Bitmap.DibSection) d->Dib = dc->Bitmap;
    if (!d->S || !d->N) { if (d->Owned) ExFreePool(d->R); return FALSE; }
    if (dc->InPath) { if (d->Owned) ExFreePool(d->R); return FALSE; }
    return TRUE;
}

/* the area about to be drawn on (surface coordinates): a DIB section brings in its pixels */
static VOID Prepare(DRAW *d, RECT r)
{
    if (d->Dib) GdiDibToSurface(d->Dib, &r);
}

static VOID Touch(DRAW *d, LONG l, LONG t, LONG r, LONG b)
{
    RECT x = { l, t, r, b };
    if (RectEmpty(&x)) return;
    if (RectEmpty(&d->Touched)) d->Touched = x;
    else UnionRect(&d->Touched, &x);
}

static VOID End(DRAW *d)
{
    if (!RectEmpty(&d->Touched)) {
        if (d->Dib) GdiSurfaceToDib(d->Dib, &d->Touched);
        RECT dev = { d->Touched.left - d->Off.x, d->Touched.top - d->Off.y, d->Touched.right - d->Off.x, d->Touched.bottom - d->Off.y };
        if (d->Dc->Wnd) GdiDcChanged(d->Dc, dev);
    }
    if (d->Owned) ExFreePool(d->R);
}

/* the clip's bounding box */
static RECT ClipBounds(DRAW *d)
{
    RECT b = d->R[0];
    for (ULONG i = 1; i < d->N; i++) UnionRect(&b, &d->R[i]);
    return b;
}

/* a colour as the target holds it */
static ULONG Luma(ULONG c) { return (GetR(c) * 30 + GetG(c) * 59 + GetB(c) * 11) / 100; }
static ULONG DevColor(DRAW *d, COLORREF c)
{
    ULONG v = GdiColor(d->Dc, c) | 0xFF000000u;
    if (d->Mono) v = Luma(v) >= 128 ? 0xFFFFFFFFu : 0xFF000000u;
    return v;
}

/* ------------------------------------------------------------ raster operations */
static inline ULONG Rop2(int rop, ULONG P, ULONG D)
{
    switch (rop) {
    case R2_COPYPEN: return P;
    case R2_XORPEN: return (P ^ D) | 0xFF000000u;
    case R2_NOT: return ~D | 0xFF000000u;
    case R2_NOP: return D;
    case R2_BLACK: return 0xFF000000u;
    case R2_WHITE: return 0xFFFFFFFFu;
    case R2_MASKPEN: return P & D;
    case R2_MERGEPEN: return P | D;
    case R2_NOTCOPYPEN: return ~P | 0xFF000000u;
    }
    ULONG c = (ULONG)(rop - 1), r = 0;
    if (c & 1) r |= ~P & ~D;
    if (c & 2) r |= ~P & D;
    if (c & 4) r |= P & ~D;
    if (c & 8) r |= P & D;
    return r | 0xFF000000u;
}

static inline ULONG Rop3(UCHAR c, ULONG P, ULONG S, ULONG D)
{
    switch (c) {
    case 0xCC: return S;
    case 0xF0: return P;
    case 0x66: return S ^ D;
    case 0x88: return S & D;
    case 0xEE: return S | D;
    case 0x55: return ~D;
    case 0x00: return 0;
    case 0xFF: return 0xFFFFFF;
    case 0x5A: return P ^ D;
    case 0x33: return ~S;
    case 0xAA: return D;
    }
    ULONG r = 0;
    if (c & 0x01) r |= ~P & ~S & ~D;
    if (c & 0x02) r |= ~P & ~S & D;
    if (c & 0x04) r |= ~P & S & ~D;
    if (c & 0x08) r |= ~P & S & D;
    if (c & 0x10) r |= P & ~S & ~D;
    if (c & 0x20) r |= P & ~S & D;
    if (c & 0x40) r |= P & S & ~D;
    if (c & 0x80) r |= P & S & D;
    return r;
}

/* ------------------------------------------------------------ brushes */
static const UCHAR Hatches[6][8] = {
    { 0x00, 0x00, 0x00, 0xFF, 0x00, 0x00, 0x00, 0x00 },     /* HS_HORIZONTAL */
    { 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08 },     /* HS_VERTICAL */
    { 0x80, 0x40, 0x20, 0x10, 0x08, 0x04, 0x02, 0x01 },     /* HS_FDIAGONAL */
    { 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80 },     /* HS_BDIAGONAL */
    { 0x08, 0x08, 0x08, 0xFF, 0x08, 0x08, 0x08, 0x08 },     /* HS_CROSS */
    { 0x81, 0x42, 0x24, 0x18, 0x18, 0x24, 0x42, 0x81 },     /* HS_DIAGCROSS */
};

typedef struct {
    UINT Kind;                  /* 0 none, 1 solid, 2 hatch, 3 pattern */
    ULONG Color, Bk;
    BOOLEAN BkTransparent;
    const UCHAR *Hatch;
    PSURFACE Pat;
    BOOLEAN PatMono;
    ULONG MonoFg, MonoBg;       /* a mono pattern's colours: 0 = text colour, 1 = background */
    LONG OrgX, OrgY;            /* surface position of the pattern's (0,0) */
} BRUSHX;

static VOID BrushOf(DRAW *d, PGDI_OBJ b, BRUSHX *x)
{
    memset(x, 0, sizeof(*x));
    x->OrgX = d->Off.x + d->Dc->BrushOrg.x;
    x->OrgY = d->Off.y + d->Dc->BrushOrg.y;
    if (!b || b->Type != GO_BRUSH || b->Brush.Style == BS_NULL) return;
    switch (b->Brush.Style) {
    case BS_SOLID: x->Kind = 1; x->Color = DevColor(d, b->Brush.Color); break;
    case BS_HATCHED:
        x->Kind = 2;
        x->Color = DevColor(d, b->Brush.Color);
        x->Bk = DevColor(d, d->Dc->BkColor);
        x->BkTransparent = d->Dc->BkMode == TRANSPARENT;
        x->Hatch = Hatches[b->Brush.Hatch < 6 ? b->Brush.Hatch : 0];
        break;
    default:
        if (!b->Brush.Pattern) { x->Kind = 1; x->Color = DevColor(d, 0); break; }
        x->Kind = 3;
        x->Pat = GdiBitmapSurface(b->Brush.Pattern);
        x->PatMono = b->Brush.Pattern->Bitmap.Bpp == 1;
        x->MonoFg = DevColor(d, d->Dc->TextColor);
        x->MonoBg = DevColor(d, d->Dc->BkColor);
        if (!x->Pat) { x->Kind = 1; x->Color = 0xFF000000u; }
        break;
    }
}

static inline ULONG BrushAt(const BRUSHX *x, LONG sx, LONG sy, BOOLEAN *Skip)
{
    *Skip = FALSE;
    switch (x->Kind) {
    case 1: return x->Color;
    case 2: {
        LONG px = (sx - x->OrgX) & 7, py = (sy - x->OrgY) & 7;
        if (x->Hatch[py] & (0x80 >> px)) return x->Color;
        if (x->BkTransparent) *Skip = TRUE;
        return x->Bk;
    }
    case 3: {
        LONG w = x->Pat->Width, h = x->Pat->Height;
        LONG px = (sx - x->OrgX) % w, py = (sy - x->OrgY) % h;
        if (px < 0) px += w;
        if (py < 0) py += h;
        ULONG c = x->Pat->Bits[py * x->Pat->Stride + px];
        if (x->PatMono) return (c & 0xFFFFFF) ? x->MonoBg : x->MonoFg;
        return c | 0xFF000000u;
    }
    }
    *Skip = TRUE;
    return 0;
}

/* ------------------------------------------------------------ spans */
/* one row, [x0, x1) in surface coordinates, with a colour */
static VOID SpanColor(DRAW *d, LONG y, LONG x0, LONG x1, ULONG c, int rop)
{
    if (x1 <= x0) return;
    for (ULONG i = 0; i < d->N; i++) {
        RECT *r = &d->R[i];
        if (y < r->top || y >= r->bottom) continue;
        LONG a = MAX(x0, r->left), b = MIN(x1, r->right);
        if (a >= b) continue;
        PULONG p = d->S->Bits + y * d->S->Stride;
        if (rop == R2_COPYPEN) for (LONG x = a; x < b; x++) p[x] = c;
        else for (LONG x = a; x < b; x++) p[x] = Rop2(rop, c, p[x]);
        Touch(d, a, y, b, y + 1);
    }
}

static VOID SpanBrush(DRAW *d, LONG y, LONG x0, LONG x1, const BRUSHX *br, int rop)
{
    if (x1 <= x0 || !br->Kind) return;
    if (br->Kind == 1) { SpanColor(d, y, x0, x1, br->Color, rop); return; }
    for (ULONG i = 0; i < d->N; i++) {
        RECT *r = &d->R[i];
        if (y < r->top || y >= r->bottom) continue;
        LONG a = MAX(x0, r->left), b = MIN(x1, r->right);
        if (a >= b) continue;
        PULONG p = d->S->Bits + y * d->S->Stride;
        for (LONG x = a; x < b; x++) {
            BOOLEAN skip;
            ULONG c = BrushAt(br, x, y, &skip);
            if (!skip) p[x] = Rop2(rop, c, p[x]);
        }
        Touch(d, a, y, b, y + 1);
    }
}

static VOID Pixel(DRAW *d, LONG x, LONG y, ULONG c, int rop) { SpanColor(d, y, x, x + 1, c, rop); }

/* ------------------------------------------------------------ pens */
typedef struct {
    BOOLEAN Null;
    ULONG Color, Bk;
    LONG Width;
    BOOLEAN Opaque;             /* gaps in dashes get the background colour */
    const UCHAR *Dash;          /* on/off run lengths, 0-terminated */
    ULONG Phase;
} PENX;

static const UCHAR DashLine[] = { 18, 6, 0 }, DotLine[] = { 3, 3, 0 }, DashDot[] = { 9, 6, 3, 6, 0 }, DashDotDot[] = { 9, 3, 3, 3, 3, 3, 0 };

static VOID PenOf(DRAW *d, PENX *p)
{
    PGDI_OBJ o = d->Dc->Pen;
    memset(p, 0, sizeof(*p));
    if (!o || o->Pen.Style == PS_NULL) { p->Null = TRUE; return; }
    p->Color = DevColor(d, o->Pen.Color);
    p->Bk = DevColor(d, d->Dc->BkColor);
    p->Opaque = d->Dc->BkMode == OPAQUE;
    p->Width = GdiScaleX(d->Dc, o->Pen.Width);
    if (p->Width < 1) p->Width = 1;
    if (p->Width == 1)
        switch (o->Pen.Style) {
        case PS_DASH: p->Dash = DashLine; break;
        case PS_DOT: case 7 /* PS_ALTERNATE */: p->Dash = DotLine; break;
        case PS_DASHDOT: p->Dash = DashDot; break;
        case PS_DASHDOTDOT: p->Dash = DashDotDot; break;
        }
}

/* does step n of a styled line draw? 1 = pen, 0 = gap */
static BOOLEAN DashOn(const PENX *p, ULONG n)
{
    ULONG total = 0;
    for (const UCHAR *s = p->Dash; *s; s++) total += *s;
    n %= total;
    BOOLEAN on = TRUE;
    for (const UCHAR *s = p->Dash; *s; s++, on = !on) { if (n < *s) return on; n -= *s; }
    return TRUE;
}

/* polygon scan conversion: rows of [x0, x1) spans in surface coordinates */
typedef VOID (*SPANFN)(DRAW *d, LONG y, LONG x0, LONG x1, PVOID ctx);

static VOID ScanPolygon(DRAW *d, const POINT *P, const INT *Counts, int Polys, int Mode, SPANFN Fn, PVOID ctx)
{
    int total = 0;
    for (int k = 0; k < Polys; k++) total += Counts[k];
    if (total < 2) return;
    LONG top = 0x7FFFFFFF, bottom = -0x7FFFFFFF;
    for (int i = 0; i < total; i++) { top = MIN(top, P[i].y); bottom = MAX(bottom, P[i].y); }
    RECT cb = ClipBounds(d);
    top = MAX(top, cb.top);
    bottom = MIN(bottom, cb.bottom);
    LONG *xs = ExAllocatePoolWithTag(NonPagedPool, total * (sizeof(LONG) + sizeof(int)), 'pP23');
    if (!xs) return;
    int *dirs = (int *)(xs + total);
    for (LONG y = top; y < bottom; y++) {
        int n = 0;
        const POINT *p = P;
        for (int k = 0; k < Polys; k++) {
            int c = Counts[k];
            for (int i = 0; i < c; i++) {
                POINT a = p[i], b = p[(i + 1) % c];
                if (a.y == b.y) continue;
                int dir = a.y < b.y ? 1 : -1;
                if (a.y > b.y) { POINT t = a; a = b; b = t; }
                if (y < a.y || y >= b.y) continue;
                /* where the edge crosses the row's centre, rounded */
                LONGLONG num = (LONGLONG)(y - a.y) * 2 + 1;
                LONGLONG den = 2LL * (b.y - a.y);
                LONGLONG dx = num * (b.x - a.x);
                LONG x = a.x + (LONG)((dx >= 0 ? dx + den / 2 : dx - den / 2) / den);
                xs[n] = x;
                dirs[n] = dir;
                n++;
            }
            p += c;
        }
        for (int i = 1; i < n; i++)
            for (int j = i; j > 0 && xs[j - 1] > xs[j]; j--) {
                LONG t = xs[j]; xs[j] = xs[j - 1]; xs[j - 1] = t;
                int u = dirs[j]; dirs[j] = dirs[j - 1]; dirs[j - 1] = u;
            }
        if (Mode == WINDING) {
            int w = 0;
            for (int i = 0; i + 1 < n; i++) { w += dirs[i]; if (w && xs[i + 1] > xs[i]) Fn(d, y, xs[i], xs[i + 1], ctx); }
        } else
            for (int i = 0; i + 1 < n; i += 2) Fn(d, y, xs[i], xs[i + 1], ctx);
    }
    ExFreePool(xs);
}

typedef struct { const BRUSHX *Br; ULONG Color; int Rop; BOOLEAN UseColor; } FILLCTX;
static VOID FillSpanFn(DRAW *d, LONG y, LONG x0, LONG x1, PVOID c)
{
    FILLCTX *f = c;
    if (f->UseColor) SpanColor(d, y, x0, x1, f->Color, f->Rop);
    else SpanBrush(d, y, x0, x1, f->Br, f->Rop);
}

/* a line from a to b (surface coordinates), not including b; wide pens draw a filled quad */
static VOID DrawLine(DRAW *d, PENX *p, POINT a, POINT b, BOOLEAN Last)
{
    int rop = d->Dc->Rop2;
    if (p->Null) return;
    if (p->Width > 1) {
        LONG dx = b.x - a.x, dy = b.y - a.y;
        ULONG len = 0;
        { ULONGLONG v = (ULONGLONG)((LONGLONG)dx * dx + (LONGLONG)dy * dy), r = 0, bit = 1ULL << 62;
          while (bit > v) bit >>= 2;
          while (bit) { if (v >= r + bit) { v -= r + bit; r = (r >> 1) + bit; } else r >>= 1; bit >>= 2; }
          len = (ULONG)r; }
        LONG hw = p->Width;
        if (!len) {
            /* a dot: a square of the pen's width */
            for (LONG y = a.y - hw / 2; y < a.y - hw / 2 + hw; y++) SpanColor(d, y, a.x - hw / 2, a.x - hw / 2 + hw, p->Color, rop);
            return;
        }
        /* the perpendicular, half the width, in 1/16 pixel */
        LONG nx = (LONG)(-(LONGLONG)dy * hw * 8 / (LONG)len), ny = (LONG)((LONGLONG)dx * hw * 8 / (LONG)len);
        POINT q[4] = {
            { a.x + (nx + 8) / 16, a.y + (ny + 8) / 16 }, { b.x + (nx + 8) / 16, b.y + (ny + 8) / 16 },
            { b.x - (nx - 8) / 16, b.y - (ny - 8) / 16 }, { a.x - (nx - 8) / 16, a.y - (ny - 8) / 16 } };
        INT four = 4;
        FILLCTX f = { NULL, p->Color, rop, TRUE };
        ScanPolygon(d, q, &four, 1, WINDING, FillSpanFn, &f);
        /* round joins: a disc at the start */
        LONG r = hw / 2;
        if (r >= 2)
            for (LONG y = -r; y <= r; y++) {
                LONG w = 0;
                while ((w + 1) * (w + 1) + y * y <= r * r) w++;
                SpanColor(d, a.y + y, a.x - w, a.x + w + 1, p->Color, R2_COPYPEN == rop ? rop : rop);
            }
        UNREFERENCED_PARAMETER(Last);
        return;
    }
    LONG dx = ABS(b.x - a.x), dy = -ABS(b.y - a.y);
    LONG sx = a.x < b.x ? 1 : -1, sy = a.y < b.y ? 1 : -1, err = dx + dy;
    LONG x = a.x, y = a.y;
    for (;;) {
        if (x == b.x && y == b.y) { if (Last) Pixel(d, x, y, p->Color, rop); break; }
        if (!p->Dash || DashOn(p, p->Phase)) Pixel(d, x, y, p->Color, rop);
        else if (p->Opaque) Pixel(d, x, y, p->Bk, rop);
        p->Phase++;
        LONG e2 = 2 * err;
        if (e2 >= dy) { err += dy; x += sx; }
        if (e2 <= dx) { err += dx; y += sy; }
    }
}

static POINT ToSurf(DRAW *d, LONG x, LONG y)
{
    POINT p = GdiLpToDp(d->Dc, x, y);
    p.x += d->Off.x;
    p.y += d->Off.y;
    return p;
}

/* ------------------------------------------------------------ lines */
BOOL WINAPI gdi32_MoveToEx(HDC h, int x, int y, LPPOINT old)
{
    PGDI_DC dc = GdiDc(h);
    if (!dc) return FALSE;
    if (old) *old = dc->Cur;
    dc->Cur = (POINT){ x, y };
    return TRUE;
}

BOOL WINAPI gdi32_LineTo(HDC h, int x, int y)
{
    PGDI_DC dc = GdiDc(h);
    if (!dc) return FALSE;
    DRAW d;
    if (Begin(&d, dc)) {
        PENX p;
        PenOf(&d, &p);
        Prepare(&d, ClipBounds(&d));
        DrawLine(&d, &p, ToSurf(&d, dc->Cur.x, dc->Cur.y), ToSurf(&d, x, y), FALSE);
        End(&d);
    }
    dc->Cur = (POINT){ x, y };
    return TRUE;
}

static BOOL PolylineI(PGDI_DC dc, const POINT *pts, DWORD n, BOOLEAN Closed)
{
    if (n < 2) return n == 1;
    DRAW d;
    if (!Begin(&d, dc)) return TRUE;
    PENX p;
    PenOf(&d, &p);
    Prepare(&d, ClipBounds(&d));
    for (DWORD i = 0; i + 1 < n; i++) DrawLine(&d, &p, ToSurf(&d, pts[i].x, pts[i].y), ToSurf(&d, pts[i + 1].x, pts[i + 1].y), FALSE);
    if (Closed) DrawLine(&d, &p, ToSurf(&d, pts[n - 1].x, pts[n - 1].y), ToSurf(&d, pts[0].x, pts[0].y), FALSE);
    End(&d);
    return TRUE;
}

BOOL WINAPI gdi32_Polyline(HDC h, const POINT *p, int n) { PGDI_DC dc = GdiDc(h); return dc ? PolylineI(dc, p, n, FALSE) : FALSE; }
BOOL WINAPI gdi32_PolylineTo(HDC h, const POINT *p, DWORD n)
{
    PGDI_DC dc = GdiDc(h);
    if (!dc || !n) return FALSE;
    POINT *all = ExAllocatePoolWithTag(NonPagedPool, (n + 1) * sizeof(POINT), 'pP23');
    if (!all) return FALSE;
    all[0] = dc->Cur;
    memcpy(all + 1, p, n * sizeof(POINT));
    PolylineI(dc, all, n + 1, FALSE);
    dc->Cur = p[n - 1];
    ExFreePool(all);
    return TRUE;
}
BOOL WINAPI gdi32_PolyPolyline(HDC h, const POINT *p, const DWORD *c, DWORD n)
{
    PGDI_DC dc = GdiDc(h);
    if (!dc) return FALSE;
    for (DWORD i = 0; i < n; i++) { PolylineI(dc, p, c[i], FALSE); p += c[i]; }
    return TRUE;
}

/* Bezier curves, flattened */
static ULONG Flatten(const POINT *p, DWORD n, POINT *out, ULONG max)
{
    ULONG k = 0;
    if (!n) return 0;
    out[k++] = p[0];
    for (DWORD i = 0; i + 3 < n + 0 && i + 3 <= n - 1; i += 3) {
        POINT a = p[i], b = p[i + 1], c = p[i + 2], e = p[i + 3];
        LONG len = ABS(b.x - a.x) + ABS(b.y - a.y) + ABS(c.x - b.x) + ABS(c.y - b.y) + ABS(e.x - c.x) + ABS(e.y - c.y);
        LONG steps = MAX(2, MIN(64, len / 4));
        for (LONG s = 1; s <= steps && k < max; s++) {
            LONGLONG t = s * 1024 / steps, u = 1024 - t;
            LONGLONG x = (u * u * u * a.x + 3 * u * u * t * b.x + 3 * u * t * t * c.x + t * t * t * e.x);
            LONGLONG y = (u * u * u * a.y + 3 * u * u * t * b.y + 3 * u * t * t * c.y + t * t * t * e.y);
            out[k++] = (POINT){ (LONG)((x + (1LL << 29)) >> 30), (LONG)((y + (1LL << 29)) >> 30) };
        }
    }
    return k;
}
BOOL WINAPI gdi32_PolyBezier(HDC h, const POINT *p, DWORD n)
{
    PGDI_DC dc = GdiDc(h);
    if (!dc || n < 4) return FALSE;
    ULONG max = n * 22;
    POINT *f = ExAllocatePoolWithTag(NonPagedPool, max * sizeof(POINT), 'pP23');
    if (!f) return FALSE;
    ULONG k = Flatten(p, n, f, max);
    PolylineI(dc, f, k, FALSE);
    ExFreePool(f);
    return TRUE;
}
BOOL WINAPI gdi32_PolyBezierTo(HDC h, const POINT *p, DWORD n)
{
    PGDI_DC dc = GdiDc(h);
    if (!dc || !n) return FALSE;
    POINT *all = ExAllocatePoolWithTag(NonPagedPool, (n + 1) * sizeof(POINT), 'pP23');
    if (!all) return FALSE;
    all[0] = dc->Cur;
    memcpy(all + 1, p, n * sizeof(POINT));
    gdi32_PolyBezier(h, all, n + 1);
    dc->Cur = p[n - 1];
    ExFreePool(all);
    return TRUE;
}

/* ------------------------------------------------------------ shapes */
/* the rows of an ellipse (or rounded rectangle) inside [l, r) x [t, b), corners rw x rh */
static BOOLEAN RoundSpan(LONG l, LONG t, LONG r, LONG b, LONG rw, LONG rh, LONG y, LONG *x0, LONG *x1)
{
    if (y < t || y >= b || r <= l) return FALSE;
    LONG rx2 = rw, ry2 = rh;                 /* the corner ellipse's full size */
    if (rx2 > r - l) rx2 = r - l;
    if (ry2 > b - t) ry2 = b - t;
    if (rx2 < 2 || ry2 < 2) { *x0 = l; *x1 = r; return TRUE; }
    /* distance into the corner, at the row's centre, in half pixels */
    LONG cy2;
    LONG top2 = 2 * t + ry2, bot2 = 2 * b - ry2, yc = 2 * y + 1;
    if (yc < top2) cy2 = top2 - yc;
    else if (yc > bot2) cy2 = yc - bot2;
    else { *x0 = l; *x1 = r; return TRUE; }
    /* (x / (rx2/2))^2 + (cy2/2 / (ry2/2))^2 <= 1  =>  x = rx2/2 * sqrt(1 - (cy2/ry2)^2) */
    LONGLONG q = (LONGLONG)ry2 * ry2 - (LONGLONG)cy2 * cy2;
    if (q <= 0) return FALSE;
    ULONGLONG v = (ULONGLONG)q * 1024 * 1024 / ((ULONGLONG)ry2 * ry2), s = 0, bit = 1ULL << 62;
    while (bit > v) bit >>= 2;
    while (bit) { if (v >= s + bit) { v -= s + bit; s = (s >> 1) + bit; } else s >>= 1; bit >>= 2; }
    /* s/1024 = sqrt(...); half-width of the corner part in half pixels */
    LONG hw2 = (LONG)((LONGLONG)rx2 * (LONG)s / 1024);
    LONG inset2 = rx2 - hw2;                 /* in half pixels */
    LONG inset = (inset2 + 1) / 2;
    *x0 = l + inset;
    *x1 = r - inset;
    return *x1 > *x0;
}

/* a filled outline: the pen's ring around the brush's inside */
static VOID ShapeFill(DRAW *d, LONG l, LONG t, LONG r, LONG b, LONG rw, LONG rh, BOOLEAN Fill)
{
    PENX p;
    BRUSHX br;
    PenOf(d, &p);
    BrushOf(d, d->Dc->Brush, &br);
    int rop = d->Dc->Rop2;
    if (p.Null) { r--; b--; }                /* Windows: no pen means one pixel smaller */
    LONG pw = p.Null ? 0 : p.Width;
    if (!Fill) br.Kind = 0;
    LONG irw = MAX(rw - 2 * pw, 0), irh = MAX(rh - 2 * pw, 0);
    RECT cb = ClipBounds(d);
    for (LONG y = MAX(t, cb.top); y < MIN(b, cb.bottom); y++) {
        LONG a0, a1, i0, i1;
        if (!RoundSpan(l, t, r, b, rw, rh, y, &a0, &a1)) continue;
        if (pw && RoundSpan(l + pw, t + pw, r - pw, b - pw, irw, irh, y, &i0, &i1) && i1 > i0) {
            SpanColor(d, y, a0, i0, p.Color, rop);
            SpanColor(d, y, i1, a1, p.Color, rop);
            SpanBrush(d, y, i0, i1, &br, rop);
        } else if (pw) SpanColor(d, y, a0, a1, p.Color, rop);
        else SpanBrush(d, y, a0, a1, &br, rop);
    }
}

static BOOLEAN ShapeBox(DRAW *d, int l, int t, int r, int b, RECT *o)
{
    POINT a = ToSurf(d, l, t), c = ToSurf(d, r, b);
    *o = (RECT){ MIN(a.x, c.x), MIN(a.y, c.y), MAX(a.x, c.x), MAX(a.y, c.y) };
    return !RectEmpty(o);
}

BOOL WINAPI gdi32_Rectangle(HDC h, int l, int t, int r, int b)
{
    PGDI_DC dc = GdiDc(h);
    if (!dc) return FALSE;
    DRAW d;
    RECT o;
    if (Begin(&d, dc)) {
        if (ShapeBox(&d, l, t, r, b, &o)) { Prepare(&d, o); ShapeFill(&d, o.left, o.top, o.right, o.bottom, 0, 0, TRUE); }
        End(&d);
    }
    return TRUE;
}
BOOL WINAPI gdi32_RoundRect(HDC h, int l, int t, int r, int b, int w, int hh)
{
    PGDI_DC dc = GdiDc(h);
    if (!dc) return FALSE;
    DRAW d;
    RECT o;
    if (Begin(&d, dc)) {
        if (ShapeBox(&d, l, t, r, b, &o)) { Prepare(&d, o); ShapeFill(&d, o.left, o.top, o.right, o.bottom, GdiScaleX(dc, w), GdiScaleY(dc, hh), TRUE); }
        End(&d);
    }
    return TRUE;
}
BOOL WINAPI gdi32_Ellipse(HDC h, int l, int t, int r, int b)
{
    PGDI_DC dc = GdiDc(h);
    if (!dc) return FALSE;
    DRAW d;
    RECT o;
    if (Begin(&d, dc)) {
        if (ShapeBox(&d, l, t, r, b, &o)) { Prepare(&d, o); ShapeFill(&d, o.left, o.top, o.right, o.bottom, o.right - o.left, o.bottom - o.top, TRUE); }
        End(&d);
    }
    return TRUE;
}

/* arcs, pies and chords: the ellipse's pixels selected by angle */
static LONGLONG Cross(LONGLONG ax, LONGLONG ay, LONGLONG bx, LONGLONG by) { return ax * by - ay * bx; }
static BOOLEAN InSector(LONGLONG sx, LONGLONG sy, LONGLONG ex, LONGLONG ey, LONGLONG px, LONGLONG py)
{
    /* counter-clockwise from s to e, in maths orientation (y up) */
    if (Cross(sx, sy, ex, ey) == 0 && sx * ex + sy * ey > 0) return TRUE;           /* the whole ellipse */
    if (Cross(sx, sy, ex, ey) >= 0) return Cross(sx, sy, px, py) >= 0 && Cross(px, py, ex, ey) >= 0;
    return Cross(sx, sy, px, py) >= 0 || Cross(px, py, ex, ey) >= 0;
}

static POINT OnEllipse(LONG cx2, LONG cy2, LONG rx2, LONG ry2, LONGLONG dx, LONGLONG dy)
{
    /* where the ray from the centre along (dx, dy) leaves the ellipse; all in half pixels */
    if (!dx && !dy) return (POINT){ cx2 / 2, cy2 / 2 };
    LONGLONG a = (LONGLONG)ry2 * ry2 * dx * dx + (LONGLONG)rx2 * rx2 * dy * dy;
    ULONGLONG v = (ULONGLONG)a, s = 0, bit = 1ULL << 62;
    while (bit > v) bit >>= 2;
    while (bit) { if (v >= s + bit) { v -= s + bit; s = (s >> 1) + bit; } else s >>= 1; bit >>= 2; }
    if (!s) s = 1;
    LONGLONG k = (LONGLONG)rx2 * ry2;
    return (POINT){ (LONG)((cx2 + dx * k / (LONGLONG)s) / 2), (LONG)((cy2 + dy * k / (LONGLONG)s) / 2) };
}

enum { ARC_ARC, ARC_PIE, ARC_CHORD };
static BOOL ArcShape(HDC h, int l, int t, int r, int b, int xs, int ys, int xe, int ye, int Kind)
{
    PGDI_DC dc = GdiDc(h);
    if (!dc) return FALSE;
    DRAW d;
    RECT o;
    if (!Begin(&d, dc)) return TRUE;
    if (!ShapeBox(&d, l, t, r, b, &o)) { End(&d); return TRUE; }
    Prepare(&d, o);
    POINT S = ToSurf(&d, xs, ys), E = ToSurf(&d, xe, ye);
    if (dc->ArcDir == 2) { POINT x = S; S = E; E = x; }      /* AD_CLOCKWISE */
    LONG cx2 = o.left + o.right, cy2 = o.top + o.bottom;     /* the centre, doubled */
    LONGLONG sx = 2LL * S.x - cx2, sy = -(2LL * S.y - cy2), ex = 2LL * E.x - cx2, ey = -(2LL * E.y - cy2);
    PENX p;
    BRUSHX br;
    PenOf(&d, &p);
    BrushOf(&d, dc->Brush, &br);
    int rop = dc->Rop2;
    LONG pw = p.Null ? 0 : p.Width;
    LONG rw = o.right - o.left, rh = o.bottom - o.top;
    POINT A = OnEllipse(cx2, cy2, rw, rh, sx, -sy), B = OnEllipse(cx2, cy2, rw, rh, ex, -ey);
    RECT cb = ClipBounds(&d);
    for (LONG y = MAX(o.top, cb.top); y < MIN(o.bottom, cb.bottom); y++) {
        LONG a0, a1, i0 = 0, i1 = 0;
        if (!RoundSpan(o.left, o.top, o.right, o.bottom, rw, rh, y, &a0, &a1)) continue;
        BOOLEAN inner = pw ? RoundSpan(o.left + pw, o.top + pw, o.right - pw, o.bottom - pw, MAX(rw - 2 * pw, 0), MAX(rh - 2 * pw, 0), y, &i0, &i1) : FALSE;
        for (LONG x = a0; x < a1; x++) {
            LONGLONG px = 2LL * x + 1 - cx2, py = -(2LL * y + 1 - cy2);
            BOOLEAN ring = pw && (!inner || x < i0 || x >= i1);
            /* a chord keeps the arc's side of the line A-B (y grows downwards here) */
            BOOLEAN in = Kind == ARC_CHORD ? Cross(B.x - A.x, B.y - A.y, x - A.x, y - A.y) >= 0 : InSector(sx, sy, ex, ey, px, py);
            if (Kind == ARC_CHORD && ring) in = in || InSector(sx, sy, ex, ey, px, py);
            if (!in) continue;
            if (ring) Pixel(&d, x, y, p.Color, rop);
            else if (Kind != ARC_ARC && br.Kind) {
                BOOLEAN skip;
                ULONG c = BrushAt(&br, x, y, &skip);
                if (!skip) Pixel(&d, x, y, c, rop);
            }
        }
    }
    /* the straight edges */
    if (pw && Kind == ARC_PIE) {
        POINT c = { cx2 / 2, cy2 / 2 };
        DrawLine(&d, &p, c, A, TRUE);
        DrawLine(&d, &p, c, B, TRUE);
    } else if (pw && Kind == ARC_CHORD) DrawLine(&d, &p, A, B, TRUE);
    End(&d);
    return TRUE;
}
BOOL WINAPI gdi32_Arc(HDC h, int l, int t, int r, int b, int xs, int ys, int xe, int ye) { return ArcShape(h, l, t, r, b, xs, ys, xe, ye, ARC_ARC); }
BOOL WINAPI gdi32_Pie(HDC h, int l, int t, int r, int b, int xs, int ys, int xe, int ye) { return ArcShape(h, l, t, r, b, xs, ys, xe, ye, ARC_PIE); }
BOOL WINAPI gdi32_Chord(HDC h, int l, int t, int r, int b, int xs, int ys, int xe, int ye) { return ArcShape(h, l, t, r, b, xs, ys, xe, ye, ARC_CHORD); }
BOOL WINAPI gdi32_ArcTo(HDC h, int l, int t, int r, int b, int xs, int ys, int xe, int ye)
{
    PGDI_DC dc = GdiDc(h);
    if (!dc) return FALSE;
    gdi32_Arc(h, l, t, r, b, xs, ys, xe, ye);
    dc->Cur = (POINT){ xe, ye };
    return TRUE;
}
int WINAPI gdi32_SetArcDirection(HDC h, int dir) { PGDI_DC dc = GdiDc(h); if (!dc) return 0; int o = dc->ArcDir; dc->ArcDir = dir; return o; }
int WINAPI gdi32_GetArcDirection(HDC h) { PGDI_DC dc = GdiDc(h); return dc ? dc->ArcDir : 0; }

static BOOL PolygonI(PGDI_DC dc, const POINT *pts, const INT *counts, int polys)
{
    DRAW d;
    if (!Begin(&d, dc)) return TRUE;
    int total = 0;
    for (int k = 0; k < polys; k++) total += counts[k];
    POINT *sp = ExAllocatePoolWithTag(NonPagedPool, (total + 1) * sizeof(POINT), 'pP23');
    if (!sp) { End(&d); return FALSE; }
    for (int i = 0; i < total; i++) sp[i] = ToSurf(&d, pts[i].x, pts[i].y);
    Prepare(&d, ClipBounds(&d));
    BRUSHX br;
    BrushOf(&d, dc->Brush, &br);
    if (br.Kind) {
        FILLCTX f = { &br, 0, dc->Rop2, FALSE };
        ScanPolygon(&d, sp, counts, polys, dc->PolyFill, FillSpanFn, &f);
    }
    PENX p;
    PenOf(&d, &p);
    const POINT *q = sp;
    for (int k = 0; k < polys; k++) {
        for (int i = 0; i < counts[k] && counts[k] > 1; i++) DrawLine(&d, &p, q[i], q[(i + 1) % counts[k]], FALSE);
        q += counts[k];
    }
    ExFreePool(sp);
    End(&d);
    return TRUE;
}
BOOL WINAPI gdi32_Polygon(HDC h, const POINT *p, int n) { PGDI_DC dc = GdiDc(h); return dc && n >= 2 ? PolygonI(dc, p, &n, 1) : FALSE; }
BOOL WINAPI gdi32_PolyPolygon(HDC h, const POINT *p, const INT *c, int n) { PGDI_DC dc = GdiDc(h); return dc ? PolygonI(dc, p, c, n) : FALSE; }

/* ------------------------------------------------------------ pixels */
COLORREF WINAPI gdi32_SetPixel(HDC h, int x, int y, COLORREF c)
{
    PGDI_DC dc = GdiDc(h);
    if (!dc) return CLR_INVALID;
    DRAW d;
    if (!Begin(&d, dc)) return CLR_INVALID;
    POINT p = ToSurf(&d, x, y);
    RECT r = { p.x, p.y, p.x + 1, p.y + 1 };
    Prepare(&d, r);
    ULONG v = DevColor(&d, c);
    SpanColor(&d, p.y, p.x, p.x + 1, v, R2_COPYPEN);
    End(&d);
    return GdiColorRef(v);
}
BOOL WINAPI gdi32_SetPixelV(HDC h, int x, int y, COLORREF c) { return gdi32_SetPixel(h, x, y, c) != CLR_INVALID; }
COLORREF WINAPI gdi32_GetPixel(HDC h, int x, int y)
{
    PGDI_DC dc = GdiDc(h);
    if (!dc) return CLR_INVALID;
    DRAW d;
    if (!Begin(&d, dc)) return CLR_INVALID;
    POINT p = ToSurf(&d, x, y);
    COLORREF r = CLR_INVALID;
    for (ULONG i = 0; i < d.N; i++)
        if (PtInRect(&d.R[i], p.x, p.y)) {
            RECT one = { p.x, p.y, p.x + 1, p.y + 1 };
            Prepare(&d, one);
            r = GdiColorRef(d.S->Bits[p.y * d.S->Stride + p.x]);
            break;
        }
    End(&d);
    return r;
}

/* ------------------------------------------------------------ fills */
VOID GdiFillRectBrush(PGDI_DC dc, RECT r, PGDI_OBJ brush)
{
    DRAW d;
    if (!Begin(&d, dc)) return;
    POINT a = ToSurf(&d, r.left, r.top), b = ToSurf(&d, r.right, r.bottom);
    RECT o = { MIN(a.x, b.x), MIN(a.y, b.y), MAX(a.x, b.x), MAX(a.y, b.y) };
    RECT cb = ClipBounds(&d), x;
    if (IntersectRect(&x, &o, &cb)) {
        Prepare(&d, x);
        BRUSHX br;
        BrushOf(&d, brush, &br);
        for (LONG y = x.top; y < x.bottom; y++) SpanBrush(&d, y, x.left, x.right, &br, R2_COPYPEN);
    }
    End(&d);
}

/* user32's brush handles may also be COLOR_xxx + 1 */
HBRUSH WINAPI user32_GetSysColorBrush(int Index);
static PGDI_OBJ BrushArg(HBRUSH b)
{
    if ((ULONG_PTR)b > 0 && (ULONG_PTR)b <= 31) b = user32_GetSysColorBrush((int)(ULONG_PTR)b - 1);
    return GdiObjType(b, GO_BRUSH);
}

int WINAPI user32_FillRect(HDC h, const RECT *r, HBRUSH b)
{
    PGDI_DC dc = GdiDc(h);
    PGDI_OBJ br = BrushArg(b);
    if (!dc || !br || !r) return 0;
    GdiFillRectBrush(dc, *r, br);
    return 1;
}
int WINAPI user32_FrameRect(HDC h, const RECT *r, HBRUSH b)
{
    PGDI_DC dc = GdiDc(h);
    PGDI_OBJ br = BrushArg(b);
    if (!dc || !br || !r || r->right <= r->left || r->bottom <= r->top) return 0;
    GdiFillRectBrush(dc, (RECT){ r->left, r->top, r->right, r->top + 1 }, br);
    GdiFillRectBrush(dc, (RECT){ r->left, r->bottom - 1, r->right, r->bottom }, br);
    GdiFillRectBrush(dc, (RECT){ r->left, r->top, r->left + 1, r->bottom }, br);
    GdiFillRectBrush(dc, (RECT){ r->right - 1, r->top, r->right, r->bottom }, br);
    return 1;
}

BOOL WINAPI gdi32_PatBlt(HDC h, int x, int y, int w, int hh, DWORD Rop);
BOOL WINAPI user32_InvertRect(HDC h, const RECT *r) { return r && gdi32_PatBlt(h, r->left, r->top, r->right - r->left, r->bottom - r->top, DSTINVERT); }

BOOL WINAPI gdi32_FillRgn(HDC h, HRGN rg, HBRUSH b)
{
    PGDI_DC dc = GdiDc(h);
    PGDI_OBJ o = GdiObjType(rg, GO_REGION), br = BrushArg(b);
    if (!dc || !o || !br) return FALSE;
    for (ULONG i = 0; i < o->Rgn.Count; i++) GdiFillRectBrush(dc, o->Rgn.Rects[i], br);
    return TRUE;
}
BOOL WINAPI gdi32_PaintRgn(HDC h, HRGN rg) { PGDI_DC dc = GdiDc(h); return dc && gdi32_FillRgn(h, rg, GdiHandleOf(dc->Brush)); }
BOOL WINAPI gdi32_InvertRgn(HDC h, HRGN rg)
{
    PGDI_OBJ o = GdiObjType(rg, GO_REGION);
    if (!o) return FALSE;
    for (ULONG i = 0; i < o->Rgn.Count; i++) user32_InvertRect(h, &o->Rgn.Rects[i]);
    return TRUE;
}
BOOL WINAPI gdi32_FrameRgn(HDC h, HRGN rg, HBRUSH b, int w, int hh)
{
    PGDI_OBJ o = GdiObjType(rg, GO_REGION);
    if (!o) return FALSE;
    /* the region minus itself shrunk */
    HRGN in = gdi32_CreateRectRgn(0, 0, 0, 0), t = gdi32_CreateRectRgn(0, 0, 0, 0), frame = gdi32_CreateRectRgn(0, 0, 0, 0);
    gdi32_CombineRgn(in, rg, NULL, RGN_COPY);
    int dxs[4] = { w, -w, 0, 0 }, dys[4] = { 0, 0, hh, -hh };
    for (int k = 0; k < 4; k++) {
        gdi32_CombineRgn(t, rg, NULL, RGN_COPY);
        gdi32_OffsetRgn(t, dxs[k], dys[k]);
        gdi32_CombineRgn(in, in, t, RGN_AND);
    }
    gdi32_CombineRgn(frame, rg, in, RGN_DIFF);
    gdi32_FillRgn(h, frame, b);
    gdi32_DeleteObject(in);
    gdi32_DeleteObject(t);
    gdi32_DeleteObject(frame);
    return TRUE;
}

/* flood fill: spans to the left and right, rows above and below */
BOOL WINAPI gdi32_ExtFloodFill(HDC h, int x, int y, COLORREF c, UINT Type)
{
    PGDI_DC dc = GdiDc(h);
    if (!dc) return FALSE;
    DRAW d;
    if (!Begin(&d, dc)) return FALSE;
    POINT p = ToSurf(&d, x, y);
    RECT cb = ClipBounds(&d);
    if (!PtInRect(&cb, p.x, p.y)) { End(&d); return FALSE; }
    Prepare(&d, cb);
    LONG W = cb.right - cb.left, H = cb.bottom - cb.top;
    PUCHAR seen = ExAllocatePoolZero(NonPagedPool, (ULONG)W * H, 'lF23');
    POINT *stack = ExAllocatePoolWithTag(NonPagedPool, 65536 * sizeof(POINT), 'lF23');
    if (!seen || !stack) { if (seen) ExFreePool(seen); if (stack) ExFreePool(stack); End(&d); return FALSE; }
    ULONG want = DevColor(&d, c) & 0xFFFFFF;
    PSURFACE S = d.S;
#define FILLABLE(px, py) (!seen[((py) - cb.top) * W + (px) - cb.left] && \
    (Type == 1 /* FLOODFILLSURFACE */ ? (S->Bits[(py) * S->Stride + (px)] & 0xFFFFFF) == want : (S->Bits[(py) * S->Stride + (px)] & 0xFFFFFF) != want))
    if (!FILLABLE(p.x, p.y)) { ExFreePool(seen); ExFreePool(stack); End(&d); return FALSE; }
    BRUSHX br;
    BrushOf(&d, dc->Brush, &br);
    ULONG sp = 0;
    stack[sp++] = p;
    while (sp) {
        POINT q = stack[--sp];
        if (!FILLABLE(q.x, q.y)) continue;
        LONG a = q.x, b = q.x;
        while (a > cb.left && FILLABLE(a - 1, q.y)) a--;
        while (b + 1 < cb.right && FILLABLE(b + 1, q.y)) b++;
        for (LONG i = a; i <= b; i++) seen[(q.y - cb.top) * W + i - cb.left] = 1;
        for (int dy = -1; dy <= 1; dy += 2) {
            LONG ny = q.y + dy;
            if (ny < cb.top || ny >= cb.bottom) continue;
            BOOLEAN run = FALSE;
            for (LONG i = a; i <= b; i++) {
                BOOLEAN f = FILLABLE(i, ny);
                if (f && !run && sp < 65536) stack[sp++] = (POINT){ i, ny };
                run = f;
            }
        }
    }
#undef FILLABLE
    /* paint what was found, a row of runs at a time */
    for (LONG yy = 0; yy < H; yy++)
        for (LONG xx = 0; xx < W;) {
            if (!seen[yy * W + xx]) { xx++; continue; }
            LONG s0 = xx;
            while (xx < W && seen[yy * W + xx]) xx++;
            SpanBrush(&d, yy + cb.top, s0 + cb.left, xx + cb.left, &br, R2_COPYPEN);
        }
    ExFreePool(seen);
    ExFreePool(stack);
    End(&d);
    return TRUE;
}
BOOL WINAPI gdi32_FloodFill(HDC h, int x, int y, COLORREF c) { return gdi32_ExtFloodFill(h, x, y, c, 0); }

/* ------------------------------------------------------------ bit-block transfers */
typedef struct {
    PSURFACE S;
    RECT Area;                  /* where the source may be read, surface coordinates */
    BOOLEAN Mono;               /* black and white source: 0 -> text colour, 1 -> background */
    ULONG Bk;                   /* a colour source onto a mono target: this colour becomes white */
    BOOLEAN Copy;               /* S is a private copy (overlapping blits) */
} SRCX;

static BOOLEAN NeedsSource(UCHAR c) { return ((c >> 2) & 0x33) != (c & 0x33); }
static BOOLEAN NeedsPattern(UCHAR c) { return ((c >> 4) & 0x0F) != (c & 0x0F); }

/* the source DC's pixels, with the overlap case copied first */
static BOOLEAN SourceOf(PGDI_DC sdc, DRAW *dst, RECT need, SRCX *s, POINT *Off)
{
    memset(s, 0, sizeof(*s));
    RECT clip;
    GdiDcTarget(sdc, &s->S, &clip, Off);
    if (!s->S) return FALSE;
    RECT full = { 0, 0, s->S->Width, s->S->Height };
    IntersectRect(&s->Area, &clip, &full);
    s->Mono = IsMonoDc(sdc);
    s->Bk = GdiColor(sdc, sdc->BkColor) & 0xFFFFFF;
    if (sdc->Memory && sdc->Bitmap && sdc->Bitmap->Bitmap.DibSection) GdiDibToSurface(sdc->Bitmap, &need);
    if (s->S == dst->S) {
        /* the same pixels: read from a copy of the part needed */
        RECT r;
        if (!IntersectRect(&r, &need, &s->Area)) return FALSE;
        PSURFACE c = GdiCreateSurface(s->S->Width, s->S->Height);
        if (!c) return FALSE;
        for (LONG y = r.top; y < r.bottom; y++) memcpy(c->Bits + y * c->Stride + r.left, s->S->Bits + y * s->S->Stride + r.left, (r.right - r.left) * 4);
        s->S = c;
        s->Area = r;
        s->Copy = TRUE;
    }
    return TRUE;
}

/* the core: dest rectangle (surface coordinates, may be mirrored by negative sizes) from source
   rectangle; Mask (for MaskBlt) selects between two ROPs */
typedef struct {
    LONG Dx, Dy, Dw, Dh;        /* destination, surface coordinates; Dw/Dh may be negative (mirror) */
    LONG Sx, Sy, Sw, Sh;        /* source, its surface coordinates */
    DWORD Rop;
    SRCX *Src;
    PSURFACE Mask; LONG Mx, My; DWORD BackRop;
    BOOLEAN Transparent; ULONG TransColor;      /* TransparentBlt */
    BOOLEAN Alpha; UCHAR ConstAlpha; BOOLEAN SrcAlpha;
} BLT;

static VOID DoBlt(DRAW *d, BLT *b)
{
    BRUSHX br;
    BrushOf(d, d->Dc->Brush, &br);
    UCHAR fore = (UCHAR)(b->Rop >> 16), back = (UCHAR)(b->BackRop >> 16);
    BOOLEAN needP = NeedsPattern(fore) || (b->Mask && NeedsPattern(back));
    ULONG txt = DevColor(d, d->Dc->TextColor) & 0xFFFFFF, bkc = DevColor(d, d->Dc->BkColor) & 0xFFFFFF;
    BOOLEAN mirrorX = b->Dw < 0, mirrorY = b->Dh < 0;
    LONG dw = ABS(b->Dw), dh = ABS(b->Dh);
    LONG dx0 = mirrorX ? b->Dx + b->Dw : b->Dx, dy0 = mirrorY ? b->Dy + b->Dh : b->Dy;
    RECT dr = { dx0, dy0, dx0 + dw, dy0 + dh };
    RECT cb = ClipBounds(d), area;
    if (!IntersectRect(&area, &dr, &cb)) return;
    Prepare(d, area);
    BOOLEAN sw = b->Sw < 0, sh = b->Sh < 0;
    LONG aw = ABS(b->Sw), ah = ABS(b->Sh);
    if (sw) mirrorX = !mirrorX;
    if (sh) mirrorY = !mirrorY;
    LONG sx0 = sw ? b->Sx + b->Sw : b->Sx, sy0 = sh ? b->Sy + b->Sh : b->Sy;
    for (ULONG i = 0; i < d->N; i++) {
        RECT c;
        if (!IntersectRect(&c, &d->R[i], &area)) continue;
        for (LONG y = c.top; y < c.bottom; y++) {
            LONG ry = y - dy0;
            if (mirrorY) ry = dh - 1 - ry;
            LONG sy = dh ? sy0 + (LONG)((LONGLONG)ry * ah / dh) : sy0;
            PULONG drow = d->S->Bits + y * d->S->Stride;
            BOOLEAN rowOk = b->Src && sy >= b->Src->Area.top && sy < b->Src->Area.bottom;
            PULONG srow = rowOk ? b->Src->S->Bits + sy * b->Src->S->Stride : NULL;
            for (LONG x = c.left; x < c.right; x++) {
                LONG rx = x - dx0;
                if (mirrorX) rx = dw - 1 - rx;
                ULONG S = 0, P = 0, D = drow[x] & 0xFFFFFF;
                UCHAR rop = fore;
                if (b->Mask) {
                    LONG mx = b->Mx + rx, my = b->My + (y - dy0);
                    BOOLEAN m = mx >= 0 && my >= 0 && mx < b->Mask->Width && my < b->Mask->Height && (b->Mask->Bits[my * b->Mask->Stride + mx] & 0xFFFFFF);
                    if (!m) rop = back;
                }
                if (b->Src) {
                    LONG sx = dw ? sx0 + (LONG)((LONGLONG)rx * aw / dw) : sx0;
                    if (!srow || sx < b->Src->Area.left || sx >= b->Src->Area.right) continue;
                    ULONG raw = srow[sx];
                    if (b->Alpha) {
                        ULONG sa = b->SrcAlpha ? GetA(raw) : 255;
                        ULONG ca = b->ConstAlpha;
                        ULONG r = GetR(raw), g = GetG(raw), bl = GetB(raw);
                        if (b->SrcAlpha) {
                            r = r * ca / 255; g = g * ca / 255; bl = bl * ca / 255; sa = sa * ca / 255;
                            ULONG ia = 255 - sa;
                            drow[x] = 0xFF000000u | (MIN(255u, r + GetR(drow[x]) * ia / 255) << 16) | (MIN(255u, g + GetG(drow[x]) * ia / 255) << 8) | MIN(255u, bl + GetB(drow[x]) * ia / 255);
                        } else {
                            ULONG ia = 255 - ca;
                            drow[x] = 0xFF000000u | ((r * ca + GetR(drow[x]) * ia) / 255 << 16) | ((g * ca + GetG(drow[x]) * ia) / 255 << 8) | ((bl * ca + GetB(drow[x]) * ia) / 255);
                        }
                        continue;
                    }
                    S = raw & 0xFFFFFF;
                    if (b->Transparent) { if (S == b->TransColor) continue; drow[x] = S | 0xFF000000u; continue; }
                    if (b->Src->Mono && !d->Mono) S = S ? bkc : txt;
                    else if (!b->Src->Mono && d->Mono) S = S == b->Src->Bk ? 0xFFFFFF : 0;
                }
                if (needP) {
                    BOOLEAN skip;
                    P = BrushAt(&br, x, y, &skip) & 0xFFFFFF;
                }
                drow[x] = Rop3(rop, P, S, D) | 0xFF000000u;
                if (d->Mono) drow[x] = (drow[x] & 0xFFFFFF) ? (Luma(drow[x]) >= 128 ? 0xFFFFFFFFu : 0xFF000000u) : 0xFF000000u;
            }
        }
        Touch(d, c.left, c.top, c.right, c.bottom);
    }
}

static BOOL BltI(HDC hd, int x, int y, int w, int h, HDC hs, int sx, int sy, int sw, int sh, BLT *proto)
{
    PGDI_DC dc = GdiDc(hd);
    if (!dc) return FALSE;
    BLT b = *proto;
    PGDI_DC sdc = hs ? GdiDc(hs) : NULL;
    BOOLEAN needS = b.Alpha || b.Transparent || NeedsSource((UCHAR)(b.Rop >> 16)) || (b.Mask && NeedsSource((UCHAR)(b.BackRop >> 16)));
    if (needS && !sdc) return FALSE;
    DRAW d;
    if (!Begin(&d, dc)) return TRUE;
    POINT a = ToSurf(&d, x, y);
    b.Dx = a.x; b.Dy = a.y; b.Dw = GdiScaleX(dc, w); b.Dh = GdiScaleY(dc, h);
    SRCX src;
    if (needS) {
        POINT so;
        POINT sp = GdiLpToDp(sdc, sx, sy);
        LONG ssw = GdiScaleX(sdc, sw), ssh = GdiScaleY(sdc, sh);
        RECT clip;
        PSURFACE ss;
        GdiDcTarget(sdc, &ss, &clip, &so);
        LONG l = sp.x + so.x, t = sp.y + so.y;
        RECT need = { MIN(l, l + ssw), MIN(t, t + ssh), MAX(l, l + ssw), MAX(t, t + ssh) };
        if (!SourceOf(sdc, &d, need, &src, &so)) { End(&d); return TRUE; }
        b.Src = &src;
        b.Sx = l; b.Sy = t; b.Sw = ssw; b.Sh = ssh;
    }
    DoBlt(&d, &b);
    if (needS && src.Copy) GdiFreeSurface(src.S);
    End(&d);
    return TRUE;
}

BOOL WINAPI gdi32_BitBlt(HDC hd, int x, int y, int w, int h, HDC hs, int sx, int sy, DWORD Rop)
{
    BLT b = { 0 };
    b.Rop = Rop;
    return BltI(hd, x, y, w, h, hs, sx, sy, w, h, &b);
}
BOOL WINAPI gdi32_StretchBlt(HDC hd, int x, int y, int w, int h, HDC hs, int sx, int sy, int sw, int sh, DWORD Rop)
{
    BLT b = { 0 };
    b.Rop = Rop;
    return BltI(hd, x, y, w, h, hs, sx, sy, sw, sh, &b);
}
BOOL WINAPI gdi32_PatBlt(HDC h, int x, int y, int w, int hh, DWORD Rop)
{
    BLT b = { 0 };
    b.Rop = Rop;
    return BltI(h, x, y, w, hh, NULL, 0, 0, w, hh, &b);
}
BOOL WINAPI gdi32_MaskBlt(HDC hd, int x, int y, int w, int h, HDC hs, int sx, int sy, HBITMAP Mask, int mx, int my, DWORD Rop)
{
    BLT b = { 0 };
    b.Rop = Rop & 0xFFFFFF;
    b.BackRop = ((Rop >> 8) & 0xFF0000) | (Rop & 0xFFFF);
    PGDI_OBJ m = GdiObjType(Mask, GO_BITMAP);
    if (m) { GdiDibToSurface(m, NULL); b.Mask = GdiBitmapSurface(m); b.Mx = mx; b.My = my; }
    else b.BackRop = b.Rop;
    return BltI(hd, x, y, w, h, hs, sx, sy, w, h, &b);
}
BOOL WINAPI gdi32_PlgBlt(HDC hd, const POINT *p, HDC hs, int sx, int sy, int w, int h, HBITMAP m, int mx, int my)
{
    /* only the unrotated case */
    if (p[1].y != p[0].y || p[2].x != p[0].x) return FALSE;
    if (m) return gdi32_MaskBlt(hd, p[0].x, p[0].y, p[1].x - p[0].x, p[2].y - p[0].y, hs, sx, sy, m, mx, my, 0xCCAA0020);
    return gdi32_StretchBlt(hd, p[0].x, p[0].y, p[1].x - p[0].x, p[2].y - p[0].y, hs, sx, sy, w, h, SRCCOPY);
}

BOOL WINAPI msimg32_TransparentBlt(HDC hd, int x, int y, int w, int h, HDC hs, int sx, int sy, int sw, int sh, UINT Trans)
{
    BLT b = { 0 };
    b.Rop = SRCCOPY;
    b.Transparent = TRUE;
    b.TransColor = GdiColor(GdiDc(hs), Trans) & 0xFFFFFF;
    return BltI(hd, x, y, w, h, hs, sx, sy, sw, sh, &b);
}
BOOL WINAPI gdi32_GdiTransparentBlt(HDC hd, int x, int y, int w, int h, HDC hs, int sx, int sy, int sw, int sh, UINT t)
{ return msimg32_TransparentBlt(hd, x, y, w, h, hs, sx, sy, sw, sh, t); }

typedef struct { BYTE BlendOp, BlendFlags, SourceConstantAlpha, AlphaFormat; } BLENDFUNCTION;
BOOL WINAPI msimg32_AlphaBlend(HDC hd, int x, int y, int w, int h, HDC hs, int sx, int sy, int sw, int sh, BLENDFUNCTION bf)
{
    BLT b = { 0 };
    b.Rop = SRCCOPY;
    b.Alpha = TRUE;
    b.ConstAlpha = bf.SourceConstantAlpha;
    b.SrcAlpha = (bf.AlphaFormat & 1) != 0;
    return BltI(hd, x, y, w, h, hs, sx, sy, sw, sh, &b);
}
BOOL WINAPI gdi32_GdiAlphaBlend(HDC hd, int x, int y, int w, int h, HDC hs, int sx, int sy, int sw, int sh, BLENDFUNCTION bf)
{ return msimg32_AlphaBlend(hd, x, y, w, h, hs, sx, sy, sw, sh, bf); }

typedef struct { LONG x, y; USHORT Red, Green, Blue, Alpha; } TRIVERTEX;
BOOL WINAPI msimg32_GradientFill(HDC h, TRIVERTEX *v, ULONG nv, PVOID mesh, ULONG nm, ULONG Mode)
{
    PGDI_DC dc = GdiDc(h);
    if (!dc) return FALSE;
    DRAW d;
    if (!Begin(&d, dc)) return TRUE;
    Prepare(&d, ClipBounds(&d));
    for (ULONG m = 0; m < nm; m++) {
        if (Mode == 0 || Mode == 1) {
            ULONG *g = (ULONG *)mesh + m * 2;
            if (g[0] >= nv || g[1] >= nv) continue;
            TRIVERTEX a = v[g[0]], b = v[g[1]];
            POINT p0 = ToSurf(&d, a.x, a.y), p1 = ToSurf(&d, b.x, b.y);
            RECT r = { MIN(p0.x, p1.x), MIN(p0.y, p1.y), MAX(p0.x, p1.x), MAX(p0.y, p1.y) };
            LONG span = Mode == 0 ? p1.x - p0.x : p1.y - p0.y;
            for (LONG y = r.top; y < r.bottom; y++)
                for (LONG x = r.left; x < r.right; x++) {
                    LONG pos = Mode == 0 ? x - p0.x : y - p0.y;
                    LONG t = span ? (LONG)((LONGLONG)pos * 256 / span) : 0;
                    t = MAX(0, MIN(256, t));
                    ULONG rr = ((a.Red >> 8) * (256 - t) + (b.Red >> 8) * t) >> 8;
                    ULONG gg = ((a.Green >> 8) * (256 - t) + (b.Green >> 8) * t) >> 8;
                    ULONG bb = ((a.Blue >> 8) * (256 - t) + (b.Blue >> 8) * t) >> 8;
                    Pixel(&d, x, y, RGB(rr, gg, bb), R2_COPYPEN);
                }
        } else if (Mode == 2) {
            ULONG *g = (ULONG *)mesh + m * 3;
            if (g[0] >= nv || g[1] >= nv || g[2] >= nv) continue;
            TRIVERTEX *A = &v[g[0]], *B = &v[g[1]], *C = &v[g[2]];
            POINT pa = ToSurf(&d, A->x, A->y), pb = ToSurf(&d, B->x, B->y), pc = ToSurf(&d, C->x, C->y);
            LONG minx = MIN(pa.x, MIN(pb.x, pc.x)), maxx = MAX(pa.x, MAX(pb.x, pc.x));
            LONG miny = MIN(pa.y, MIN(pb.y, pc.y)), maxy = MAX(pa.y, MAX(pb.y, pc.y));
            LONGLONG area = Cross(pb.x - pa.x, pb.y - pa.y, pc.x - pa.x, pc.y - pa.y);
            if (!area) continue;
            for (LONG y = miny; y <= maxy; y++)
                for (LONG x = minx; x <= maxx; x++) {
                    LONGLONG w0 = Cross(pb.x - x, pb.y - y, pc.x - x, pc.y - y), w1 = Cross(pc.x - x, pc.y - y, pa.x - x, pa.y - y), w2 = area - w0 - w1;
                    if (area > 0 ? (w0 < 0 || w1 < 0 || w2 < 0) : (w0 > 0 || w1 > 0 || w2 > 0)) continue;
                    ULONG rr = (ULONG)(((A->Red >> 8) * w0 + (B->Red >> 8) * w1 + (C->Red >> 8) * w2) / area);
                    ULONG gg = (ULONG)(((A->Green >> 8) * w0 + (B->Green >> 8) * w1 + (C->Green >> 8) * w2) / area);
                    ULONG bb = (ULONG)(((A->Blue >> 8) * w0 + (B->Blue >> 8) * w1 + (C->Blue >> 8) * w2) / area);
                    Pixel(&d, x, y, RGB(MIN(rr, 255u), MIN(gg, 255u), MIN(bb, 255u)), R2_COPYPEN);
                }
        }
    }
    End(&d);
    return TRUE;
}
BOOL WINAPI gdi32_GdiGradientFill(HDC h, TRIVERTEX *v, ULONG nv, PVOID m, ULONG nm, ULONG mode) { return msimg32_GradientFill(h, v, nv, m, nm, mode); }

/* DIBs straight to a DC: through a temporary bitmap */
int WINAPI gdi32_StretchDIBits(HDC hd, int x, int y, int w, int h, int sx, int sy, int sw, int sh, const VOID *Bits, const BITMAPINFO *bi, UINT Usage, DWORD Rop)
{
    if (!bi || !Bits) return 0;
    HBITMAP tmp = GdiBitmapFromDib(bi, Bits, Usage);
    if (!tmp) return 0;
    PGDI_OBJ bo = GdiObj(tmp);
    if (bo) bo->Bitmap.Bpp = 32;                     /* drawn in colour */
    HDC mem = gdi32_CreateCompatibleDC(hd);
    HGDIOBJ old = gdi32_SelectObject(mem, tmp);
    LONG H = bi->bmiHeader.biSize == sizeof(BITMAPCOREHEADER) ? ((const BITMAPCOREHEADER *)bi)->bcHeight : bi->bmiHeader.biHeight;
    /* bottom-up DIBs count the source's y from the bottom */
    int top = H > 0 ? (int)H - sy - sh : sy;
    gdi32_StretchBlt(hd, x, y, w, h, mem, sx, top, sw, sh, Rop);
    gdi32_SelectObject(mem, old);
    gdi32_DeleteDC(mem);
    gdi32_DeleteObject(tmp);
    return sh ? ABS(sh) : 1;
}
int WINAPI gdi32_SetDIBitsToDevice(HDC hd, int x, int y, DWORD w, DWORD h, int sx, int sy, UINT Start, UINT Lines, const VOID *Bits, const BITMAPINFO *bi, UINT Usage)
{
    if (!bi || !Bits || !Lines) return 0;
    /* a header for just the rows given */
    ULONG hs = bi->bmiHeader.biSize;
    if (hs == sizeof(BITMAPCOREHEADER)) return gdi32_StretchDIBits(hd, x, y, w, h, sx, sy, w, h, Bits, bi, Usage, SRCCOPY);
    ULONG colors = bi->bmiHeader.biClrUsed ? bi->bmiHeader.biClrUsed : (bi->bmiHeader.biBitCount <= 8 ? 1u << bi->bmiHeader.biBitCount : 0);
    if (bi->bmiHeader.biCompression == BI_BITFIELDS && hs == 40) colors += 3;
    ULONG csize = Usage == DIB_PAL_COLORS ? colors * 2 : colors * 4;
    PUCHAR copy = ExAllocatePoolWithTag(NonPagedPool, hs + csize + 4, 'iD23');
    if (!copy) return 0;
    memcpy(copy, bi, hs + csize);
    BITMAPINFOHEADER *nh = (BITMAPINFOHEADER *)copy;
    BOOLEAN top = bi->bmiHeader.biHeight < 0;
    nh->biHeight = top ? -(LONG)Lines : (LONG)Lines;
    nh->biSizeImage = 0;
    HBITMAP tmp = (bi->bmiHeader.biCompression == BI_RLE8 || bi->bmiHeader.biCompression == BI_RLE4) ? GdiBitmapFromDib(bi, Bits, Usage) : GdiBitmapFromDib((BITMAPINFO *)copy, Bits, Usage);
    ExFreePool(copy);
    if (!tmp) return 0;
    PGDI_OBJ bo = GdiObj(tmp);
    if (bo) bo->Bitmap.Bpp = 32;
    HDC mem = gdi32_CreateCompatibleDC(hd);
    HGDIOBJ old = gdi32_SelectObject(mem, tmp);
    int srcTop;
    if (bi->bmiHeader.biCompression == BI_RLE8 || bi->bmiHeader.biCompression == BI_RLE4) srcTop = (int)ABS(bi->bmiHeader.biHeight) - sy - (int)h;
    else srcTop = top ? sy - (int)Start : (int)(Start + Lines) - sy - (int)h;
    gdi32_BitBlt(hd, x, y, w, h, mem, sx, srcTop, SRCCOPY);
    gdi32_SelectObject(mem, old);
    gdi32_DeleteDC(mem);
    gdi32_DeleteObject(tmp);
    return (int)Lines;
}

/* ------------------------------------------------------------ text */
/* UTF-16 to UTF-8, n characters (-1 = to the end) */
static ULONG ToUtf8(PCHAR out, ULONG max, LPCWSTR s, int n)
{
    ULONG k = 0;
    for (int i = 0; (n < 0 ? s[i] != 0 : i < n) && k + 4 < max; i++) {
        ULONG c = s[i];
        if (c >= 0xD800 && c < 0xDC00 && (n < 0 || i + 1 < n) && s[i + 1] >= 0xDC00 && s[i + 1] < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (s[i + 1] - 0xDC00); i++; }
        if (c < 0x80) out[k++] = (CHAR)c;
        else if (c < 0x800) { out[k++] = (CHAR)(0xC0 | (c >> 6)); out[k++] = (CHAR)(0x80 | (c & 0x3F)); }
        else if (c < 0x10000) { out[k++] = (CHAR)(0xE0 | (c >> 12)); out[k++] = (CHAR)(0x80 | ((c >> 6) & 0x3F)); out[k++] = (CHAR)(0x80 | (c & 0x3F)); }
        else { out[k++] = (CHAR)(0xF0 | (c >> 18)); out[k++] = (CHAR)(0x80 | ((c >> 12) & 0x3F)); out[k++] = (CHAR)(0x80 | ((c >> 6) & 0x3F)); out[k++] = (CHAR)(0x80 | (c & 0x3F)); }
    }
    out[k] = 0;
    return k;
}

static GDI_FONT *FontOfDc(PGDI_DC dc)
{
    PGDI_OBJ f = dc->Font && dc->Font->Type == GO_FONT ? dc->Font : GdiGetStock(SYSTEM_FONT);
    return &f->Font;
}

static LONG CharWidth(GDI_FONT *f, WCHAR c)
{
    CHAR u[8];
    WCHAR s[2] = { c, 0 };
    ToUtf8(u, sizeof(u), s, 1);
    if (c == L'\t') return f->AvgWidth * 8;
    return f->Font ? FontMeasure(f->Font, u) : 7;
}

LONG GdiTextWidthW(PGDI_DC dc, LPCWSTR s, int n)
{
    GDI_FONT *f = FontOfDc(dc);
    if (n < 0) n = (int)wcslen(s);
    if (!n) return 0;
    CHAR buf[2048];
    LONG w = 0;
    /* in chunks the buffer holds */
    for (int i = 0; i < n;) {
        int k = MIN(n - i, 400);
        ToUtf8(buf, sizeof(buf), s + i, k);
        w += f->Font ? FontMeasure(f->Font, buf) : k * 7;
        i += k;
    }
    return w + dc->CharExtra * n;
}

/* text at a device-independent point; Dx: per-character advances; Clip/Fill: logical rectangles */
static VOID TextOutI(PGDI_DC dc, int x, int y, LPCWSTR s, int n, UINT Options, const RECT *Rect, const INT *Dx)
{
    GDI_FONT *f = FontOfDc(dc);
    if (n < 0) n = (int)wcslen(s);
    if (dc->TextAlign & TA_UPDATECP) { x = dc->Cur.x; y = dc->Cur.y; }
    LONG width = 0;
    if (Dx) for (int i = 0; i < n; i++) width += Dx[i];
    else width = GdiTextWidthW(dc, s, n);
    DRAW d;
    if (!Begin(&d, dc)) goto done;
    POINT p = ToSurf(&d, x, y);
    UINT ha = dc->TextAlign & 6, va = dc->TextAlign & 24;
    LONG left = ha == TA_RIGHT ? p.x - width : ha == TA_CENTER ? p.x - width / 2 : p.x;
    LONG base = va == TA_BASELINE ? p.y : va == TA_BOTTOM ? p.y - f->Descent : p.y + f->Ascent;
    RECT box = { left, base - f->Ascent, left + width, base + f->Descent };
    /* the clip for this text: ETO_CLIPPED narrows it to Rect */
    RECT clip = ClipBounds(&d), r2;
    if (Rect) {
        POINT a = ToSurf(&d, Rect->left, Rect->top), b = ToSurf(&d, Rect->right, Rect->bottom);
        r2 = (RECT){ MIN(a.x, b.x), MIN(a.y, b.y), MAX(a.x, b.x), MAX(a.y, b.y) };
    }
    RECT work = box;
    if (Rect && (Options & ETO_OPAQUE)) { if (RectEmpty(&work)) work = r2; else UnionRect(&work, &r2); }
    if (Rect && (Options & ETO_CLIPPED)) IntersectRect(&work, &work, &r2);
    RECT prep;
    if (IntersectRect(&prep, &work, &clip)) Prepare(&d, prep);
    ULONG fg = DevColor(&d, dc->TextColor), bg = DevColor(&d, dc->BkColor);
    if (Rect && (Options & ETO_OPAQUE)) for (LONG yy = r2.top; yy < r2.bottom; yy++) SpanColor(&d, yy, r2.left, r2.right, bg, R2_COPYPEN);
    if (dc->BkMode == OPAQUE && !(Rect && (Options & ETO_OPAQUE))) {
        RECT bb = box;
        if (Rect && (Options & ETO_CLIPPED)) IntersectRect(&bb, &bb, &r2);
        for (LONG yy = bb.top; yy < bb.bottom; yy++) SpanColor(&d, yy, bb.left, bb.right, bg, R2_COPYPEN);
    }
    CHAR buf[2048];
    for (ULONG i = 0; i < d.N; i++) {
        RECT c = d.R[i];
        if (Rect && (Options & ETO_CLIPPED) && !IntersectRect(&c, &c, &r2)) continue;
        RECT saved = d.S->Clip;
        d.S->Clip = c;
        if (Dx || dc->CharExtra) {
            LONG pen = left;
            for (int k = 0; k < n; k++) {
                if (s[k] != L' ' && s[k] != L'\t' && f->Font) { ToUtf8(buf, 16, s + k, 1); FontDraw(d.S, f->Font, pen, base, buf, fg); }
                pen += Dx ? Dx[k] : CharWidth(f, s[k]) + dc->CharExtra;
            }
        } else if (f->Font) {
            LONG pen = left;
            for (int k = 0; k < n;) {
                int m = MIN(n - k, 400);
                ToUtf8(buf, sizeof(buf), s + k, m);
                /* tabs are not drawn: the space they take is kept */
                for (PCHAR q = buf; *q; q++) if (*q == '\t') *q = ' ';
                pen += FontDraw(d.S, f->Font, pen, base, buf, fg);
                k += m;
            }
        }
        LONG lw = MAX(1, (f->Height + 10) / 20);
        if (f->Underline) for (LONG t = 0; t < lw; t++) { RECT u = { left, base + 1 + t, left + width, base + 2 + t }; RECT x2; if (IntersectRect(&x2, &u, &c)) for (LONG xx = x2.left; xx < x2.right; xx++) d.S->Bits[x2.top * d.S->Stride + xx] = fg; }
        if (f->StrikeOut) { LONG sy = base - f->Ascent / 3; RECT u = { left, sy, left + width, sy + lw }; RECT x2; if (IntersectRect(&x2, &u, &c)) for (LONG yy = x2.top; yy < x2.bottom; yy++) for (LONG xx = x2.left; xx < x2.right; xx++) d.S->Bits[yy * d.S->Stride + xx] = fg; }
        d.S->Clip = saved;
        RECT t;
        if (IntersectRect(&t, &c, &box)) {
            Touch(&d, t.left, t.top, t.right, t.bottom);
            /* a monochrome target holds black and white only */
            if (d.Mono)
                for (LONG yy = t.top; yy < t.bottom; yy++)
                    for (LONG xx = t.left; xx < t.right; xx++) {
                        PULONG q = &d.S->Bits[yy * d.S->Stride + xx];
                        *q = Luma(*q) >= 128 ? 0xFFFFFFFFu : 0xFF000000u;
                    }
        }
    }
    End(&d);
done:
    if (dc->TextAlign & TA_UPDATECP) dc->Cur.x = x + width;
}

VOID GdiTextOutW(PGDI_DC dc, int x, int y, LPCWSTR s, int n, const RECT *clip, BOOL Opaque, const RECT *Fill)
{
    UNREFERENCED_PARAMETER(Fill);
    TextOutI(dc, x, y, s, n, (clip ? ETO_CLIPPED : 0) | (Opaque && clip ? ETO_OPAQUE : 0), clip, NULL);
}

BOOL WINAPI gdi32_ExtTextOutW(HDC h, int x, int y, UINT Options, const RECT *r, LPCWSTR s, UINT n, const INT *Dx)
{
    PGDI_DC dc = GdiDc(h);
    if (!dc) return FALSE;
    if (!s) n = 0;
    if (!n) {
        if (r && (Options & ETO_OPAQUE)) TextOutI(dc, x, y, L"", 0, Options, r, NULL);
        return TRUE;
    }
    TextOutI(dc, x, y, s, (int)n, Options, r, Dx);
    return TRUE;
}
BOOL WINAPI gdi32_ExtTextOutA(HDC h, int x, int y, UINT Options, const RECT *r, LPCSTR s, UINT n, const INT *Dx)
{
    if (!s || !n) return gdi32_ExtTextOutW(h, x, y, Options, r, NULL, 0, NULL);
    PWCHAR w = ExAllocatePoolWithTag(NonPagedPool, (n + 1) * sizeof(WCHAR), 'tT23');
    if (!w) return FALSE;
    int k = W32AtoW(w, n + 1, s, n);
    BOOL res = gdi32_ExtTextOutW(h, x, y, Options, r, w, (UINT)k, Dx);
    ExFreePool(w);
    return res;
}
BOOL WINAPI gdi32_TextOutW(HDC h, int x, int y, LPCWSTR s, int n) { return gdi32_ExtTextOutW(h, x, y, 0, NULL, s, n, NULL); }
BOOL WINAPI gdi32_TextOutA(HDC h, int x, int y, LPCSTR s, int n) { return gdi32_ExtTextOutA(h, x, y, 0, NULL, s, n, NULL); }
typedef struct { int x, y; UINT n; LPCWSTR lpstr; UINT uiFlags; RECT rcl; int *pdx; } POLYTEXTW;
BOOL WINAPI gdi32_PolyTextOutW(HDC h, const POLYTEXTW *p, int n)
{
    for (int i = 0; i < n; i++) gdi32_ExtTextOutW(h, p[i].x, p[i].y, p[i].uiFlags, &p[i].rcl, p[i].lpstr, p[i].n, p[i].pdx);
    return TRUE;
}

BOOL WINAPI gdi32_GetTextExtentPoint32W(HDC h, LPCWSTR s, int n, LPSIZE sz)
{
    PGDI_DC dc = GdiDc(h);
    if (!dc || !sz) return FALSE;
    sz->cx = n > 0 && s ? GdiTextWidthW(dc, s, n) : 0;
    sz->cy = FontOfDc(dc)->Height;
    return TRUE;
}
BOOL WINAPI gdi32_GetTextExtentPoint32A(HDC h, LPCSTR s, int n, LPSIZE sz)
{
    if (n <= 0 || !s) return gdi32_GetTextExtentPoint32W(h, L"", 0, sz);
    PWCHAR w = ExAllocatePoolWithTag(NonPagedPool, (n + 1) * sizeof(WCHAR), 'tT23');
    if (!w) return FALSE;
    int k = W32AtoW(w, n + 1, s, n);
    BOOL r = gdi32_GetTextExtentPoint32W(h, w, k, sz);
    ExFreePool(w);
    return r;
}
BOOL WINAPI gdi32_GetTextExtentPointW(HDC h, LPCWSTR s, int n, LPSIZE sz) { return gdi32_GetTextExtentPoint32W(h, s, n, sz); }
BOOL WINAPI gdi32_GetTextExtentPointA(HDC h, LPCSTR s, int n, LPSIZE sz) { return gdi32_GetTextExtentPoint32A(h, s, n, sz); }
BOOL WINAPI gdi32_GetTextExtentExPointW(HDC h, LPCWSTR s, int n, int Max, LPINT Fit, LPINT Dx, LPSIZE sz)
{
    PGDI_DC dc = GdiDc(h);
    if (!dc) return FALSE;
    GDI_FONT *f = FontOfDc(dc);
    LONG w = 0;
    int fit = 0;
    /* each prefix's width: measured as a whole so kerning and rounding match drawing */
    for (int i = 0; i < n; i++) {
        LONG nw = GdiTextWidthW(dc, s, i + 1);
        if (Max >= 0 && nw > Max && Fit) { if (!Dx) break; }
        else if (Max < 0 || nw <= Max) fit = i + 1;
        if (Dx) Dx[i] = nw;
        w = nw;
    }
    if (Fit) *Fit = Max < 0 ? n : fit;
    if (sz) { sz->cx = w; sz->cy = f->Height; }
    return TRUE;
}
BOOL WINAPI gdi32_GetTextExtentExPointA(HDC h, LPCSTR s, int n, int Max, LPINT Fit, LPINT Dx, LPSIZE sz)
{
    PWCHAR w = ExAllocatePoolWithTag(NonPagedPool, (n + 1) * sizeof(WCHAR), 'tT23');
    if (!w) return FALSE;
    int k = W32AtoW(w, n + 1, s, n);
    BOOL r = gdi32_GetTextExtentExPointW(h, w, k, Max, Fit, Dx, sz);
    ExFreePool(w);
    return r;
}
DWORD WINAPI user32_GetTabbedTextExtentW(HDC h, LPCWSTR s, int n, int nt, const INT *tabs);

BOOL WINAPI gdi32_GetTextMetricsW(HDC h, TEXTMETRICW *tm)
{
    PGDI_DC dc = GdiDc(h);
    if (!dc || !tm) return FALSE;
    GDI_FONT *f = FontOfDc(dc);
    memset(tm, 0, sizeof(*tm));
    tm->tmHeight = f->Height;
    tm->tmAscent = f->Ascent;
    tm->tmDescent = f->Descent;
    tm->tmInternalLeading = MAX(0, f->Height - (f->Log.lfHeight < 0 ? -f->Log.lfHeight : f->Height));
    tm->tmExternalLeading = 0;
    tm->tmAveCharWidth = f->AvgWidth;
    tm->tmMaxCharWidth = f->MaxWidth;
    tm->tmWeight = f->Bold ? FW_BOLD : FW_NORMAL;
    tm->tmDigitizedAspectX = tm->tmDigitizedAspectY = 96;
    tm->tmFirstChar = 0x20;
    tm->tmLastChar = 0xFFFC;
    tm->tmDefaultChar = 0x1F;
    tm->tmBreakChar = 0x20;
    tm->tmItalic = f->Log.lfItalic;
    tm->tmUnderlined = f->Underline;
    tm->tmStruckOut = f->StrikeOut;
    BOOLEAN fixed = (f->Log.lfPitchAndFamily & 3) == 1 || !_wcsnicmp(f->Log.lfFaceName, L"Courier", 7) || !_wcsicmp(f->Log.lfFaceName, L"Fixedsys") || !_wcsicmp(f->Log.lfFaceName, L"Terminal") || !_wcsnicmp(f->Log.lfFaceName, L"Lucida Console", 14);
    /* TMPF_FIXED_PITCH set means variable pitch (Windows' naming); TMPF_VECTOR | TMPF_TRUETYPE */
    tm->tmPitchAndFamily = (fixed ? 0 : 1) | 2 | 4 | (f->Log.lfPitchAndFamily & 0xF0);
    tm->tmCharSet = 0;
    return TRUE;
}
BOOL WINAPI gdi32_GetTextMetricsA(HDC h, TEXTMETRICA *tm)
{
    TEXTMETRICW w;
    if (!gdi32_GetTextMetricsW(h, &w)) return FALSE;
    memcpy(tm, &w, FIELD_OFFSET(TEXTMETRICA, tmFirstChar));
    tm->tmFirstChar = 0x20; tm->tmLastChar = 0xFF; tm->tmDefaultChar = 0x1F; tm->tmBreakChar = 0x20;
    tm->tmItalic = w.tmItalic; tm->tmUnderlined = w.tmUnderlined; tm->tmStruckOut = w.tmStruckOut;
    tm->tmPitchAndFamily = w.tmPitchAndFamily; tm->tmCharSet = w.tmCharSet;
    return TRUE;
}
int WINAPI gdi32_GetTextFaceW(HDC h, int n, LPWSTR out)
{
    PGDI_DC dc = GdiDc(h);
    if (!dc) return 0;
    LPCWSTR f = FontOfDc(dc)->Log.lfFaceName;
    if (!f[0]) f = L"System";
    int len = (int)wcslen(f);
    if (!out) return len + 1;
    int k = MIN(len, n - 1);
    if (k < 0) return 0;
    memcpy(out, f, k * sizeof(WCHAR));
    out[k] = 0;
    return k;
}
int WINAPI gdi32_GetTextFaceA(HDC h, int n, LPSTR out)
{
    WCHAR w[LF_FACESIZE];
    int len = gdi32_GetTextFaceW(h, LF_FACESIZE, w);
    if (!out) return len + 1;
    W32WtoA(out, n, w, -1);
    return (int)strlen(out);
}
BOOL WINAPI gdi32_GetCharWidth32W(HDC h, UINT First, UINT Last, LPINT out)
{
    PGDI_DC dc = GdiDc(h);
    if (!dc || !out) return FALSE;
    GDI_FONT *f = FontOfDc(dc);
    for (UINT c = First; c <= Last; c++) out[c - First] = CharWidth(f, (WCHAR)c);
    return TRUE;
}
BOOL WINAPI gdi32_GetCharWidth32A(HDC h, UINT First, UINT Last, LPINT out)
{
    PGDI_DC dc = GdiDc(h);
    if (!dc || !out) return FALSE;
    GDI_FONT *f = FontOfDc(dc);
    for (UINT c = First; c <= Last; c++) { CHAR a = (CHAR)c; WCHAR w; W32AtoW(&w, 1, &a, 1); out[c - First] = CharWidth(f, w); }
    return TRUE;
}
BOOL WINAPI gdi32_GetCharWidthW(HDC h, UINT a, UINT b, LPINT o) { return gdi32_GetCharWidth32W(h, a, b, o); }
BOOL WINAPI gdi32_GetCharWidthA(HDC h, UINT a, UINT b, LPINT o) { return gdi32_GetCharWidth32A(h, a, b, o); }
BOOL WINAPI gdi32_GetCharABCWidthsW(HDC h, UINT First, UINT Last, ABC *abc)
{
    PGDI_DC dc = GdiDc(h);
    if (!dc || !abc) return FALSE;
    GDI_FONT *f = FontOfDc(dc);
    for (UINT c = First; c <= Last; c++) { abc[c - First].abcA = 0; abc[c - First].abcB = CharWidth(f, (WCHAR)c); abc[c - First].abcC = 0; }
    return TRUE;
}
BOOL WINAPI gdi32_GetCharABCWidthsA(HDC h, UINT First, UINT Last, ABC *abc) { return gdi32_GetCharABCWidthsW(h, First, Last, abc); }
DWORD WINAPI gdi32_GetFontData(HDC h, DWORD t, DWORD o, PVOID b, DWORD n) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(t); UNREFERENCED_PARAMETER(o); UNREFERENCED_PARAMETER(b); UNREFERENCED_PARAMETER(n); return GDI_ERROR; }
UINT WINAPI gdi32_GetOutlineTextMetricsW(HDC h, UINT n, PVOID o) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(n); UNREFERENCED_PARAMETER(o); return 0; }
UINT WINAPI gdi32_GetOutlineTextMetricsA(HDC h, UINT n, PVOID o) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(n); UNREFERENCED_PARAMETER(o); return 0; }
DWORD WINAPI gdi32_GetKerningPairsW(HDC h, DWORD n, PVOID p) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(n); UNREFERENCED_PARAMETER(p); return 0; }
DWORD WINAPI gdi32_GetKerningPairsA(HDC h, DWORD n, PVOID p) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(n); UNREFERENCED_PARAMETER(p); return 0; }
DWORD WINAPI gdi32_GetFontLanguageInfo(HDC h) { UNREFERENCED_PARAMETER(h); return 0; }
int WINAPI gdi32_GetTextCharset(HDC h) { UNREFERENCED_PARAMETER(h); return 0; }
int WINAPI gdi32_GetTextCharsetInfo(HDC h, PVOID sig, DWORD f) { UNREFERENCED_PARAMETER(h); if (sig) memset(sig, 0, 24); UNREFERENCED_PARAMETER(f); return 0; }
DWORD WINAPI gdi32_GetGlyphOutlineW(HDC h, UINT c, UINT f, PVOID gm, DWORD n, PVOID b, const VOID *m) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(gm); UNREFERENCED_PARAMETER(n); UNREFERENCED_PARAMETER(b); UNREFERENCED_PARAMETER(m); return GDI_ERROR; }
DWORD WINAPI gdi32_GetGlyphOutlineA(HDC h, UINT c, UINT f, PVOID gm, DWORD n, PVOID b, const VOID *m) { return gdi32_GetGlyphOutlineW(h, c, f, gm, n, b, m); }
DWORD WINAPI gdi32_GetGlyphIndicesW(HDC h, LPCWSTR s, int n, PWORD out, DWORD f)
{
    UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(f);
    for (int i = 0; i < n; i++) out[i] = s[i];
    return n;
}
DWORD WINAPI gdi32_GetCharacterPlacementW(HDC h, LPCWSTR s, int n, int Max, PVOID res, DWORD f)
{
    UNREFERENCED_PARAMETER(Max); UNREFERENCED_PARAMETER(res); UNREFERENCED_PARAMETER(f);
    SIZE sz = { 0, 0 };
    gdi32_GetTextExtentPoint32W(h, s, n, &sz);
    return MAKELONG(sz.cx, sz.cy);
}

/* ------------------------------------------------------------ paths: accepted, not drawn */
BOOL WINAPI gdi32_BeginPath(HDC h) { PGDI_DC dc = GdiDc(h); if (!dc) return FALSE; dc->InPath = TRUE; return TRUE; }
BOOL WINAPI gdi32_EndPath(HDC h) { PGDI_DC dc = GdiDc(h); if (!dc) return FALSE; dc->InPath = FALSE; return TRUE; }
BOOL WINAPI gdi32_AbortPath(HDC h) { PGDI_DC dc = GdiDc(h); if (!dc) return FALSE; dc->InPath = FALSE; return TRUE; }
BOOL WINAPI gdi32_CloseFigure(HDC h) { UNREFERENCED_PARAMETER(h); return TRUE; }
BOOL WINAPI gdi32_StrokePath(HDC h) { UNREFERENCED_PARAMETER(h); return TRUE; }
BOOL WINAPI gdi32_FillPath(HDC h) { UNREFERENCED_PARAMETER(h); return TRUE; }
BOOL WINAPI gdi32_StrokeAndFillPath(HDC h) { UNREFERENCED_PARAMETER(h); return TRUE; }
BOOL WINAPI gdi32_FlattenPath(HDC h) { UNREFERENCED_PARAMETER(h); return TRUE; }
BOOL WINAPI gdi32_WidenPath(HDC h) { UNREFERENCED_PARAMETER(h); return TRUE; }
BOOL WINAPI gdi32_SelectClipPath(HDC h, int m) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(m); return TRUE; }
HRGN WINAPI gdi32_PathToRegion(HDC h) { UNREFERENCED_PARAMETER(h); return gdi32_CreateRectRgn(0, 0, 0, 0); }
int WINAPI gdi32_GetPath(HDC h, LPPOINT p, PBYTE t, int n) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(t); UNREFERENCED_PARAMETER(n); return 0; }
BOOL WINAPI gdi32_SetMiterLimit(HDC h, FLOAT l, FLOAT *o) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(l); if (o) *(ULONG *)o = 0x41200000; return TRUE; }

/* ------------------------------------------------------------ printing and metafiles: not here */
typedef struct { int cbSize; LPCWSTR lpszDocName, lpszOutput, lpszDatatype; DWORD fwType; } DOCINFOW;
int WINAPI gdi32_StartDocW(HDC h, const DOCINFOW *d) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(d); W32SetLastError(ERROR_NOT_SUPPORTED); return 0; }
int WINAPI gdi32_StartDocA(HDC h, const VOID *d) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(d); W32SetLastError(ERROR_NOT_SUPPORTED); return 0; }
int WINAPI gdi32_EndDoc(HDC h) { UNREFERENCED_PARAMETER(h); return 0; }
int WINAPI gdi32_StartPage(HDC h) { UNREFERENCED_PARAMETER(h); return 0; }
int WINAPI gdi32_EndPage(HDC h) { UNREFERENCED_PARAMETER(h); return 0; }
int WINAPI gdi32_AbortDoc(HDC h) { UNREFERENCED_PARAMETER(h); return 0; }
int WINAPI gdi32_SetAbortProc(HDC h, PVOID p) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(p); return 1; }
int WINAPI gdi32_Escape(HDC h, int e, int n, LPCSTR i, LPVOID o) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(e); UNREFERENCED_PARAMETER(n); UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(o); return 0; }
int WINAPI gdi32_ExtEscape(HDC h, int e, int n, LPCSTR i, int no, LPSTR o) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(e); UNREFERENCED_PARAMETER(n); UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(no); UNREFERENCED_PARAMETER(o); return 0; }
HDC WINAPI gdi32_CreateEnhMetaFileW(HDC h, LPCWSTR f, const RECT *r, LPCWSTR d) { UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(r); UNREFERENCED_PARAMETER(d); return gdi32_CreateCompatibleDC(h); }
HANDLE WINAPI gdi32_CloseEnhMetaFile(HDC h) { gdi32_DeleteDC(h); return NULL; }
BOOL WINAPI gdi32_DeleteEnhMetaFile(HANDLE h) { UNREFERENCED_PARAMETER(h); return TRUE; }
BOOL WINAPI gdi32_PlayEnhMetaFile(HDC h, HANDLE m, const RECT *r) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(m); UNREFERENCED_PARAMETER(r); return TRUE; }
BOOL WINAPI gdi32_DeleteMetaFile(HANDLE h) { UNREFERENCED_PARAMETER(h); return TRUE; }
