#!/bin/sh
# mkuzdoom.sh <build dir> [UZDoom source] - UZDoom for ApexOS, as a POSIX program.
# The build tools (lemon, re2c, zipdir) are built for this machine first; then UZDoom
# (ext/uzdoom) is cross-built with CMake for i386 musl + libc++, its platform layer
# (window, input, video, sound) coming from games/uzdoom/port. Out come
# <build>/uzdoom/UZDOOM.EXE and the .pk3 files it needs.
set -e
B=$(cd "$1" && pwd)
TOP=$(cd "$(dirname "$0")/.." && pwd)
SRC=${2:-$TOP/ext/uzdoom}
SR=$B/px/sysroot
RES=$(clang -print-resource-dir)
W=$B/uzdoom
mkdir -p "$W/host" "$W/target"
export PKG_CONFIG_LIBDIR=/nonexistent PKG_CONFIG_PATH=
# the version it reports: upstream's, not the ApexOS repository's
export GIT_DESCRIBE=${UZ_VERSION:-5.1.0-pre-g62afe5f}
# --------------------------------------------------------------- host tools
if [ ! -f "$W/host/ImportExecutables.cmake" ]; then
    cmake -G Ninja -S "$TOP/games/uzdoom/hosttools" -B "$W/host" -DUZ="$SRC" -DCMAKE_BUILD_TYPE=Release > "$W/host.log" 2>&1
    ninja -C "$W/host" >> "$W/host.log" 2>&1 || { tail -20 "$W/host.log"; exit 1; }
fi
# --------------------------------------------------------------- UZDoom
CFLAGS="-march=pentium4 -msse2 -mfpmath=sse -fno-stack-protector -fPIE -nostdinc -isystem $SR/include -isystem $TOP/sdk/px/include -isystem $RES/include -I$TOP/sdk/px -D__APEXOS__ -DAPEXOS -DZ7_AFFINITY_DISABLE"
cat > "$W/toolchain.cmake" <<EOT
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR i686)
set(CMAKE_C_COMPILER clang)
set(CMAKE_CXX_COMPILER clang++)
set(CMAKE_C_COMPILER_TARGET i686-linux-musl)
set(CMAKE_CXX_COMPILER_TARGET i686-linux-musl)
set(CMAKE_AR $(command -v llvm-ar))
set(CMAKE_RANLIB $(command -v llvm-ranlib))
set(CMAKE_C_FLAGS_INIT "$CFLAGS")
set(CMAKE_CXX_FLAGS_INIT "-nostdinc++ -isystem $SR/include/c++/v1 $CFLAGS")
set(CMAKE_USER_MAKE_RULES_OVERRIDE $W/rules.cmake)
EOT
LINK="ld -m elf_i386 -pie --no-dynamic-linker -z noexecstack -z norelro --hash-style=sysv -e _start_apex --eh-frame-hdr -s"
LIBS="$SR/lib/libc++.a $SR/lib/libc++abi.a $SR/lib/libunwind.a $SR/lib/libc.a $SR/lib/libcompiler_rt.a $B/sdk/px/libapexos.so"
cat > "$W/rules.cmake" <<EOT
set(CMAKE_C_LINK_EXECUTABLE "$TOP/tools/pxld.sh $LINK -o <TARGET> $B/pxobj/sdk/px/crt0.o <OBJECTS> <LINK_LIBRARIES> $B/pxobj/sdk/px/cxa_thread.o $LIBS")
set(CMAKE_CXX_LINK_EXECUTABLE "$TOP/tools/pxld.sh $LINK -o <TARGET> $B/pxobj/sdk/px/crt0.o <OBJECTS> <LINK_LIBRARIES> $B/pxobj/sdk/px/cxa_thread.o $LIBS")
EOT
if [ ! -f "$W/target/build.ninja" ]; then
    cmake -G Ninja -S "$SRC" -B "$W/target" -DCMAKE_TOOLCHAIN_FILE="$W/toolchain.cmake" -DCMAKE_BUILD_TYPE=Release \
        -DAPEXOS=ON -DAPEXOS_PORT_DIR="$TOP/games/uzdoom/port" -DFORCE_CROSSCOMPILE=ON \
        -DIMPORT_EXECUTABLES="$W/host/ImportExecutables.cmake" -DHAVE_VULKAN=OFF -DHAVE_GLES2=OFF -DNO_OPENAL=ON \
        -DNO_OPENMP=ON -DSEND_ANON_STATS=OFF -DENABLE_IWYU=OFF -DUSE_UPDATER=OFF -DBUILD_NONFREE=ON \
        -DSKIP_INSTALL_ALL=ON -DFT_DISABLE_BZIP2=ON -DFT_DISABLE_PNG=ON -DFT_DISABLE_BROTLI=ON -DFT_DISABLE_HARFBUZZ=ON -DFT_DISABLE_ZLIB=ON -DBUILD_SHARED_LIBS=OFF -DFORCE_NO_LTO=ON -DCAN_DO_MFPMATH=ON > "$W/cmake.log" 2>&1 || { grep -A8 "CMake Error" "$W/cmake.log" | head -40; exit 1; }
fi
ninja -C "$W/target" ${NINJA_TARGETS:-} > "$W/build.log" 2>&1 || { grep -B2 -A12 "FAILED\|error:" "$W/build.log" | head -60; exit 1; }
