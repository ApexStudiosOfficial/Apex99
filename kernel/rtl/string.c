/*
 * string.c - Rtl memory/string routines and counted Unicode strings
 */
#include "../inc/apex.h"

void *memset(void *d, int c, SIZE_T n)
{
    UCHAR *p = d;
    ULONG v = (UCHAR)c;
    v |= v << 8;
    v |= v << 16;
    while (n && ((ULONG_PTR)p & 3)) { *p++ = (UCHAR)c; n--; }
    ULONG words = n >> 2;
    __asm__ volatile("rep stosl" : "+D"(p), "+c"(words) : "a"(v) : "memory");
    n &= 3;
    while (n--) *p++ = (UCHAR)c;
    return d;
}

void *memcpy(void *d, const void *s, SIZE_T n)
{
    void *ret = d;
    ULONG words = n >> 2, rest = n & 3;
    __asm__ volatile("rep movsl" : "+D"(d), "+S"(s), "+c"(words) :: "memory");
    __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(rest) :: "memory");
    return ret;
}

void *memmove(void *d, const void *s, SIZE_T n)
{
    UCHAR *dp = d;
    const UCHAR *sp = s;
    if (dp == sp || n == 0)
        return d;
    if (dp < sp || dp >= sp + n)
        return memcpy(d, s, n);
    dp += n;
    sp += n;
    while (n--) *--dp = *--sp;
    return d;
}

void *memchr(const void *s, int c, SIZE_T n)
{
    const unsigned char *p = s;
    for (SIZE_T i = 0; i < n; i++) if (p[i] == (unsigned char)c) return (void *)(p + i);
    return NULL;
}

int memcmp(const void *a, const void *b, SIZE_T n)
{
    const UCHAR *p = a, *q = b;
    for (; n; n--, p++, q++)
        if (*p != *q) return *p - *q;
    return 0;
}

SIZE_T strlen(const char *s) { const char *p = s; while (*p) p++; return p - s; }

int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return (UCHAR)*a - (UCHAR)*b;
}

int strncmp(const char *a, const char *b, SIZE_T n)
{
    for (; n; n--, a++, b++) {
        if (*a != *b) return (UCHAR)*a - (UCHAR)*b;
        if (!*a) return 0;
    }
    return 0;
}

static int lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

int _stricmp(const char *a, const char *b)
{
    while (*a && lower(*a) == lower(*b)) { a++; b++; }
    return lower((UCHAR)*a) - lower((UCHAR)*b);
}

char *strcpy(char *d, const char *s) { char *r = d; while ((*d++ = *s++)) { } return r; }

char *strncpy(char *d, const char *s, SIZE_T n)
{
    SIZE_T i = 0;
    for (; i < n && s[i]; i++) d[i] = s[i];
    for (; i < n; i++) d[i] = 0;
    return d;
}

char *strcat(char *d, const char *s) { strcpy(d + strlen(d), s); return d; }

int _strnicmp(const char *a, const char *b, SIZE_T n)
{
    for (SIZE_T i = 0; i < n; i++) {
        int x = lower((unsigned char)a[i]), y = lower((unsigned char)b[i]);
        if (x != y || !x) return x - y;
    }
    return 0;
}

char *strrchr(const char *s, int c)
{
    const char *r = NULL;
    for (; *s; s++) if (*s == (char)c) r = s;
    return (char *)(c ? r : s);
}

char *strncat(char *d, const char *s, SIZE_T n)
{
    char *e = d + strlen(d);
    while (n-- && *s) *e++ = *s++;
    *e = 0;
    return d;
}

char *strstr(const char *h, const char *n)
{
    SIZE_T ln = strlen(n);
    if (!ln) return (char *)h;
    for (; *h; h++)
        if (*h == *n && strncmp(h, n, ln) == 0) return (char *)h;
    return NULL;
}

char *strchr(const char *s, int c)
{
    for (; *s; s++) if (*s == (char)c) return (char *)s;
    return c ? NULL : (char *)s;
}

SIZE_T wcslen(PCWSTR s) { PCWSTR p = s; while (*p) p++; return p - s; }

int wcscmp(PCWSTR a, PCWSTR b)
{
    while (*a && *a == *b) { a++; b++; }
    return (int)*a - (int)*b;
}

WCHAR RtlUpcaseUnicodeChar(WCHAR c) { return (c >= 'a' && c <= 'z') ? c - 32 : c; }

int _wcsicmp(PCWSTR a, PCWSTR b)
{
    while (*a && RtlUpcaseUnicodeChar(*a) == RtlUpcaseUnicodeChar(*b)) { a++; b++; }
    return RtlUpcaseUnicodeChar(*a) - RtlUpcaseUnicodeChar(*b);
}

int _wcsnicmp(PCWSTR a, PCWSTR b, SIZE_T n)
{
    for (; n; n--, a++, b++) {
        WCHAR x = RtlUpcaseUnicodeChar(*a), y = RtlUpcaseUnicodeChar(*b);
        if (x != y) return x - y;
        if (!x) return 0;
    }
    return 0;
}

VOID RtlInitUnicodeString(PUNICODE_STRING Dest, PCWSTR Source)
{
    if (Source) {
        SIZE_T len = wcslen(Source) * sizeof(WCHAR);
        Dest->Length = (USHORT)len;
        Dest->MaximumLength = (USHORT)(len + sizeof(WCHAR));
    } else {
        Dest->Length = Dest->MaximumLength = 0;
    }
    Dest->Buffer = (PWSTR)Source;
}

LONG RtlCompareUnicodeString(PCUNICODE_STRING A, PCUNICODE_STRING B, BOOLEAN CaseInsensitive)
{
    ULONG la = A->Length / 2, lb = B->Length / 2, n = MIN(la, lb);
    for (ULONG i = 0; i < n; i++) {
        WCHAR x = A->Buffer[i], y = B->Buffer[i];
        if (CaseInsensitive) { x = RtlUpcaseUnicodeChar(x); y = RtlUpcaseUnicodeChar(y); }
        if (x != y) return (LONG)x - (LONG)y;
    }
    return (LONG)la - (LONG)lb;
}

BOOLEAN RtlEqualUnicodeString(PCUNICODE_STRING A, PCUNICODE_STRING B, BOOLEAN CaseInsensitive)
{
    return A->Length == B->Length && RtlCompareUnicodeString(A, B, CaseInsensitive) == 0;
}

NTSTATUS RtlDuplicateUnicodeString(PCUNICODE_STRING Source, PUNICODE_STRING Dest)
{
    PWSTR buf = ExAllocatePoolWithTag(NonPagedPool, Source->Length + sizeof(WCHAR), 'rtSU');
    if (!buf) return STATUS_INSUFFICIENT_RESOURCES;
    memcpy(buf, Source->Buffer, Source->Length);
    buf[Source->Length / 2] = 0;
    Dest->Buffer = buf;
    Dest->Length = Source->Length;
    Dest->MaximumLength = Source->Length + sizeof(WCHAR);
    return STATUS_SUCCESS;
}

ULONG RtlUnicodeToAnsi(PCHAR Dest, ULONG DestSize, PCWSTR Src, ULONG SrcChars)
{
    ULONG i = 0;
    if (!DestSize) return 0;
    for (; i < SrcChars && i + 1 < DestSize; i++)
        Dest[i] = Src[i] < 0x80 ? (CHAR)Src[i] : '?';
    Dest[i] = 0;
    return i;
}

ULONG RtlAnsiToUnicode(PWCHAR Dest, ULONG DestChars, PCSTR Src)
{
    ULONG i = 0;
    if (!DestChars) return 0;
    for (; Src[i] && i + 1 < DestChars; i++)
        Dest[i] = (UCHAR)Src[i];
    Dest[i] = 0;
    return i;
}

ULONG RtlRandom(PULONG Seed)
{
    *Seed = *Seed * 1103515245u + 12345u;
    return (*Seed >> 1) & 0x7FFFFFFF;
}

/* ------------------------------------------------------------------
 * 64-bit division helpers normally provided by libgcc
 * ------------------------------------------------------------------ */
ULONGLONG __udivmoddi4(ULONGLONG num, ULONGLONG den, ULONGLONG *rem)
{
    ULONGLONG q = 0, r = 0;
    if (den == 0) { if (rem) *rem = 0; return 0; }
    if ((den >> 32) == 0 && (num >> 32) == 0) {
        ULONG n = (ULONG)num, d = (ULONG)den;
        if (rem) *rem = n % d;
        return n / d;
    }
    for (int i = 63; i >= 0; i--) {
        r = (r << 1) | ((num >> i) & 1);
        if (r >= den) { r -= den; q |= 1ULL << i; }
    }
    if (rem) *rem = r;
    return q;
}

ULONGLONG __udivdi3(ULONGLONG a, ULONGLONG b) { return __udivmoddi4(a, b, NULL); }
ULONGLONG __umoddi3(ULONGLONG a, ULONGLONG b) { ULONGLONG r; __udivmoddi4(a, b, &r); return r; }

LONGLONG __divdi3(LONGLONG a, LONGLONG b)
{
    int neg = (a < 0) ^ (b < 0);
    ULONGLONG q = __udivmoddi4(a < 0 ? -(ULONGLONG)a : (ULONGLONG)a, b < 0 ? -(ULONGLONG)b : (ULONGLONG)b, NULL);
    return neg ? -(LONGLONG)q : (LONGLONG)q;
}

LONGLONG __moddi3(LONGLONG a, LONGLONG b)
{
    ULONGLONG r;
    __udivmoddi4(a < 0 ? -(ULONGLONG)a : (ULONGLONG)a, b < 0 ? -(ULONGLONG)b : (ULONGLONG)b, &r);
    return a < 0 ? -(LONGLONG)r : (LONGLONG)r;
}

LONGLONG __divmoddi4(LONGLONG a, LONGLONG b, LONGLONG *rem)
{
    LONGLONG q = __divdi3(a, b);
    if (rem) *rem = a - q * b;
    return q;
}

PWSTR wcscpy(PWSTR d, PCWSTR s) { PWSTR r = d; while ((*d++ = *s++)) ; return r; }

PWSTR wcsncpy(PWSTR d, PCWSTR s, SIZE_T n)
{
    SIZE_T i = 0;
    for (; i < n && s[i]; i++) d[i] = s[i];
    for (; i < n; i++) d[i] = 0;
    return d;
}

PWSTR wcscat(PWSTR d, PCWSTR s) { wcscpy(d + wcslen(d), s); return d; }
PWSTR wcschr(PCWSTR s, WCHAR c) { for (; *s; s++) if (*s == c) return (PWSTR)s; return c ? NULL : (PWSTR)s; }
PWSTR wcsrchr(PCWSTR s, WCHAR c) { PCWSTR r = NULL; for (; *s; s++) if (*s == c) r = s; return c ? (PWSTR)r : (PWSTR)s; }
