#!/bin/sh
# mkpx64rt.sh <build dir> - px64's toolchain pieces (Milestone 39: 64-bit Linux programs, for Wine):
#   <build>/px64/sysroot     musl (ext/musl) for x86-64, static and shared (ld-musl), built without the
#                            red zone: ApexOS runs everything in ring 0, where an interrupt would
#                            overwrite the 128 bytes below the stack pointer
set -e
B=$(cd "$1" && pwd)
TOP=$(cd "$(dirname "$0")/.." && pwd)
SYSROOT=$B/px64/sysroot
CC="clang --target=x86_64-linux-musl -mno-red-zone"
mkdir -p $B/px64/musl $SYSROOT
cd $B/px64/musl
if [ ! -f $SYSROOT/lib/libc.so ]; then
    CC="$CC" AR=llvm-ar RANLIB=llvm-ranlib LIBCC="$(clang --target=x86_64-linux-gnu -print-libgcc-file-name 2>/dev/null)" \
        $TOP/ext/musl/configure --target=x86_64 --prefix=$SYSROOT --syslibdir=$SYSROOT/lib \
        CFLAGS="-O2 -fno-stack-protector -mno-red-zone" > configure.log
    env -u MAKEFLAGS -u MFLAGS -u MAKELEVEL -u ARCH make -j2 > make.log 2>&1
    env -u MAKEFLAGS -u MFLAGS -u MAKELEVEL -u ARCH make install > install.log 2>&1
fi
touch $SYSROOT/lib/libc.a
