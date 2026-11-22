#pragma once
#include <stddef.h>
size_t ApexJsUsableSize(const void *p);
#define malloc_usable_size ApexJsUsableSize
