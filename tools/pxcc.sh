#!/bin/bash
# pxcc.sh - the compiler for ApexOS POSIX programs' plug-ins (libretro cores): clang for
# i386 against musl's headers; a link (no -c) makes an ELF shared object with GNU ld,
# without crt files or libraries (the program that loads it supplies the C library).
#   PXSYS: musl's sysroot (build/px/sysroot)       PXCXX=1: compile as C++
TOP=$(cd "$(dirname "$0")/.." && pwd)
PXSYS=${PXSYS:-$TOP/build/px/sysroot}
RES=$(clang -print-resource-dir)
CC="clang --target=i686-linux-musl -march=pentium4 -mfpmath=sse -msse2 -fno-stack-protector -D__APEXOS__ -U__linux__ -U__linux -Ulinux -U__gnu_linux__ -Wno-everything"
INC="-nostdinc -isystem $PXSYS/include -isystem $RES/include"
# C++ (a .cpp file, or PXCXX=1): libc++'s headers first; a link takes libc++ (with libc++abi and libunwind) in
for a in "$@"; do case "$a" in *.cpp|*.cc|*.cxx) PXCXX=1;; esac; done
[ -n "$PXCXX" ] && INC="-nostdinc++ -D_LIBCPP_HAS_THREAD_API_PTHREAD -isystem $PXSYS/include/c++/v1 $INC"
for a in "$@"; do case "$a" in -c|-E|-M|-MM|-S) exec $CC $INC -fPIC ${PXDEPS:+-MD} "$@";; esac; done
# a link
out=a.out; args=(); next=
for a in "$@"; do
    if [ -n "$next" ]; then out=$a; next=; continue; fi
    case "$a" in
        -o) next=1;;
        -o*) out=${a#-o};;
        -Wl,*) IFS=, read -ra w <<< "${a#-Wl,}"; for x in "${w[@]}"; do case "$x" in -no-undefined|--no-undefined|-z|defs) ;; *) args+=("$x");; esac; done;;
        -l*|-L*|-shared|-static*|-f*|-m*|-O*|-g*|-s|-pthread|-nostdlib|-std=*|-D*|-I*|-W*) ;;
        *.o|*.a|*.lo) args+=("$a");;
        *) ;;
    esac
done
# a C++ plug-in needs __dso_handle (static destructors register against it), which crtbegin would give
if [ -n "$PXCXX" ]; then
    DSO="$PXSYS/lib/pxdso.o"
    [ -f "$DSO" ] || echo '__attribute__((visibility("hidden"))) void *__dso_handle = &__dso_handle;' | $CC -fPIC -x c -c - -o "$DSO"
    args+=("$DSO" "$PXSYS/lib/libc++.a" "$PXSYS/lib/libc++abi.a" "$PXSYS/lib/libunwind.a")
fi
exec ld -m elf_i386 -shared --hash-style=sysv --eh-frame-hdr -z noexecstack -o "$out" "${args[@]}" "$PXSYS/lib/libcompiler_rt.a"
