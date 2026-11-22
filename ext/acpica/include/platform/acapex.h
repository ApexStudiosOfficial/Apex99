/*
 * acapex.h - ACPICA's platform header for ApexOS (Milestone 35): the kernel's own string and
 * memory functions, 32- or 64-bit, many threads (the OS layer is kernel/acpi/oslapex.c).
 */
#ifndef __ACAPEX_H__
#define __ACAPEX_H__

#if defined(__x86_64__)
#define ACPI_MACHINE_WIDTH          64
#else
#define ACPI_MACHINE_WIDTH          32
#define ACPI_USE_NATIVE_DIVIDE
#define ACPI_USE_NATIVE_MATH64
#endif

#define COMPILER_DEPENDENT_INT64    long long
#define COMPILER_DEPENDENT_UINT64   unsigned long long

#define ACPI_USE_SYSTEM_CLIBRARY
#define ACPI_USE_DO_WHILE_0
#define ACPI_USE_LOCAL_CACHE
#define ACPI_CPU_FLAGS              unsigned long
#define ACPI_FLUSH_CPU_CACHE()      __asm__ __volatile__("wbinvd" ::: "memory")
#define ACPI_DEBUGGER_COMMAND_PROMPT '-'

/* the kernel's C library (kernel/rtl) and the rest from kernel/acpi/oslapex.c */
typedef __SIZE_TYPE__ acpi_size_t;
void *memcpy(void *d, const void *s, acpi_size_t n);
void *memmove(void *d, const void *s, acpi_size_t n);
void *memset(void *d, int c, acpi_size_t n);
int memcmp(const void *a, const void *b, acpi_size_t n);
acpi_size_t strlen(const char *s);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, acpi_size_t n);
char *strcpy(char *d, const char *s);
char *strncpy(char *d, const char *s, acpi_size_t n);
char *strcat(char *d, const char *s);
char *strncat(char *d, const char *s, acpi_size_t n);
char *strchr(const char *s, int c);
char *strstr(const char *h, const char *n);
unsigned long strtoul(const char *s, char **e, int base);
int toupper(int c);
int tolower(int c);
#define isdigit(c)  ((c) >= '0' && (c) <= '9')
#define isxdigit(c) (isdigit(c) || ((c) >= 'a' && (c) <= 'f') || ((c) >= 'A' && (c) <= 'F'))
#define isspace(c)  ((c) == ' ' || ((c) >= 9 && (c) <= 13))
#define isprint(c)  ((c) >= 0x20 && (c) < 0x7F)
#define isupper(c)  ((c) >= 'A' && (c) <= 'Z')
#define islower(c)  ((c) >= 'a' && (c) <= 'z')

#endif
