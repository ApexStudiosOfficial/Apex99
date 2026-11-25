/* mspackio.h - forced into libmspack's files for SAMHOST.EXE: its messages go to
   samhost.c's log instead of a stderr msvcrt would have to give out */
#include <stdio.h>
#undef stderr
#define stderr mspack_stderr
#define fprintf mspack_fprintf
#define vfprintf mspack_vfprintf
#define fputc mspack_fputc
#define fflush mspack_fflush
extern void *mspack_stderr;
int mspack_fprintf(void *f, const char *fmt, ...);
int mspack_vfprintf(void *f, const char *fmt, __builtin_va_list a);
int mspack_fputc(int c, void *f);
int mspack_fflush(void *f);
