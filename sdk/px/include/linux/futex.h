/* linux/futex.h for POSIX programs on ApexOS: just what libc++ needs. musl's
   struct timespec has a 64-bit time_t, so futex waits go through futex_time64. */
#ifndef _APEX_LINUX_FUTEX_H
#define _APEX_LINUX_FUTEX_H
#include <sys/syscall.h>
#undef SYS_futex
#define SYS_futex SYS_futex_time64
#define FUTEX_WAIT 0
#define FUTEX_WAKE 1
#define FUTEX_PRIVATE_FLAG 128
#define FUTEX_WAIT_PRIVATE (FUTEX_WAIT | FUTEX_PRIVATE_FLAG)
#define FUTEX_WAKE_PRIVATE (FUTEX_WAKE | FUTEX_PRIVATE_FLAG)
#endif
