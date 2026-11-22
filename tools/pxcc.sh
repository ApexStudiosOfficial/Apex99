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
exec ld -m elf_i386 -shared --hash-style=sysv -z noexecstack -o "$out" "${args[@]}" "$PXSYS/lib/libcompiler_rt.a"
