#!/usr/bin/env python3
"""mklive.py - the Apex Live disc's other files (Milestone 32): Setup's and the programs' icons
and the README.

    mklive.py <disc folder>

    ICONS\\   SETUP, PRODUCT, FAMILY, CHAT, CHATSRV, TOOLBAR, WRITER, SLIDES, FILMEDIT
             (48x48 and 16x16 .AIM, each era's style too)

The programs (SETUP.EXE, LIVE\\*.EXE, LIVE64\\*.EXE) are put there by make. Everything here is drawn
by this script: the Apex Live mark is ApexOS's own (a ring of four colours around a spark).
"""
import sys, os, math
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mkassets
from mkassets import _finish_icon, _grad_fill, _shadow
mkassets.ICON_SETS = True
from PIL import Image, ImageDraw

out = sys.argv[1]
icons = os.path.join(out, 'ICONS')
os.makedirs(icons, exist_ok=True)
N = 256
s = N / 48
W = (255, 255, 255, 255)


def tile(c0, c1):
    im = Image.new('RGBA', (N, N), (0, 0, 0, 0))
    t = Image.new('L', (N, N), 0)
    ImageDraw.Draw(t).rounded_rectangle([5*s, 5*s, 43*s, 43*s], radius=10*s, fill=255)
    im = Image.alpha_composite(im, _shadow(t, N, (0, int(1.4*s)), int(1.8*s), 110))
    im = Image.alpha_composite(im, _grad_fill(N, (0, 5*s, N, 43*s), c0, c1, t))
    gl = Image.new('L', (N, N), 0)
    ImageDraw.Draw(gl).rounded_rectangle([7*s, 6*s, 41*s, 21*s], radius=9*s, fill=64)
    return Image.alpha_composite(im, Image.merge('RGBA', (Image.new('L', (N, N), 255),) * 3 + (gl,)))


def live_mark(d, cx, cy, r, w):
    """the Apex Live mark: four arcs (blue, green, amber, red) around a white spark"""
    cols = [(40, 140, 240, 255), (60, 190, 90, 255), (250, 180, 40, 255), (235, 70, 70, 255)]
    for i, c in enumerate(cols):
        a0 = i * 90 + 8
        d.arc([cx - r, cy - r, cx + r, cy + r], a0, a0 + 74, fill=c, width=int(w))
    k = r * 0.42
    d.polygon([(cx, cy - k), (cx + k * 0.28, cy - k * 0.28), (cx + k, cy), (cx + k * 0.28, cy + k * 0.28),
               (cx, cy + k), (cx - k * 0.28, cy + k * 0.28), (cx - k, cy), (cx - k * 0.28, cy - k * 0.28)], fill=W)


def icon_setup():
    im = tile((70, 90, 120, 255), (25, 35, 55, 255))
    live_mark(ImageDraw.Draw(im), 24*s, 24*s, 13*s, 4.2*s)
    return im


def icon_family():
    im = tile((90, 200, 120, 255), (30, 130, 70, 255))
    d = ImageDraw.Draw(im)
    # a shield, and a grown-up and a child in it
    d.polygon([(24*s, 9*s), (37*s, 14*s), (35*s, 30*s), (24*s, 39*s), (13*s, 30*s), (11*s, 14*s)], fill=(255, 255, 255, 235))
    G = (30, 120, 60, 255)
    d.ellipse([17*s, 15*s, 22*s, 20*s], fill=G); d.rounded_rectangle([16*s, 21*s, 23*s, 32*s], radius=2.5*s, fill=G)
    d.ellipse([26*s, 19*s, 30*s, 23*s], fill=(250, 170, 40, 255)); d.rounded_rectangle([25*s, 24*s, 31*s, 32*s], radius=2*s, fill=(250, 170, 40, 255))
    return im


def icon_chat():
    im = tile((255, 210, 70, 255), (235, 140, 20, 255))
    d = ImageDraw.Draw(im)
    d.rounded_rectangle([9*s, 11*s, 31*s, 27*s], radius=6*s, fill=W)
    d.polygon([(13*s, 25*s), (12*s, 32*s), (19*s, 26*s)], fill=W)
    d.rounded_rectangle([19*s, 21*s, 39*s, 35*s], radius=6*s, fill=(40, 120, 230, 255))
    d.polygon([(34*s, 33*s), (36*s, 39*s), (29*s, 34*s)], fill=(40, 120, 230, 255))
    for i in range(3):
        d.ellipse([(14 + i * 5)*s, 17.5*s, (16.6 + i * 5)*s, 20.1*s], fill=(235, 140, 20, 255))
    return im


def icon_chatsrv():
    im = tile((120, 130, 150, 255), (60, 66, 80, 255))
    d = ImageDraw.Draw(im)
    for i in range(3):
        y = (12 + i * 8) * s
        d.rounded_rectangle([12*s, y, 32*s, y + 6.5*s], radius=1.5*s, fill=(235, 238, 244, 255))
        d.ellipse([28*s, y + 2*s, 30.4*s, y + 4.4*s], fill=(60, 200, 90, 255))
    d.rounded_rectangle([27*s, 27*s, 41*s, 37*s], radius=4*s, fill=(255, 200, 50, 255))
    d.polygon([(30*s, 35*s), (29*s, 40*s), (34*s, 36*s)], fill=(255, 200, 50, 255))
    return im


def icon_toolbar():
    im = tile((60, 150, 240, 255), (20, 80, 180, 255))
    d = ImageDraw.Draw(im)
    d.rounded_rectangle([8*s, 17*s, 40*s, 31*s], radius=7*s, fill=W)
    d.ellipse([26*s, 19.5*s, 34*s, 27.5*s], outline=(20, 80, 180, 255), width=int(2*s))
    d.line([32*s, 26*s, 36*s, 30*s], fill=(20, 80, 180, 255), width=int(2.4*s))
    d.line([12*s, 24*s, 22*s, 24*s], fill=(150, 170, 200, 255), width=int(1.6*s))
    return im


def icon_writer():
    im = tile((240, 110, 90, 255), (190, 50, 50, 255))
    d = ImageDraw.Draw(im)
    d.rounded_rectangle([11*s, 9*s, 31*s, 39*s], radius=2*s, fill=W)
    for i in range(5):
        d.line([14*s, (15 + i * 4.5)*s, (27 if i % 2 else 25)*s, (15 + i * 4.5)*s], fill=(200, 205, 215, 255), width=int(1.4*s))
    # a pen across the page
    d.polygon([(38*s, 14*s), (41*s, 17*s), (26*s, 34*s), (22*s, 35*s), (23*s, 31*s)], fill=(40, 50, 70, 255))
    d.polygon([(23*s, 31*s), (26*s, 34*s), (22*s, 35*s)], fill=(250, 200, 90, 255))
    return im


def icon_slides():
    im = tile((160, 110, 240, 255), (90, 50, 180, 255))
    d = ImageDraw.Draw(im)
    d.rounded_rectangle([13*s, 10*s, 37*s, 30*s], radius=2*s, fill=(230, 225, 250, 255))
    d.rounded_rectangle([9*s, 14*s, 35*s, 36*s], radius=2*s, fill=W)
    d.rectangle([11*s, 16*s, 33*s, 32*s], fill=(110, 180, 240, 255))
    d.polygon([(11*s, 32*s), (19*s, 23*s), (25*s, 29*s), (28*s, 26*s), (33*s, 32*s)], fill=(60, 170, 80, 255))
    d.ellipse([27*s, 18*s, 31*s, 22*s], fill=(255, 220, 80, 255))
    d.ellipse([28*s, 28*s, 41*s, 41*s], fill=(255, 255, 255, 255))
    d.polygon([(32.5*s, 31.5*s), (32.5*s, 37.5*s), (37.5*s, 34.5*s)], fill=(90, 50, 180, 255))
    return im


def icon_filmedit():
    im = tile((60, 70, 90, 255), (20, 24, 34, 255))
    d = ImageDraw.Draw(im)
    # a clapperboard
    d.rounded_rectangle([10*s, 19*s, 38*s, 38*s], radius=2*s, fill=(245, 245, 248, 255))
    d.polygon([(10*s, 12*s), (36*s, 8*s), (37*s, 14*s), (11*s, 18*s)], fill=(245, 245, 248, 255))
    for i in range(4):
        x = (13 + i * 6.5) * s
        d.polygon([(x, 11.5*s), (x + 3.2*s, 11*s), (x + 4.4*s, 16.5*s), (x + 1.2*s, 17*s)], fill=(30, 34, 44, 255))
    # the timeline: three coloured clips
    for i, c in enumerate([(240, 90, 80, 255), (70, 170, 240, 255), (90, 200, 110, 255)]):
        d.rounded_rectangle([(12 + i * 8.6)*s, 27*s, (19.6 + i * 8.6)*s, 33*s], radius=1.2*s, fill=c)
    d.line([25*s, 23*s, 25*s, 36*s], fill=(250, 190, 40, 255), width=int(1.4*s))
    return im


def icon_sam():
    im = tile((60, 120, 230, 255), (14, 40, 120, 255))
    d = ImageDraw.Draw(im)
    # Sam's face: a little dark screen in a silver rim, lime eyes and a talking mouth
    d.rounded_rectangle([9*s, 11*s, 39*s, 35*s], radius=4*s, fill=(220, 226, 236, 255))
    d.rounded_rectangle([11*s, 13*s, 37*s, 33*s], radius=3*s, fill=(16, 22, 28, 255))
    lime = (154, 223, 46, 255)
    d.ellipse([16*s, 17.5*s, 20.5*s, 22*s], fill=lime)
    d.ellipse([27.5*s, 17.5*s, 32*s, 22*s], fill=lime)
    d.ellipse([19*s, 25*s, 29*s, 29.5*s], fill=lime)
    # a speech wave beside him
    for i, r in enumerate((3, 5.5)):
        d.arc([(40 - r)*s, (23 - r)*s, (40 + r)*s, (23 + r)*s], 300, 60, fill=(255, 255, 255, 230), width=int(1.3*s))
    return im


def icon_scenecraft():
    """SceneCraft's own icon (assets/scenecraft/ICON.PNG, from its Windows version)"""
    src = Image.open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'assets', 'scenecraft', 'ICON.PNG')).convert('RGBA')
    im = Image.new('RGBA', (N, N), (0, 0, 0, 0))
    k = int(N * 0.94)
    im.alpha_composite(src.resize((k, k), Image.LANCZOS), ((N - k) // 2, (N - k) // 2))
    return im


def save_icon(im, name, small):
    _finish_icon(im, 48, os.path.join(icons, name + '.AIM'))
    _finish_icon(im, 16, os.path.join(icons, small + '.AIM'))


save_icon(icon_setup(), 'SETUP', 'SETUP16')
save_icon(icon_setup(), 'PRODUCT', 'PRODUC16')
save_icon(icon_family(), 'FAMILY', 'FAMILY16')
save_icon(icon_chat(), 'CHAT', 'CHAT16')
save_icon(icon_chatsrv(), 'CHATSRV', 'CHATSR16')
save_icon(icon_toolbar(), 'TOOLBAR', 'TOOLBA16')
save_icon(icon_writer(), 'WRITER', 'WRITER16')
save_icon(icon_slides(), 'SLIDES', 'SLIDES16')
save_icon(icon_filmedit(), 'FILMEDIT', 'FILMED16')
save_icon(icon_sam(), 'SAM', 'SAM16')
save_icon(icon_scenecraft(), 'SCENE', 'SCENE16')

open(os.path.join(out, 'README.TXT'), 'w', newline='').write(
    'Apex Live\r\n'
    '=========\r\n\r\n'
    'Programs for ApexOS, to install the ones you want:\r\n\r\n'
    '  Apex Film Editor       make movies from your videos, photos and music\r\n'
    '  Apex Live Slideshow    organise, fix up and show your photos\r\n'
    '  Apex Journal Writer    write your journal (a blog) and publish it\r\n'
    '  Apex Chat              instant messages with the people on your network\r\n'
    '  Apex Chat Server       a chat server of your own, for Apex Chat\r\n'
    '  Apex Live Toolbar      search and more, right in Apex Thundershock\r\n'
    '  Apex Family Controls   time limits, game and film ratings, and more, for your children\r\n'
    '  Sam Assistant          a talking desktop assistant: Claude thinks, Microsoft Sam talks\r\n'
    '                         (needs your own Claude API key; for Sam, Mike and Mary, open\r\n'
    '                         your msttsl.exe on ApexOS first)\r\n'
    '  SceneCraft             write screenplays: dialogue and scene beats, 79 skins\r\n\r\n'
    'To install: open this disc in Computer and double-click SETUP.EXE.\r\n')
