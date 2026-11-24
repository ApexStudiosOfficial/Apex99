#!/bin/sh
# mkwinetree.sh OUT HOSTWINE PX64WINE WINESRC - a Wine tree for ApexOS (docs/STEAM.md): the Windows side
# (PE DLLs, share/wine) from a host Wine build's `make install-lib DESTDIR=...` (HOSTWINE is that
# install's prefix, e.g. ~/wine-inst/usr/local), the Unix side (loader, wineserver, *.so) from the
# px64 build of Wine (PX64WINE, configured with CC=tools/px64cc.sh and ports/wine/apexos.patch
# applied, its unixlibs linked with -Wl,-rpath,$ORIGIN), debug info stripped, and apexwine (the
# launcher, ports/wine/apexwine.c) at the top as APEXWINE.EXE; Wine's own fonts from its source.
set -e
O=$1; H=$2; X=$3; W=$4
TOP=$(cd "$(dirname "$0")/.." && pwd)
S=${LLVM_STRIP:-llvm-strip}
rm -rf $O; cp -a $H $O
for f in $X/dlls/*/*.so; do cp $f $O/lib/wine/x86_64-unix/; done
cp $X/loader/wine $O/lib/wine/x86_64-unix/wine
cp $X/loader/wine $O/bin/wine
cp $X/server/wineserver $O/bin/wineserver
rm -f $O/lib/wine/x86_64-unix/wine-preloader $O/lib/wine/x86_64-unix/*.a
$S --strip-debug $O/lib/wine/x86_64-unix/*.so $O/lib/wine/x86_64-unix/wine $O/bin/wine $O/bin/wineserver
find $O/lib/wine/x86_64-windows -type f -print0 | xargs -0 $S --strip-debug 2>/dev/null || true
rm -rf $O/share/man $O/share/applications
mkdir -p $O/share/wine/fonts && cp $W/fonts/*.ttf $O/share/wine/fonts/
$TOP/tools/px64cc.sh -static -O2 -o $O/APEXWINE.EXE $TOP/ports/wine/apexwine.c
