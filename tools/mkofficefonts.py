#!/usr/bin/env python3
"""mkofficefonts.py - Apex Office's fonts (the FONTS folder of the Office disc).

    mkofficefonts.py <out folder>

Each family is drawn from a freely licensed font in assets/fonts/office into ApexOS's bitmap
font files: FONTS\\<nn><style><px>.FNT, nn the family's number in office/common/ofc.c's
OfcFamilies (keep the two lists in step), style R, B, I or X (bold italic), px the size in
pixels for the point sizes Apex Office offers. A converted font is a Modified Version under
the Open Font License, so the families get Apex names; FONTS\\LICENSES has the originals'.
"""
import os, shutil, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mkassets import make_font, compress_file, WEB_EXTRA_CP, WEB_BIG_CP

SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'assets', 'fonts', 'office')

# number: (Apex name, what it stands in for, {style: file})
FAMILIES = {
    3: ('Apex Body', 'Carlito', {'R': 'Carlito-Regular', 'B': 'Carlito-Bold', 'I': 'Carlito-Italic', 'X': 'Carlito-BoldItalic'}),
    4: ('Apex Headings', 'Caladea', {'R': 'Caladea-Regular', 'B': 'Caladea-Bold', 'I': 'Caladea-Italic', 'X': 'Caladea-BoldItalic'}),
    5: ('Apex Grotesk', 'Liberation Sans', {'R': 'LiberationSans-Regular', 'B': 'LiberationSans-Bold', 'I': 'LiberationSans-Italic', 'X': 'LiberationSans-BoldItalic'}),
    6: ('Apex Roman', 'Liberation Serif', {'R': 'LiberationSerif-Regular', 'B': 'LiberationSerif-Bold', 'I': 'LiberationSerif-Italic', 'X': 'LiberationSerif-BoldItalic'}),
    7: ('Apex Typewriter', 'Liberation Mono', {'R': 'LiberationMono-Regular', 'B': 'LiberationMono-Bold', 'I': 'LiberationMono-Italic', 'X': 'LiberationMono-BoldItalic'}),
    8: ('Apex Oldstyle', 'Crimson Pro', {'R': 'CrimsonPro-Regular', 'B': 'CrimsonPro-Bold', 'I': 'CrimsonPro-Italic'}),
    9: ('Apex Geometric', 'Poppins', {'R': 'Poppins-Regular', 'B': 'Poppins-Bold', 'I': 'Poppins-Italic', 'X': 'Poppins-BoldItalic'}),
    10: ('Apex Book', 'Lora', {'R': 'Lora-Regular', 'B': 'Lora-Bold', 'I': 'Lora-Italic', 'X': 'Lora-BoldItalic'}),
    11: ('Apex Gothic', 'Work Sans', {'R': 'WorkSans-Regular', 'B': 'WorkSans-Bold', 'I': 'WorkSans-Italic', 'X': 'WorkSans-BoldItalic'}),
    12: ('Apex Baskerville', 'Libre Baskerville', {'R': 'LibreBaskerville-Regular'}),
    13: ('Apex Code', 'JetBrains Mono', {'R': 'JetBrainsMono-Regular', 'B': 'JetBrainsMono-Bold'}),
    14: ('Apex Modern', 'Outfit', {'R': 'Outfit-Regular', 'B': 'Outfit-Bold'}),
    15: ('Apex Condensed', 'Big Shoulders', {'R': 'BigShoulders-Regular', 'B': 'BigShoulders-Bold'}),
    16: ('Apex Poster', 'Young Serif', {'R': 'YoungSerif-Regular'}),
    17: ('Apex Deco', 'Poiret One', {'R': 'PoiretOne-Regular'}),
    18: ('Apex Handwriting', 'Nothing You Could Do', {'R': 'NothingYouCouldDo-Regular'}),
    19: ('Apex Pixel', 'Pixelify Sans', {'R': 'PixelifySans-Medium'}),
}
# the pixel sizes of 8, 9, 10, 11, 12, 14, 16, 18, 20, 24, 28, 36, 48 and 72 points (96 dpi)
SIZES = (11, 12, 13, 15, 16, 19, 21, 24, 27, 32, 37, 48, 64, 96)


def main():
    out = sys.argv[1]
    os.makedirs(os.path.join(out, 'LICENSES'), exist_ok=True)
    for num, (name, orig, styles) in FAMILIES.items():
        for st, f in styles.items():
            for px in SIZES:
                if px == 96 and st not in 'RB':
                    continue                    # 72-point italics are drawn from the 48
                path = os.path.join(out, '%02d%s%d.FNT' % (num, st, px))
                make_font(os.path.join(SRC, f + '.ttf'), px, path, WEB_EXTRA_CP if px <= 27 else WEB_BIG_CP)
                compress_file(path)
    lic = os.path.join(SRC, 'licenses')
    for f in sorted(os.listdir(lic)):
        shutil.copy(os.path.join(lic, f), os.path.join(out, 'LICENSES', f.upper().replace('-OFL', '').replace('.TXT', '')[:8] + '.TXT'))
    with open(os.path.join(out, 'LICENSES', 'README.TXT'), 'w', newline='\r\n') as f:
        f.write('Apex Office fonts\n=================\n\nThe fonts in this folder are drawn from these free fonts, under their licenses\n'
                '(the SIL Open Font License, version 1.1, unless the license file says otherwise).\n'
                'As converted fonts they carry Apex names, not the originals\' reserved names.\n\n')
        for num, (name, orig, styles) in FAMILIES.items():
            f.write('  %-18s %s\n' % (name, orig))


if __name__ == '__main__':
    main()
