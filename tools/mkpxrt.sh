#!/bin/sh
# mkpxrt.sh <build dir> - the POSIX subsystem's toolchain pieces:
#   <build>/px/sysroot          musl (ext/musl) for i386: headers, libc.a, crt
#   <build>/px/sysroot/lib/libcompiler_rt.a   compiler-rt's builtins (64-bit division and the like)
set -e
B=$(cd "$1" && pwd)
TOP=$(cd "$(dirname "$0")/.." && pwd)
SYSROOT=$B/px/sysroot
CC="clang --target=i686-linux-musl -march=pentium4"
RES=$(clang -print-resource-dir)
mkdir -p $B/px/musl $SYSROOT
cd $B/px/musl
if [ ! -f $SYSROOT/lib/libc.a ]; then
    CC="$CC" AR=llvm-ar RANLIB=llvm-ranlib $TOP/ext/musl/configure --target=i386 --prefix=$SYSROOT \
        --disable-shared CFLAGS="-O2 -fno-pic -fno-stack-protector" > configure.log
    env -u MAKEFLAGS -u MFLAGS -u MAKELEVEL -u ARCH make -j8 > make.log 2>&1
    env -u MAKEFLAGS -u MFLAGS -u MAKELEVEL -u ARCH make install > install.log 2>&1
fi
mkdir -p $B/px/crt
cd $TOP/ext/compiler-rt/builtins
for f in *.c i386/*.S cpu_model/x86.c; do
    case $f in divtc3.c|multc3.c|truncdfbf2.c|truncsfbf2.c|enable_execute_stack.c|clear_cache.c|crtbegin.c|crtend.c|os_version_check.c|emutls.c) continue;; esac
    o=$B/px/crt/$(echo $f | tr / _).o
    [ -f $o ] || $CC -O2 -fno-pic -fno-stack-protector -nostdinc -isystem $SYSROOT/include -isystem $RES/include -c $f -o $o
done
rm -f $SYSROOT/lib/libcompiler_rt.a
llvm-ar rcs $SYSROOT/lib/libcompiler_rt.a $B/px/crt/*.o
touch $SYSROOT/lib/libc.a
