#!/bin/sh
# mkfreetype.sh <build dir> - FreeType 2.13.3 (ext/freetype) for px64 (Milestone 39): Wine's
# win32u renders every font with it (it dlopens libfreetype.so.6). Built straight from its
# sources with tools/px64cc.sh, every module, no PNG/HarfBuzz/Brotli/BZip2 (gzip and LZW use
# FreeType's own copies). Into the px64 sysroot: include/freetype2 and lib/libfreetype.so(.6).
set -e
B=$(cd "$1" && pwd)
TOP=$(cd "$(dirname "$0")/.." && pwd)
SYSROOT=$B/px64/sysroot
F=$TOP/ext/freetype
O=$B/px64/freetype
CC="$TOP/tools/px64cc.sh"
mkdir -p $O
SRCS="base/ftsystem.c base/ftinit.c base/ftdebug.c base/ftbase.c base/ftbbox.c base/ftbdf.c base/ftbitmap.c
      base/ftcid.c base/ftfstype.c base/ftgasp.c base/ftglyph.c base/ftgxval.c base/ftmm.c base/ftotval.c
      base/ftpatent.c base/ftpfr.c base/ftstroke.c base/ftsynth.c base/fttype1.c base/ftwinfnt.c
      autofit/autofit.c truetype/truetype.c type1/type1.c cff/cff.c cid/type1cid.c pfr/pfr.c
      type42/type42.c winfonts/winfnt.c pcf/pcf.c bdf/bdf.c psaux/psaux.c psnames/psnames.c
      pshinter/pshinter.c sfnt/sfnt.c smooth/smooth.c raster/raster.c sdf/sdf.c svg/svg.c
      gzip/ftgzip.c lzw/ftlzw.c"
OBJS=""
for s in $SRCS; do
    o=$O/$(echo $s | tr / _ | sed 's/\.c$/.o/')
    if [ ! -f $o ] || [ $F/src/$s -nt $o ]; then
        $CC -O2 -fPIC -DFT2_BUILD_LIBRARY -I$F/include -c $F/src/$s -o $o
    fi
    OBJS="$OBJS $o"
done
$CC -shared -Wl,-soname,libfreetype.so.6 -o $O/libfreetype.so.6 $OBJS
mkdir -p $SYSROOT/include/freetype2 $SYSROOT/lib
rm -rf $SYSROOT/include/freetype2/freetype
cp -r $F/include/ft2build.h $F/include/freetype $SYSROOT/include/freetype2/
cp $O/libfreetype.so.6 $SYSROOT/lib/libfreetype.so.6
cp $O/libfreetype.so.6 $SYSROOT/lib/libfreetype.so
echo "FreeType: $SYSROOT/lib/libfreetype.so.6"
