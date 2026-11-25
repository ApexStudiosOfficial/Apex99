#!/bin/bash
# mkcores.sh <build dir> - RetroArch's emulator cores (ext/cores) as plug-ins for ApexOS:
# each is copied to <build>/cores/<name>, built with tools/pxcc.sh (clang against musl,
# linked into an ELF shared object the program's dlopen loads), and put in
# <build>/games/cores/<NAME>.so, stripped.
set -e
B=$(cd "$1" && pwd)
TOP=$(cd "$(dirname "$0")/.." && pwd)
P=$TOP/tools/pxcc.sh
mkdir -p "$B/cores" "$B/games/cores" "$B/cores/nogit"
# the cores ask git for their version, which would be ApexOS's: they're told the upstream one instead
printf '#!/bin/sh\nexit 1\n' > "$B/cores/nogit/git"; chmod +x "$B/cores/nogit/git"
export PATH="$B/cores/nogit:$PATH"
build() {   # name, output .so, disc name, make arguments... (PXCXX=1 before it: a C++ core)
    local name=$1 so=$2 out=$3; shift 3
    if [ -f "$B/games/cores/$out.so" ] && [ -z "$(find "$TOP/ext/cores/$name" -newer "$B/games/cores/$out.so" -print -quit)" ]; then return; fi
    rm -rf "$B/cores/$name"; cp -r "$TOP/ext/cores/$name" "$B/cores/$name"
    echo "core: $name"
    ( cd "$B/cores/$name" && make -j2 CC=$P CXX=$P LD=$P "$@" > build.log 2>&1 ) || { tail -20 "$B/cores/$name/build.log"; exit 1; }
    strip --strip-unneeded -o "$B/games/cores/$out.so" "$B/cores/$name/$so"
}
build fceumm fceumm_libretro.so FCEUMM -f Makefile.libretro platform=linux-portable 'GIT_VERSION=" ac0d00a"'
build snes9x2005 snes9x2005_libretro.so SNES9X platform=linux-portable
build genesis_plus_gx genesis_plus_gx_libretro.so GPGX -f Makefile.libretro platform=linux-portable 'GIT_VERSION=" 60bee4c"'
build pcsx_rearmed pcsx_rearmed_libretro.so PCSX -f Makefile.libretro platform=linux-portable DYNAREC=0 HAVE_CHD=1 \
    NDRC_THREAD=0 HAVE_PHYSICAL_CDROM=0 GIT_VERSION=
# DOSBox Pure is C++ (libc++, exceptions; PXCXX=1 makes its link take the C++ runtime in); the interpreter core only
PXCXX=1 build dosbox-pure dosbox_pure_libretro.so DOSBOX platform=unix CPUFLAGS="-DDISABLE_DYNAREC=1 -DPAGESIZE=4096" STRIPCMD=true
# mGBA builds with CMake
if [ ! -f "$B/games/cores/MGBA.so" ] || [ -n "$(find "$TOP/ext/cores/mgba" -newer "$B/games/cores/MGBA.so" -print -quit)" ]; then
    echo "core: mgba"
    rm -rf "$B/cores/mgba"; mkdir -p "$B/cores/mgba"
    ( cd "$B/cores/mgba" && cmake -G Ninja "$TOP/ext/cores/mgba" -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=i686 \
        -DCMAKE_C_COMPILER=$P -DCMAKE_CXX_COMPILER=$P -DCMAKE_AR=$(command -v llvm-ar) -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY \
        -DCMAKE_BUILD_TYPE=Release -DBUILD_LIBRETRO=ON -DBUILD_QT=OFF -DBUILD_SDL=OFF -DBUILD_SHARED=OFF -DBUILD_STATIC=OFF \
        -DBUILD_GL=OFF -DBUILD_GLES2=OFF -DBUILD_GLES3=OFF -DUSE_FFMPEG=OFF -DUSE_ZLIB=OFF -DUSE_MINIZIP=OFF -DUSE_PNG=OFF \
        -DUSE_LIBZIP=OFF -DUSE_SQLITE3=OFF -DUSE_ELF=OFF -DUSE_LUA=OFF -DUSE_EDITLINE=OFF -DUSE_EPOXY=OFF -DUSE_DISCORD_RPC=OFF \
        -DUSE_JSON_C=OFF -DUSE_LZMA=OFF -DENABLE_SCRIPTING=OFF -DUSE_DEBUGGERS=OFF -DUSE_GDB_STUB=OFF -DSKIP_LIBRARY=ON \
        -DBUILD_PYTHON=OFF -DBUILD_UPDATER=OFF -DUSE_FREETYPE=OFF > build.log 2>&1 && ninja mgba_libretro >> build.log 2>&1 ) \
        || { tail -20 "$B/cores/mgba/build.log"; exit 1; }
    strip --strip-unneeded -o "$B/games/cores/MGBA.so" "$B/cores/mgba/mgba_libretro.so"
fi
