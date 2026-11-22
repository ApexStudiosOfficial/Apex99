#pragma once
typedef void *jmp_buf[5];
#define setjmp(b) __builtin_setjmp(b)
#define longjmp(b, v) __builtin_longjmp((b), 1)
#define _setjmp setjmp
#define _longjmp longjmp
