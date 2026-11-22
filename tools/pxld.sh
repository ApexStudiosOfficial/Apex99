#!/bin/sh
# pxld.sh ld-arguments... - links a POSIX program for ApexOS with ld, dropping the compiler-
# driver options CMake adds (-pthread, -ldl, -lrt and the like are all in musl's libc.a).
args=""
for a in "$@"; do
    case "$a" in
        -pthread|-lpthread|-ldl|-lrt|-lm|-latomic|-rdynamic|-Wl,--as-needed|-fopenmp) ;;
        -Wl,*) args="$args $(echo "$a" | cut -c5- | tr , ' ')" ;;
        *) args="$args $a" ;;
    esac
done
out=$($args 2>&1); st=$?
printf "%s\n" "$out" | grep -v "read-only section\|DT_TEXTREL\|^$" >&2
exit $st
