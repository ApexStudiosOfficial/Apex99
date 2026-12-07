"""iconsets.py - ApexOS's icons in each era's style (Milestone 29).

Every icon ApexOS (and Apex Office and Apex Plus) draws is also written in five more styles,
next to it in ICONS\\<SET>\\, so the icons can follow the theme or be picked in Personalize:

    CLASSIC  the 9x look: chunky pixels, the 20-colour system palette, hard edges
    LUNA     the XP look: bright, saturated colours, a dark outline and a soft shadow
    AERO     the Vista/7 look: richer colour and a glassy shine over the top
    M8       the Windows 8 look: flat areas of colour, no shading or shadow
    M10      the Windows 10 look: flat, lighter colours with a thin crisp outline

The base icons (ICONS\\*.AIM) are the Fluent set. Each style is made from the same drawing,
so every icon has all six.
"""
import os
import numpy as np
from PIL import Image, ImageFilter

SETS = ('W2K', 'W2K16')             # Apex99: Windows 2000's look, in 256 colours and in 16

# the 9x era's 256-colour palette: the 6 x 6 x 6 colour cube and the system greys
_PAL = np.array([(r, g, b) for r in range(0, 256, 51) for g in range(0, 256, 51) for b in range(0, 256, 51)] +
                [(192, 192, 192), (128, 128, 128), (160, 160, 164), (192, 220, 192), (166, 202, 240), (255, 251, 240)], np.float32) / 255


def _arr(im):
    return np.asarray(im.convert('RGBA')).astype(np.float32) / 255


def _resize(arr, size, nearest=False):
    """premultiplied resize of a straight-alpha float array"""
    pm = arr.copy()
    pm[..., :3] *= pm[..., 3:4]
    im = Image.fromarray((np.clip(pm, 0, 1) * 255 + 0.5).astype(np.uint8), 'RGBA')
    im = im.resize((size, size), Image.NEAREST if nearest else Image.LANCZOS)
    pm = np.asarray(im).astype(np.float32) / 255
    a = pm[..., 3:4]
    out = pm.copy()
    out[..., :3] = np.where(a > 0, pm[..., :3] / np.maximum(a, 1e-6), 0)
    return np.clip(out, 0, 1)


def _sat(rgb, k, bright=1.0):
    g = (rgb * np.array([0.30, 0.59, 0.11], np.float32)).sum(-1, keepdims=True)
    return np.clip((g + (rgb - g) * k) * bright, 0, 1)


def _outline(arr, color_k=0.45, width=1):
    """a dark line round the shape: its own colours, darkened, where the alpha just ends"""
    a = arr[..., 3]
    m = Image.fromarray((a * 255).astype(np.uint8)).filter(ImageFilter.MaxFilter(2 * width + 1))
    grown = np.asarray(m).astype(np.float32) / 255
    ring = np.clip(grown - a, 0, 1)
    rgb = Image.fromarray((arr[..., :3] * 255).astype(np.uint8)).filter(ImageFilter.MaxFilter(2 * width + 1))
    dark = np.asarray(rgb).astype(np.float32) / 255 * color_k
    out = arr.copy()
    out[..., :3] = arr[..., :3] * a[..., None] + dark * ring[..., None]
    out[..., 3] = np.clip(a + ring, 0, 1)
    out[..., :3] /= np.maximum(out[..., 3:4], 1e-6)
    return np.clip(out, 0, 1)


def _shadow(arr, dx, dy, blur, alpha):
    a = arr[..., 3]
    sh = Image.fromarray((a * 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(blur))
    s = np.roll(np.roll(np.asarray(sh).astype(np.float32) / 255 * alpha, dy, 0), dx, 1)
    out = arr.copy()
    oa = a + s * (1 - a)
    out[..., :3] = arr[..., :3] * (a / np.maximum(oa, 1e-6))[..., None]
    out[..., 3] = oa
    return np.clip(out, 0, 1)


def _flat(arr, colors, smooth):
    """flat areas of colour: the picture cut down to a few colours, no shading; hard edges"""
    a = (arr[..., 3] > 0.55)
    rgb = arr[..., :3].copy()
    if a.any():
        rgb[~a] = rgb[a].mean(0)                      # the outside doesn't take up a colour
    im = Image.fromarray((rgb * 255).astype(np.uint8))
    if smooth > 1: im = im.filter(ImageFilter.MedianFilter(smooth))
    q = im.quantize(colors=colors, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE).convert('RGB')
    out = arr.copy()
    out[..., :3] = np.asarray(q).astype(np.float32) / 255
    out[..., 3] = a.astype(np.float32)
    return out


_VGA16 = np.array([(0, 0, 0), (128, 0, 0), (0, 128, 0), (128, 128, 0), (0, 0, 128), (128, 0, 128), (0, 128, 128), (192, 192, 192),
                   (128, 128, 128), (255, 0, 0), (0, 255, 0), (255, 255, 0), (0, 0, 255), (255, 0, 255), (0, 255, 255), (255, 255, 255)],
                  np.float32) / 255
# Apex99's 256: the colour cube, the 16, Apex99's own colours and greys (apexwin/depth.c's palette)
_HALF = np.concatenate([np.array([(r, g, b) for r in range(0, 256, 51) for g in range(0, 256, 51) for b in range(0, 256, 51)], np.float32) / 255,
                        _VGA16,
                        np.array([(212, 208, 200), (58, 110, 165), (10, 36, 106), (166, 202, 240), (64, 64, 64), (236, 233, 216),
                                  (240, 240, 240), (16, 48, 160), (240, 190, 60)], np.float32) / 255,
                        np.array([(v, v, v) for v in (np.arange(1, 22) * 255 // 25)], np.float32) / 255])
_BAYER = np.array([[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]], np.float32) / 16 - 0.47


NATIVE = False     # the drawing is Apex99's own (w2kicons.py): already outlined, so no edge or shadow added


def _w2k(arr, size, pal, dither):
    """Windows 2000's icons: soft shading kept, a little more colour, a crisp dark edge, the shape
       cut out (no half-see-through edge), every pixel one of the palette's colours"""
    a = arr.copy()
    if not NATIVE: a[..., :3] = _sat(a[..., :3], 1.12, 1.02)
    a = _resize(a, size)
    a = _outline(a, 0.32, 1) if size > 16 and not NATIVE else a
    a = _shadow(a, 1, 1, 0.6, 0.35) if size > 16 and not NATIVE else a
    alpha = (a[..., 3] > 0.5).astype(np.float32)
    rgb = a[..., :3]
    if dither:
        h, w = rgb.shape[:2]
        t = np.tile(_BAYER, (h // 4 + 1, w // 4 + 1))[:h, :w][..., None] * dither
        rgb = np.clip(rgb + t, 0, 1)
    d = ((rgb[:, :, None, :] - pal[None, None, :, :]) ** 2 * np.array([3, 4, 2], np.float32)).sum(-1)
    rgb = pal[d.argmin(-1)]
    return np.concatenate([rgb, alpha[..., None]], -1)


def variant(im, set_name, size):
    """the icon (a PIL RGBA picture, any size) in a style, as a straight-alpha float array at size"""
    arr = _arr(im)
    if set_name == 'W2K':
        return _w2k(arr, size, _HALF, 0)          # 256 colours: never dithered
    if set_name == 'W2K16':
        return _w2k(arr, size, _VGA16, 0.28 if size > 16 else 0.1)
    if set_name == 'CLASSIC':
        # draw it small, in the system palette with hard edges, then make each pixel a square
        grid = 16 if size <= 16 else 24 if size < 40 else 32 if size < 64 else size // 2
        small = _resize(arr, grid)
        a = (small[..., 3] > 0.5).astype(np.float32)
        rgb = small[..., :3]
        d = ((rgb[:, :, None, :] - _PAL[None, None, :, :]) ** 2).sum(-1)
        rgb = _PAL[d.argmin(-1)]
        out = np.concatenate([rgb, a[..., None]], -1)
        return _resize(out, size, nearest=True) if grid != size else out
    if set_name == 'LUNA':
        a = arr.copy()
        a[..., :3] = _sat(a[..., :3], 1.45, 1.05)
        a = _resize(a, size)
        a = _outline(a, 0.42, 1)
        return _shadow(a, 1, 1, 1.0 if size <= 16 else 1.5, 0.45)
    if set_name == 'AERO':
        a = arr.copy()
        a[..., :3] = _sat(a[..., :3], 1.2, 1.02)
        h = a.shape[0]
        y = np.linspace(0, 1, h, dtype=np.float32)[:, None]
        gloss = np.clip((0.5 - y) / 0.5, 0, 1) ** 1.1 * 0.55
        a[..., :3] = a[..., :3] * (1 - gloss[..., None]) + gloss[..., None]
        a = _resize(a, size)
        return _shadow(a, 0, 1, 2.0 if size > 16 else 0.8, 0.35)
    if set_name == 'M8':
        a = arr.copy()
        a[..., :3] = _sat(a[..., :3], 1.35)
        return _flat(_resize(a, size), 7, 3 if size > 16 else 1)
    if set_name == 'M10':
        a = arr.copy()
        a[..., :3] = _sat(a[..., :3], 0.92, 1.08)
        f = _flat(_resize(a, size), 9, 3 if size > 16 else 1)
        return _outline(f, 0.55, 1) if size > 16 else f
    raise ValueError(set_name)


def write_variants(im, size, out, save_apxi):
    """next to out (...\\NAME.AIM): ...\\ICONS\\<SET>\\NAME.AIM, or <SET>\\NAME.AIM when out is in ICONS"""
    folder, leaf = os.path.split(out)
    base = folder if os.path.basename(folder).upper() == 'ICONS' else os.path.join(folder, 'ICONS')
    for s in SETS:
        d = os.path.join(base, s)
        os.makedirs(d, exist_ok=True)
        save_apxi(variant(im, s, size), os.path.join(d, leaf))
