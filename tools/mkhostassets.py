#!/usr/bin/env python3
"""mkhostassets.py ISO_STAGING OUT.h - what Setup for Windows and Setup for Linux draw with (Milestone 32):
ApexOS's own fonts from the disc (the APXF format, hs_font_*) and its logo at 48, 72 and 96 pixels,
premultiplied BGRA (hs_logo*), as C arrays."""
import struct, sys, os
from PIL import Image

def carray(name, data):
    lines = [f'static const unsigned char {name}[{len(data)}] = {{']
    for i in range(0, len(data), 24):
        lines.append(','.join(str(b) for b in data[i:i + 24]) + ',')
    lines.append('};')
    return '\n'.join(lines) + '\n'

def main():
    iso, out = sys.argv[1], sys.argv[2]
    fonts = os.path.join(iso, 'APEX', 'FONTS')
    parts = ['/* made by tools/mkhostassets.py from the disc - do not edit */\n']
    for name, f in (('hs_font_ui', 'APXUI.FNT'), ('hs_font_bold', 'APXUIB.FNT'), ('hs_font_title', 'APXDISP.FNT')):
        parts.append(carray(name, open(os.path.join(fonts, f), 'rb').read()))
    d = open(os.path.join(iso, 'APEX', 'SYSTEM32', 'LOGO.AIM'), 'rb').read()
    magic, w, h = struct.unpack_from('<4sHH', d, 0)
    assert magic == b'APXI'
    bgra = d[12:12 + w * h * 4]
    # premultiplied BGRA -> RGBA (premultiplied resizes correctly), back after
    im = Image.frombytes('RGBA', (w, h), bgra, 'raw', 'BGRA')
    for size in (48, 72, 96):
        s = im.resize((size, size), Image.LANCZOS)
        parts.append(carray(f'hs_logo{size}', s.tobytes('raw', 'BGRA')))
    open(out, 'w').write(''.join(parts))

if __name__ == '__main__':
    main()
