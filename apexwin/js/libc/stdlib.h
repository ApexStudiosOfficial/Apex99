#pragma once
#include <stddef.h>
void *ApexJsMalloc(size_t n);
void *ApexJsRealloc(void *p, size_t n);
void ApexJsFree(void *p);
#define malloc ApexJsMalloc
#define realloc ApexJsRealloc
#define free ApexJsFree
void abort(void) __attribute__((noreturn));
void exit(int) __attribute__((noreturn));
static inline int abs(int v) { return v < 0 ? -v : v; }
