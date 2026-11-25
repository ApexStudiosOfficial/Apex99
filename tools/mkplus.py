#!/usr/bin/env python3
"""mkplus.py - the Apex Plus disc's other files (Milestone 28): Setup's and the games' icons,
the seven themes' pictures and Personalize thumbnails, and the README.

    mkplus.py <disc folder>

    ICONS\\    SETUP, PRODUCT and each game's icon (48x48 and 16x16 .AIM)
    THEMES\\   AQUA, LIQUID, PLEX, SLATE, JADE (.JPG, 1920x1080) and a thumbnail for every
              theme (.AIM, 160x120), the two Classic ones included (they have no picture)

The programs (SETUP.EXE, PLUS\\*.EXE, PLUS64\\*.EXE) are put there by make. Everything here is
drawn by this script, except the Cows' backgrounds, which come from assets/plus when there.
"""
import sys, os
import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mkassets
from mkassets import _finish_icon, _grad_fill, _shadow, save_apxi
mkassets.ICON_SETS = True      # each era's style too (Milestone 29)
from PIL import Image, ImageDraw, ImageFilter

out = sys.argv[1]
icons = os.path.join(out, 'ICONS')
themes = os.path.join(out, 'THEMES')
os.makedirs(icons, exist_ok=True)
os.makedirs(themes, exist_ok=True)
N = 256
s = N / 48


def tile(c0, c1):
    """a rounded glossy tile, the base of the icons"""
    im = Image.new('RGBA', (N, N), (0, 0, 0, 0))
    t = Image.new('L', (N, N), 0)
    ImageDraw.Draw(t).rounded_rectangle([5*s, 5*s, 43*s, 43*s], radius=9*s, fill=255)
    im = Image.alpha_composite(im, _shadow(t, N, (0, int(1.4*s)), int(1.8*s), 110))
    im = Image.alpha_composite(im, _grad_fill(N, (0, 5*s, N, 43*s), c0, c1, t))
    gl = Image.new('L', (N, N), 0)
    ImageDraw.Draw(gl).rounded_rectangle([7*s, 6*s, 41*s, 22*s], radius=8*s, fill=70)
    im = Image.alpha_composite(im, Image.merge('RGBA', (Image.new('L', (N, N), 255),) * 3 + (gl,)))
    return im


def card(d, x, y, w, h, fill=(255, 255, 255, 255)):
    d.rounded_rectangle([x, y, x + w, y + h], radius=2.5*s, fill=fill, outline=(70, 80, 100, 255), width=max(1, int(0.6*s)))


def heart(d, cx, cy, r, col):
    d.ellipse([cx - r, cy - r * 0.9, cx, cy + r * 0.1], fill=col)
    d.ellipse([cx, cy - r * 0.9, cx + r, cy + r * 0.1], fill=col)
    d.polygon([(cx - r * 0.97, cy - r * 0.25), (cx + r * 0.97, cy - r * 0.25), (cx, cy + r * 1.05)], fill=col)


def spade(d, cx, cy, r, col):
    d.ellipse([cx - r, cy - r * 0.1, cx, cy + r * 0.9], fill=col)
    d.ellipse([cx, cy - r * 0.1, cx + r, cy + r * 0.9], fill=col)
    d.polygon([(cx - r * 0.97, cy + r * 0.25), (cx + r * 0.97, cy + r * 0.25), (cx, cy - r * 1.05)], fill=col)
    d.polygon([(cx, cy + r * 0.4), (cx - r * 0.45, cy + r * 1.2), (cx + r * 0.45, cy + r * 1.2)], fill=col)


def icon_setup():
    im = tile((120, 110, 250, 255), (60, 40, 170, 255))
    d = ImageDraw.Draw(im)
    W = (255, 255, 255, 255)
    d.rounded_rectangle([21*s, 12*s, 27*s, 36*s], radius=2*s, fill=W)
    d.rounded_rectangle([12*s, 21*s, 36*s, 27*s], radius=2*s, fill=W)
    d.ellipse([31*s, 9*s, 39*s, 17*s], fill=(255, 220, 90, 255))       # a little star of light
    return im


def icon_war():
    im = Image.new('RGBA', (N, N), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    back = Image.new('RGBA', (N, N), (0, 0, 0, 0))
    db = ImageDraw.Draw(back)
    card(db, 6*s, 9*s, 20*s, 28*s, (40, 100, 200, 255))
    db.rectangle([9*s, 12*s, 23*s, 34*s], outline=(255, 255, 255, 140), width=int(0.7*s))
    im.alpha_composite(back.rotate(12, center=(16*s, 23*s), resample=Image.BICUBIC))
    front = Image.new('RGBA', (N, N), (0, 0, 0, 0))
    df = ImageDraw.Draw(front)
    card(df, 21*s, 10*s, 20*s, 28*s)
    spade(df, 31*s, 22*s, 5*s, (20, 20, 24, 255))
    im.alpha_composite(front.rotate(-10, center=(31*s, 24*s), resample=Image.BICUBIC))
    d = ImageDraw.Draw(im)
    # two swords crossed in front
    for a, b in (((8*s, 42*s), (40*s, 14*s)), ((40*s, 42*s), (8*s, 14*s))):
        d.line([a, b], fill=(60, 60, 70, 255), width=int(3.2*s))
        d.line([a, b], fill=(220, 226, 236, 255), width=int(1.8*s))
    for x in (8*s, 40*s):
        d.ellipse([x - 2.5*s, 40*s, x + 2.5*s, 45*s], fill=(200, 150, 40, 255))
    return im


def icon_reversi():
    im = tile((70, 170, 90, 255), (20, 100, 50, 255))
    d = ImageDraw.Draw(im)
    for i in range(1, 3):
        d.line([(5*s + i * 38*s / 3, 7*s), (5*s + i * 38*s / 3, 41*s)], fill=(10, 60, 30, 160), width=int(0.6*s))
        d.line([(7*s, 5*s + i * 38*s / 3), (41*s, 5*s + i * 38*s / 3)], fill=(10, 60, 30, 160), width=int(0.6*s))
    for (cx, cy, white) in ((18.5, 18.5, False), (29.5, 18.5, True), (18.5, 29.5, True), (29.5, 29.5, False)):
        r = 4.6*s
        d.ellipse([cx*s - r, cy*s - r + 0.8*s, cx*s + r, cy*s + r + 0.8*s], fill=(0, 30, 10, 120))
        d.ellipse([cx*s - r, cy*s - r, cx*s + r, cy*s + r], fill=(245, 245, 240, 255) if white else (24, 24, 28, 255))
        d.ellipse([cx*s - r*0.55, cy*s - r*0.75, cx*s + r*0.2, cy*s - r*0.2], fill=(255, 255, 255, 90 if white else 60))
    return im


def icon_freecell():
    im = Image.new('RGBA', (N, N), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    # the four free cells
    for i in range(4):
        d.rounded_rectangle([(4 + i * 10.5)*s, 5*s, (12 + i * 10.5)*s, 16*s], radius=1.5*s, outline=(40, 110, 60, 255), width=int(0.8*s), fill=(210, 240, 215, 255))
    card(d, 9*s, 14*s, 18*s, 26*s)
    card(d, 19*s, 18*s, 18*s, 26*s)
    heart(d, 28*s, 31*s, 5*s, (210, 30, 40, 255))
    d.text((21.5*s, 19*s), "K", fill=(210, 30, 40, 255))
    return im


def icon_hearts():
    im = Image.new('RGBA', (N, N), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    rot = Image.new('RGBA', (N, N), (0, 0, 0, 0))
    card(ImageDraw.Draw(rot), 13*s, 7*s, 22*s, 32*s)
    im.alpha_composite(rot.rotate(14, center=(24*s, 23*s), resample=Image.BICUBIC))
    rot2 = Image.new('RGBA', (N, N), (0, 0, 0, 0))
    card(ImageDraw.Draw(rot2), 13*s, 8*s, 22*s, 32*s)
    im.alpha_composite(rot2.rotate(-8, center=(24*s, 24*s), resample=Image.BICUBIC))
    d = ImageDraw.Draw(im)
    heart(d, 24*s, 26*s, 9*s, (220, 34, 48, 255))
    d.ellipse([18*s, 19*s, 23*s, 23*s], fill=(255, 255, 255, 110))
    return im


def save_icon(im, name, small):
    _finish_icon(im, 48, os.path.join(icons, name + '.AIM'))
    _finish_icon(im, 16, os.path.join(icons, small + '.AIM'))


save_icon(icon_setup(), 'SETUP', 'SETUP16')
save_icon(icon_setup(), 'PRODUCT', 'PRODUC16')
save_icon(icon_war(), 'WAR', 'WAR16')
save_icon(icon_reversi(), 'REVERSI', 'REVERS16')
save_icon(icon_freecell(), 'FREECELL', 'FREECE16')
save_icon(icon_hearts(), 'HEARTS', 'HEARTS16')

# ---------------------------------------------------------------- the theme pictures
W, H = 1920, 1080
yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
u, v = xx / W, yy / H
rng = np.random.default_rng(28)


def grad(stops, t):
    t = np.clip(t, 0, 1)
    out = np.zeros(t.shape + (3,), np.float32)
    for i in range(len(stops) - 1):
        (a, ca), (b, cb) = stops[i], stops[i + 1]
        m = (t >= a) & (t <= b)
        k = ((t - a) / max(b - a, 1e-6))[..., None]
        out = np.where(m[..., None], np.array(ca) * (1 - k) + np.array(cb) * k, out)
    return out


def blur(img, r):
    im = Image.fromarray((np.clip(img, 0, 1) * 255).astype(np.uint8))
    return np.asarray(im.filter(ImageFilter.GaussianBlur(r))).astype(np.float32) / 255


def noise(scale, octaves=5, seed=0):
    """smooth value noise 0..1 (fractal), made by blurring random fields"""
    g = np.random.default_rng(seed)
    acc = np.zeros((H, W), np.float32)
    amp, tot = 1.0, 0.0
    for o in range(octaves):
        n = max(2, int(scale * 2 ** o))
        small = g.random((n * H // W + 2, n + 2)).astype(np.float32)
        im = Image.fromarray((small * 255).astype(np.uint8)).resize((W, H), Image.BICUBIC)
        acc += np.asarray(im).astype(np.float32) / 255 * amp
        tot += amp
        amp *= 0.5
    return acc / tot


def circle_mask(cx, cy, r):
    return np.clip(r - np.hypot(xx - cx, yy - cy), 0, 1.5) / 1.5


def bubble(img, cx, cy, r, tint=(1, 1, 1), strength=1.0):
    """a glossy bubble: a clear body, a bright rim, a highlight up and to the left"""
    d = np.hypot(xx - cx, yy - cy) / r
    body = np.clip(1 - d, 0, 1) > 0
    rim = np.exp(-((d - 0.96) / 0.05) ** 2) * (d < 1.05)
    inner = np.clip(d, 0, 1) ** 4 * body * 0.35
    hl = np.exp(-(((xx - (cx - r * 0.38)) / (r * 0.28)) ** 2 + ((yy - (cy - r * 0.42)) / (r * 0.18)) ** 2)) * body
    a = np.clip((rim * 0.7 + inner + hl * 0.9) * strength, 0, 1)[..., None]
    return img * (1 - a) + np.array(tint, np.float32) * a


def save_jpg(img, name):
    img = np.clip(img + rng.uniform(-0.5, 0.5, img.shape).astype(np.float32) / 255, 0, 1)
    Image.fromarray((img * 255 + 0.5).astype(np.uint8)).save(os.path.join(themes, name + '.JPG'), quality=90, optimize=True)


def aqua():
    """Helvetica Aqua Aero: clear aqua water under a bright sky, glossy bubbles, white light"""
    img = grad([(0, (0.62, 0.90, 1.0)), (0.42, (0.20, 0.72, 0.95)), (0.70, (0.03, 0.46, 0.80)), (1, (0.01, 0.20, 0.48))], v)
    # soft rays of light from the surface
    ang = np.arctan2(xx - 760, yy + 400)
    rays = (np.sin(ang * 38) * 0.5 + 0.5) * (np.sin(ang * 17 + 1.3) * 0.5 + 0.5)
    img += (rays * np.clip(1 - v * 1.3, 0, 1) * 0.10)[..., None]
    # two white swooshes of light
    for (a, b, c0, w, k) in ((0.62, -0.30, 0.10, 0.030, 0.9), (0.55, -0.22, 0.23, 0.018, 0.6)):
        y0 = a + b * (u - 0.5) + c0 * np.sin(u * 3.2 + 0.4)
        band = np.exp(-((v - y0) / w) ** 2) * k
        img = img * (1 - band[..., None] * 0.8) + band[..., None] * 0.8
    img = blur(img, 1.2)
    for (cx, cy, r) in ((1450, 330, 150), (1640, 560, 80), (1290, 610, 55), (1720, 250, 42), (420, 760, 95), (300, 600, 38),
                        (560, 880, 30), (1530, 820, 34), (980, 200, 26), (1120, 420, 18), (760, 330, 22)):
        img = bubble(img, cx, cy, r, (0.95, 1.0, 1.0))
    return img


def liquid():
    """Liquid Glass's: big soft colour fields with crisp rings and lines, so the glass has something to bend"""
    img = grad([(0, (0.98, 0.78, 0.62)), (0.45, (0.80, 0.70, 0.98)), (1, (0.30, 0.48, 0.95))], u * 0.6 + v * 0.4)
    for (cx, cy, r, col) in ((0.25, 0.30, 0.38, (1.0, 0.55, 0.45)), (0.78, 0.25, 0.32, (0.45, 0.80, 1.0)),
                             (0.62, 0.78, 0.42, (0.55, 0.40, 0.95)), (0.15, 0.85, 0.28, (1.0, 0.85, 0.40))):
        m = np.exp(-(((u - cx) * 1.78) ** 2 + (v - cy) ** 2) / (r * r * 0.5))
        img = img * (1 - m[..., None] * 0.8) + np.array(col) * m[..., None] * 0.8
    img = blur(img, 6)
    # crisp rings and thin lines
    for (cx, cy, r, w) in ((1180, 520, 330, 3.0), (1180, 520, 250, 2.0), (520, 360, 190, 2.5), (1600, 840, 140, 2.0)):
        ring = np.exp(-((np.hypot(xx - cx, yy - cy) - r) / w) ** 2)
        img = img * (1 - ring[..., None] * 0.55) + ring[..., None] * 0.55
    for k in range(9):
        y0 = 120 + k * 110
        line = np.exp(-((yy - y0 - 0.18 * (xx - 960)) / 1.2) ** 2) * 0.22
        img = img * (1 - line[..., None]) + line[..., None]
    return img


def plex():
    """Cow Plex: near black, with ribbons of cool aqua light low across it"""
    img = grad([(0, (0.05, 0.06, 0.08)), (0.6, (0.03, 0.04, 0.05)), (1, (0.02, 0.03, 0.04))], v)
    for (a, amp, f, ph, w, col, k) in ((0.70, 0.08, 2.2, 0.3, 0.020, (0.0, 0.75, 0.95), 0.9), (0.74, 0.10, 1.7, 1.4, 0.035, (0.1, 0.55, 0.85), 0.6),
                                        (0.66, 0.06, 2.9, 2.2, 0.012, (0.6, 0.95, 1.0), 0.8), (0.80, 0.05, 1.3, 0.8, 0.06, (0.0, 0.35, 0.55), 0.5)):
        y0 = a + amp * np.sin(u * f * np.pi + ph)
        band = np.exp(-((v - y0) / w) ** 2) * k * np.clip(0.2 + u * 1.1, 0, 1)
        glow = np.exp(-((v - y0) / (w * 6)) ** 2) * k * 0.25
        img += (band + glow)[..., None] * np.array(col)
    g = noise(40, 2, 9)
    img += ((g > 0.83) * (rng.random((H, W)) > 0.995))[..., None] * 0.5     # a few faint stars
    vig = 1 - 0.5 * np.clip(np.hypot(u - 0.5, v - 0.55) - 0.2, 0, 1)
    return img * vig[..., None]


def slate():
    """Cow Slate: blue-grey stone in layers, split along its grain, lit from above"""
    n = noise(3, 6, 5)
    t = v * 7 + n * 2.6 + u * 0.7
    band = np.floor(t)
    frac = t - band
    tone = (np.sin(band * 12.9898) * 43758.5453) % 1.0                      # each layer its own shade
    base = grad([(0, (0.52, 0.57, 0.65)), (1, (0.24, 0.27, 0.33))], v * 0.75 + n * 0.35)
    img = base * (0.86 + 0.16 * tone[..., None])
    img *= (1 - 0.35 * np.exp(-(frac / 0.012) ** 2))[..., None]                # the split between layers
    img += (0.10 * np.exp(-((frac - 0.03) / 0.02) ** 2))[..., None]            # its lit edge
    grain = blur(np.repeat(rng.random((H, W)).astype(np.float32)[..., None], 3, 2), 0.7)[..., 0]
    img *= (0.95 + 0.10 * grain)[..., None]
    light = np.exp(-(((u - 0.35) * 1.4) ** 2 + ((v - 0.2) * 1.8) ** 2)) * 0.16
    return img + light[..., None]


def jade():
    """Cow Jade: polished green stone with pale veins and a soft shine"""
    n = noise(2.5, 6, 11)
    m = noise(2, 3, 12)
    img = grad([(0, (0.10, 0.36, 0.28)), (0.5, (0.22, 0.58, 0.45)), (1, (0.55, 0.82, 0.68))], n * 1.1 - 0.05)
    vein = np.clip(1 - np.abs(np.sin((u * 3.0 + v * 1.6 + m * 1.8) * np.pi)) * 7, 0, 1) ** 2   # marbled streaks
    vein = blur(np.repeat(vein[..., None], 3, 2), 3)[..., 0]
    img = img * (1 - vein[..., None] * 0.28) + np.array([0.80, 0.95, 0.86]) * vein[..., None] * 0.28
    img = blur(img, 1.5)
    shine = np.exp(-(((u - 0.62) * 1.3) ** 2 + ((v - 0.28) * 2.2) ** 2)) * 0.22
    return img + shine[..., None]


def supplied(name, fallback):
    """a background supplied for the theme (assets/plus/NAME.JPG, Milestone 38: the Cows'), cropped
    to fill 1920x1080; without one, the drawn picture"""
    p = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'assets', 'plus', name + '.JPG')
    if not os.path.exists(p):
        return fallback()
    im = Image.open(p).convert('RGB')
    k = max(W / im.width, H / im.height)
    im = im.resize((round(im.width * k), round(im.height * k)), Image.LANCZOS)
    l, t = (im.width - W) // 2, (im.height - H) // 2
    return np.asarray(im.crop((l, t, l + W, t + H))).astype(np.float32) / 255


def needed():
    raise SystemExit('mkplus: a theme picture is missing from assets/plus')


pictures = {'AQUA': aqua(), 'LIQUID': liquid(), 'PLEX': supplied('PLEX', plex), 'SLATE': supplied('SLATE', slate), 'JADE': supplied('JADE', jade)}
# Milestone 39: the user's own backgrounds for the new themes
for name in ('TECHNO', 'DORFIC', 'DARKAERO', 'FOURCOL', 'GLASSCOR', 'VECTOR'):
    pictures[name] = supplied(name, needed)
for name, img in pictures.items():
    save_jpg(img, name)


# ---------------------------------------------------------------- thumbnails (a little window on the desktop)
def thumb(name, desk, title, body=(1, 1, 1), frame=None, rounded=True, outline=(0.2, 0.25, 0.3)):
    TW, TH = 160, 120
    if isinstance(desk, np.ndarray):
        im = Image.fromarray((np.clip(desk, 0, 1) * 255).astype(np.uint8)).resize((TW, TH), Image.LANCZOS)
    else:
        im = Image.new('RGB', (TW, TH), tuple(int(c * 255) for c in desk))
    im = im.convert('RGBA')
    d = ImageDraw.Draw(im)
    f = tuple(int(c * 255) for c in (frame or title))
    t = tuple(int(c * 255) for c in title)
    ol = tuple(int(c * 255) for c in outline)
    box = [30, 22, 132, 96]
    d.rounded_rectangle(box, radius=5 if rounded else 0, fill=f + (235,), outline=ol + (255,))
    d.rounded_rectangle([box[0] + 1, box[1] + 1, box[2] - 1, box[1] + 13], radius=4 if rounded else 0, fill=t + (255,))
    d.rectangle([box[0] + 4, box[1] + 15, box[2] - 4, box[3] - 4], fill=tuple(int(c * 255) for c in body) + (255,), outline=ol + (255,))
    arr = np.asarray(im).astype(np.float32) / 255
    save_apxi(arr, os.path.join(themes, name + '.AIM'))


thumb('AQUA', pictures['AQUA'], (0.55, 0.85, 1.0), frame=(0.40, 0.75, 0.95))
thumb('LIQUID', pictures['LIQUID'], (0.94, 0.95, 0.98), frame=(0.90, 0.92, 0.96), outline=(1, 1, 1))
thumb('PLEX', pictures['PLEX'], (0.15, 0.36, 0.77), frame=(0.20, 0.43, 0.83), outline=(0.08, 0.20, 0.50))
thumb('SLATE', pictures['SLATE'], (0.87, 0.89, 0.91), frame=(0.17, 0.29, 0.61), outline=(0.21, 0.25, 0.24))
thumb('JADE', pictures['JADE'], (0.82, 0.84, 0.85), frame=(0.10, 0.11, 0.12), outline=(0.16, 0.63, 0.43))
thumb('Y2K', (0.227, 0.431, 0.647), (0.04, 0.14, 0.42), frame=(0.83, 0.82, 0.78), rounded=False, outline=(0.25, 0.25, 0.25))
dots = np.zeros((120, 160, 3), np.float32)
dots[:] = 0.67
dots[(np.add.outer(np.arange(120), np.arange(160)) % 2) == 1] = 1.0
thumb('EIGHTIES', dots, (0.0, 0.0, 0.67), frame=(1, 1, 1), rounded=False, outline=(0, 0, 0))
# Milestone 39
thumb('TECHNO', pictures['TECHNO'], (0.42, 0.80, 0.55), frame=(0.55, 0.86, 0.66), outline=(0.10, 0.40, 0.20))
thumb('DORFIC', pictures['DORFIC'], (0.96, 0.55, 0.10), frame=(0.98, 0.70, 0.25), outline=(0.50, 0.22, 0.02))
thumb('DARKAERO', pictures['DARKAERO'], (0.12, 0.20, 0.24), body=(0.16, 0.17, 0.19), frame=(0.18, 0.28, 0.32), outline=(0.30, 0.55, 0.60))
thumb('FOURCOL', pictures['FOURCOL'], (0.66, 0.24, 0.50), frame=(0.85, 0.45, 0.30), outline=(0.35, 0.10, 0.30))
thumb('GLASSCOR', pictures['GLASSCOR'], (0.88, 0.90, 0.94), frame=(0.80, 0.84, 0.90), outline=(0.40, 0.48, 0.60))
thumb('VECTOR', pictures['VECTOR'], (0.44, 0.70, 0.10), frame=(0.44, 0.70, 0.10), rounded=False, outline=(0.20, 0.36, 0.04))
check = np.zeros((120, 160, 3), np.float32)
check[(np.add.outer(np.arange(120), np.arange(160)) % 2) == 1] = 1.0
thumb('MAC84', check, (1, 1, 1), frame=(1, 1, 1), rounded=False, outline=(0, 0, 0))
thumb('MAC99', (0.40, 0.40, 0.80), (0.87, 0.87, 0.87), frame=(0.87, 0.87, 0.87), rounded=False, outline=(0.27, 0.27, 0.27))

# ---------------------------------------------------------------- the Metro 2015 sound scheme (Milestone 38)
import mkschemes, shutil
shutil.rmtree(os.path.join(out, 'SOUNDS'), ignore_errors=True)
mkschemes.make(out, ['METRO15'])
os.rename(os.path.join(out, 'METRO15'), os.path.join(out, 'SOUNDS'))

# ---------------------------------------------------------------- README
open(os.path.join(out, 'README.TXT'), 'w', newline='\r\n').write('''Apex Plus
=========

More for ApexOS (Milestone 28 or newer). To install it, open this disc in Computer and
double-click SETUP.EXE (you need to be an administrator).

  Themes        Fifteen new themes, each in its family in Personalize:
                  Aero        Helvetica Aqua Aero, Liquid Glass, Technozen, DORFic,
                              Dark Aero, Four Colors, Glass Core
                  Metro       Vectordelia
                  Classic     Classic Y2K, Classic 80s, 1984, 1999
                  Kid's Toy   Cow Plex, Cow Slate, Cow Jade
                and the Classic Y2K and Classic 80s boot screens
                and the Metro 2015 sound scheme, for Metro 2015's look

  Games         Reversi, FreeCell, Hearts and War, in the Start menu's Games folder

  Theme Creator     make your own themes (comes with ApexOS Ultimate)
  Apex Media Center your pictures, music and videos on the big screen
                    (comes with ApexOS Media Center and Ultimate)

Setup skips whatever your ApexOS already has: an edition that comes with Theme Creator
or Media Center won't get them twice, and running Setup again only adds what's missing.
Apex Plus isn't for ApexOS Server.

Remove it in Control Panel > Programs and Features.
''')
