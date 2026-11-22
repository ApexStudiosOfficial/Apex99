#!/bin/bash
# pxexe.sh - a C/C++ compiler for ApexOS POSIX programs that configure scripts can use (Milestone 34):
# compiling is clang for i386 musl (+ libc++ for C++, PXCXX=1 or called as pxexe++); a link makes a
# whole program (static-PIE ELF with ApexOS's crt0, libc, libc++ and apexos imports).
TOP=$(cd "$(dirname "$0")/.." && pwd)
B=${PXB:-$TOP/build}
SR=$B/px/sysroot
RES=$(clang -print-resource-dir)
CXX=${PXCXX:-0}
case "$(basename "$0")" in *++*) CXX=1;; esac
FL="--target=i686-linux-musl -march=pentium4 -mfpmath=sse -msse2 -fno-stack-protector -fPIE -D__APEXOS__ -U__linux__ -U__linux -Ulinux -U__gnu_linux__ -Wno-everything"
INC="-nostdinc -isystem $SR/include -isystem $TOP/sdk/px/include -isystem $RES/include -I$TOP/sdk/px"
if [ "$CXX" = 1 ]; then CC="clang++ $FL -D_LIBCPP_HAS_THREAD_API_PTHREAD -nostdinc++ -isystem $SR/include/c++/v1"; else CC="clang $FL"; fi
for a in "$@"; do case "$a" in -c|-E|-M|-MM|-S) exec $CC $INC "$@";; esac; done
# a link: compile any sources first
out=a.out; objs=(); srcs=(); next=; tmp=$(mktemp -d)
for a in "$@"; do
    if [ -n "$next" ]; then out=$a; next=; continue; fi
    case "$a" in
        -o) next=1;;
        -o*) out=${a#-o};;
        *.c|*.cc|*.cpp|*.cxx|*.C) o=$tmp/$(basename "$a").o; $CC $INC $(printf '%s\n' "$@" | grep -E '^-(D|I|O|f|m|std)' | tr '\n' ' ') -c "$a" -o "$o" || { rm -rf $tmp; exit 1; }; objs+=("$o");;
        *.o|*.a) objs+=("$a");;
        *) ;;
    esac
done
LIBS="$SR/lib/libc.a $SR/lib/libcompiler_rt.a $B/sdk/px/libapexos.so"
[ "$CXX" = 1 ] && LIBS="$SR/lib/libc++.a $SR/lib/libc++abi.a $SR/lib/libunwind.a $B/pxobj/sdk/px/cxa_thread.o $LIBS"
ld -m elf_i386 -pie --no-dynamic-linker -z notext -z noexecstack -z norelro --hash-style=sysv -e _start_apex --eh-frame-hdr -s \
   -o "$out" $B/pxobj/sdk/px/crt0.o "${objs[@]}" $LIBS
r=$?; rm -rf $tmp; exit $r
