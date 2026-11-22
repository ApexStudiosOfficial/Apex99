#!/usr/bin/env python3
"""mkga.py - the Apex Guest Additions disc's other files: icons and README.

    mkga.py <disc folder>

GA\\GUESTADD.AIM (48x48) and GA\\GUESTA16.AIM (16x16) go next to GUESTADD.EXE.
"""
import sys, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mkassets import _finish_icon, _grad_fill, _shadow, icon_computer
from PIL import Image, ImageDraw

out = sys.argv[1]
ga = os.path.join(out, sys.argv[2] if len(sys.argv) > 2 else 'GA')
os.makedirs(ga, exist_ok=True)

N = 256
s = N / 48
im = icon_computer(N)
# a blue box badge: something added to the computer
b = Image.new('L', (N, N), 0)
ImageDraw.Draw(b).rounded_rectangle([26*s, 24*s, 46*s, 44*s], radius=3*s, fill=255)
im = Image.alpha_composite(im, _shadow(b, N, (0, int(1*s)), int(1.5*s), 110))
im = Image.alpha_composite(im, _grad_fill(N, (0, 24*s, N, 44*s), (90, 160, 250, 255), (30, 80, 190, 255), b))
d = ImageDraw.Draw(im)
w = max(1, int(2.2*s))
d.line([(36*s, 28*s), (36*s, 40*s)], fill=(255, 255, 255, 255), width=w)
d.line([(30*s, 34*s), (42*s, 34*s)], fill=(255, 255, 255, 255), width=w)
_finish_icon(im, 48, os.path.join(ga, 'GUESTADD.AIM'))
_finish_icon(im, 16, os.path.join(ga, 'GUESTA16.AIM'))

open(os.path.join(out, 'README.TXT'), 'w', newline='\r\n').write('''Apex Guest Additions 1.0
========================

For ApexOS (Milestone 17 or newer) running in a VirtualBox virtual machine:

  - Shared clipboard: copy and paste between your computer and ApexOS
  - Shared folders: folders on your computer as drives in Computer
  - Drag and drop: drag files from your computer onto the VM's window

Mouse integration and screen auto-resize are built into ApexOS and don't need
this disc. On other virtual machines (QEMU, VMware, Hyper-V) or a real PC there
is no need to install it.

To install: in VirtualBox, Devices > Optical Drives, choose this ISO. Then in
ApexOS open the disc in Computer and double-click SETUP.EXE, or press
Windows+R and type  D:\\SETUP.EXE  (use your CD drive's letter). You need to be
an administrator. The Guest Additions start right away, and with ApexOS from
then on.

In the VM's settings, turn on what you'd like:
  General > Advanced > Shared Clipboard: Bidirectional
  General > Advanced > Drag'n'Drop: Host To Guest (or Bidirectional)
  Shared Folders: add a folder, with Auto-mount

To remove them: Control Panel > Programs and Features, or run Setup again.
''')
