#!/usr/bin/env python3
"""mkhostassets.py LOGO.AIM OUT.h - pictures and fonts for ApexOS Setup for Windows and Linux
(Milestone 32), as C arrays:
  hs_logo48 / hs_logo72 / hs_logo96   the ApexOS mark for the wizard's header, premultiplied BGRA
  hs_font_ui, hs_font_bold, hs_font_title   ApexOS's own font files (Inter), for the Linux window,
                                            which draws its own text
"""
import os, struct, sys, tempfile
import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mkassets   # noqa: E402  (make_font, the fonts' folder)


def load_aim(path):
    d = open(path, 'rb').read()
    magic, w, h, _, _ = struct.unpack_from('<4sHHhh', d, 0)
    assert magic == b'APXI', path
    bgra = np.frombuffer(d, np.uint8, w * h * 4, 12).reshape(h, w, 4).astype(np.float32) / 255.0
    a = bgra[..., 3:4]
    rgb = np.where(a > 0, bgra[..., :3] / np.maximum(a, 1e-6), 0)            # straight alpha
    rgba = np.concatenate([rgb[..., ::-1], a], axis=2)
    return Image.fromarray(np.round(np.clip(rgba, 0, 1) * 255).astype(np.uint8), 'RGBA')


def premul_bgra(im):
    a = np.asarray(im).astype(np.float32) / 255.0
    out = np.zeros(a.shape, np.uint8)
    out[..., 0] = np.round(a[..., 2] * a[..., 3] * 255)
    out[..., 1] = np.round(a[..., 1] * a[..., 3] * 255)
    out[..., 2] = np.round(a[..., 0] * a[..., 3] * 255)
    out[..., 3] = np.round(a[..., 3] * 255)
    return out.tobytes()


def carray(name, data):
    lines = ['static const unsigned char %s[%d] = {' % (name, len(data))]
    for i in range(0, len(data), 24):
        lines.append('    ' + ', '.join('%d' % b for b in data[i:i + 24]) + ',')
    lines.append('};')
    return '\n'.join(lines)


def main():
    logo, out = sys.argv[1], sys.argv[2]
    src = load_aim(logo)
    parts = ['/* made by tools/mkhostassets.py */']
    for s in (48, 72, 96):
        parts.append(carray('hs_logo%d' % s, premul_bgra(src.resize((s, s), Image.LANCZOS))))
    with tempfile.TemporaryDirectory() as t:
        for name, face, size in (('hs_font_ui', 'Inter-Regular.otf', 13), ('hs_font_bold', 'Inter-SemiBold.otf', 13),
                                 ('hs_font_title', 'Inter-Regular.otf', 20)):
            f = os.path.join(t, name + '.fnt')
            mkassets.make_font(mkassets.FONTDIR + face, size, f)
            parts.append(carray(name, open(f, 'rb').read()))
    open(out, 'w').write('\n'.join(parts) + '\n')


if __name__ == '__main__':
    main()
