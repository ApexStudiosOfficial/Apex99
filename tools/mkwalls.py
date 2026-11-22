#!/usr/bin/env python3
"""
mkwalls.py - wallpapers for the theme families added in Milestone 8
(written at 800x600; the shell scales them to the screen).

  BLOOMD / BLOOML   Fluent Dark / Light: a soft 3D bloom of glass petals
  METROL / METROD   Metro Light / Dark: flat colour with simple geometric shapes
  LUNAB / LUNAG / LUNAS   Kid's Toy Blue, Green and Silver: rolling hills under a big sky
  (Classic uses a plain teal desktop, no picture)
"""
import math
import numpy as np
from PIL import Image, ImageDraw, ImageFilter

W, H = 800, 600


def save(img, out):
    Image.fromarray((np.clip(img, 0, 1) * 255 + 0.5).astype(np.uint8), 'RGB').save(out, format='BMP')


def grad_v(stops):
    y = np.linspace(0, 1, H, dtype=np.float32)[:, None]
    img = np.zeros((H, W, 3), np.float32)
    for (a0, c0), (a1, c1) in zip(stops, stops[1:]):
        m = ((y >= a0) & (y <= a1))[:, 0]
        t = ((y[m] - a0) / max(a1 - a0, 1e-6))
        t = t * t * (3 - 2 * t)
        img[m] = (np.array(c0) * (1 - t) + np.array(c1) * t)[:, None, :]
    return img


def screen(base, add):
    return 1 - (1 - base) * (1 - np.clip(add, 0, 1))


def over(base, color, alpha):
    a = np.clip(alpha, 0, 1)[..., None]
    return base * (1 - a) + np.array(color, np.float32) * a


# ---------------------------------------------------------------- Fluent bloom
def bloom(dark):
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    if dark:
        img = grad_v([(0, (0.02, 0.04, 0.10)), (0.6, (0.03, 0.08, 0.20)), (1, (0.05, 0.10, 0.24))])
    else:
        img = grad_v([(0, (0.80, 0.88, 0.97)), (0.6, (0.88, 0.93, 0.99)), (1, (0.93, 0.96, 1.0))])
    cx, cy = W * 0.5, H * 0.62
    petals = 7
    for layer in range(3):                          # back to front
        for k in range(petals):
            ang = math.pi * (0.10 + 0.80 * (k + 0.5 * layer) / petals) + math.pi
            L = (370 - layer * 70) * (0.85 + 0.15 * math.sin(k * 1.7))
            wdt = 80 - layer * 12
            dx, dy = math.cos(ang), math.sin(ang)
            # coordinates along / across the petal
            px, py = xx - cx, yy - cy
            along = px * dx + py * dy
            across = -px * dy + py * dx
            t = along / L
            shape = (t > 0) & (t < 1)
            half = wdt * np.maximum(np.sin(np.clip(t, 0, 1) * math.pi), 0) ** 0.8
            inside = shape & (np.abs(across) < half)
            edge = np.clip((half - np.abs(across)) / 2.5, 0, 1) * shape
            shade = 0.45 + 0.55 * np.clip(t, 0, 1) - 0.25 * (across / np.maximum(half, 1)) * (1 if k % 2 else -1)
            base = np.array((0.05, 0.35, 0.95) if dark else (0.15, 0.50, 1.0), np.float32)
            hi = np.array((0.45, 0.80, 1.0) if dark else (0.60, 0.85, 1.0), np.float32)
            col = base[None, None, :] * (1 - shade[..., None]) + hi[None, None, :] * shade[..., None]
            a = edge * (0.55 + 0.15 * layer)
            img = img * (1 - a[..., None]) + col * a[..., None]
            # a bright rim along the petal edge
            rim = np.exp(-((half - np.abs(across)) / 3.0) ** 2) * inside * (0.35 if dark else 0.25)
            img = screen(img, rim[..., None] * np.array([0.7, 0.9, 1.0]))
    glow = np.exp(-(((xx - cx) / 160) ** 2 + ((yy - cy) / 110) ** 2))
    img = screen(img, glow[..., None] * np.array([0.25, 0.45, 0.9]) * (0.6 if dark else 0.35))
    return img


# ---------------------------------------------------------------- Metro
def metro(dark):
    if dark:
        img = grad_v([(0, (0.10, 0.07, 0.16)), (1, (0.13, 0.09, 0.20))])
        cols = [(0.55, 0.25, 0.75), (0.20, 0.55, 0.85), (0.95, 0.45, 0.20), (0.25, 0.70, 0.45)]
    else:
        img = grad_v([(0, (0.00, 0.55, 0.62)), (1, (0.00, 0.47, 0.55))])
        cols = [(1, 1, 1), (0.75, 0.95, 0.95), (0.95, 0.85, 0.30), (0.45, 0.85, 0.85)]
    im = Image.fromarray((img * 255).astype(np.uint8), 'RGB').convert('RGBA')
    layer = Image.new('RGBA', (W, H), (0, 0, 0, 0))
    d = ImageDraw.Draw(layer)
    # flat, overlapping shapes: big circles and long diagonal bands, like Windows 8 art
    rng = np.random.default_rng(8 if dark else 3)
    for i in range(7):
        c = cols[i % len(cols)]
        r = int(rng.uniform(60, 200)); x = int(rng.uniform(380, 820)); y = int(rng.uniform(-60, 520))
        d.ellipse([x - r, y - r, x + r, y + r], outline=tuple(int(v * 255) for v in c) + (150,), width=int(rng.uniform(6, 22)))
    for i in range(5):
        c = cols[(i + 1) % len(cols)]
        off = int(rng.uniform(-200, 500)); w = int(rng.uniform(10, 40))
        d.polygon([(off, H), (off + w, H), (off + w + 420, 0), (off + 420, 0)], fill=tuple(int(v * 255) for v in c) + (60,))
    im = Image.alpha_composite(im, layer)
    return np.asarray(im.convert('RGB')).astype(np.float32) / 255


# ---------------------------------------------------------------- Kid's Toy (Luna) hills
def hills(sky, cloud, hill1, hill2, seed):
    rng = np.random.default_rng(seed)
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    u, v = xx / W, yy / H
    img = grad_v(sky)
    for _ in range(18):                              # soft clouds
        cx, cy = rng.uniform(-0.1, 1.1), rng.uniform(0.05, 0.42)
        rx, ry = rng.uniform(0.06, 0.16), rng.uniform(0.025, 0.06)
        g = np.exp(-(((u - cx) / rx) ** 2 + ((v - cy) / ry) ** 2))
        img = screen(img, g[..., None] * np.array(cloud) * rng.uniform(0.35, 0.7))
    # the far hill and the big near hill, smooth and rounded
    far = 0.60 + 0.05 * np.sin(u * 5.0 + 1.2) + 0.03 * np.sin(u * 11 + 0.4)
    img = over(img, hill2[1], np.clip((v - far) * 200, 0, 1))
    img = img * (1 - np.clip((v - far) * 200, 0, 1)[..., None] * 0) + 0
    shade_far = np.clip((v - far) / 0.25, 0, 1)
    img = np.where((v > far)[..., None], np.array(hill2[0]) * (1 - shade_far[..., None]) + np.array(hill2[1]) * shade_far[..., None], img)
    near = 0.70 - 0.16 * np.exp(-((u - 0.35) / 0.42) ** 2) + 0.05 * np.sin(u * 3.1)
    shade = np.clip((v - near) / 0.35, 0, 1)
    light = np.clip(1 - np.abs(u - 0.35) * 1.4, 0, 1) * (1 - shade) * 0.35
    hillc = np.array(hill1[0]) * (1 - shade[..., None]) + np.array(hill1[1]) * shade[..., None]
    hillc = screen(hillc, light[..., None] * np.array([0.9, 1.0, 0.7]))
    img = np.where((v > near)[..., None], hillc, img)
    edge = np.exp(-((v - near) * 300) ** 2)        # anti-alias the horizon a little
    img = img * (1 - edge[..., None] * 0.3) + np.array(hill1[0]) * edge[..., None] * 0.3
    return img


def make_all(web):
    import os
    def p(n): return os.path.join(web, n + '.BMP')
    save(bloom(True), p('BLOOMD'))
    save(bloom(False), p('BLOOML'))
    save(metro(False), p('METROL'))
    save(metro(True), p('METROD'))
    save(hills([(0, (0.10, 0.35, 0.85)), (0.55, (0.40, 0.65, 0.98)), (1, (0.75, 0.88, 1.0))], (1, 1, 1),
               ((0.40, 0.75, 0.20), (0.15, 0.45, 0.08)), ((0.45, 0.70, 0.40), (0.25, 0.55, 0.25)), 5), p('LUNAB'))
    save(hills([(0, (0.55, 0.62, 0.40)), (0.55, (0.85, 0.80, 0.55)), (1, (0.98, 0.92, 0.75))], (1, 0.97, 0.88),
               ((0.60, 0.65, 0.25), (0.35, 0.40, 0.12)), ((0.55, 0.58, 0.35), (0.40, 0.45, 0.25)), 6), p('LUNAG'))
    save(hills([(0, (0.55, 0.60, 0.70)), (0.55, (0.78, 0.81, 0.88)), (1, (0.92, 0.93, 0.96))], (1, 1, 1),
               ((0.62, 0.66, 0.72), (0.38, 0.42, 0.50)), ((0.70, 0.73, 0.80), (0.55, 0.58, 0.66)), 7), p('LUNAS'))
    # Classic has no picture, but Personalize still wants a thumbnail
    Image.new('RGB', (W, H), (0, 128, 128)).save(p('CLASSIC'), format='BMP')
    return ['BLOOMD', 'BLOOML', 'METROL', 'METROD', 'LUNAB', 'LUNAG', 'LUNAS', 'CLASSIC']


if __name__ == '__main__':
    import sys
    make_all(sys.argv[1])
