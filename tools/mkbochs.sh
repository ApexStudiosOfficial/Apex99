#!/bin/bash
# mkbochs.sh BUILD OUTDIR - Apex Internal PC's engine (Milestone 34): Bochs (ext/bochs, LGPL) built as
# an ApexOS POSIX program with ApexOS's display (ports/bochs/apexgui.cc, in place of gui/nogui.cc),
# and the BIOS files it needs, into OUTDIR: BOCHS.EXE, BIOS.BIN, VGABIOS.BIN, VGACIRR.BIN, COPYING.TXT.
set -e
TOP=$(cd "$(dirname "$0")/.." && pwd)
B=$(cd "$1" && pwd)
OUT=$2
SRC=$B/bochs/src
T=$TOP/tools
export PXB=$B
mkdir -p "$B/bochs" "$OUT"
OUT=$(cd "$OUT" && pwd)
if [ ! -f "$SRC/config.status" ] || [ "$TOP/tools/mkbochs.sh" -nt "$SRC/config.status" ]; then
    rm -rf "$SRC"
    cp -r "$TOP/ext/bochs" "$SRC"
    cd "$SRC"
    CC=$T/pxexe.sh CXX=$T/pxexe++.sh CFLAGS="-O3 -fomit-frame-pointer" CXXFLAGS="-O3 -fomit-frame-pointer" ./configure --host=i686-linux-musl --build=x86_64-pc-linux-gnu \
        --disable-plugins --with-nogui --enable-cpu-level=6 --enable-x86-64 --enable-pci --enable-cdrom --enable-clgd54xx \
        --enable-a20-pin --enable-fpu --enable-handlers-chaining --enable-repeat-speedups --enable-fast-function-calls \
        --enable-trace-linking --disable-debugger --disable-docbook --disable-gameport --enable-sb16 --enable-es1370 \
        --disable-readline > "$B/bochs/configure.log" 2>&1
    # Milestone 38: the idle hack (sim_is_idle when the guest halts: apexgui.cc gives the processor back),
    # which Bochs only allows for X11 and term
    sed -i 's/^#define BX_USE_IDLE_HACK 0/#define BX_USE_IDLE_HACK 1/; s/^#if (BX_USE_IDLE_HACK \&\& !BX_WITH_X11 \&\& !BX_WITH_TERM)/#if 0/' config.h
    # i386 has three register arguments at most
    sed -i 's/^#  define BX_CPP_AttrRegparmN(X) __attribute__((regparm(X)))/#  define BX_CPP_AttrRegparmN(X) __attribute__((regparm((X) > 3 ? 3 : (X))))/' config.h
fi
cd "$SRC"
cmp -s "$TOP/ports/bochs/apexgui.cc" gui/nogui.cc || cp "$TOP/ports/bochs/apexgui.cc" gui/nogui.cc
make -j"$(nproc)" bochs > "$B/bochs/make.log" 2>&1 || { tail -30 "$B/bochs/make.log"; exit 1; }
cp bochs "$OUT/BOCHS.EXE"
cp bios/BIOS-bochs-latest "$OUT/BIOS.BIN"
cp bios/VGABIOS-lgpl/VGABIOS-lgpl-latest.bin "$OUT/VGABIOS.BIN"
cp bios/VGABIOS-lgpl/VGABIOS-lgpl-latest-cirrus.bin "$OUT/VGACIRR.BIN"
{ printf 'Apex Internal PC runs virtual PCs with Bochs, https://bochs.sourceforge.io (https://github.com/bochs-emu/Bochs),\r\n'
  printf 'by Kevin Lawton and the Bochs project, under the GNU Lesser General Public License (below).\r\n'
  printf 'BIOS.BIN is the Bochs BIOS (LGPL); VGABIOS.BIN and VGACIRR.BIN are the LGPL VGA BIOS (http://savannah.nongnu.org/projects/vgabios).\r\n'
  printf 'The ApexOS display, keyboard and mouse for Bochs are ports/bochs/apexgui.cc in the ApexOS source, under the same licence.\r\n\r\n'
  sed 's/$/\r/' COPYING; } > "$OUT/COPYING.TXT"
ls -la "$OUT"
