#!/usr/bin/env python3
"""mkgames.py - the Apex Games disc's other files: Setup's and the games' icons, the
data files the games bring along, licences and the README.

    mkgames.py <disc folder>

The programs themselves (SETUP.EXE, CCUBE\\CCUBE.EXE, ...) are put there by make.
"""
import sys, os, shutil
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mkassets import _finish_icon, _grad_fill, _shadow
from PIL import Image, ImageDraw

TOP = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
out = sys.argv[1]
N = 256
s = N / 48


def icon_from_png(path):
    """a game's own icon, centred on a transparent square"""
    im = Image.open(path).convert('RGBA')
    big = Image.new('RGBA', (N, N), (0, 0, 0, 0))
    k = min(N * 0.94 / im.width, N * 0.94 / im.height)
    im = im.resize((int(im.width * k), int(im.height * k)), Image.NEAREST if im.width <= 64 else Image.LANCZOS)
    big.alpha_composite(im, ((N - im.width) // 2, (N - im.height) // 2))
    return big


def icon_gamepad():
    """the games disc: a rounded game pad on a green tile"""
    im = Image.new('RGBA', (N, N), (0, 0, 0, 0))
    t = Image.new('L', (N, N), 0)
    ImageDraw.Draw(t).rounded_rectangle([5*s, 5*s, 43*s, 43*s], radius=9*s, fill=255)
    im = Image.alpha_composite(im, _shadow(t, N, (0, int(1.4*s)), int(1.8*s), 110))
    im = Image.alpha_composite(im, _grad_fill(N, (0, 5*s, N, 43*s), (110, 200, 110, 255), (30, 130, 60, 255), t))
    d = ImageDraw.Draw(im)
    W = (255, 255, 255, 255)
    d.rounded_rectangle([10*s, 17*s, 38*s, 33*s], radius=7*s, fill=W)
    d.ellipse([8*s, 22*s, 18*s, 36*s], fill=W)
    d.ellipse([30*s, 22*s, 40*s, 36*s], fill=W)
    g = (40, 130, 60, 255)
    d.rectangle([14*s, 23*s, 20*s, 25*s], fill=g)
    d.rectangle([16*s, 21*s, 18*s, 27*s], fill=g)
    d.ellipse([29*s, 20*s, 32*s, 23*s], fill=(220, 70, 60, 255))
    d.ellipse([32*s, 24*s, 35*s, 27*s], fill=(60, 110, 220, 255))
    return im


def save_icon(big, folder, name, small):
    os.makedirs(folder, exist_ok=True)
    _finish_icon(big, 48, os.path.join(folder, name + '.AIM'))
    _finish_icon(big, 16, os.path.join(folder, small + '.AIM'))


save_icon(icon_gamepad(), out, 'SETUP', 'SETUP16')

# ---------------------------------------------------------------- ClassiCube
cc = os.path.join(out, 'CCUBE')
ext = os.path.join(TOP, 'ext', 'classicube')
save_icon(icon_from_png(os.path.join(ext, 'misc', 'CCicon.png')), cc, 'CCUBE', 'CCUBE16')
shutil.copy(os.path.join(ext, 'misc', 'cc_textures.zip'), os.path.join(cc, 'CCTEX.ZIP'))
shutil.copy(os.path.join(ext, 'misc', 'cc_audio.zip'), os.path.join(cc, 'CCAUDIO.ZIP'))
os.makedirs(os.path.join(cc, 'FONTS'), exist_ok=True)
dv = '/usr/share/fonts/truetype/dejavu/'
shutil.copy(dv + 'DejaVuSans.ttf', os.path.join(cc, 'FONTS', 'DEJAVU.TTF'))
shutil.copy(dv + 'DejaVuSans-Bold.ttf', os.path.join(cc, 'FONTS', 'DEJAVUB.TTF'))
lic = open(os.path.join(ext, 'license.txt')).read()
dvlic = open('/usr/share/doc/fonts-dejavu-core/copyright').read()
open(os.path.join(cc, 'LICENSE.TXT'), 'w', newline='\r\n').write(
    'ClassiCube for ApexOS\n=====================\n\nClassiCube is by UnknownShadow200 and its contributors, '
    'https://www.classicube.net. It is under the licence below; the ApexOS window, OpenGL and sound parts\n'
    'are part of ApexOS. Its texture pack and sounds come from the ClassiCube project (see Sound credits.txt).\n\n'
    + lic + '\n\nThe fonts in FONTS are DejaVu Sans:\n\n' + dvlic)
shutil.copy(os.path.join(ext, 'sound-credits.md'), os.path.join(cc, 'SOUNDS.TXT'))

# ---------------------------------------------------------------- RetroArch
ra = os.path.join(out, 'RETROARC')
rx = os.path.join(TOP, 'ext', 'retroarch')
cx = os.path.join(TOP, 'ext', 'cores')
save_icon(icon_from_png(os.path.join(TOP, 'games', 'retroarch', 'retroarch.png')), ra, 'RETROARC', 'RETROA16')
os.makedirs(os.path.join(ra, 'INFO'), exist_ok=True)
CORES = [('FCEUMM', 'fceumm', 'FCEUmm', 'fceumm/Copying'),
         ('SNES9X', 'snes9x2005', 'Snes9x 2005', 'snes9x2005/copyright'),
         ('GPGX', 'genesis_plus_gx', 'Genesis Plus GX', 'genesis_plus_gx/LICENSE.txt'),
         ('MGBA', 'mgba', 'mGBA', 'mgba/LICENSE'),
         ('PCSX', 'pcsx_rearmed', 'PCSX ReARMed', 'pcsx_rearmed/COPYING')]
for disc, name, _, _ in CORES:
    shutil.copy(os.path.join(cx, 'info', name + '_libretro.info'), os.path.join(ra, 'INFO', disc + '.INF'))
text = ('RetroArch for ApexOS\n====================\n\nRetroArch is by the libretro team, https://www.retroarch.com, '
        'under the GNU General Public\nLicense version 3 (below). Its source, with the ApexOS changes, is in the ApexOS source '
        'under\next/retroarch and games/retroarch. The emulator cores come with their own licences, also below;\n'
        'their source is in ext/cores. Snes9x 2005 and Genesis Plus GX may not be sold.\n')
text += '\n' + '=' * 78 + '\nRetroArch\n' + '=' * 78 + '\n\n' + open(os.path.join(rx, 'COPYING'), errors='replace').read()
for _, _, title, lic in CORES:
    text += '\n' + '=' * 78 + '\n' + title + '\n' + '=' * 78 + '\n\n' + open(os.path.join(cx, lic), errors='replace').read()
open(os.path.join(ra, 'LICENSE.TXT'), 'w', newline='\r\n').write(text)
open(os.path.join(ra, 'README.TXT'), 'w', newline='\r\n').write('''RetroArch for ApexOS
====================

RetroArch plays games from old consoles with emulators ("cores"). These come with it:

  Nintendo NES / Famicom                          FCEUmm
  Super Nintendo / Super Famicom                  Snes9x 2005
  Sega Genesis / Mega Drive, Master System,
    Game Gear, Sega CD                            Genesis Plus GX
  Game Boy, Game Boy Color, Game Boy Advance      mGBA
  Sony PlayStation                                PCSX ReARMed

No games come with it: use your own (game files you made from cartridges and discs
you own). Choose Load Content in the menu and find the game on your drives; RetroArch
picks the core. Saves, settings and save states are kept in your user folder, under
RetroArch.

PlayStation games run best with the console's BIOS file (scph5501.bin, for one) in
C:\\Users\\<you>\\RetroArch\\system; without one, a built-in replacement is used
that doesn't run every game. Sega CD games need a BIOS file there too.

Keys: arrows = D-pad, Z/X = B/A, A/S = Y/X, Q/W = L/R, Enter = Start,
Right Shift = Select, F1 = menu, F2 / F4 = save / load state,
Space = fast forward, Esc = quit.
The emulators run on the processor alone; the PlayStation needs a fast computer.
''')

# ---------------------------------------------------------------- DOSBox (RetroArch with DOSBox Pure)
def icon_dos():
    """DOSBox: a little monitor with a prompt on it (ApexOS's own drawing)"""
    im = Image.new('RGBA', (N, N), (0, 0, 0, 0))
    t = Image.new('L', (N, N), 0)
    ImageDraw.Draw(t).rounded_rectangle([4*s, 6*s, 44*s, 36*s], radius=4*s, fill=255)
    im = Image.alpha_composite(im, _shadow(t, N, (0, int(1.4*s)), int(1.8*s), 110))
    im = Image.alpha_composite(im, _grad_fill(N, (0, 6*s, N, 36*s), (214, 208, 190, 255), (150, 144, 126, 255), t))
    d = ImageDraw.Draw(im)
    d.rounded_rectangle([8*s, 10*s, 40*s, 31*s], radius=2*s, fill=(12, 16, 40, 255))
    g = (200, 200, 200, 255)
    # "C:\>" in blocky strokes, then a cursor
    w = max(1, int(1.6*s))
    d.line([(14*s, 15*s), (11*s, 15*s), (11*s, 21*s), (14*s, 21*s)], fill=g, width=w)
    d.rectangle([16*s, 16*s, 17*s, 17*s], fill=g); d.rectangle([16*s, 19.5*s, 17*s, 20.5*s], fill=g)
    d.line([(19*s, 15*s), (23*s, 21*s)], fill=g, width=w)
    d.line([(25*s, 15*s), (28*s, 18*s), (25*s, 21*s)], fill=g, width=w)
    d.rectangle([30*s, 20*s, 34*s, 21.6*s], fill=(120, 230, 120, 255))
    d.rectangle([18*s, 36*s, 30*s, 40*s], fill=(150, 144, 126, 255))
    d.rounded_rectangle([12*s, 39*s, 36*s, 43*s], radius=1.5*s, fill=(180, 174, 156, 255))
    return im


db = os.path.join(out, 'DOSBOX')
dx = os.path.join(cx, 'dosbox-pure')
save_icon(icon_dos(), db, 'DOSBOX', 'DOSBOX16')
os.makedirs(os.path.join(db, 'INFO'), exist_ok=True)
shutil.copy(os.path.join(dx, 'dosbox_pure_libretro.info'), os.path.join(db, 'INFO', 'DOSBOX.INF'))
text = ('DOSBox for ApexOS\n=================\n\nThis is DOSBox Pure (https://github.com/schellingb/dosbox-pure), by Bernhard Schelling,\n'
        'built on DOSBox by the DOSBox Team, running in RetroArch by the libretro team. DOSBox Pure is\n'
        'under the GNU General Public License version 2 (below), RetroArch under version 3 (below).\n'
        'Their source, with the ApexOS changes, is in the ApexOS source under ext/cores/dosbox-pure,\n'
        'ext/retroarch and games/retroarch.\n')
text += '\n' + '=' * 78 + '\nDOSBox Pure\n' + '=' * 78 + '\n\n' + open(os.path.join(dx, 'LICENSE'), errors='replace').read()
text += '\n' + '=' * 78 + '\nRetroArch\n' + '=' * 78 + '\n\n' + open(os.path.join(rx, 'COPYING'), errors='replace').read()
open(os.path.join(db, 'LICENSE.TXT'), 'w', newline='\r\n').write(text)
open(os.path.join(db, 'README.TXT'), 'w', newline='\r\n').write('''DOSBox for ApexOS
=================

DOSBox runs games and programs made for MS-DOS. It is DOSBox Pure, running in
RetroArch; it comes with its own copy of RetroArch, so RetroArch doesn't need to be
installed.

No games come with it: use your own. Start DOSBox and pick a game from its start
menu, or open one with it: a .zip of the game's folder (DOSBox reads it as a drive,
without unpacking), a CD image (.iso, .cue), a floppy image (.img, .ima) or the
game's .exe, .com or .bat. DOSBox finds the program to start and remembers your
choice; Pause/F1 opens the RetroArch menu, where Quick Menu > Core Options holds
DOSBox's settings (CPU speed, memory, sound cards, keyboard layout).

Saves, settings and save states are kept in your user folder, under RetroArch.
DOSBox's own saves of a game (what the game writes to its drive) go in
RetroArch\\saves.

Keys: the keyboard is the DOS computer's keyboard. F1 = RetroArch menu (when
Game Focus is off; Scroll Lock switches it), Esc in DOSBox's start menu = quit.
DOSBox emulates the processor alone; games from the early 1990s run well, later
ones need a fast computer.
''')

# ---------------------------------------------------------------- UZDoom
uz = os.path.join(out, 'UZDOOM')
ux = os.environ.get('UZ_DIR', os.path.join(TOP, 'ext', 'uzdoom'))
save_icon(icon_from_png(os.path.join(ux, 'branding', 'misc', 'appicon.png')), uz, 'UZDOOM', 'UZDOOM16')
shutil.copy(os.path.join(ux, 'soundfont', 'uzdoom.sf2'), os.path.join(uz, 'UZDOOM.SF2'))
shutil.copy(os.path.join(ux, 'fm_banks', 'GENMIDI.GS.wopl'), os.path.join(uz, 'GENMIDI.WPL'))
text = ('UZDoom for ApexOS\n=================\n\nUZDoom is by the UZDoom team and the GZDoom and ZDoom authors before them,\n'
        'https://github.com/UZDoom/UZDoom. Its source, with the ApexOS changes, is in the ApexOS source under\n'
        'ext/uzdoom and games/uzdoom. Its logo is (c) 2025 the UZDoom Team, CC BY-SA 4.0. The licence of\n'
        'UZDoom and the licences of the parts it is made from follow.\n\n')
text += open(os.path.join(ux, 'LICENSE'), errors='replace').read()
for extra in ['wadsrc_widepix/static/license.md']:
    pth = os.path.join(ux, extra)
    if os.path.exists(pth):
        text += '\n' + '=' * 78 + '\n' + extra + '\n' + '=' * 78 + '\n\n' + open(pth, errors='replace').read()
open(os.path.join(uz, 'LICENSE.TXT'), 'w', newline='\r\n').write(text)
open(os.path.join(uz, 'README.TXT'), 'w', newline='\r\n').write('''UZDoom for ApexOS
=================

UZDoom plays Doom and the games made with its engine: Doom, Doom II, Final Doom,
Heretic, Hexen, Strife, Chex Quest, Freedoom and thousands of mods.

No game comes with it: copy your own game files (DOOM.WAD, DOOM2.WAD, HERETIC.WAD,
HEXEN.WAD, freedoom1.wad...) to your UZDoom folder, C:\\Users\\<you>\\UZDoom (or its
"wads" folder, or next to UZDoom.exe). When UZDoom finds more than one, it asks which
game to play. Double-clicking a .wad file plays it, too.

Settings (uzdoom.ini), saved games and screenshots are kept in C:\\Users\\<you>\\UZDoom.

ApexOS draws UZDoom with its software renderer, in true colour; the OpenGL and Vulkan
renderers aren't available. Click in the window to capture the mouse; Ctrl+Alt lets it
go. Esc opens the menu.
''')

open(os.path.join(out, 'README.TXT'), 'w', newline='\r\n').write('''Apex Games
==========

Games ported to ApexOS (Milestone 14 or newer). To install them, open this disc in
Computer and double-click SETUP.EXE (you need to be an administrator).

  ClassiCube   Build with blocks, by yourself or on ClassiCube servers. Its first start
               offers to download Minecraft Classic's textures and sounds; say No and it
               plays with ClassiCube's own, which come on this disc.

  RetroArch    Play games for the NES, SNES, Game Boy (Color, Advance), Genesis /
               Master System and PlayStation, with your own game files.

  DOSBox       Games and programs for MS-DOS, with your own copies of them (DOSBox Pure,
               in its own copy of RetroArch).

  UZDoom       Doom, Heretic, Hexen and the games and mods made with their engine,
               with your own game files (such as DOOM.WAD).

Each game goes in C:\\Program Files and on the Start menu, and can be removed in
Control Panel > Programs and Features. A game that captures the mouse lets go of it
when you press Ctrl+Alt.
''')
