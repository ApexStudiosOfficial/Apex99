#!/bin/sh
# mkcxxrt.sh <build dir> [llvm source] - the C++ runtime for POSIX programs: LLVM's libc++,
# libc++abi and libunwind (ext/llvm-runtimes), built static for i386 against musl into
# <build>/px/sysroot (headers in include/c++/v1; libc++.a holds all three).
set -e
B=$(cd "$1" && pwd)
TOP=$(cd "$(dirname "$0")/.." && pwd)
SRC=${2:-$TOP/ext/llvm-runtimes}
SR=$B/px/sysroot
RES=$(clang -print-resource-dir)
W=$B/px/cxxrt
[ -f "$SR/lib/libc++.a" ] && [ "$SR/lib/libc++.a" -nt "$0" ] && exit 0
mkdir -p "$W"
cat > "$W/toolchain.cmake" <<EOT
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR i686)
set(CMAKE_C_COMPILER clang)
set(CMAKE_CXX_COMPILER clang++)
set(CMAKE_C_COMPILER_TARGET i686-linux-musl)
set(CMAKE_CXX_COMPILER_TARGET i686-linux-musl)
set(CMAKE_ASM_COMPILER_TARGET i686-linux-musl)
set(CMAKE_AR $(command -v llvm-ar))
set(CMAKE_RANLIB $(command -v llvm-ranlib))
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
set(CMAKE_C_FLAGS_INIT "-march=pentium4 -msse2 -mfpmath=sse -fno-stack-protector -nostdinc -isystem $SR/include -isystem $TOP/sdk/px/include -isystem $RES/include")
set(CMAKE_CXX_FLAGS_INIT "-march=pentium4 -msse2 -mfpmath=sse -fno-stack-protector -nostdinc++ -nostdinc -isystem $RES/include -isystem $SR/include -isystem $TOP/sdk/px/include")
set(CMAKE_ASM_FLAGS_INIT "-march=pentium4")
EOT
cd "$W"
cmake -G Ninja "$SRC/runtimes" -DCMAKE_TOOLCHAIN_FILE="$W/toolchain.cmake" -DCMAKE_BUILD_TYPE=Release \
    -DLLVM_ENABLE_RUNTIMES="libcxx;libcxxabi;libunwind" -DCMAKE_INSTALL_PREFIX="$SR" -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
    -DLIBCXX_HAS_MUSL_LIBC=ON -DLIBCXX_ENABLE_SHARED=OFF -DLIBCXXABI_ENABLE_SHARED=OFF -DLIBUNWIND_ENABLE_SHARED=OFF \
    -DLIBCXXABI_USE_LLVM_UNWINDER=ON -DLIBCXXABI_ENABLE_STATIC_UNWINDER=ON -DLIBCXXABI_USE_COMPILER_RT=ON \
    -DLIBCXX_USE_COMPILER_RT=ON -DLIBUNWIND_USE_COMPILER_RT=ON -DLIBCXX_INCLUDE_BENCHMARKS=OFF -DLIBCXX_INCLUDE_TESTS=OFF \
    -DLIBCXXABI_INCLUDE_TESTS=OFF -DLIBUNWIND_INCLUDE_TESTS=OFF -DLIBCXX_INCLUDE_DOCS=OFF -DLLVM_INCLUDE_TESTS=OFF \
    -DLIBCXX_ENABLE_STATIC_ABI_LIBRARY=ON -DLIBCXX_STATICALLY_LINK_ABI_IN_STATIC_LIBRARY=ON \
    -DLIBCXXABI_STATICALLY_LINK_UNWINDER_IN_STATIC_LIBRARY=ON -DLIBCXX_HARDENING_MODE=none -DLIBCXX_CXX_ABI=libcxxabi \
    > cmake.log 2>&1 || { tail -20 cmake.log; exit 1; }
ninja install > build.log 2>&1 || { grep -A10 FAILED build.log | head -40; exit 1; }
touch "$SR/lib/libc++.a"
