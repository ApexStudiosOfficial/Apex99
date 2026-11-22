#ifndef _APEX_SHIM_STDLIB_H
#define _APEX_SHIM_STDLIB_H
#include <stddef.h>
void *ShCodecAlloc(size_t n);
void *ShCodecRealloc(void *p, size_t oldn, size_t n);
void  ShCodecFree(void *p);
static inline int abs(int v) { return v < 0 ? -v : v; }
#define malloc(n) ShCodecAlloc(n)
#define free(p) ShCodecFree(p)
#endif
