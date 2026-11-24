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
# the Linux kernel's user-space headers (linux/, asm/, asm-generic/), as Alpine's linux-headers give musl
for d in linux asm-generic mtd rdma sound video drm misc; do [ -d /usr/include/$d ] && cp -r /usr/include/$d $SYSROOT/include/; done
[ -d /usr/include/x86_64-linux-gnu/asm ] && cp -r /usr/include/x86_64-linux-gnu/asm $SYSROOT/include/
# compiler-rt's builtins as libgcc.a (what clang links by default), also without the red zone
RES=$(/usr/bin/clang -print-resource-dir)
mkdir -p $B/px64/crt
cd $TOP/ext/compiler-rt/builtins
for f in *.c x86_64/*.c x86_64/*.S cpu_model/x86.c; do
    [ -f "$f" ] || continue
    case $f in divtc3.c|multc3.c|enable_execute_stack.c|clear_cache.c|crtbegin.c|crtend.c|os_version_check.c|emutls.c|gcc_personality_v0.c) continue;; esac
    o=$B/px64/crt/$(echo $f | tr / _).o
    [ -f $o ] || /usr/bin/clang --target=x86_64-linux-musl -mno-red-zone -O2 -fPIC -fno-stack-protector -nostdinc -isystem $SYSROOT/include -isystem $RES/include -c $f -o $o 2>/dev/null || true
done
# LLVM's libunwind too (Wine's ntdll.so wants _Unwind_Find_FDE, as libgcc_eh gives it on glibc)
U=$TOP/ext/llvm-runtimes/libunwind
mkdir -p $B/px64/unwind
for f in libunwind.cpp UnwindLevel1.c UnwindLevel1-gcc-ext.c UnwindRegistersSave.S UnwindRegistersRestore.S; do
    o=$B/px64/unwind/$f.o
    case $f in *.cpp) X="-std=c++17 -fno-exceptions -fno-rtti -nostdinc++";; *.c) X="-std=c99";; *) X="";; esac
    [ -f $o ] || /usr/bin/clang --target=x86_64-linux-musl -mno-red-zone -O2 -fPIC -fno-stack-protector -funwind-tables $X \
        -D_LIBUNWIND_IS_NATIVE_ONLY -D_LIBUNWIND_HIDE_SYMBOLS=0 -I$U/include -nostdinc -isystem $SYSROOT/include -isystem $RES/include -c $U/src/$f -o $o
done
rm -f $SYSROOT/lib/libgcc.a $SYSROOT/lib/libgcc_s.a $SYSROOT/lib/libunwind.a
llvm-ar rcs $SYSROOT/lib/libunwind.a $B/px64/unwind/*.o
llvm-ar rcs $SYSROOT/lib/libgcc.a $B/px64/crt/*.o $B/px64/unwind/*.o
llvm-ar rcs $SYSROOT/lib/libgcc_s.a
llvm-ar rcs $SYSROOT/lib/libgcc_eh.a      # static links ask for it; libgcc.a has the unwinder already
touch $SYSROOT/lib/libc.a
