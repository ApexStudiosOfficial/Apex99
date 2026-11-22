/*
 * crtstr.c - msvcrt: memory and string functions, narrow, wide and "multibyte" (a single
 * byte here: the code page is 1252), character classes, and integer conversions.
 */
#include "crt.h"

static int Up(int c) { return (c >= 'a' && c <= 'z') || (c >= 0xE0 && c <= 0xFE && c != 0xF7) ? c - 32 : c == 0x9A || c == 0x9C || c == 0x9E ? c - 16 : c == 0xFF ? 0x9F : c; }
static int Low(int c) { return (c >= 'A' && c <= 'Z') || (c >= 0xC0 && c <= 0xDE && c != 0xD7) ? c + 32 : c == 0x8A || c == 0x8C || c == 0x8E ? c + 16 : c == 0x9F ? 0xFF : c; }
static WCHAR WUp(WCHAR c) { return W32Upper(c); }
static WCHAR WLow(WCHAR c) { return W32Lower(c); }

/* ------------------------------------------------------------ memory */
void *__cdecl msvcrt_memcpy(void *d, const void *s, size_t n) { return memmove(d, s, n); }   /* overlapping copies work, as they do in msvcrt */
void *__cdecl msvcrt_memmove(void *d, const void *s, size_t n) { return memmove(d, s, n); }
void *__cdecl msvcrt_memset(void *d, int c, size_t n) { return memset(d, c, n); }
int __cdecl msvcrt_memcmp(const void *a, const void *b, size_t n) { return memcmp(a, b, n); }
void *__cdecl msvcrt_memchr(const void *s, int c, size_t n)
{
    const UCHAR *p = s;
    for (size_t i = 0; i < n; i++) if (p[i] == (UCHAR)c) return (void *)(p + i);
    return NULL;
}
int __cdecl msvcrt__memicmp(const void *a, const void *b, size_t n)
{
    const UCHAR *x = a, *y = b;
    for (size_t i = 0; i < n; i++) { int d = Low(x[i]) - Low(y[i]); if (d) return d; }
    return 0;
}
void *__cdecl msvcrt__memccpy(void *d, const void *s, int c, size_t n)
{
    UCHAR *o = d;
    const UCHAR *i = s;
    for (size_t k = 0; k < n; k++) { o[k] = i[k]; if (i[k] == (UCHAR)c) return o + k + 1; }
    return NULL;
}
int __cdecl msvcrt_memcpy_s(void *d, size_t dn, const void *s, size_t n) { if (n > dn) { if (d && dn) memset(d, 0, dn); return CRT_ERANGE; } memmove(d, s, n); return 0; }
int __cdecl msvcrt_memmove_s(void *d, size_t dn, const void *s, size_t n) { return msvcrt_memcpy_s(d, dn, s, n); }
void __cdecl msvcrt__swab(char *s, char *d, int n) { for (int i = 0; i + 1 < n; i += 2) { char t = s[i]; d[i] = s[i + 1]; d[i + 1] = t; } }

/* ------------------------------------------------------------ narrow strings */
size_t __cdecl msvcrt_strlen(const char *s) { return strlen(s); }
size_t __cdecl msvcrt_strnlen(const char *s, size_t n) { size_t i = 0; while (i < n && s[i]) i++; return i; }
char *__cdecl msvcrt_strcpy(char *d, const char *s) { char *r = d; while ((*d++ = *s++)) {} return r; }
char *__cdecl msvcrt_strncpy(char *d, const char *s, size_t n)
{
    size_t i = 0;
    for (; i < n && s[i]; i++) d[i] = s[i];
    for (; i < n; i++) d[i] = 0;
    return d;
}
char *__cdecl msvcrt_strcat(char *d, const char *s) { msvcrt_strcpy(d + strlen(d), s); return d; }
char *__cdecl msvcrt_strncat(char *d, const char *s, size_t n)
{
    char *e = d + strlen(d);
    size_t i = 0;
    for (; i < n && s[i]; i++) e[i] = s[i];
    e[i] = 0;
    return d;
}
int __cdecl msvcrt_strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return (UCHAR)*a < (UCHAR)*b ? -1 : (UCHAR)*a > (UCHAR)*b;
}
int __cdecl msvcrt_strncmp(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (a[i] != b[i]) return (UCHAR)a[i] < (UCHAR)b[i] ? -1 : 1;
        if (!a[i]) return 0;
    }
    return 0;
}
int __cdecl msvcrt__stricmp(const char *a, const char *b)
{
    for (;; a++, b++) {
        int x = Low((UCHAR)*a), y = Low((UCHAR)*b);
        if (x != y || !x) return x - y;
    }
}
int __cdecl msvcrt__strcmpi(const char *a, const char *b) { return msvcrt__stricmp(a, b); }
int __cdecl msvcrt__strnicmp(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        int x = Low((UCHAR)a[i]), y = Low((UCHAR)b[i]);
        if (x != y || !x) return x - y;
    }
    return 0;
}
int __cdecl msvcrt_strcoll(const char *a, const char *b) { return msvcrt_strcmp(a, b); }
int __cdecl msvcrt__stricoll(const char *a, const char *b) { return msvcrt__stricmp(a, b); }
int __cdecl msvcrt__strncoll(const char *a, const char *b, size_t n) { return msvcrt_strncmp(a, b, n); }
int __cdecl msvcrt__strnicoll(const char *a, const char *b, size_t n) { return msvcrt__strnicmp(a, b, n); }
size_t __cdecl msvcrt_strxfrm(char *d, const char *s, size_t n) { size_t l = strlen(s); if (d && n) { msvcrt_strncpy(d, s, n); if (l >= n) d[n - 1] = 0; } return l; }
char *__cdecl msvcrt_strchr(const char *s, int c) { for (;; s++) { if (*s == (char)c) return (char *)s; if (!*s) return NULL; } }
char *__cdecl msvcrt_strrchr(const char *s, int c) { const char *r = NULL; for (;; s++) { if (*s == (char)c) r = s; if (!*s) return (char *)r; } }
char *__cdecl msvcrt_strstr(const char *s, const char *f)
{
    size_t n = strlen(f);
    if (!n) return (char *)s;
    for (; *s; s++) if (*s == *f && !msvcrt_strncmp(s, f, n)) return (char *)s;
    return NULL;
}
size_t __cdecl msvcrt_strspn(const char *s, const char *set) { size_t i = 0; while (s[i] && msvcrt_strchr(set, s[i])) i++; return i; }
size_t __cdecl msvcrt_strcspn(const char *s, const char *set) { size_t i = 0; while (s[i] && !msvcrt_strchr(set, s[i])) i++; return i; }
char *__cdecl msvcrt_strpbrk(const char *s, const char *set) { for (; *s; s++) if (msvcrt_strchr(set, *s)) return (char *)s; return NULL; }
char *__cdecl msvcrt_strtok_s(char *s, const char *d, char **ctx)
{
    if (!s) s = *ctx;
    if (!s) return NULL;
    s += msvcrt_strspn(s, d);
    if (!*s) { *ctx = NULL; return NULL; }
    char *e = s + msvcrt_strcspn(s, d);
    if (*e) *e++ = 0;
    *ctx = e;
    return s;
}
char *__cdecl msvcrt_strtok(char *s, const char *d) { return msvcrt_strtok_s(s, d, &Crt()->StrtokNext); }
char *__cdecl msvcrt__strdup(const char *s)
{
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char *d = msvcrt_malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}
char *__cdecl msvcrt__strupr(char *s) { for (char *p = s; *p; p++) *p = (char)Up((UCHAR)*p); return s; }
char *__cdecl msvcrt__strlwr(char *s) { for (char *p = s; *p; p++) *p = (char)Low((UCHAR)*p); return s; }
int __cdecl msvcrt__strupr_s(char *s, size_t n) { UNREFERENCED_PARAMETER(n); msvcrt__strupr(s); return 0; }
int __cdecl msvcrt__strlwr_s(char *s, size_t n) { UNREFERENCED_PARAMETER(n); msvcrt__strlwr(s); return 0; }
char *__cdecl msvcrt__strrev(char *s)
{
    size_t n = strlen(s);
    for (size_t i = 0; i < n / 2; i++) { char t = s[i]; s[i] = s[n - 1 - i]; s[n - 1 - i] = t; }
    return s;
}
char *__cdecl msvcrt__strset(char *s, int c) { for (char *p = s; *p; p++) *p = (char)c; return s; }
char *__cdecl msvcrt__strnset(char *s, int c, size_t n) { for (size_t i = 0; i < n && s[i]; i++) s[i] = (char)c; return s; }
int __cdecl msvcrt_strcpy_s(char *d, size_t n, const char *s)
{
    if (!d || !n) return CRT_EINVAL;
    size_t l = strlen(s);
    if (l >= n) { d[0] = 0; return CRT_ERANGE; }
    memcpy(d, s, l + 1);
    return 0;
}
int __cdecl msvcrt_strcat_s(char *d, size_t n, const char *s)
{
    if (!d || !n) return CRT_EINVAL;
    size_t a = msvcrt_strnlen(d, n), l = strlen(s);
    if (a + l >= n) { d[0] = 0; return CRT_ERANGE; }
    memcpy(d + a, s, l + 1);
    return 0;
}
int __cdecl msvcrt_strncpy_s(char *d, size_t n, const char *s, size_t c)
{
    if (!d || !n) return CRT_EINVAL;
    size_t l = msvcrt_strnlen(s, c == (size_t)-1 ? n - 1 : c);
    if (l >= n) { if (c == (size_t)-1) l = n - 1; else { d[0] = 0; return CRT_ERANGE; } }
    memcpy(d, s, l);
    d[l] = 0;
    return 0;
}
int __cdecl msvcrt_strncat_s(char *d, size_t n, const char *s, size_t c)
{
    size_t a = msvcrt_strnlen(d, n), l = msvcrt_strnlen(s, c);
    if (a + l >= n) { if (n) d[0] = 0; return CRT_ERANGE; }
    memcpy(d + a, s, l);
    d[a + l] = 0;
    return 0;
}
char *__cdecl msvcrt_strerror(int e)
{
    CRT *c = Crt();
    return e >= 0 && e < 43 ? c->SysErrlist[e] : c->SysErrlist[43];
}
int __cdecl msvcrt_strerror_s(char *b, size_t n, int e) { return msvcrt_strncpy_s(b, n, msvcrt_strerror(e), (size_t)-1); }
char *__cdecl msvcrt__strerror(const char *s)
{
    CRT *c = Crt();
    if (s && *s) W32Sprintf(c->ErrBuf, sizeof(c->ErrBuf), "%s: %s\n", s, msvcrt_strerror(c->Errno));
    else W32Sprintf(c->ErrBuf, sizeof(c->ErrBuf), "%s\n", msvcrt_strerror(c->Errno));
    return c->ErrBuf;
}

/* ------------------------------------------------------------ wide strings */
size_t __cdecl msvcrt_wcslen(const wchar_t *s) { return wcslen(s); }
size_t __cdecl msvcrt_wcsnlen(const wchar_t *s, size_t n) { size_t i = 0; while (i < n && s[i]) i++; return i; }
wchar_t *__cdecl msvcrt_wcscpy(wchar_t *d, const wchar_t *s) { wchar_t *r = d; while ((*d++ = *s++)) {} return r; }
wchar_t *__cdecl msvcrt_wcsncpy(wchar_t *d, const wchar_t *s, size_t n)
{
    size_t i = 0;
    for (; i < n && s[i]; i++) d[i] = s[i];
    for (; i < n; i++) d[i] = 0;
    return d;
}
wchar_t *__cdecl msvcrt_wcscat(wchar_t *d, const wchar_t *s) { msvcrt_wcscpy(d + wcslen(d), s); return d; }
wchar_t *__cdecl msvcrt_wcsncat(wchar_t *d, const wchar_t *s, size_t n)
{
    wchar_t *e = d + wcslen(d);
    size_t i = 0;
    for (; i < n && s[i]; i++) e[i] = s[i];
    e[i] = 0;
    return d;
}
int __cdecl msvcrt_wcscmp(const wchar_t *a, const wchar_t *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a < *b ? -1 : *a > *b;
}
int __cdecl msvcrt_wcsncmp(const wchar_t *a, const wchar_t *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
        if (!a[i]) return 0;
    }
    return 0;
}
int __cdecl msvcrt__wcsicmp(const wchar_t *a, const wchar_t *b)
{
    for (;; a++, b++) {
        int x = WLow(*a), y = WLow(*b);
        if (x != y || !x) return x - y;
    }
}
int __cdecl msvcrt__wcsnicmp(const wchar_t *a, const wchar_t *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        int x = WLow(a[i]), y = WLow(b[i]);
        if (x != y || !x) return x - y;
    }
    return 0;
}
int __cdecl msvcrt_wcscoll(const wchar_t *a, const wchar_t *b) { return msvcrt_wcscmp(a, b); }
int __cdecl msvcrt__wcsicoll(const wchar_t *a, const wchar_t *b) { return msvcrt__wcsicmp(a, b); }
int __cdecl msvcrt__wcsncoll(const wchar_t *a, const wchar_t *b, size_t n) { return msvcrt_wcsncmp(a, b, n); }
int __cdecl msvcrt__wcsnicoll(const wchar_t *a, const wchar_t *b, size_t n) { return msvcrt__wcsnicmp(a, b, n); }
size_t __cdecl msvcrt_wcsxfrm(wchar_t *d, const wchar_t *s, size_t n) { size_t l = wcslen(s); if (d && n) { msvcrt_wcsncpy(d, s, n); if (l >= n) d[n - 1] = 0; } return l; }
wchar_t *__cdecl msvcrt_wcschr(const wchar_t *s, wchar_t c) { for (;; s++) { if (*s == c) return (wchar_t *)s; if (!*s) return NULL; } }
wchar_t *__cdecl msvcrt_wcsrchr(const wchar_t *s, wchar_t c) { const wchar_t *r = NULL; for (;; s++) { if (*s == c) r = s; if (!*s) return (wchar_t *)r; } }
wchar_t *__cdecl msvcrt_wcsstr(const wchar_t *s, const wchar_t *f)
{
    size_t n = wcslen(f);
    if (!n) return (wchar_t *)s;
    for (; *s; s++) if (*s == *f && !msvcrt_wcsncmp(s, f, n)) return (wchar_t *)s;
    return NULL;
}
size_t __cdecl msvcrt_wcsspn(const wchar_t *s, const wchar_t *set) { size_t i = 0; while (s[i] && msvcrt_wcschr(set, s[i])) i++; return i; }
size_t __cdecl msvcrt_wcscspn(const wchar_t *s, const wchar_t *set) { size_t i = 0; while (s[i] && !msvcrt_wcschr(set, s[i])) i++; return i; }
wchar_t *__cdecl msvcrt_wcspbrk(const wchar_t *s, const wchar_t *set) { for (; *s; s++) if (msvcrt_wcschr(set, *s)) return (wchar_t *)s; return NULL; }
wchar_t *__cdecl msvcrt_wcstok_s(wchar_t *s, const wchar_t *d, wchar_t **ctx)
{
    if (!s) s = *ctx;
    if (!s) return NULL;
    s += msvcrt_wcsspn(s, d);
    if (!*s) { *ctx = NULL; return NULL; }
    wchar_t *e = s + msvcrt_wcscspn(s, d);
    if (*e) *e++ = 0;
    *ctx = e;
    return s;
}
wchar_t *__cdecl msvcrt_wcstok(wchar_t *s, const wchar_t *d) { return msvcrt_wcstok_s(s, d, &Crt()->WcstokNext); }
wchar_t *__cdecl msvcrt__wcsdup(const wchar_t *s)
{
    if (!s) return NULL;
    size_t n = (wcslen(s) + 1) * sizeof(wchar_t);
    wchar_t *d = msvcrt_malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}
wchar_t *__cdecl msvcrt__wcsupr(wchar_t *s) { for (wchar_t *p = s; *p; p++) *p = WUp(*p); return s; }
wchar_t *__cdecl msvcrt__wcslwr(wchar_t *s) { for (wchar_t *p = s; *p; p++) *p = WLow(*p); return s; }
int __cdecl msvcrt__wcsupr_s(wchar_t *s, size_t n) { UNREFERENCED_PARAMETER(n); msvcrt__wcsupr(s); return 0; }
int __cdecl msvcrt__wcslwr_s(wchar_t *s, size_t n) { UNREFERENCED_PARAMETER(n); msvcrt__wcslwr(s); return 0; }
wchar_t *__cdecl msvcrt__wcsrev(wchar_t *s)
{
    size_t n = wcslen(s);
    for (size_t i = 0; i < n / 2; i++) { wchar_t t = s[i]; s[i] = s[n - 1 - i]; s[n - 1 - i] = t; }
    return s;
}
wchar_t *__cdecl msvcrt__wcsset(wchar_t *s, wchar_t c) { for (wchar_t *p = s; *p; p++) *p = c; return s; }
wchar_t *__cdecl msvcrt__wcsnset(wchar_t *s, wchar_t c, size_t n) { for (size_t i = 0; i < n && s[i]; i++) s[i] = c; return s; }
int __cdecl msvcrt_wcscpy_s(wchar_t *d, size_t n, const wchar_t *s)
{
    if (!d || !n) return CRT_EINVAL;
    size_t l = wcslen(s);
    if (l >= n) { d[0] = 0; return CRT_ERANGE; }
    memcpy(d, s, (l + 1) * sizeof(wchar_t));
    return 0;
}
int __cdecl msvcrt_wcscat_s(wchar_t *d, size_t n, const wchar_t *s)
{
    size_t a = msvcrt_wcsnlen(d, n), l = wcslen(s);
    if (a + l >= n) { if (n) d[0] = 0; return CRT_ERANGE; }
    memcpy(d + a, s, (l + 1) * sizeof(wchar_t));
    return 0;
}
int __cdecl msvcrt_wcsncpy_s(wchar_t *d, size_t n, const wchar_t *s, size_t c)
{
    if (!d || !n) return CRT_EINVAL;
    size_t l = msvcrt_wcsnlen(s, c == (size_t)-1 ? n - 1 : c);
    if (l >= n) { if (c == (size_t)-1) l = n - 1; else { d[0] = 0; return CRT_ERANGE; } }
    memcpy(d, s, l * sizeof(wchar_t));
    d[l] = 0;
    return 0;
}
int __cdecl msvcrt_wcsncat_s(wchar_t *d, size_t n, const wchar_t *s, size_t c)
{
    size_t a = msvcrt_wcsnlen(d, n), l = msvcrt_wcsnlen(s, c);
    if (a + l >= n) { if (n) d[0] = 0; return CRT_ERANGE; }
    memcpy(d + a, s, l * sizeof(wchar_t));
    d[a + l] = 0;
    return 0;
}
wchar_t *__cdecl msvcrt__wcserror(int e)
{
    static WCHAR buf[96];
    W32AtoW(buf, 96, msvcrt_strerror(e), -1);
    return buf;
}
wchar_t *__cdecl msvcrt_wmemcpy(wchar_t *d, const wchar_t *s, size_t n) { return memmove(d, s, n * 2); }
wchar_t *__cdecl msvcrt_wmemmove(wchar_t *d, const wchar_t *s, size_t n) { return memmove(d, s, n * 2); }
wchar_t *__cdecl msvcrt_wmemset(wchar_t *d, wchar_t c, size_t n) { for (size_t i = 0; i < n; i++) d[i] = c; return d; }
int __cdecl msvcrt_wmemcmp(const wchar_t *a, const wchar_t *b, size_t n) { for (size_t i = 0; i < n; i++) if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1; return 0; }
wchar_t *__cdecl msvcrt_wmemchr(const wchar_t *s, wchar_t c, size_t n) { for (size_t i = 0; i < n; i++) if (s[i] == c) return (wchar_t *)s + i; return NULL; }

/* ------------------------------------------------------------ character classes */
static int Cls(int c) { return c >= -1 && c <= 255 ? CrtCType[c] : 0; }
int __cdecl msvcrt__isctype(int c, int m) { return Cls(c) & m; }
int __cdecl msvcrt_isalpha(int c) { return Cls(c) & (_UPPER | _LOWER); }
int __cdecl msvcrt_isupper(int c) { return Cls(c) & _UPPER; }
int __cdecl msvcrt_islower(int c) { return Cls(c) & _LOWER; }
int __cdecl msvcrt_isdigit(int c) { return Cls(c) & _DIGIT; }
int __cdecl msvcrt_isxdigit(int c) { return Cls(c) & _HEX; }
int __cdecl msvcrt_isspace(int c) { return Cls(c) & _SPACE; }
int __cdecl msvcrt_ispunct(int c) { return Cls(c) & _PUNCT; }
int __cdecl msvcrt_isalnum(int c) { return Cls(c) & (_UPPER | _LOWER | _DIGIT); }
int __cdecl msvcrt_isprint(int c) { return Cls(c) & (_UPPER | _LOWER | _DIGIT | _PUNCT | _BLANK); }
int __cdecl msvcrt_isgraph(int c) { return Cls(c) & (_UPPER | _LOWER | _DIGIT | _PUNCT); }
int __cdecl msvcrt_iscntrl(int c) { return Cls(c) & _CONTROL; }
int __cdecl msvcrt_isblank(int c) { return c == ' ' || c == '\t'; }
int __cdecl msvcrt___isascii(int c) { return (unsigned)c < 0x80; }
int __cdecl msvcrt___toascii(int c) { return c & 0x7F; }
int __cdecl msvcrt___iscsym(int c) { return msvcrt_isalnum(c) || c == '_'; }
int __cdecl msvcrt___iscsymf(int c) { return msvcrt_isalpha(c) || c == '_'; }
int __cdecl msvcrt_toupper(int c) { return c >= 0 && c <= 255 ? Up(c) : c; }
int __cdecl msvcrt_tolower(int c) { return c >= 0 && c <= 255 ? Low(c) : c; }
int __cdecl msvcrt__toupper(int c) { return c - 'a' + 'A'; }
int __cdecl msvcrt__tolower(int c) { return c - 'A' + 'a'; }
int __cdecl msvcrt__isalpha_l(int c, PVOID l) { UNREFERENCED_PARAMETER(l); return msvcrt_isalpha(c); }
int __cdecl msvcrt__toupper_l(int c, PVOID l) { UNREFERENCED_PARAMETER(l); return msvcrt_toupper(c); }
int __cdecl msvcrt__tolower_l(int c, PVOID l) { UNREFERENCED_PARAMETER(l); return msvcrt_tolower(c); }

static int WCls(wchar_t c) { return c < 256 ? CrtCType[c] : (WUp(c) != c ? _LOWER : WLow(c) != c ? _UPPER : (c >= 0x2000 && c < 0x2070) ? _PUNCT : _UPPER | _LOWER); }
int __cdecl msvcrt_iswctype(wchar_t c, unsigned short m) { return WCls(c) & m; }
int __cdecl msvcrt_is_wctype(wchar_t c, unsigned short m) { return WCls(c) & m; }
int __cdecl msvcrt_iswalpha(wchar_t c) { return WCls(c) & (_UPPER | _LOWER); }
int __cdecl msvcrt_iswupper(wchar_t c) { return WCls(c) & _UPPER; }
int __cdecl msvcrt_iswlower(wchar_t c) { return WCls(c) & _LOWER; }
int __cdecl msvcrt_iswdigit(wchar_t c) { return c < 256 && (CrtCType[c] & _DIGIT); }
int __cdecl msvcrt_iswxdigit(wchar_t c) { return c < 256 && (CrtCType[c] & _HEX); }
int __cdecl msvcrt_iswspace(wchar_t c) { return c < 256 ? (CrtCType[c] & _SPACE) : c == 0x2028 || c == 0x3000; }
int __cdecl msvcrt_iswpunct(wchar_t c) { return WCls(c) & _PUNCT; }
int __cdecl msvcrt_iswalnum(wchar_t c) { return WCls(c) & (_UPPER | _LOWER | _DIGIT); }
int __cdecl msvcrt_iswprint(wchar_t c) { return c >= 0x20 && c != 0x7F && !(c >= 0x80 && c < 0xA0); }
int __cdecl msvcrt_iswgraph(wchar_t c) { return c > 0x20 && c != 0x7F && !(c >= 0x80 && c <= 0xA0); }
int __cdecl msvcrt_iswcntrl(wchar_t c) { return c < 0x20 || c == 0x7F || (c >= 0x80 && c < 0xA0); }
int __cdecl msvcrt_iswascii(wchar_t c) { return c < 0x80; }
wchar_t __cdecl msvcrt_towupper(wchar_t c) { return WUp(c); }
wchar_t __cdecl msvcrt_towlower(wchar_t c) { return WLow(c); }

/* ------------------------------------------------------------ integers */
static ULONGLONG ParseU(const char *s, const char **end, int base, BOOLEAN *neg, BOOLEAN *over, ULONGLONG limit)
{
    const char *p = s;
    while (CrtCType[(UCHAR)*p] & _SPACE) p++;
    *neg = FALSE;
    *over = FALSE;
    if (*p == '+' || *p == '-') { *neg = *p == '-'; p++; }
    if ((base == 0 || base == 16) && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) { p += 2; base = 16; }
    else if (base == 0) base = p[0] == '0' ? 8 : 10;
    ULONGLONG v = 0;
    const char *start = p;
    for (;; p++) {
        int d;
        if (*p >= '0' && *p <= '9') d = *p - '0';
        else if (*p >= 'a' && *p <= 'z') d = *p - 'a' + 10;
        else if (*p >= 'A' && *p <= 'Z') d = *p - 'A' + 10;
        else break;
        if (d >= base) break;
        if (v > (limit - d) / base) *over = TRUE;
        else v = v * base + d;
    }
    if (p == start) { if (end) *end = s; return 0; }
    if (end) *end = p;
    return v;
}
CLONG __cdecl msvcrt_strtol(const char *s, char **e, int b)
{
    BOOLEAN neg, over;
    ULONGLONG v = ParseU(s, (const char **)e, b, &neg, &over, 0xFFFFFFFFull);
    if (!over && !neg && v > 0x7FFFFFFF) over = TRUE;
    if (!over && neg && v > 0x80000000ull) over = TRUE;
    if (over) { Crt()->Errno = CRT_ERANGE; return neg ? (CLONG)0x80000000 : 0x7FFFFFFF; }
    return neg ? -(CLONG)v : (CLONG)v;
}
unsigned CLONG __cdecl msvcrt_strtoul(const char *s, char **e, int b)
{
    BOOLEAN neg, over;
    ULONGLONG v = ParseU(s, (const char **)e, b, &neg, &over, 0xFFFFFFFFull);
    if (over) { Crt()->Errno = CRT_ERANGE; return 0xFFFFFFFF; }
    return neg ? (unsigned CLONG)-(CLONG)v : (unsigned CLONG)v;
}
LONGLONG __cdecl msvcrt__strtoi64(const char *s, char **e, int b)
{
    BOOLEAN neg, over;
    ULONGLONG v = ParseU(s, (const char **)e, b, &neg, &over, ~0ull);
    if (over || (!neg && v > 0x7FFFFFFFFFFFFFFFull) || (neg && v > 0x8000000000000000ull)) { Crt()->Errno = CRT_ERANGE; return neg ? (LONGLONG)0x8000000000000000ull : 0x7FFFFFFFFFFFFFFFll; }
    return neg ? -(LONGLONG)v : (LONGLONG)v;
}
ULONGLONG __cdecl msvcrt__strtoui64(const char *s, char **e, int b)
{
    BOOLEAN neg, over;
    ULONGLONG v = ParseU(s, (const char **)e, b, &neg, &over, ~0ull);
    if (over) { Crt()->Errno = CRT_ERANGE; return ~0ull; }
    return neg ? (ULONGLONG)-(LONGLONG)v : v;
}
LONGLONG __cdecl msvcrt_strtoll(const char *s, char **e, int b) { return msvcrt__strtoi64(s, e, b); }
ULONGLONG __cdecl msvcrt_strtoull(const char *s, char **e, int b) { return msvcrt__strtoui64(s, e, b); }
int __cdecl msvcrt_atoi(const char *s) { BOOLEAN n, o; ULONGLONG v = ParseU(s, NULL, 10, &n, &o, ~0ull); return n ? -(int)v : (int)v; }
CLONG __cdecl msvcrt_atol(const char *s) { return msvcrt_atoi(s); }
LONGLONG __cdecl msvcrt__atoi64(const char *s) { BOOLEAN n, o; ULONGLONG v = ParseU(s, NULL, 10, &n, &o, ~0ull); return n ? -(LONGLONG)v : (LONGLONG)v; }
LONGLONG __cdecl msvcrt_atoll(const char *s) { return msvcrt__atoi64(s); }

/* the wide forms: through a narrow copy (digits are ASCII) */
static VOID Narrow(const wchar_t *s, char *b, size_t n) { size_t i = 0; for (; i + 1 < n && s[i]; i++) b[i] = s[i] < 128 ? (char)s[i] : '?'; b[i] = 0; }
#define WCONV(type, name, nfn) \
    type __cdecl msvcrt_##name(const wchar_t *s, wchar_t **e, int b) { char t[128]; Narrow(s, t, sizeof(t)); char *ne; type r = nfn(t, &ne, b); if (e) *e = (wchar_t *)s + (ne - t); return r; }
WCONV(CLONG, wcstol, msvcrt_strtol)
WCONV(unsigned CLONG, wcstoul, msvcrt_strtoul)
WCONV(LONGLONG, _wcstoi64, msvcrt__strtoi64)
WCONV(ULONGLONG, _wcstoui64, msvcrt__strtoui64)
int __cdecl msvcrt__wtoi(const wchar_t *s) { char t[64]; Narrow(s, t, sizeof(t)); return msvcrt_atoi(t); }
CLONG __cdecl msvcrt__wtol(const wchar_t *s) { return msvcrt__wtoi(s); }
LONGLONG __cdecl msvcrt__wtoi64(const wchar_t *s) { char t[64]; Narrow(s, t, sizeof(t)); return msvcrt__atoi64(t); }

static char *ToStr(ULONGLONG v, BOOLEAN neg, char *out, int base)
{
    char tmp[72];
    int n = 0;
    if (base < 2 || base > 36) base = 10;
    do { int d = (int)(v % base); tmp[n++] = (char)(d < 10 ? '0' + d : 'a' + d - 10); v /= base; } while (v);
    char *o = out;
    if (neg) *o++ = '-';
    while (n) *o++ = tmp[--n];
    *o = 0;
    return out;
}
char *__cdecl msvcrt__itoa(int v, char *o, int b) { return ToStr(b == 10 && v < 0 ? (ULONGLONG)-(LONGLONG)v : (ULONG)v, b == 10 && v < 0, o, b); }
char *__cdecl msvcrt__ltoa(CLONG v, char *o, int b) { return msvcrt__itoa(v, o, b); }
char *__cdecl msvcrt__ultoa(unsigned CLONG v, char *o, int b) { return ToStr(v, FALSE, o, b); }
char *__cdecl msvcrt__i64toa(LONGLONG v, char *o, int b) { return ToStr(b == 10 && v < 0 ? (ULONGLONG)-v : (ULONGLONG)v, b == 10 && v < 0, o, b); }
char *__cdecl msvcrt__ui64toa(ULONGLONG v, char *o, int b) { return ToStr(v, FALSE, o, b); }
int __cdecl msvcrt__itoa_s(int v, char *o, size_t n, int b) { char t[72]; msvcrt__itoa(v, t, b); return msvcrt_strcpy_s(o, n, t); }
int __cdecl msvcrt__ltoa_s(CLONG v, char *o, size_t n, int b) { return msvcrt__itoa_s(v, o, n, b); }
int __cdecl msvcrt__ultoa_s(unsigned CLONG v, char *o, size_t n, int b) { char t[72]; msvcrt__ultoa(v, t, b); return msvcrt_strcpy_s(o, n, t); }
int __cdecl msvcrt__i64toa_s(LONGLONG v, char *o, size_t n, int b) { char t[72]; msvcrt__i64toa(v, t, b); return msvcrt_strcpy_s(o, n, t); }
int __cdecl msvcrt__ui64toa_s(ULONGLONG v, char *o, size_t n, int b) { char t[72]; msvcrt__ui64toa(v, t, b); return msvcrt_strcpy_s(o, n, t); }
static wchar_t *Widen(const char *a, wchar_t *w) { size_t i = 0; for (; a[i]; i++) w[i] = (UCHAR)a[i]; w[i] = 0; return w; }
wchar_t *__cdecl msvcrt__itow(int v, wchar_t *o, int b) { char t[72]; return Widen(msvcrt__itoa(v, t, b), o); }
wchar_t *__cdecl msvcrt__ltow(CLONG v, wchar_t *o, int b) { char t[72]; return Widen(msvcrt__ltoa(v, t, b), o); }
wchar_t *__cdecl msvcrt__ultow(unsigned CLONG v, wchar_t *o, int b) { char t[72]; return Widen(msvcrt__ultoa(v, t, b), o); }
wchar_t *__cdecl msvcrt__i64tow(LONGLONG v, wchar_t *o, int b) { char t[72]; return Widen(msvcrt__i64toa(v, t, b), o); }
wchar_t *__cdecl msvcrt__ui64tow(ULONGLONG v, wchar_t *o, int b) { char t[72]; return Widen(msvcrt__ui64toa(v, t, b), o); }
int __cdecl msvcrt__itow_s(int v, wchar_t *o, size_t n, int b) { wchar_t t[72]; msvcrt__itow(v, t, b); return msvcrt_wcscpy_s(o, n, t); }

/* ------------------------------------------------------------ multibyte: one byte per character */
int __cdecl msvcrt_mblen(const char *s, size_t n) { return !s ? 0 : !n ? -1 : *s ? 1 : 0; }
int __cdecl msvcrt_mbtowc(wchar_t *w, const char *s, size_t n)
{
    if (!s) return 0;
    if (!n) return -1;
    if (w) W32AtoW(w, 1, s, 1);
    return *s ? 1 : 0;
}
int __cdecl msvcrt_wctomb(char *s, wchar_t w) { if (!s) return 0; W32WtoA(s, 1, &w, 1); return 1; }
size_t __cdecl msvcrt_mbstowcs(wchar_t *w, const char *s, size_t n)
{
    size_t l = strlen(s);
    if (!w) return l;
    size_t k = MIN(l, n);
    W32AtoW(w, (ULONG)k, s, (LONG)k);
    if (k < n) w[k] = 0;
    return k;
}
size_t __cdecl msvcrt_wcstombs(char *s, const wchar_t *w, size_t n)
{
    size_t l = wcslen(w);
    if (!s) return l;
    size_t k = MIN(l, n);
    W32WtoA(s, (ULONG)k, w, (LONG)k);
    if (k < n) s[k] = 0;
    return k;
}
int __cdecl msvcrt_mbstowcs_s(size_t *r, wchar_t *w, size_t n, const char *s, size_t c)
{
    size_t k = MIN(strlen(s), c == (size_t)-1 ? (size_t)-1 : c);
    if (w && k >= n) k = n - 1;
    if (w) { W32AtoW(w, (ULONG)k, s, (LONG)k); w[k] = 0; }
    if (r) *r = k + 1;
    return 0;
}
int __cdecl msvcrt_wcstombs_s(size_t *r, char *s, size_t n, const wchar_t *w, size_t c)
{
    size_t k = MIN(wcslen(w), c == (size_t)-1 ? (size_t)-1 : c);
    if (s && k >= n) k = n - 1;
    if (s) { W32WtoA(s, (ULONG)k, w, (LONG)k); s[k] = 0; }
    if (r) *r = k + 1;
    return 0;
}
USHORT __cdecl msvcrt_btowc(int c) { if (c == -1) return 0xFFFF; CHAR a = (CHAR)c; WCHAR w; W32AtoW(&w, 1, &a, 1); return w; }
int __cdecl msvcrt_wctob(USHORT w) { WCHAR c = (WCHAR)w; CHAR a; W32WtoA(&a, 1, &c, 1); return (UCHAR)a; }
size_t __cdecl msvcrt_mbrtowc(wchar_t *w, const char *s, size_t n, PVOID st) { UNREFERENCED_PARAMETER(st); return (size_t)msvcrt_mbtowc(w, s, n); }
size_t __cdecl msvcrt_wcrtomb(char *s, wchar_t w, PVOID st) { UNREFERENCED_PARAMETER(st); return (size_t)msvcrt_wctomb(s, w); }
size_t __cdecl msvcrt_mbrlen(const char *s, size_t n, PVOID st) { UNREFERENCED_PARAMETER(st); return (size_t)msvcrt_mblen(s, n); }
int __cdecl msvcrt_mbsinit(PVOID st) { UNREFERENCED_PARAMETER(st); return 1; }

/* _mbs*: the single-byte forms */
size_t __cdecl msvcrt__mbslen(const unsigned char *s) { return strlen((const char *)s); }
unsigned char *__cdecl msvcrt__mbscpy(unsigned char *d, const unsigned char *s) { return (unsigned char *)msvcrt_strcpy((char *)d, (const char *)s); }
unsigned char *__cdecl msvcrt__mbscat(unsigned char *d, const unsigned char *s) { return (unsigned char *)msvcrt_strcat((char *)d, (const char *)s); }
int __cdecl msvcrt__mbscmp(const unsigned char *a, const unsigned char *b) { return msvcrt_strcmp((const char *)a, (const char *)b); }
int __cdecl msvcrt__mbsicmp(const unsigned char *a, const unsigned char *b) { return msvcrt__stricmp((const char *)a, (const char *)b); }
int __cdecl msvcrt__mbsncmp(const unsigned char *a, const unsigned char *b, size_t n) { return msvcrt_strncmp((const char *)a, (const char *)b, n); }
int __cdecl msvcrt__mbsnbcmp(const unsigned char *a, const unsigned char *b, size_t n) { return msvcrt_strncmp((const char *)a, (const char *)b, n); }
int __cdecl msvcrt__mbsnicmp(const unsigned char *a, const unsigned char *b, size_t n) { return msvcrt__strnicmp((const char *)a, (const char *)b, n); }
int __cdecl msvcrt__mbsnbicmp(const unsigned char *a, const unsigned char *b, size_t n) { return msvcrt__strnicmp((const char *)a, (const char *)b, n); }
int __cdecl msvcrt__mbscoll(const unsigned char *a, const unsigned char *b) { return msvcrt_strcmp((const char *)a, (const char *)b); }
int __cdecl msvcrt__mbsicoll(const unsigned char *a, const unsigned char *b) { return msvcrt__stricmp((const char *)a, (const char *)b); }
unsigned char *__cdecl msvcrt__mbschr(const unsigned char *s, unsigned c) { return (unsigned char *)msvcrt_strchr((const char *)s, (int)c); }
unsigned char *__cdecl msvcrt__mbsrchr(const unsigned char *s, unsigned c) { return (unsigned char *)msvcrt_strrchr((const char *)s, (int)c); }
unsigned char *__cdecl msvcrt__mbsstr(const unsigned char *s, const unsigned char *f) { return (unsigned char *)msvcrt_strstr((const char *)s, (const char *)f); }
unsigned char *__cdecl msvcrt__mbstok(unsigned char *s, const unsigned char *d) { return (unsigned char *)msvcrt_strtok((char *)s, (const char *)d); }
unsigned char *__cdecl msvcrt__mbsinc(const unsigned char *s) { return (unsigned char *)s + 1; }
unsigned char *__cdecl msvcrt__mbsninc(const unsigned char *s, size_t n) { size_t l = strlen((const char *)s); return (unsigned char *)s + MIN(l, n); }
unsigned char *__cdecl msvcrt__mbsdec(const unsigned char *b, const unsigned char *s) { return s > b ? (unsigned char *)s - 1 : NULL; }
unsigned int __cdecl msvcrt__mbsnextc(const unsigned char *s) { return *s; }
size_t __cdecl msvcrt__mbclen(const unsigned char *s) { UNREFERENCED_PARAMETER(s); return 1; }
void __cdecl msvcrt__mbccpy(unsigned char *d, const unsigned char *s) { *d = *s; }
unsigned char *__cdecl msvcrt__mbsupr(unsigned char *s) { return (unsigned char *)msvcrt__strupr((char *)s); }
unsigned char *__cdecl msvcrt__mbslwr(unsigned char *s) { return (unsigned char *)msvcrt__strlwr((char *)s); }
unsigned char *__cdecl msvcrt__mbsrev(unsigned char *s) { return (unsigned char *)msvcrt__strrev((char *)s); }
unsigned char *__cdecl msvcrt__mbsdup(const unsigned char *s) { return (unsigned char *)msvcrt__strdup((const char *)s); }
size_t __cdecl msvcrt__mbsspn(const unsigned char *s, const unsigned char *c) { return msvcrt_strspn((const char *)s, (const char *)c); }
size_t __cdecl msvcrt__mbscspn(const unsigned char *s, const unsigned char *c) { return msvcrt_strcspn((const char *)s, (const char *)c); }
unsigned char *__cdecl msvcrt__mbspbrk(const unsigned char *s, const unsigned char *c) { return (unsigned char *)msvcrt_strpbrk((const char *)s, (const char *)c); }
unsigned char *__cdecl msvcrt__mbsncpy(unsigned char *d, const unsigned char *s, size_t n) { return (unsigned char *)msvcrt_strncpy((char *)d, (const char *)s, n); }
unsigned char *__cdecl msvcrt__mbsnbcpy(unsigned char *d, const unsigned char *s, size_t n) { return (unsigned char *)msvcrt_strncpy((char *)d, (const char *)s, n); }
unsigned char *__cdecl msvcrt__mbsncat(unsigned char *d, const unsigned char *s, size_t n) { return (unsigned char *)msvcrt_strncat((char *)d, (const char *)s, n); }
unsigned char *__cdecl msvcrt__mbsnbcat(unsigned char *d, const unsigned char *s, size_t n) { return (unsigned char *)msvcrt_strncat((char *)d, (const char *)s, n); }
unsigned char *__cdecl msvcrt__mbsset(unsigned char *s, unsigned c) { return (unsigned char *)msvcrt__strset((char *)s, (int)c); }
unsigned char *__cdecl msvcrt__mbsnbset(unsigned char *s, unsigned c, size_t n) { return (unsigned char *)msvcrt__strnset((char *)s, (int)c, n); }
size_t __cdecl msvcrt__mbsnbcnt(const unsigned char *s, size_t n) { return msvcrt_strnlen((const char *)s, n); }
size_t __cdecl msvcrt__mbsnccnt(const unsigned char *s, size_t n) { return msvcrt_strnlen((const char *)s, n); }
int __cdecl msvcrt__ismbblead(unsigned c) { UNREFERENCED_PARAMETER(c); return 0; }
int __cdecl msvcrt__ismbbtrail(unsigned c) { UNREFERENCED_PARAMETER(c); return 0; }
int __cdecl msvcrt__ismbslead(const unsigned char *a, const unsigned char *b) { UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(b); return 0; }
int __cdecl msvcrt__ismbcalpha(unsigned c) { return msvcrt_isalpha((int)c); }
int __cdecl msvcrt__ismbcdigit(unsigned c) { return msvcrt_isdigit((int)c); }
int __cdecl msvcrt__ismbcspace(unsigned c) { return msvcrt_isspace((int)c); }
int __cdecl msvcrt__ismbcupper(unsigned c) { return msvcrt_isupper((int)c); }
int __cdecl msvcrt__ismbclower(unsigned c) { return msvcrt_islower((int)c); }
int __cdecl msvcrt__ismbcprint(unsigned c) { return msvcrt_isprint((int)c); }
int __cdecl msvcrt__ismbcalnum(unsigned c) { return msvcrt_isalnum((int)c); }
int __cdecl msvcrt__ismbcpunct(unsigned c) { return msvcrt_ispunct((int)c); }
int __cdecl msvcrt__ismbbkana(unsigned c) { UNREFERENCED_PARAMETER(c); return 0; }
unsigned __cdecl msvcrt__mbctoupper(unsigned c) { return (unsigned)msvcrt_toupper((int)c); }
unsigned __cdecl msvcrt__mbctolower(unsigned c) { return (unsigned)msvcrt_tolower((int)c); }
unsigned __cdecl msvcrt__mbbtombc(unsigned c) { return c; }
unsigned __cdecl msvcrt__mbctombb(unsigned c) { return c; }
int __cdecl msvcrt__mbbtype(unsigned char c, int t) { UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(t); return 0; }
int __cdecl msvcrt__mbsbtype(const unsigned char *s, size_t n) { UNREFERENCED_PARAMETER(s); UNREFERENCED_PARAMETER(n); return 0; }
