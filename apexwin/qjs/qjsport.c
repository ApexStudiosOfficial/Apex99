/*
 * qjsport.c - what QuickJS (Fabrice Bellard and Charlie Gordon's ES2023 engine, MIT licence; see
 * apexwin/qjs/LICENSE) needs from the C library, for Apex Thundershock's JavaScript (Milestone 31).
 * Memory comes from the kernel's pool; the maths is the x87/SSE code shared with the codecs.
 */
#include "../shell.h"

/* ------------------------------------------------------------ memory, with the size in front */
typedef struct { SIZE_T Size; SIZE_T Pad; } JSBLK;      /* 8 or 16 bytes: doubles stay aligned */

void *ApexJsMalloc(size_t n)
{
    JSBLK *b = ExAllocatePoolWithTag(NonPagedPool, sizeof(JSBLK) + (n ? n : 1), 'sJbW');
    if (!b) return NULL;
    b->Size = n;
    return b + 1;
}
void ApexJsFree(void *p) { if (p) ExFreePool((JSBLK *)p - 1); }
size_t ApexJsUsableSize(const void *p) { return p ? ((const JSBLK *)p - 1)->Size : 0; }
void *ApexJsRealloc(void *p, size_t n)
{
    if (!p) return ApexJsMalloc(n);
    if (!n) { ApexJsFree(p); return NULL; }
    JSBLK *b = (JSBLK *)p - 1;
    if (n <= b->Size && n > b->Size / 2) return p;
    void *q = ApexJsMalloc(n);
    if (!q) return NULL;
    memcpy(q, p, MIN(b->Size, (SIZE_T)n));
    ApexJsFree(p);
    return q;
}

/* ------------------------------------------------------------ odds and ends */
#define WEAK __attribute__((weak))       /* other ports (Space Cadet's, the codecs') may have these too */
WEAK __attribute__((noreturn)) void abort(void) { KeBugCheckEx(0xDEAD0006, 0, 0, 0, 0); for (;;) {} }
typedef struct _APXFILE FILE;
WEAK FILE *stdout, *stderr;
WEAK int printf(const char *f, ...) { UNREFERENCED_PARAMETER(f); return 0; }
WEAK int fprintf(FILE *s, const char *f, ...) { UNREFERENCED_PARAMETER(s); UNREFERENCED_PARAMETER(f); return 0; }
WEAK int putchar(int c) { return c; }
WEAK int fputc(int c, FILE *f) { UNREFERENCED_PARAMETER(f); return c; }
WEAK int fputs(const char *s, FILE *f) { UNREFERENCED_PARAMETER(s); UNREFERENCED_PARAMETER(f); return 0; }

/* ------------------------------------------------------------ time: UTC (ApexOS keeps no time zone) */
struct timeval { long tv_sec; long tv_usec; };
typedef long long time_t;
struct tm { int tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year, tm_wday, tm_yday, tm_isdst; long tm_gmtoff; const char *tm_zone; };

WEAK int gettimeofday(struct timeval *tv, void *tz)
{
    UNREFERENCED_PARAMETER(tz);
    LARGE_INTEGER t;
    KeQuerySystemTime(&t);                      /* 100 ns since 1601 */
    LONGLONG us = (t.QuadPart - 116444736000000000LL) / 10;
    tv->tv_sec = (long)(us / 1000000);
    tv->tv_usec = (long)(us % 1000000);
    return 0;
}

WEAK struct tm *localtime_r(const time_t *t, struct tm *r)
{
    /* days since 1970 -> civil date (Howard Hinnant's algorithm) */
    LONGLONG s = *t, days = s / 86400, rem = s % 86400;
    if (rem < 0) { rem += 86400; days--; }
    r->tm_hour = (int)(rem / 3600); r->tm_min = (int)(rem % 3600 / 60); r->tm_sec = (int)(rem % 60);
    r->tm_wday = (int)((days + 4) % 7); if (r->tm_wday < 0) r->tm_wday += 7;
    LONGLONG z = days + 719468, era = (z >= 0 ? z : z - 146096) / 146097;
    LONGLONG doe = z - era * 146097, yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    LONGLONG y = yoe + era * 400, doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    LONGLONG d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9;
    y += m <= 2;
    r->tm_year = (int)(y - 1900); r->tm_mon = (int)(m - 1); r->tm_mday = (int)d;
    r->tm_yday = 0; r->tm_isdst = 0; r->tm_gmtoff = 0; r->tm_zone = "UTC";
    return r;
}

/* ------------------------------------------------------------ the maths the shared code doesn't have */
double exp(double), log(double), sqrt(double), pow(double, double), floor(double), fabs(double);
WEAK double log10(double x) { return log(x) / 2.302585092994045684; }
WEAK double log2(double x) { return log(x) / 0.693147180559945309; }
WEAK double cbrt(double x) { if (x == 0 || x != x) return x; double r = x < 0 ? -pow(-x, 1.0 / 3) : pow(x, 1.0 / 3); return r - (r * r * r - x) / (3 * r * r); }
WEAK double sinh(double x) { double e = exp(x); return (e - 1 / e) / 2; }
WEAK double cosh(double x) { double e = exp(x); return (e + 1 / e) / 2; }
WEAK double tanh(double x) { if (x > 20) return 1; if (x < -20) return -1; double e = exp(2 * x); return (e - 1) / (e + 1); }
WEAK double asinh(double x) { return x < 0 ? -log(-x + sqrt(x * x + 1)) : log(x + sqrt(x * x + 1)); }
WEAK double acosh(double x) { return log(x + sqrt(x * x - 1)); }
WEAK double atanh(double x) { return 0.5 * log((1 + x) / (1 - x)); }
WEAK double expm1(double x)
{
    if (fabs(x) < 1e-5) return x + x * x / 2 + x * x * x / 6;
    return exp(x) - 1;
}
WEAK double log1p(double x)
{
    if (fabs(x) < 1e-4) return x - x * x / 2 + x * x * x / 3;
    return log(1 + x);
}
WEAK double hypot(double x, double y)
{
    x = fabs(x); y = fabs(y);
    if (x != x || y != y) return x + y;
    if (x < y) { double t = x; x = y; y = t; }
    if (x == 0) return 0;
    double r = y / x;
    return x * sqrt(1 + r * r);
}
WEAK double fmin(double a, double b) { return a != a ? b : b != b ? a : a < b ? a : b; }
WEAK double fmax(double a, double b) { return a != a ? b : b != b ? a : a > b ? a : b; }
WEAK long lrint(double x) { double f = floor(x), d = x - f; if (d > 0.5 || (d == 0.5 && ((long)f & 1))) f += 1; return (long)f; }
