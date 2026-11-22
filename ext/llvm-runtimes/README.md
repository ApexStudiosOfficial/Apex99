# LLVM C++ runtimes for ApexOS POSIX programs

libc++, libc++abi and libunwind from LLVM 18.1.8 (https://github.com/llvm/llvm-project,
tag `llvmorg-18.1.8`; Apache 2.0 with LLVM exceptions, see LICENSE.TXT), unmodified,
without their tests and benchmarks. `tools/mkcxxrt.sh` builds them static for i386
against musl into `build/px/sysroot`, so C++ programs (UZDoom) can be built for ApexOS.

`sdk/px/include/linux/futex.h` is the one Linux header libc++ wants; it sends futex
waits through `futex_time64`, because musl's `struct timespec` has a 64-bit `time_t`.
