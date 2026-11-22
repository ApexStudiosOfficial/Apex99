#pragma once
#include <stdint.h>
/* the kernel's printf takes ll for 64 bits on both x86 and x86-64 */
#define __PRI64 "ll"
#define PRId64 __PRI64 "d"
#define PRIu64 __PRI64 "u"
#define PRIx64 __PRI64 "x"
#define PRIX64 __PRI64 "X"
#define PRIo64 __PRI64 "o"
#define PRId32 "d"
#define PRIu32 "u"
#define PRIx32 "x"
#if defined(__x86_64__)
#define PRIdPTR "lld"
#define PRIuPTR "llu"
#define PRIxPTR "llx"
#else
#define PRIdPTR "d"
#define PRIuPTR "u"
#define PRIxPTR "x"
#endif
