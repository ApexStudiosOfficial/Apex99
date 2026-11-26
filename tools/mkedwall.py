#!/usr/bin/env python3
"""mkedwall.py EDITION OUTDIR - the edition's own wallpaper (Milestone 22), like Windows XP's logo
background: the edition's colour (the boot screen's), the ApexOS logo and its name with the edition
in the middle. Writes OUTDIR/EDITION.JPG (2560 x 1600) and OUTDIR/EDTHUMB.AIM (160 x 120).
EDITION: Home, Professional, Workstation, "Media Center", Server, Ultimate, Starter, Enterprise, Business,
Embedded, Student, Educator, or Full (no edition). A white edition (Student) gets a light background with dark
writing."""
import os, sys, struct
import numpy as np
from PIL import Image, ImageDraw, ImageFont, ImageFilter
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mklogo

COLORS = {'Home': (70, 190, 60), 'Professional': (110, 185, 255), 'Workstation': (30, 70, 190),
          'Media Center': (0, 160, 160), 'Server': (150, 150, 150), 'Ultimate': (235, 180, 40), 'Starter': (168, 172, 178),
          'Enterprise': (128, 60, 200), 'Business': (72, 74, 82), 'Embedded': (205, 36, 44),
          'Student': (250, 250, 252), 'Educator': (14, 14, 16),
          'Full': (48, 110, 230)}
FONT = '/usr/share/fonts/opentype/inter/'

def save_apxi(rgba, out):
    h, w = rgba.shape[:2]
    a = np.clip(rgba[..., 3], 0, 1); rgb = np.clip(rgba[..., :3], 0, 1) * a[..., None]
    bgra = np.zeros((h, w, 4), np.uint8)
    bgra[..., 0] = np.round(rgb[..., 2] * 255); bgra[..., 1] = np.round(rgb[..., 1] * 255)
    bgra[..., 2] = np.round(rgb[..., 0] * 255); bgra[..., 3] = np.round(a * 255)
    with open(out, 'wb') as f:
        f.write(struct.pack('<4sHHhh', b'APXI', w, h, 0, 0)); f.write(bgra.tobytes())

def make(edition, outdir, W=2560, H=1600):
    c = np.array(COLORS.get(edition, COLORS['Full']), np.float32) / 255
    y, x = np.mgrid[0:H, 0:W].astype(np.float32)
    u, v = x / W, y / H
    # the colour, deeper at the edges and the bottom, a soft light behind the logo
    base = c * (0.55 + 0.25 * (1 - v))[..., None]
    r = np.hypot((u - 0.5) * W / H, v - 0.46)
    img = base + (np.exp(-(r / 0.55) ** 2) * 0.32)[..., None] * (c * 0.6 + 0.4)
    img *= (1 - 0.45 * np.clip(r - 0.45, 0, 1) ** 1.3)[..., None]
    # a faint sweep of light, like XP's
    sweep = np.exp(-((v - (0.78 - 0.18 * np.sin(u * 3.14))) / 0.10) ** 2) * 0.10
    img += sweep[..., None]
    light = float(np.dot(c, [0.3, 0.59, 0.11])) > 0.8
    if light:                                           # white: paper-white, soft grey towards the edges
        img = np.ones_like(base) * (0.985 - 0.06 * v)[..., None]
        img -= (0.16 * np.clip(r - 0.35, 0, 1) ** 1.2)[..., None]
        img -= (np.exp(-((v - (0.78 - 0.18 * np.sin(u * 3.14))) / 0.10) ** 2) * 0.035)[..., None]
    img += np.random.default_rng(7).uniform(-0.5, 0.5, img.shape).astype(np.float32) / 255
    im = Image.fromarray((np.clip(img, 0, 1) * 255 + 0.5).astype(np.uint8)).convert('RGBA')
    # the logo and the name
    L = 360
    logo = mklogo.flat(L)
    logo_im = Image.fromarray((logo * 255).astype(np.uint8), 'RGBA')
    title = ImageFont.truetype(FONT + 'Inter-SemiBold.otf', 190)
    sub = ImageFont.truetype(FONT + 'Inter-Regular.otf', 92)
    d0 = ImageDraw.Draw(im)
    tw = d0.textlength('ApexOS', font=title)
    ed = '' if edition == 'Full' else edition
    sw = d0.textlength(ed, font=sub) if ed else 0
    gap = 60
    total = L + gap + max(tw, sw)
    lx, ly = int(W / 2 - total / 2), int(H * 0.46 - L / 2)
    glow = Image.new('L', (W, H), 0)
    ImageDraw.Draw(glow).ellipse([lx - 60, ly - 60, lx + L + 60, ly + L + 60], fill=36 if float(np.dot(c, [0.3, 0.59, 0.11])) < 0.15 else 110)
    glow = glow.filter(ImageFilter.GaussianBlur(70))
    im.alpha_composite(Image.merge('RGBA', (Image.new('L', (W, H), 255),) * 3 + (glow,)))
    shadow = Image.new('RGBA', (W, H), (0, 0, 0, 0))
    sa = logo_im.split()[3].point(lambda a: a * 0.35)
    shadow.paste(Image.new('RGBA', logo_im.size, (0, 0, 0, 255)), (lx + 10, ly + 14), sa)
    im.alpha_composite(shadow.filter(ImageFilter.GaussianBlur(10)))
    im.alpha_composite(logo_im, (lx, ly))
    tx = lx + L + gap
    txt = Image.new('RGBA', (W, H), (0, 0, 0, 0))
    dt = ImageDraw.Draw(txt)
    ty = ly + L // 2 - 150
    ink = (34, 36, 44, 255) if light else (255, 255, 255, 255)
    dt.text((tx + 6, ty + 8), 'ApexOS', font=title, fill=(0, 0, 0, 40 if light else 90))
    dt.text((tx, ty), 'ApexOS', font=title, fill=ink)
    if ed:
        tint = (110, 116, 128) if light else tuple(int(min(255, k * 255 * 0.15 + 255 * 0.85)) for k in c)
        dt.text((tx + int(tw - sw) + 4, ty + 230 + 6), ed, font=sub, fill=(0, 0, 0, 30 if light else 130))
        dt.text((tx + int(tw - sw), ty + 230), ed, font=sub, fill=tint + (255,))
    im.alpha_composite(txt.filter(ImageFilter.GaussianBlur(0.6)))
    im = im.convert('RGB')
    os.makedirs(outdir, exist_ok=True)
    im.save(os.path.join(outdir, 'EDITION.JPG'), quality=90, optimize=True)
    th = im.resize((214, 134), Image.LANCZOS).crop((27, 7, 187, 127))
    a = np.asarray(th).astype(np.float32) / 255
    save_apxi(np.concatenate([a, np.ones((120, 160, 1), np.float32)], -1), os.path.join(outdir, 'EDTHUMB.AIM'))

if __name__ == '__main__':
    make(sys.argv[1], sys.argv[2])
