#ifndef _APEX_SHIM_STDIO_H
#define _APEX_SHIM_STDIO_H
#include <stddef.h>
#include <stdarg.h>
int _snprintf(char *b, size_t n, const char *f, ...);
#define sprintf(b, ...) _snprintf((b), 256, __VA_ARGS__)
#define snprintf _snprintf
#endif
