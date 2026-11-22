/* BearSSL only reaches this through the compiler intrinsics headers */
#pragma once
#include <stddef.h>
void *malloc(size_t n);
void free(void *p);
int posix_memalign(void **p, size_t a, size_t n);
