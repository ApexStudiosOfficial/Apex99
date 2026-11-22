/* the bits of <stdlib.h> QuickJS uses, from webjs.c and the kernel's run-time library (Milestone 31) */
#pragma once
#include <stddef.h>
void *ApexJsMalloc(size_t n);
void *ApexJsRealloc(void *p, size_t n);
void  ApexJsFree(void *p);
#define malloc ApexJsMalloc
#define realloc ApexJsRealloc
#define free ApexJsFree
void abort(void) __attribute__((noreturn));
void exit(int) __attribute__((noreturn));
static inline int abs(int v) { return v < 0 ? -v : v; }
static inline long labs(long v) { return v < 0 ? -v : v; }
static inline long long llabs(long long v) { return v < 0 ? -v : v; }
long strtol(const char *s, char **e, int b);
unsigned long strtoul(const char *s, char **e, int b);
long long strtoll(const char *s, char **e, int b);
unsigned long long strtoull(const char *s, char **e, int b);
double strtod(const char *s, char **e);
void qsort(void *b, size_t n, size_t s, int (*c)(const void *, const void *));
char *getenv(const char *n);
int atoi(const char *s);
size_t ApexJsUsableSize(const void *p);
#define malloc_usable_size ApexJsUsableSize
#define alloca __builtin_alloca
