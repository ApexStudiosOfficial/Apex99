/* the bits of <string.h> the bundled libraries use, from the kernel's run-time library */
#ifndef _APEX_SHIM_STRING_H
#define _APEX_SHIM_STRING_H
#include <stddef.h>
void  *memset(void *d, int c, size_t n);
void  *memcpy(void *d, const void *s, size_t n);
void  *memmove(void *d, const void *s, size_t n);
int    memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
int    strcmp(const char *a, const char *b);
int    strncmp(const char *a, const char *b, size_t n);
#endif
