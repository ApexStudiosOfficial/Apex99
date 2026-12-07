#!/usr/bin/env python3
"""mkotf.py - the OpenType fonts that come with Apex99 (APEX/FONTS on the disc):
   APEXSANS.OTF  "Apex Sans OT": DejaVu Sans' shapes redrawn as PostScript (CFF) outlines - an
                 OpenType font in the strict sense - renamed, as the Bitstream Vera licence asks of a
                 modified copy.
   APEXSERF.TTF  "Apex Serif": DejaVu Serif's TrueType outlines, renamed.
Usage: mkotf.py OUTDIR"""
import sys, os
from fontTools.ttLib import TTFont
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.t2CharStringPen import T2CharStringPen

SRC = '/usr/share/fonts/truetype/dejavu/'

def rename(font, family, style='Regular'):
    name = font['name']
    full = family if style == 'Regular' else family + ' ' + style
    ps = (family + '-' + style).replace(' ', '')
    for rec in list(name.names):
        if rec.nameID in (1, 3, 4, 6, 16, 17, 21, 22):
            name.removeNames(nameID=rec.nameID)
    for pid, eid, lid in ((3, 1, 0x409), (1, 0, 0)):
        name.setName(family, 1, pid, eid, lid)
        name.setName(style, 2, pid, eid, lid)
        name.setName('ApexSoft: ' + full, 3, pid, eid, lid)
        name.setName(full, 4, pid, eid, lid)
        name.setName(ps, 6, pid, eid, lid)
    name.setName('Based on DejaVu (Bitstream Vera) - renamed and redrawn for Apex99. Free to share.', 0, 3, 1, 0x409)

def cff(src, out, family):
    f = TTFont(src)
    gs = f.getGlyphSet()
    order = f.getGlyphOrder()
    charstrings = {}
    for g in order:
        pen = T2CharStringPen(gs[g].width, gs)
        gs[g].draw(pen)
        charstrings[g] = pen.getCharString()
    fb = FontBuilder(f['head'].unitsPerEm, isTTF=False)
    fb.setupGlyphOrder(order)
    fb.setupCharacterMap(f.getBestCmap())
    ps = family.replace(' ', '') + '-Regular'
    fb.setupCFF(ps, {'FullName': family, 'FamilyName': family, 'Weight': 'Regular'}, charstrings, {})
    fb.setupHorizontalMetrics({g: f['hmtx'][g] for g in order})
    hh = f['hhea']
    fb.setupHorizontalHeader(ascent=hh.ascent, descent=hh.descent)
    fb.setupNameTable({'familyName': family, 'styleName': 'Regular'})
    os2 = f['OS/2']
    fb.setupOS2(sTypoAscender=os2.sTypoAscender, sTypoDescender=os2.sTypoDescender, usWinAscent=os2.usWinAscent,
                usWinDescent=os2.usWinDescent, achVendID='APEX')
    fb.setupPost()
    if 'kern' in f: fb.font['kern'] = f['kern']
    rename(fb.font, family)
    fb.save(out)

def ttf(src, out, family):
    f = TTFont(src)
    for t in ('GSUB', 'GPOS', 'GDEF'):
        pass
    rename(f, family)
    f.save(out)

out = sys.argv[1]
os.makedirs(out, exist_ok=True)
cff(SRC + 'DejaVuSans.ttf', os.path.join(out, 'APEXSANS.OTF'), 'Apex Sans OT')
ttf(SRC + 'DejaVuSerif.ttf', os.path.join(out, 'APEXSERF.TTF'), 'Apex Serif')
