"""w2kicons.py - Apex99's own icons, drawn in the look of the turn of the century.

Every system icon is drawn here from scratch: objects seen a little from above and to the left, so
a box shows its front, its top and its right side; light from the top left (the top brightest, the
right side darkest); a black outline round each part; strong, clear colours. They are drawn on a
48-unit grid at four times the size they're shown, and tools/iconsets.py then cuts them down to the
256- and 16-colour palettes.

Each drawing takes N (the canvas, in pixels) and OW (the outline's width in canvas pixels), so the
16-pixel copies can have outlines thick enough to survive being made small.
"""
import math
from PIL import Image, ImageDraw

BLACK = (0, 0, 0)
WHITE = (255, 255, 255)
BEIGE = ((248, 246, 234), (228, 224, 206), (188, 182, 160))      # top, front, side
GREY = ((236, 236, 236), (200, 200, 200), (140, 140, 140))
NAVY = (0, 0, 128)
TEAL = (0, 128, 128)
YEL = ((255, 240, 160), (255, 214, 90), (214, 166, 40))


class Pen:
    """a canvas with a 48-unit grid"""

    def __init__(self, N, ow):
        self.N, self.u, self.ow = N, N / 48.0, max(1, int(round(ow)))
        self.im = Image.new('RGBA', (N, N), (0, 0, 0, 0))
        self.d = ImageDraw.Draw(self.im)

    def P(self, pts):
        return [(x * self.u, y * self.u) for x, y in pts]

    def poly(self, pts, fill, line=BLACK):
        p = self.P(pts)
        self.d.polygon(p, fill=fill + (255,) if fill and len(fill) == 3 else fill)
        if line: self.d.line(p + [p[0]], fill=line + (255,), width=self.ow, joint='curve')

    def rect(self, x0, y0, x1, y1, fill, line=BLACK):
        self.poly([(x0, y0), (x1, y0), (x1, y1), (x0, y1)], fill, line)

    def grad(self, pts, c0, c1, line=BLACK, horiz=False):
        """a polygon filled top to bottom (or left to right) from c0 to c1"""
        m = Image.new('L', (self.N, self.N), 0)
        p = self.P(pts)
        ImageDraw.Draw(m).polygon(p, fill=255)
        g = Image.new('RGBA', (self.N, self.N))
        gd = ImageDraw.Draw(g)
        xs, ys = [q[0] for q in p], [q[1] for q in p]
        a, b = (min(xs), max(xs)) if horiz else (min(ys), max(ys))
        for i in range(int(a), int(b) + 2):
            t = (i - a) / max(1.0, b - a)
            c = tuple(int(c0[k] + (c1[k] - c0[k]) * t) for k in range(3)) + (255,)
            if horiz: gd.line([(i, 0), (i, self.N)], fill=c)
            else: gd.line([(0, i), (self.N, i)], fill=c)
        self.im.paste(g, (0, 0), m)
        if line: self.d.line(p + [p[0]], fill=line + (255,), width=self.ow, joint='curve')

    def ellipse(self, x0, y0, x1, y1, fill, line=BLACK):
        u = self.u
        self.d.ellipse([x0 * u, y0 * u, x1 * u, y1 * u], fill=fill + (255,) if fill else None,
                       outline=line + (255,) if line else None, width=self.ow if line else 1)

    def ball(self, x0, y0, x1, y1, light, dark, line=BLACK):
        """a sphere: dark at the bottom right, a light spot at the top left"""
        u = self.u
        cx, cy, r = (x0 + x1) / 2, (y0 + y1) / 2, (x1 - x0) / 2
        for k in range(24, -1, -1):
            t = k / 24
            c = tuple(int(light[i] + (dark[i] - light[i]) * t) for i in range(3)) + (255,)
            rr = r * (0.25 + 0.75 * t)
            ox, oy = -r * 0.35 * (1 - t), -r * 0.35 * (1 - t)
            self.d.ellipse([(cx + ox - rr) * u, (cy + oy - rr) * u, (cx + ox + rr) * u, (cy + oy + rr) * u], fill=c)
        if line: self.d.ellipse([x0 * u, y0 * u, x1 * u, y1 * u], outline=line + (255,), width=self.ow)

    def line(self, pts, color=BLACK, w=1.0):
        self.d.line(self.P(pts), fill=color + (255,), width=max(1, int(round(self.ow * w))), joint='curve')

    def arc(self, x0, y0, x1, y1, a0, a1, color=BLACK, w=1.0):
        u = self.u
        self.d.arc([x0 * u, y0 * u, x1 * u, y1 * u], a0, a1, fill=color + (255,), width=max(1, int(round(self.ow * w))))

    def box(self, x, y, w, h, dep, cols, line=BLACK):
        """a box seen from the top left: front (x, y, w, h), its top and right side going back dep"""
        top, front, side = cols
        dx, dy = dep * 0.75, dep * 0.6
        self.poly([(x, y), (x + dx, y - dy), (x + w + dx, y - dy), (x + w, y)], top, line)
        self.poly([(x + w, y), (x + w + dx, y - dy), (x + w + dx, y + h - dy), (x + w, y + h)], side, line)
        self.grad([(x, y), (x + w, y), (x + w, y + h), (x, y + h)], front, _mix(front, side, 0.35), line)

    def text(self, x, y, s, color=WHITE, size=1.0):
        """tiny block letters (5 x 7 cells), for "C:\\", "Aa" and the like"""
        for ch in s:
            rows = _FONT.get(ch)
            if rows:
                for r, bits in enumerate(rows):
                    for c in range(5):
                        if bits >> (4 - c) & 1:
                            self.rect(x + c * size, y + r * size, x + (c + 1) * size, y + (r + 1) * size, color, None)
            x += 6 * size


_FONT = {'C': (14, 17, 16, 16, 16, 17, 14), ':': (0, 12, 12, 0, 12, 12, 0), '\\': (16, 16, 8, 4, 2, 1, 1),
         '>': (8, 4, 2, 1, 2, 4, 8), '_': (0, 0, 0, 0, 0, 0, 31), 'A': (14, 17, 17, 31, 17, 17, 17),
         'a': (0, 0, 14, 1, 15, 17, 15), '1': (4, 12, 4, 4, 4, 4, 14), '2': (14, 17, 1, 2, 4, 8, 31),
         '!': (4, 4, 4, 4, 4, 0, 4), 'i': (4, 0, 12, 4, 4, 4, 14), '?': (14, 17, 1, 6, 4, 0, 4),
         'Z': (31, 1, 2, 4, 8, 16, 31), 'x': (0, 0, 17, 10, 4, 10, 17), '$': (4, 15, 20, 14, 5, 30, 4)}


def _mix(a, b, t):
    return tuple(int(a[i] + (b[i] - a[i]) * t) for i in range(3))


def _shade(c):
    """a colour's top, front and side"""
    return (_mix(c, WHITE, 0.45), c, _mix(c, BLACK, 0.35))


# ======================================================================== pieces used by several icons
def _monitor(p, x, y, w, h, screen, dep=5):
    """a beige CRT seen from the front left; screen(p, x0, y0, x1, y1) paints the glass"""
    p.box(x, y, w, h, dep, BEIGE)
    b = 2.6
    p.grad([(x + b, y + b), (x + w - b, y + b), (x + w - b, y + h - b - 1.6), (x + b, y + h - b - 1.6)], (120, 116, 100), (70, 68, 60))
    screen(p, x + b + 1.2, y + b + 1.2, x + w - b - 1.2, y + h - b - 2.8)
    p.rect(x + w - 5, y + h - 3, x + w - 3, y + h - 1.8, (40, 200, 60), None)     # the power light


def _desk_screen(p, x0, y0, x1, y1):
    """the screen of a computer: the blue-green desktop, an icon and a grey taskbar"""
    p.grad([(x0, y0), (x1, y0), (x1, y1), (x0, y1)], (24, 120, 140), (0, 80, 112), None)
    tb = y1 - (y1 - y0) * 0.16
    p.rect(x0, tb, x1, y1, (200, 200, 200), None)
    p.rect(x0 + 0.6, tb + 0.4, x0 + (x1 - x0) * 0.22, y1 - 0.3, (230, 230, 230), None)
    p.rect(x0 + 1.5, y0 + 1.5, x0 + 4, y0 + 4, (255, 220, 90), None)
    p.poly([(x0, y0), (x0 + (x1 - x0) * 0.5, y0), (x0, y0 + (y1 - y0) * 0.55)], (255, 255, 255, 46), None)


def _page(p, x, y, w, h, fold=6, lines=0, fill=WHITE):
    p.poly([(x, y), (x + w - fold, y), (x + w, y + fold), (x + w, y + h), (x, y + h)], fill)
    p.poly([(x + w - fold, y), (x + w - fold, y + fold), (x + w, y + fold)], (200, 200, 200))
    for k in range(lines):
        yy = y + fold + 3 + k * 3.4
        if yy > y + h - 3: break
        p.line([(x + 3, yy), (x + w - 3 - (k % 3) * 3, yy)], (70, 70, 90), 0.9)


def _folder(p, back=YEL, front=None, open_=True):
    """a manila folder, open a little toward us"""
    front = front or YEL
    p.poly([(3, 12), (15, 12), (18, 15), (40, 15), (40, 38), (3, 38)], back[2])
    if open_:
        p.grad([(8, 19), (46, 19), (41, 41), (3, 41)], front[0], front[1])
        p.line([(9, 20.5), (44.5, 20.5)], (255, 252, 220), 0.9)
    else:
        p.grad([(3, 18), (42, 18), (42, 41), (3, 41)], front[0], front[1])


def _arrow(p, pts, fill):
    p.poly(pts, fill)


# ======================================================================== the icons
def computer(N, ow):
    p = Pen(N, ow)
    p.box(6, 32, 30, 8, 9, BEIGE)                                   # the desktop case under the monitor
    p.rect(9, 35, 22, 36.6, (90, 88, 76), None)
    p.rect(30, 35, 32, 36.5, (40, 200, 60), None)
    _monitor(p, 8, 6, 26, 22, _desk_screen, 7)
    p.poly([(15, 28), (27, 28), (29, 31), (13, 31)], BEIGE[2])          # the neck
    p.box(4, 43, 30, 3, 3, BEIGE)                                    # the keyboard
    return p.im


def folder(N, ow, inside=None):
    p = Pen(N, ow)
    p.poly([(3, 12), (15, 12), (18, 15), (40, 15), (40, 38), (3, 38)], YEL[2])
    if inside: inside(p)
    p.grad([(8, 19), (46, 19), (41, 41), (3, 41)], YEL[0], YEL[1])
    p.line([(9, 20.5), (44.5, 20.5)], (255, 252, 220), 0.9)
    return p.im


def _badge_folder(N, ow, badge):
    p = Pen(N, ow)
    p.im.alpha_composite(folder(N, ow))
    badge(p)
    return p.im


def f_documents(N, ow):
    return folder(N, ow, lambda p: _page(p, 10, 5, 24, 24, 5, 4))


def f_desktop(N, ow):
    def b(p):
        p.rect(18, 22, 44, 40, (60, 60, 60))
        _desk_screen(p, 19.4, 23.4, 42.6, 38.6)
    return _badge_folder(N, ow, b)


def f_downloads(N, ow):
    return _badge_folder(N, ow, lambda p: _arrow(p, [(26, 20), (36, 20), (36, 30), (42, 30), (31, 42), (20, 30), (26, 30)], (40, 170, 60)))


def f_music(N, ow):
    def b(p):
        p.poly([(28, 18), (42, 15), (42, 19), (31, 21.5)], (40, 40, 140))
        p.line([(29.5, 20), (29.5, 36)], BLACK, 1.6)
        p.line([(40.5, 17), (40.5, 33)], BLACK, 1.6)
        p.ellipse(23, 33, 30.5, 39, (40, 40, 140))
        p.ellipse(34, 30, 41.5, 36, (40, 40, 140))
    return _badge_folder(N, ow, b)


def f_pictures(N, ow):
    def b(p):
        p.rect(18, 20, 44, 40, (140, 90, 40))
        p.grad([(21, 23), (41, 23), (41, 37), (21, 37)], (120, 190, 255), (230, 240, 255), None)
        p.poly([(21, 37), (28, 28), (33, 33), (36, 30), (41, 37)], (40, 140, 60), None)
        p.ellipse(35, 24.5, 39, 28.5, (255, 220, 60), None)
        p.rect(21, 23, 41, 37, None)
    return _badge_folder(N, ow, b)


def f_videos(N, ow):
    def b(p):
        p.rect(19, 21, 44, 40, (40, 40, 40))
        for k in range(5):
            p.rect(20.5 + k * 4.8, 22.2, 23 + k * 4.8, 24, WHITE, None)
            p.rect(20.5 + k * 4.8, 37, 23 + k * 4.8, 38.8, WHITE, None)
        p.rect(21.5, 25.5, 41.5, 35.5, (90, 150, 230), None)
        p.poly([(28, 27), (28, 34), (35, 30.5)], WHITE, None)
    return _badge_folder(N, ow, b)


def f_options(N, ow):
    def b(p):
        p.rect(24, 22, 43, 41, WHITE)
        p.line([(27.5, 31), (31.5, 36.5), (40, 25)], (0, 128, 0), 2.2)
    return _badge_folder(N, ow, b)


def document(N, ow, lines=False):
    p = Pen(N, ow)
    _page(p, 9, 3, 30, 42, 9, 9 if lines else 0)
    if not lines:
        p.rect(14, 16, 34, 18, (60, 60, 140), None)
        p.rect(14, 22, 30, 24, (60, 60, 140), None)
    return p.im


def notepad(N, ow):
    p = Pen(N, ow)
    p.poly([(9, 7), (37, 7), (37, 45), (9, 45)], (255, 255, 196))
    p.line([(14, 8), (14, 44)], (220, 60, 60), 0.9)
    for k in range(9): p.line([(10, 14 + k * 3.4), (36, 14 + k * 3.4)], (100, 150, 220), 0.7)
    p.rect(9, 4, 37, 10, (40, 70, 160))                                 # the binding
    for k in range(6): p.ellipse(11 + k * 4.4, 2.5, 13.6 + k * 4.4, 6.5, (210, 210, 210))
    # a pencil across it
    p.poly([(22, 40), (40, 18), (44, 21.5), (26, 43.5)], (250, 200, 40))
    p.poly([(22, 40), (26, 43.5), (20.5, 45.5)], (240, 210, 170))
    p.poly([(40, 18), (44, 21.5), (45.5, 19.5), (41.5, 16)], (230, 120, 140))
    return p.im


def cmd(N, ow):
    p = Pen(N, ow)
    p.rect(3, 7, 45, 41, (200, 200, 200))
    p.grad([(4.5, 8.5), (43.5, 8.5), (43.5, 13), (4.5, 13)], NAVY, (16, 132, 208), None, horiz=True)
    p.rect(40, 9.5, 42.5, 12, (200, 200, 200), None)
    p.rect(6, 15, 42, 39, BLACK)
    p.text(8, 18, 'C:\\>', (200, 200, 200), 1.0)
    p.rect(32, 24, 35, 25, (200, 200, 200), None)
    return p.im


def hdd(N, ow):
    p = Pen(N, ow)
    p.box(4, 20, 36, 14, 10, GREY)
    p.rect(8, 25, 28, 27.4, (60, 60, 60), None)
    p.rect(32, 27, 35, 29, (40, 200, 60))
    p.line([(6, 31), (37, 31)], (160, 160, 160), 0.8)
    return p.im


def cd(N, ow):
    p = Pen(N, ow)
    p.box(4, 28, 36, 11, 8, GREY)
    p.rect(8, 32, 28, 34, (60, 60, 60), None)
    p.rect(32, 33, 35, 35, (230, 160, 30))
    # the disc on top, at an angle
    p.ellipse(10, 5, 42, 27, (220, 224, 236))
    for k, c in enumerate([(255, 130, 200), (120, 220, 255), (255, 240, 120), (150, 255, 150)]):
        p.arc(12 + k * 1.6, 7 + k * 1.1, 40 - k * 1.6, 25 - k * 1.1, 190 + k * 8, 290 + k * 8, c, 1.4)
    p.ellipse(22.5, 13.5, 29.5, 18.5, WHITE)
    p.ellipse(24.8, 15, 27.2, 17, (0, 0, 0))
    return p.im


def floppy_drive(N, ow):
    p = Pen(N, ow)
    p.box(4, 28, 36, 11, 8, BEIGE)
    # a diskette going in
    p.poly([(11, 8), (33, 8), (35, 10), (35, 31), (11, 31)], (30, 60, 150))
    p.rect(16, 8, 30, 15, (210, 210, 220))
    p.rect(25, 9.4, 28, 13.6, (40, 40, 60), None)
    p.rect(14, 19, 32, 31, WHITE)
    for k in range(2): p.line([(16, 23 + k * 3), (30, 23 + k * 3)], (60, 60, 160), 0.8)
    p.rect(8, 31.5, 36, 34, (60, 60, 60), None)
    p.rect(32, 35.5, 35, 37, (40, 200, 60), None)
    return p.im


def usb(N, ow):
    p = Pen(N, ow)
    p.poly([(26, 4), (40, 10), (36, 18), (22, 12)], (210, 210, 220))          # the plug
    p.rect(28.5, 8.5, 31, 10.5, (60, 60, 60), None)
    p.rect(33, 10.5, 35.5, 12.5, (60, 60, 60), None)
    p.grad([(22, 12), (36, 18), (22, 46), (8, 40)], (90, 150, 255), (20, 60, 170))
    p.poly([(20, 22), (26, 25), (21, 35), (15, 32)], (200, 220, 255), None)
    p.ellipse(13, 38, 16, 41, (255, 120, 40))
    return p.im


def zipf(N, ow):
    def inside(p):
        pass
    p = Pen(N, ow)
    p.im.alpha_composite(folder(N, ow))
    p.rect(22, 19.5, 28, 41, (110, 110, 120))
    for k in range(8):
        y = 20 + k * 2.4
        p.rect(22.6 if k % 2 else 25, y, 25 if k % 2 else 27.4, y + 1.2, (230, 230, 236), None)
    p.rect(21, 34, 29, 40, (200, 200, 210))
    p.rect(23.5, 36, 26.5, 38, (60, 60, 70), None)
    return p.im


def garbage(N, ow, full=False):
    p = Pen(N, ow)
    if full:
        p.poly([(13, 12), (22, 4), (28, 11), (21, 16)], WHITE)
        p.poly([(24, 10), (33, 3), (38, 12), (29, 15)], (255, 255, 200))
        p.poly([(18, 13), (26, 8), (31, 14)], (210, 230, 255))
    # the wire-mesh basket: back rim, the body narrowing down, the front rim
    p.ellipse(9, 10, 39, 18, (80, 90, 110))
    p.poly([(9, 14), (39, 14), (35, 43), (13, 43)], (200, 210, 225))
    for k in range(10):
        t = k / 9
        p.line([(9 + 30 * t, 15), (13 + 22 * t, 43)], (100, 112, 134), 0.8)
    for k in range(1, 5):
        y = 14 + k * 5.8
        t = (y - 14) / 29
        p.line([(9 + 4 * t, y), (39 - 4 * t, y)], (100, 112, 134), 0.8)
    p.poly([(9, 14), (39, 14), (35, 43), (13, 43)], None)
    p.ellipse(9, 10, 39, 18, None)
    p.ellipse(12, 41, 36, 45, (150, 160, 176))
    return p.im


def speaker(N, ow):
    p = Pen(N, ow)
    p.box(6, 10, 22, 34, 7, _shade((170, 110, 60)))                  # a wooden cabinet
    p.ellipse(10, 14, 24, 28, (40, 40, 40))
    p.ellipse(13, 17, 21, 25, (90, 90, 90))
    p.ellipse(12, 30, 22, 40, (40, 40, 40))
    p.ellipse(15, 33, 19, 37, (110, 110, 110))
    for k in range(3): p.arc(24 + k * 3, 16 - k * 2, 36 + k * 4, 36 + k * 2, -50, 50, (0, 0, 160), 1.3)
    return p.im


def copyi(N, ow):
    p = Pen(N, ow)
    _page(p, 4, 3, 24, 30, 6, 6)
    _page(p, 18, 15, 24, 30, 6, 6)
    return p.im


def display(N, ow):
    p = Pen(N, ow)
    def scr(p, x0, y0, x1, y1):
        cols = [(255, 0, 0), (255, 160, 0), (255, 255, 0), (0, 200, 0), (0, 128, 255), (128, 0, 200)]
        w = (x1 - x0) / len(cols)
        for k, c in enumerate(cols): p.rect(x0 + k * w, y0, x0 + (k + 1) * w + 0.3, y1, c, None)
    _monitor(p, 5, 6, 32, 26, scr, 7)
    p.poly([(14, 32), (28, 32), (31, 36), (11, 36)], BEIGE[2])
    p.box(8, 40, 28, 4, 5, BEIGE)
    # a paint brush leaning on it
    p.poly([(30, 30), (43, 12), (46, 14), (33, 32)], (180, 110, 50))
    p.poly([(30, 30), (33, 32), (31, 38), (27, 36)], (0, 120, 255))
    return p.im


def scrsave(N, ow):
    p = Pen(N, ow)
    def scr(p, x0, y0, x1, y1):
        p.rect(x0, y0, x1, y1, (0, 0, 40), None)
        for x, y in ((0.2, 0.3), (0.7, 0.2), (0.45, 0.7), (0.85, 0.65), (0.3, 0.85), (0.6, 0.45)):
            p.rect(x0 + (x1 - x0) * x, y0 + (y1 - y0) * y, x0 + (x1 - x0) * x + 1.2, y0 + (y1 - y0) * y + 1.2, WHITE, None)
        p.ellipse(x0 + (x1 - x0) * 0.12, y0 + 2, x0 + (x1 - x0) * 0.12 + 8, y0 + 10, (255, 240, 150), None)
        p.ellipse(x0 + (x1 - x0) * 0.12 + 2.5, y0 + 1, x0 + (x1 - x0) * 0.12 + 10.5, y0 + 9, (0, 0, 40), None)
    _monitor(p, 5, 6, 34, 26, scr, 7)
    p.poly([(15, 32), (29, 32), (32, 36), (12, 36)], BEIGE[2])
    p.box(8, 40, 30, 4, 5, BEIGE)
    return p.im


def taskbar(N, ow):
    p = Pen(N, ow)
    p.rect(3, 6, 45, 32, (24, 110, 140))                                # the desktop
    p.rect(10, 10, 34, 25, (200, 200, 200))
    p.grad([(11, 11), (33, 11), (33, 14), (11, 14)], NAVY, (16, 132, 208), None, horiz=True)
    p.rect(12, 15.5, 32, 24, WHITE, None)
    p.rect(3, 32, 45, 42, (212, 208, 200))                               # the taskbar, larger
    p.rect(5, 34, 16, 40, (230, 230, 230))
    p.rect(6.5, 35.5, 9, 38.5, (230, 60, 40), None)
    p.rect(18, 34, 31, 40, (240, 240, 240))
    p.rect(34, 34, 43.5, 40, (200, 200, 200))
    return p.im


def palette(N, ow):
    p = Pen(N, ow)
    pts = []
    for k in range(40):
        a = k / 40 * 2 * math.pi
        r = 19 + (3 if 0.8 < a < 1.6 else 0)
        pts.append((24 + r * math.cos(a), 25 + r * 0.78 * math.sin(a)))
    p.poly(pts, (214, 168, 104))
    p.ellipse(28, 28, 35, 34, (255, 255, 255, 0) if False else (230, 230, 230))       # the thumb hole
    for (x, y), c in zip(((12, 18), (19, 11), (28, 10), (37, 15), (13, 28), (20, 34)),
                         ((255, 0, 0), (255, 220, 0), (0, 170, 0), (0, 90, 255), (160, 0, 200), (255, 255, 255))):
        p.ellipse(x - 3, y - 2.5, x + 3, y + 2.5, c)
    p.poly([(30, 40), (44, 30), (46, 32), (33, 43)], (200, 140, 70))
    p.poly([(30, 40), (33, 43), (29, 46), (27, 43)], (255, 0, 0))
    return p.im


def picture(N, ow):
    p = Pen(N, ow)
    p.box(4, 8, 36, 32, 4, _shade((180, 120, 60)))
    p.grad([(8, 12), (36, 12), (36, 36), (8, 36)], (110, 180, 255), (220, 240, 255))
    p.poly([(8, 36), (17, 24), (23, 30), (28, 25), (36, 36)], (40, 150, 60), None)
    p.poly([(17, 24), (14.5, 27.5), (19.5, 27.5)], WHITE, None)
    p.ellipse(28, 15, 33, 20, (255, 220, 40), None)
    p.rect(8, 12, 36, 36, None)
    return p.im


def cpanel(N, ow):
    """Control Panel: a grey console with three sliders and a big knob"""
    p = Pen(N, ow)
    p.box(3, 14, 38, 26, 10, GREY)
    for k in range(3):
        x = 8 + k * 6
        p.rect(x, 18, x + 1.6, 36, (60, 60, 60), None)
        y = 22 + (k * 5) % 11
        p.rect(x - 1.8, y, x + 3.4, y + 3, (230, 60, 40) if k == 0 else (40, 120, 230) if k == 1 else (240, 200, 40))
    p.ball(26, 19, 38, 31, (250, 250, 250), (120, 120, 120))
    p.line([(32, 25), (34.5, 21.5)], BLACK, 1.4)
    p.rect(27, 33.5, 29, 35.5, (40, 200, 60), None)
    p.rect(31, 33.5, 33, 35.5, (230, 60, 40), None)
    return p.im


def taskmgr(N, ow):
    p = Pen(N, ow)
    def scr(p, x0, y0, x1, y1):
        p.rect(x0, y0, x1, y1, BLACK, None)
        for k in range(1, 4): p.line([(x0, y0 + (y1 - y0) * k / 4), (x1, y0 + (y1 - y0) * k / 4)], (0, 90, 0), 0.6)
        pts = [(0, 0.7), (0.15, 0.5), (0.3, 0.6), (0.45, 0.25), (0.6, 0.45), (0.75, 0.3), (0.9, 0.55), (1, 0.4)]
        p.line([(x0 + (x1 - x0) * a, y0 + (y1 - y0) * b) for a, b in pts], (0, 255, 0), 1.2)
    _monitor(p, 5, 6, 34, 26, scr, 7)
    p.poly([(15, 32), (29, 32), (32, 36), (12, 36)], BEIGE[2])
    p.box(8, 40, 30, 4, 5, BEIGE)
    return p.im


def _person(p, x, y, shirt, hair, sc=1.0):
    p.poly([(x - 9 * sc, y + 22 * sc), (x - 8 * sc, y + 13 * sc), (x - 3 * sc, y + 10 * sc), (x + 3 * sc, y + 10 * sc),
            (x + 8 * sc, y + 13 * sc), (x + 9 * sc, y + 22 * sc)], shirt)
    p.ball(x - 5.5 * sc, y - 1 * sc, x + 5.5 * sc, y + 11 * sc, (255, 224, 190), (214, 150, 110))
    p.poly([(x - 5.6 * sc, y + 4 * sc), (x - 5 * sc, y), (x - 2 * sc, y - 1.6 * sc), (x + 3 * sc, y - 1.4 * sc), (x + 5.6 * sc, y + 2 * sc),
            (x + 5.6 * sc, y + 4 * sc), (x + 2 * sc, y + 1.6 * sc), (x - 3 * sc, y + 2.4 * sc)], hair)


def users(N, ow):
    p = Pen(N, ow)
    _person(p, 31, 8, (40, 140, 60), (120, 70, 30), 0.95)
    _person(p, 17, 16, (40, 90, 210), (40, 30, 20), 1.05)
    return p.im


def shield(N, ow, check=False):
    p = Pen(N, ow)
    pts = [(24, 3), (42, 9), (40, 28), (24, 45), (8, 28), (6, 9)]
    p.grad(pts, (90, 160, 255), (0, 40, 160))
    p.poly([(24, 3), (24, 45), (8, 28), (6, 9)], (255, 220, 60, 255))
    p.poly([(24, 3), (24, 45), (8, 28), (6, 9)], None)
    p.poly(pts, None)
    if check: p.line([(13, 25), (21, 33), (36, 14)], WHITE, 3.2)
    return p.im


def paint(N, ow):
    """Apex Paint: an easel with a canvas"""
    p = Pen(N, ow)
    p.line([(13, 10), (6, 46)], (140, 80, 30), 2.2)
    p.line([(35, 10), (42, 46)], (140, 80, 30), 2.2)
    p.line([(24, 4), (24, 46)], (120, 70, 25), 2.2)
    p.rect(8, 8, 40, 32, WHITE)
    p.ellipse(12, 12, 24, 22, (255, 60, 40), None)
    p.rect(22, 18, 34, 29, (40, 120, 255), None)
    p.poly([(14, 29), (20, 20), (26, 29)], (255, 210, 0), None)
    p.rect(8, 8, 40, 32, None)
    p.rect(5, 32, 43, 35, (170, 100, 40))
    return p.im


def _card(p, x, y, ang, suit_col, mark):
    c, s = math.cos(ang), math.sin(ang)
    def R(px, py): return (x + px * c - py * s, y + px * s + py * c)
    p.poly([R(0, 0), R(18, 0), R(18, 26), R(0, 26)], WHITE)
    cx, cy = R(9, 13)
    if mark == 'heart':
        p.poly([(cx, cy + 5), (cx - 5, cy), (cx - 4.5, cy - 3.5), (cx - 1.5, cy - 4), (cx, cy - 2), (cx + 1.5, cy - 4), (cx + 4.5, cy - 3.5), (cx + 5, cy)], suit_col, None)
    else:
        p.poly([(cx, cy - 6), (cx + 4.5, cy), (cx, cy + 6), (cx - 4.5, cy)], suit_col, None)
    tx, ty = R(2, 2)
    p.text(tx, ty, 'A', suit_col, 0.7)


def cards(N, ow):
    p = Pen(N, ow)
    _card(p, 6, 12, -0.25, (0, 0, 0), 'diamond')
    p.poly([(0, 0)], None) if False else None
    _card(p, 20, 9, 0.18, (220, 0, 0), 'heart')
    return p.im


def media(N, ow):
    """Media Player: a film reel with a gold play button"""
    p = Pen(N, ow)
    p.ellipse(3, 5, 35, 37, (60, 60, 70))
    for k in range(6):
        a = k / 6 * 2 * math.pi
        cx, cy = 19 + 9 * math.cos(a), 21 + 9 * math.sin(a)
        p.ellipse(cx - 3.4, cy - 3.4, cx + 3.4, cy + 3.4, (200, 200, 210))
    p.ellipse(16.5, 18.5, 21.5, 23.5, (200, 200, 210))
    p.ball(22, 22, 46, 46, (255, 240, 140), (200, 130, 0))
    p.poly([(31, 28), (31, 40), (41, 34)], WHITE)
    return p.im


def pinball(N, ow):
    p = Pen(N, ow)
    p.poly([(4, 10), (36, 4), (44, 36), (12, 44)], (170, 20, 40))
    for x, y, c in ((18, 14, (255, 220, 0)), (28, 12, (0, 200, 255)), (23, 22, (40, 220, 60))):
        p.ellipse(x - 3, y - 3, x + 3, y + 3, c)
    p.poly([(14, 36), (24, 32), (25, 34), (15, 39)], (240, 240, 240))
    p.ball(25, 22, 39, 36, (255, 255, 255), (90, 90, 100))
    return p.im


def photos(N, ow):
    """Photos: a camera"""
    p = Pen(N, ow)
    p.box(4, 15, 36, 24, 6, _shade((60, 60, 66)))
    p.rect(8, 11, 16, 15, (60, 60, 66))
    p.rect(30, 18, 36, 21.5, (200, 230, 255))
    p.ellipse(13, 18, 33, 38, (200, 200, 210))
    p.ellipse(16, 21, 30, 35, (30, 30, 40))
    p.ellipse(19, 24, 24, 29, (120, 150, 230), None)
    return p.im


def browser(N, ow):
    """Thundershock: a globe with a lightning bolt across it"""
    p = Pen(N, ow)
    p.ball(4, 4, 40, 40, (110, 190, 255), (0, 50, 160))
    for pts in ([(12, 11), (20, 8), (23, 14), (18, 21), (12, 19)], [(24, 22), (33, 19), (35, 28), (28, 35), (24, 30)], [(9, 26), (14, 27), (13, 33)]):
        p.poly(pts, (40, 170, 60))
    p.ellipse(4, 4, 40, 40, None)
    p.poly([(30, 6), (44, 6), (34, 20), (42, 20), (20, 46), (28, 26), (20, 26)], (255, 220, 0))
    return p.im


def network(N, ow):
    p = Pen(N, ow)
    def small(x, y):
        p.box(x, y, 15, 12, 4, BEIGE)
        _desk_screen(p, x + 1.6, y + 1.6, x + 13.4, y + 9.6)
        p.box(x - 1, y + 15, 17, 3, 3, BEIGE)
    p.line([(12, 34), (12, 44), (36, 44), (36, 20)], BLACK, 1.5)
    small(4, 18)
    small(29, 5)
    return p.im


def admin(N, ow):
    p = Pen(N, ow)
    p.im.alpha_composite(computer(N, ow))
    p.ball(26, 24, 44, 42, (230, 230, 230), (110, 110, 120))
    for k in range(8):
        a = k / 8 * 2 * math.pi
        p.ellipse(35 + 9 * math.cos(a) - 2, 33 + 9 * math.sin(a) - 2, 35 + 9 * math.cos(a) + 2, 33 + 9 * math.sin(a) + 2, (170, 170, 180))
    p.ellipse(31.5, 29.5, 38.5, 36.5, (90, 90, 100))
    return p.im


def events(N, ow):
    """Event Viewer: a log book with a warning sign"""
    p = Pen(N, ow)
    p.box(6, 8, 28, 36, 5, _shade((40, 80, 160)))
    p.rect(10, 12, 30, 40, WHITE)
    for k in range(6): p.line([(12, 16 + k * 4), (28, 16 + k * 4)], (100, 100, 100), 0.8)
    p.poly([(32, 22), (45, 44), (19, 44)], (255, 220, 0))
    p.rect(31, 29, 33, 38, BLACK, None)
    p.rect(31, 40, 33, 42, BLACK, None)
    return p.im


def security(N, ow):
    return shield(N, ow, check=True)


def server(N, ow):
    p = Pen(N, ow)
    p.box(10, 8, 22, 38, 12, BEIGE)
    for k in range(3):
        p.rect(13, 12 + k * 6, 29, 16 + k * 6, (210, 206, 190))
        p.rect(15, 13.4 + k * 6, 25, 14.6 + k * 6, (60, 60, 60), None)
    p.rect(14, 33, 16, 35, (40, 200, 60), None)
    p.rect(18, 33, 20, 35, (230, 160, 30), None)
    for k in range(3): p.line([(13, 38 + k * 2), (29, 38 + k * 2)], (150, 146, 128), 0.7)
    return p.im


def sysadmin(N, ow):
    p = Pen(N, ow)
    p.im.alpha_composite(server(N, ow))
    p.ellipse(28, 26, 40, 38, (255, 210, 40))
    p.ellipse(31.5, 29.5, 36.5, 34.5, (200, 150, 20))
    p.poly([(38, 35), (46, 43), (43, 46), (40, 43), (38.5, 44.5), (37, 43), (35, 38)], (255, 210, 40))
    return p.im


def connect(N, ow):
    p = Pen(N, ow)
    p.line([(3, 40), (12, 31)], BLACK, 2.6)
    p.line([(45, 8), (36, 17)], BLACK, 2.6)
    p.poly([(10, 26), (20, 36), (16, 40), (6, 30)], (60, 60, 70))
    p.poly([(15, 21), (27, 33), (22, 38), (10, 26)], (230, 230, 230))
    p.line([(19, 21), (24, 16)], (200, 170, 40), 1.6)
    p.line([(23, 25), (28, 20)], (200, 170, 40), 1.6)
    p.poly([(26, 14), (38, 26), (33, 31), (21, 19)], (230, 230, 230))
    p.poly([(31, 9), (41, 19), (37, 23), (27, 13)], (60, 60, 70))
    return p.im


def mediacenter(N, ow):
    """Media Center: a television with an aerial"""
    p = Pen(N, ow)
    p.line([(24, 13), (14, 2)], BLACK, 1.2)
    p.line([(24, 13), (34, 2)], BLACK, 1.2)
    p.box(4, 14, 34, 26, 7, _shade((120, 80, 40)))
    p.grad([(7, 17), (30, 17), (30, 37), (7, 37)], (100, 200, 255), (0, 80, 160))
    p.poly([(15, 22), (15, 32), (24, 27)], WHITE, None)
    p.ellipse(31.5, 18, 36, 22.5, (200, 200, 200))
    p.ellipse(31.5, 25, 36, 29.5, (200, 200, 200))
    return p.im


def mouse(N, ow):
    p = Pen(N, ow)
    p.line([(24, 12), (24, 6), (30, 3), (40, 4)], BLACK, 1.2)
    pts = [(24 + 11 * math.cos(a / 30 * 2 * math.pi), 28 + 16 * math.sin(a / 30 * 2 * math.pi)) for a in range(30)]
    p.grad(pts, BEIGE[0], BEIGE[2])
    p.line([(13, 26), (35, 26)], BLACK, 0.8)
    p.line([(24, 12), (24, 26)], BLACK, 0.8)
    p.poly([(14, 25), (14, 20), (17, 15), (23, 12.5), (23, 25)], (210, 206, 190), None)
    return p.im


def vpc(N, ow):
    p = Pen(N, ow)
    def scr(p, x0, y0, x1, y1):
        _desk_screen(p, x0, y0, x1, y1)
        p.rect(x0 + 5, y0 + 3, x1 - 3, y1 - 5, (200, 200, 200))
        p.rect(x0 + 6, y0 + 4, x1 - 4, y0 + 6, NAVY, None)
        p.rect(x0 + 6, y0 + 7, x1 - 4, y1 - 6, (0, 0, 0), None)
        p.rect(x0 + 7, y0 + 8, x0 + 10, y0 + 9, (200, 200, 200), None)
    _monitor(p, 5, 6, 34, 26, scr, 7)
    p.poly([(15, 32), (29, 32), (32, 36), (12, 36)], BEIGE[2])
    p.box(8, 40, 30, 4, 5, BEIGE)
    return p.im


def datetime(N, ow):
    p = Pen(N, ow)
    p.box(4, 14, 22, 28, 4, ((250, 250, 250), WHITE, (190, 190, 190)))      # a calendar page
    p.rect(4, 14, 26, 21, (210, 30, 30))
    p.text(8, 26, '12', BLACK, 1.1)
    p.ball(20, 4, 46, 30, (255, 255, 255), (200, 200, 210))                # the clock
    p.ellipse(20, 4, 46, 30, None)
    for k in range(12):
        a = k / 12 * 2 * math.pi
        p.rect(33 + 10 * math.cos(a) - 0.6, 17 + 10 * math.sin(a) - 0.6, 33 + 10 * math.cos(a) + 0.6, 17 + 10 * math.sin(a) + 0.6, BLACK, None)
    p.line([(33, 17), (33, 9.5)], BLACK, 1.3)
    p.line([(33, 17), (38.5, 19.5)], BLACK, 1.3)
    p.line([(33, 17), (28, 24)], (220, 0, 0), 0.7)
    return p.im


def ease(N, ow):
    """Ease of Access: a magnifying glass over an eye"""
    p = Pen(N, ow)
    p.ellipse(3, 13, 31, 31, WHITE)
    p.ellipse(11, 16, 23, 28, (40, 110, 200))
    p.ellipse(14.5, 19.5, 19.5, 24.5, BLACK, None)
    p.poly([(30, 30), (34, 26), (46, 40), (42, 44)], (120, 70, 30))
    p.ball(16, 6, 40, 30, (230, 245, 255), (150, 190, 230))
    p.ellipse(16, 6, 40, 30, None)
    p.ellipse(16, 6, 40, 30, None)
    return p.im


def pos(N, ow):
    """Theater POS: a cash register"""
    p = Pen(N, ow)
    p.box(4, 26, 34, 16, 8, GREY)
    p.rect(7, 38, 35, 41, (120, 120, 120), None)
    p.box(8, 12, 22, 12, 6, _shade((70, 70, 80)))
    p.rect(10, 14.5, 28, 20.5, (0, 60, 0))
    p.text(11.5, 15.5, '$', (0, 255, 0), 0.7)
    for r in range(2):
        for c in range(4): p.rect(8 + c * 6, 29 + r * 4, 12 + c * 6, 31.5 + r * 4, (250, 250, 250))
    return p.im


def rdp(N, ow):
    p = Pen(N, ow)
    def small(x, y, sc):
        p.box(x, y, 18 * sc, 14 * sc, 4 * sc, BEIGE)
        _desk_screen(p, x + 1.8 * sc, y + 1.8 * sc, x + 16.2 * sc, y + 11.4 * sc)
    small(24, 6, 1.05)
    small(3, 22, 1.15)
    _arrow(p, [(22, 32), (34, 32), (34, 27), (42, 34.5), (34, 42), (34, 37), (22, 37)], (40, 170, 60))
    return p.im


def inventory(N, ow):
    p = Pen(N, ow)
    p.rect(8, 6, 38, 45, (180, 120, 60))
    p.rect(11, 10, 35, 42, WHITE)
    p.rect(17, 3, 29, 9, (190, 190, 200))
    for k in range(5):
        y = 14 + k * 5.5
        p.rect(13, y, 16.5, y + 3.5, WHITE)
        p.line([(13.6, y + 1.8), (14.8, y + 3), (16.8, y)], (0, 140, 0), 1.0)
        p.line([(19, y + 1.8), (32 - 3 * (k % 2), y + 1.8)], (60, 60, 120), 0.9)
    return p.im


def policy(N, ow):
    """Policy Editor: a scroll with a red seal"""
    p = Pen(N, ow)
    p.rect(9, 8, 37, 40, (255, 250, 220))
    p.ellipse(6, 4, 40, 11, (240, 230, 190))
    p.ellipse(6, 37, 40, 44, (240, 230, 190))
    for k in range(5): p.line([(13, 15 + k * 3.6), (33 - (k % 2) * 4, 15 + k * 3.6)], (90, 80, 60), 0.8)
    p.ball(26, 28, 38, 40, (255, 110, 100), (150, 0, 0))
    p.poly([(29, 38), (27, 45), (31, 43), (33, 46), (34, 38)], (200, 20, 20))
    return p.im


def classroom(N, ow):
    p = Pen(N, ow)
    p.rect(3, 5, 45, 33, (150, 90, 40))
    p.rect(6, 8, 42, 30, (20, 90, 60))
    p.text(9, 11, 'a', (240, 240, 230), 1.1)
    p.text(17, 11, '1', (240, 240, 230), 1.1)
    p.line([(26, 22), (38, 14)], (240, 240, 230), 0.8)
    p.rect(8, 33, 40, 35, (150, 90, 40))
    for k in range(3):
        x = 5 + k * 14
        p.box(x, 37, 10, 7, 3, BEIGE)
        _desk_screen(p, x + 1.3, 38.3, x + 8.7, 42.7)
    return p.im


def mine(N, ow):
    p = Pen(N, ow)
    p.box(4, 12, 34, 32, 4, ((250, 250, 250), (200, 200, 200), (128, 128, 128)))
    for k in range(8):
        a = k / 8 * 2 * math.pi
        p.line([(21 + 6 * math.cos(a), 28 + 6 * math.sin(a)), (21 + 13 * math.cos(a), 28 + 13 * math.sin(a))], BLACK, 2.0)
    p.ball(12, 19, 30, 37, (140, 140, 150), (0, 0, 0))
    p.rect(15.5, 22.5, 18.5, 25.5, WHITE, None)
    return p.im


def setup(N, ow):
    """Setup and Add/Remove Programs: a software box with a disc coming out"""
    p = Pen(N, ow)
    p.ellipse(18, 2, 44, 28, (220, 224, 236))
    p.arc(20, 4, 42, 26, 200, 300, (255, 130, 200), 1.4)
    p.arc(22, 6, 40, 24, 210, 310, (120, 220, 255), 1.4)
    p.ellipse(28, 12, 34, 18, WHITE)
    p.box(4, 18, 30, 26, 8, _shade((40, 90, 200)))
    p.poly([(4, 18), (34, 18), (34, 26), (4, 26)], (255, 200, 30))
    p.ball(10, 28, 22, 40, (255, 255, 255), (150, 170, 220))
    return p.im


def msg(N, ow, kind):
    p = Pen(N, ow)
    if kind == 'error':
        p.ball(4, 4, 44, 44, (255, 110, 90), (170, 0, 0))
        p.line([(15, 15), (33, 33)], WHITE, 3.6)
        p.line([(33, 15), (15, 33)], WHITE, 3.6)
    elif kind == 'warn':
        p.grad([(24, 3), (46, 43), (2, 43)], (255, 250, 120), (240, 190, 0))
        p.rect(22, 15, 26, 32, BLACK, None)
        p.rect(22, 35, 26, 39, BLACK, None)
    else:
        p.poly([(8, 31), (5, 44), (17, 36)], WHITE)
        p.ellipse(3, 3, 45, 37, WHITE)
        p.poly([(8.5, 31), (17, 35.5), (10, 28)], WHITE, None)
        if kind == 'info':
            p.ellipse(21, 7, 27, 13, (0, 0, 220), None)
            p.rect(21, 16, 27, 32, (0, 0, 220), None)
            p.rect(18, 16, 22, 18.5, (0, 0, 220), None)
            p.rect(18, 29.5, 30, 32, (0, 0, 220), None)
        else:
            p.text(14, 7, '?', (0, 0, 220), 3.2)
    return p.im


# -- the applets that had no icon of their own
def keyboard(N, ow):
    p = Pen(N, ow)
    p.box(3, 22, 38, 16, 12, BEIGE)
    for r in range(3):
        for c in range(8):
            x, y = 5 + c * 4.3 + r * 0.9, 24.5 + r * 4.2
            p.rect(x, y, x + 3.3, y + 3.2, (250, 250, 246))
    p.rect(11, 37, 31, 38.5, (250, 250, 246), None)
    p.line([(26, 13), (24, 6), (32, 3)], BLACK, 1.0)
    return p.im


def fonts(N, ow):
    p = Pen(N, ow)
    p.im.alpha_composite(folder(N, ow))
    p.rect(18, 18, 44, 44, WHITE)
    p.text(20, 21, 'A', (0, 0, 160), 2.5)
    p.text(34, 33, 'a', (200, 0, 0), 1.3)
    return p.im


def printer(N, ow):
    p = Pen(N, ow)
    p.poly([(14, 4), (32, 4), (34, 16), (12, 16)], WHITE)                    # paper going in
    p.box(4, 18, 34, 16, 10, BEIGE)
    p.rect(8, 22, 30, 24, (60, 60, 60), None)
    p.rect(32, 21, 35, 23, (40, 200, 60), None)
    p.poly([(8, 33), (34, 33), (36, 45), (6, 45)], WHITE)                    # and coming out
    for k in range(3): p.line([(10, 37 + k * 2.6), (30 - k * 3, 37 + k * 2.6)], (60, 60, 140), 0.8)
    return p.im


def gamectl(N, ow):
    p = Pen(N, ow)
    p.box(5, 30, 32, 10, 10, _shade((60, 60, 70)))
    p.ellipse(13, 32, 25, 37, (30, 30, 30))
    p.line([(19, 34), (24, 10)], (40, 40, 40), 3.0)
    p.ball(17, 2, 31, 16, (255, 120, 120), (170, 0, 0))
    p.ellipse(28, 31, 32, 34, (230, 40, 40))
    p.ellipse(33, 29.5, 37, 32.5, (40, 160, 255))
    return p.im


def hardware(N, ow):
    """Add/Remove Hardware: an expansion card with chips and a gold edge"""
    p = Pen(N, ow)
    p.poly([(4, 14), (40, 6), (44, 30), (8, 38)], (0, 130, 70))
    for k in range(9): p.poly([(11 + k * 3.2, 35.6 - k * 0.7), (13 + k * 3.2, 35.2 - k * 0.7), (13.5 + k * 3.2, 38 - k * 0.7), (11.5 + k * 3.2, 38.4 - k * 0.7)], (255, 200, 40), None)
    p.poly([(10, 16), (22, 13.5), (24, 23), (12, 25.5)], (30, 30, 30))
    p.poly([(26, 13), (35, 11), (36, 17), (27, 19)], (30, 30, 30))
    p.poly([(28, 21), (36, 19.5), (37, 24), (29, 25.5)], (200, 200, 210))
    p.rect(40, 2, 44, 14, (200, 200, 210))
    p.ball(32, 30, 46, 44, (140, 240, 140), (0, 140, 0))
    p.line([(35.5, 37), (42.5, 37)], WHITE, 1.6)
    p.line([(39, 33.5), (39, 40.5)], WHITE, 1.6)
    return p.im


def mail(N, ow):
    p = Pen(N, ow)
    p.poly([(3, 12), (45, 12), (45, 40), (3, 40)], WHITE)
    p.poly([(3, 40), (20, 26), (28, 26), (45, 40)], (236, 236, 236))
    p.poly([(3, 12), (24, 29), (45, 12)], (250, 250, 250))
    p.rect(35, 15, 42, 22, (230, 60, 40))
    p.rect(36.3, 16.3, 40.7, 20.7, (255, 200, 60), None)
    return p.im


def themes(N, ow):
    """Desktop Themes: three wallpapers fanned out, each its own colours"""
    p = Pen(N, ow)
    for k, (c0, c1) in enumerate((((255, 120, 200), (90, 0, 140)), ((120, 220, 255), (0, 60, 140)), ((140, 230, 100), (0, 100, 40)))):
        x, y = 4 + k * 8, 4 + k * 9
        p.grad([(x, y), (x + 28, y), (x + 28, y + 22), (x, y + 22)], c0, c1)
        if k == 2:
            p.poly([(x, y + 22), (x + 9, y + 12), (x + 15, y + 18), (x + 20, y + 13), (x + 28, y + 22)], (240, 240, 200), None)
            p.ellipse(x + 19, y + 3, x + 24, y + 8, (255, 230, 60), None)
            p.rect(x, y, x + 28, y + 22, (200, 200, 200) and None)
            p.rect(x, y, x + 28, y + 22, None)
    return p.im


def system(N, ow):
    p = Pen(N, ow)
    p.im.alpha_composite(computer(N, ow))
    p.ball(28, 26, 46, 44, (140, 190, 255), (0, 40, 170))
    p.text(34.5, 29, 'i', WHITE, 1.5)
    return p.im


# name -> drawing; the names are the files' (SYSTEM32\ICONS\<NAME>.AIM)
ICONS = {
    'PC': computer, 'FOLDER': folder, 'FDOCS': f_documents, 'FDESK': f_desktop, 'FDOWN': f_downloads, 'FMUSIC': f_music,
    'FPICS': f_pictures, 'FVIDS': f_videos, 'DOC': document, 'TXT': lambda N, ow: document(N, ow, True), 'NOTE': notepad,
    'CMD': cmd, 'HDD': hdd, 'CD': cd, 'FLOPPY': floppy_drive, 'USBDRV': usb, 'ZIP': zipf, 'GARBAGE': garbage,
    'GARBFULL': lambda N, ow: garbage(N, ow, True), 'SPEAKER': speaker, 'COPY': copyi, 'DISPLAY': display, 'SCRSAVE': scrsave,
    'TASKBAR': taskbar, 'PALETTE': palette, 'PICTURE': picture, 'CPANEL': cpanel, 'TASKMGR': taskmgr, 'USERS': users,
    'SHIELD': shield, 'PAINT': paint, 'CARDS': cards, 'MEDIA': media, 'PINBALL': pinball, 'PHOTOS': photos,
    'BROWSER': browser, 'NETWORK': network, 'ADMIN': admin, 'EVENTS': events, 'SECURE': security, 'SERVER': server,
    'SYSADMIN': sysadmin, 'CONNECT': connect, 'MEDIACTR': mediacenter, 'MOUSE': mouse, 'VPC': vpc, 'DATETIME': datetime,
    'EASE': ease, 'POS': pos, 'RDP': rdp, 'INVENT': inventory, 'POLICY': policy, 'CLASS': classroom, 'MINE': mine,
    'SETUP': setup, 'KEYBD': keyboard, 'FONTS': fonts, 'PRINTER': printer, 'GAMECTL': gamectl, 'HARDWR': hardware,
    'MAIL': mail, 'THEMES': themes, 'SYSTEM': system, 'FOLDOPT': f_options,
    'MBERROR': lambda N, ow: msg(N, ow, 'error'), 'MBWARN': lambda N, ow: msg(N, ow, 'warn'),
    'MBINFO': lambda N, ow: msg(N, ow, 'info'), 'MBQUEST': lambda N, ow: msg(N, ow, 'question'),
}


def draw(name, size):
    """the icon drawn for showing at size pixels (its outlines a pixel wide there, or a little more when tiny)"""
    N = size * 4
    ow = 4 * (1.0 if size >= 32 else 0.7)
    return ICONS[name](N, ow)
