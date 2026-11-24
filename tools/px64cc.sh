#!/bin/sh
# px64cc.sh - a C compiler for 64-bit Linux programs on ApexOS (px64, Milestone 39), for configure
# scripts: clang for x86_64-linux-musl against build64/px64/sysroot, without the red zone, linked
# with musl's own start files (there's no GCC installation to take crtbegin/crtend from).
# __APEXOS__ is defined, for ports that do things differently there (ports/wine/apexos.patch).
TOP=$(cd "$(dirname "$0")/.." && pwd)
S=${PX64_SYSROOT:-$TOP/build64/px64/sysroot}
RES=$(/usr/bin/clang -print-resource-dir)
CC="/usr/bin/clang --target=x86_64-linux-musl -mno-red-zone -D__APEXOS__=1 --sysroot=$S --gcc-toolchain=/nonexistent -nostdinc -isystem $S/include -isystem $RES/include"
link=1; shared=0; static=0
for a in "$@"; do case "$a" in -c|-E|-S|-M|-MM) link=0;; -shared) shared=1;; -static) static=1;; -static-pie) static=2;; esac; done
[ $link = 0 ] && exec $CC "$@"
CC="$CC -fuse-ld=lld"
if [ $shared = 1 ]; then exec $CC -nostartfiles "$@"; fi
if [ $static = 1 ]; then exec $CC -nostartfiles $S/lib/crt1.o $S/lib/crti.o "$@" $S/lib/crtn.o; fi
if [ $static = 2 ]; then exec $CC -nostartfiles $S/lib/rcrt1.o $S/lib/crti.o "$@" $S/lib/crtn.o; fi
exec $CC -nostartfiles $S/lib/Scrt1.o $S/lib/crti.o "$@" $S/lib/crtn.o
