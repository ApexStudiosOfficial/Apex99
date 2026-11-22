#pragma once
#include <stddef.h>
#include <stdarg.h>
typedef struct _APXFILE FILE;
extern FILE *stdout, *stderr;
#define EOF (-1)
int _snprintf(char *b, size_t n, const char *f, ...);
int _vsnprintf(char *b, size_t n, const char *f, va_list ap);
#define snprintf _snprintf
#define vsnprintf _vsnprintf
int sprintf(char *b, const char *f, ...);
int fprintf(FILE *f, const char *fmt, ...);
int vfprintf(FILE *f, const char *fmt, va_list ap);
int printf(const char *fmt, ...);
int putchar(int c);
int fputc(int c, FILE *f);
int putc(int c, FILE *f);
int fflush(FILE *f);
int fputs(const char *s, FILE *f);
size_t fwrite(const void *p, size_t s, size_t n, FILE *f);
