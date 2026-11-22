/*
 * fp_crtmath.c - msvcrt: floating point. The math functions (on the x87, as Visual C++'s
 * runtime does), the FPU control word (_controlfp and friends), strtod/atof, _ecvt/_fcvt/
 * _gcvt and difftime. The _CI* forms (arguments on the FPU stack) are in msvcrt.asm and
 * come here through the msvcrt_CI_ helpers.
 */
#include "crt.h"
int __cdecl msvcrt_strcpy_s(char *d, size_t n, const char *s);

typedef union { double d; ULONGLONG u; struct { ULONG lo, hi; } w; } DBITS;

static double Fsqrt(double x) { __asm__("fsqrt" : "+t"(x)); return x; }
static double Fsin(double x) { __asm__("fsin" : "+t"(x)); return x; }
static double Fcos(double x) { __asm__("fcos" : "+t"(x)); return x; }
static double Ftan(double x) { double r; __asm__("fptan; fstp %%st(0)" : "=t"(r) : "0"(x)); return r; }
static double Fatan2(double y, double x) { double r; __asm__("fpatan" : "=t"(r) : "0"(x), "u"(y) : "st(1)"); return r; }
static double Fyl2x(double y, double x) { double r; __asm__("fyl2x" : "=t"(r) : "0"(x), "u"(y) : "st(1)"); return r; }
/* 2^x = 2^f * 2^i with i the nearest integer and |f| <= 1/2 (f2xm1's range). The split is done in
   C: the old x87 version subtracted the wrong way round and gave 2^(i + (i - x)) when x rounded
   up, so exp() and pow() were wrong for about half their inputs (pow(27, 1/3) was 5.33). */
static double Fexp2(double x)
{
    double i = x, f, r;
    __asm__("frndint" : "+t"(i));
    f = x - i;
    __asm__("f2xm1\n\t" "fld1\n\t" "faddp\n\t" "fscale\n\t" "fstp %%st(1)" : "=t"(r) : "0"(f), "u"(i) : "st(1)");
    return r;
}
static double Frnd(double x, USHORT rc)
{
    USHORT old, cw;
    __asm__ volatile("fnstcw %0" : "=m"(old));
    cw = (USHORT)((old & ~0x0C00) | rc);
    __asm__ volatile("fldcw %0" :: "m"(cw));
    __asm__("frndint" : "+t"(x));
    __asm__ volatile("fldcw %0" :: "m"(old));
    return x;
}

static BOOLEAN IsNan(double x) { DBITS b = { x }; return ((b.w.hi & 0x7FF00000) == 0x7FF00000) && ((b.w.hi & 0xFFFFF) || b.w.lo); }
static BOOLEAN IsInf(double x) { DBITS b = { x }; return (b.w.hi & 0x7FFFFFFF) == 0x7FF00000 && !b.w.lo; }
static double Nan(VOID) { DBITS b; b.u = 0xFFF8000000000000ull; return b.d; }
static double Inf(VOID) { DBITS b; b.u = 0x7FF0000000000000ull; return b.d; }
static VOID Domain(VOID) { Crt()->Errno = CRT_EDOM; }
static VOID Range(VOID) { Crt()->Errno = CRT_ERANGE; }

double __cdecl msvcrt_sqrt(double x) { if (x < 0) { Domain(); return Nan(); } return Fsqrt(x); }
double __cdecl msvcrt_sin(double x) { if (IsInf(x)) { Domain(); return Nan(); } return Fsin(x); }
double __cdecl msvcrt_cos(double x) { if (IsInf(x)) { Domain(); return Nan(); } return Fcos(x); }
double __cdecl msvcrt_tan(double x) { if (IsInf(x)) { Domain(); return Nan(); } return Ftan(x); }
double __cdecl msvcrt_atan(double x) { return Fatan2(x, 1.0); }
double __cdecl msvcrt_atan2(double y, double x) { return Fatan2(y, x); }
double __cdecl msvcrt_asin(double x) { if (x < -1 || x > 1) { Domain(); return Nan(); } return Fatan2(x, Fsqrt(1 - x * x)); }
double __cdecl msvcrt_acos(double x) { if (x < -1 || x > 1) { Domain(); return Nan(); } return Fatan2(Fsqrt(1 - x * x), x); }
double __cdecl msvcrt_exp(double x)
{
    if (IsNan(x)) return x;
    if (x > 709.78) { Range(); return Inf(); }
    if (x < -745.2) return 0;
    return Fexp2(x * 1.4426950408889634074);
}
double __cdecl msvcrt_log(double x)
{
    if (x < 0) { Domain(); return Nan(); }
    if (x == 0) { Range(); return -Inf(); }
    return Fyl2x(0.69314718055994530942, x);
}
double __cdecl msvcrt_log10(double x)
{
    if (x < 0) { Domain(); return Nan(); }
    if (x == 0) { Range(); return -Inf(); }
    return Fyl2x(0.30102999566398119521, x);
}
double __cdecl msvcrt_log2(double x) { if (x <= 0) { Domain(); return x == 0 ? -Inf() : Nan(); } return Fyl2x(1.0, x); }
double __cdecl msvcrt_floor(double x) { return IsNan(x) || IsInf(x) ? x : Frnd(x, 0x0400); }
double __cdecl msvcrt_ceil(double x) { return IsNan(x) || IsInf(x) ? x : Frnd(x, 0x0800); }
double __cdecl msvcrt_fabs(double x) { DBITS b = { x }; b.w.hi &= 0x7FFFFFFF; return b.d; }
double __cdecl msvcrt_fmod(double x, double y)
{
    if (y == 0 || IsInf(x)) { Domain(); return Nan(); }
    double r;
    __asm__("1: fprem\n\t"
            "fnstsw %%ax\n\t"
            "sahf\n\t"
            "jp 1b" : "=t"(r) : "0"(x), "u"(y) : "ax", "cc");
    return r;
}
static BOOLEAN IsInt(double y) { return Frnd(y, 0x0C00) == y; }
double __cdecl msvcrt_pow(double x, double y)
{
    if (y == 0) return 1;
    if (IsNan(x) || IsNan(y)) return Nan();
    if (x == 0) {
        if (y < 0) { Range(); return Inf(); }
        return 0;
    }
    if (x == 1) return 1;
    BOOLEAN neg = FALSE;
    if (x < 0) {
        if (!IsInt(y)) { Domain(); return Nan(); }
        /* an odd power keeps the sign */
        double half = Frnd(y / 2, 0x0C00);
        neg = half * 2 != y;
        x = -x;
    }
    double l = Fyl2x(y, x);            /* y * log2(x) */
    if (l > 1024) { Range(); return neg ? -Inf() : Inf(); }
    if (l < -1080) return neg ? -0.0 : 0;
    double r = Fexp2(l);
    return neg ? -r : r;
}
double __cdecl msvcrt_sinh(double x) { double e = msvcrt_exp(x); return (e - 1 / e) / 2; }
double __cdecl msvcrt_cosh(double x) { double e = msvcrt_exp(x); return (e + 1 / e) / 2; }
double __cdecl msvcrt_tanh(double x)
{
    if (x > 22) return 1;
    if (x < -22) return -1;
    double e = msvcrt_exp(2 * x);
    return (e - 1) / (e + 1);
}
double __cdecl msvcrt_ldexp(double x, int e)
{
    double r;
    double ed = e;
    __asm__("fscale" : "=t"(r) : "0"(x), "u"(ed));
    if (IsInf(r) && !IsInf(x)) Range();
    return r;
}
double __cdecl msvcrt_frexp(double x, int *e)
{
    DBITS b = { x };
    *e = 0;
    if (x == 0 || IsNan(x) || IsInf(x)) return x;
    int ex = (int)((b.w.hi >> 20) & 0x7FF);
    if (!ex) { b.d = x * 18014398509481984.0; ex = (int)((b.w.hi >> 20) & 0x7FF) - 54; }
    *e = ex - 1022;
    b.w.hi = (b.w.hi & 0x800FFFFF) | (1022u << 20);
    return b.d;
}
double __cdecl msvcrt_modf(double x, double *ip)
{
    double i = IsInf(x) ? x : Frnd(x, 0x0C00);
    if (ip) *ip = i;
    return IsInf(x) ? 0 : x - i;
}
double __cdecl msvcrt__hypot(double a, double b) { return Fsqrt(a * a + b * b); }
double __cdecl msvcrt_hypot(double a, double b) { return Fsqrt(a * a + b * b); }
typedef struct { double x, y; } CPLX;
double __cdecl msvcrt__cabs(CPLX c) { return Fsqrt(c.x * c.x + c.y * c.y); }
double __cdecl msvcrt__copysign(double a, double b) { DBITS x = { a }, y = { b }; x.w.hi = (x.w.hi & 0x7FFFFFFF) | (y.w.hi & 0x80000000); return x.d; }
double __cdecl msvcrt_copysign(double a, double b) { return msvcrt__copysign(a, b); }
double __cdecl msvcrt__chgsign(double a) { DBITS x = { a }; x.w.hi ^= 0x80000000; return x.d; }
int __cdecl msvcrt__finite(double x) { return !IsNan(x) && !IsInf(x); }
int __cdecl msvcrt__isnan(double x) { return IsNan(x); }
int __cdecl msvcrt__fpclass(double x)
{
    DBITS b = { x };
    BOOLEAN neg = (b.w.hi & 0x80000000) != 0;
    if (IsNan(x)) return (b.w.hi & 0x80000) ? 2 : 1;                 /* _FPCLASS_QNAN, SNAN */
    if (IsInf(x)) return neg ? 4 : 0x200;
    if (x == 0) return neg ? 0x20 : 0x40;
    if (!(b.w.hi & 0x7FF00000)) return neg ? 0x10 : 0x80;            /* denormal */
    return neg ? 8 : 0x100;
}
double __cdecl msvcrt__logb(double x) { int e; if (x == 0) { Domain(); return -Inf(); } msvcrt_frexp(x, &e); return e - 1; }
double __cdecl msvcrt__scalb(double x, CLONG e) { return msvcrt_ldexp(x, (int)e); }
double __cdecl msvcrt__nextafter(double x, double y)
{
    if (IsNan(x) || IsNan(y)) return Nan();
    if (x == y) return y;
    DBITS b = { x };
    if (x == 0) { b.u = 1; return y > 0 ? b.d : -b.d; }
    if ((x < y) == (x > 0)) b.u++; else b.u--;
    return b.d;
}
double __cdecl msvcrt__j0(double x) { UNREFERENCED_PARAMETER(x); return 0; }
double __cdecl msvcrt__j1(double x) { UNREFERENCED_PARAMETER(x); return 0; }
double __cdecl msvcrt__y0(double x) { UNREFERENCED_PARAMETER(x); return 0; }
double __cdecl msvcrt__y1(double x) { UNREFERENCED_PARAMETER(x); return 0; }
double __cdecl msvcrt_round(double x) { return x < 0 ? -Frnd(-x + 0.5, 0x0400) : Frnd(x + 0.5, 0x0400); }
double __cdecl msvcrt_trunc(double x) { return Frnd(x, 0x0C00); }
float __cdecl msvcrt_sqrtf(float x) { return (float)msvcrt_sqrt(x); }
float __cdecl msvcrt_sinf(float x) { return (float)msvcrt_sin(x); }
float __cdecl msvcrt_cosf(float x) { return (float)msvcrt_cos(x); }
float __cdecl msvcrt_floorf(float x) { return (float)msvcrt_floor(x); }
float __cdecl msvcrt_ceilf(float x) { return (float)msvcrt_ceil(x); }
float __cdecl msvcrt_fabsf(float x) { return (float)msvcrt_fabs(x); }
float __cdecl msvcrt_powf(float x, float y) { return (float)msvcrt_pow(x, y); }
float __cdecl msvcrt_atan2f(float y, float x) { return (float)Fatan2(y, x); }
float __cdecl msvcrt_fmodf(float x, float y) { return (float)msvcrt_fmod(x, y); }

/* the _CI forms in msvcrt.asm call these with the operands as ordinary arguments */
double __cdecl CrtCI1(int op, double x)
{
    switch (op) {
    case 0: return msvcrt_sin(x);
    case 1: return msvcrt_cos(x);
    case 2: return msvcrt_tan(x);
    case 3: return msvcrt_sqrt(x);
    case 4: return msvcrt_exp(x);
    case 5: return msvcrt_log(x);
    case 6: return msvcrt_log10(x);
    case 7: return msvcrt_asin(x);
    case 8: return msvcrt_acos(x);
    case 9: return msvcrt_atan(x);
    case 10: return msvcrt_sinh(x);
    case 11: return msvcrt_cosh(x);
    case 12: return msvcrt_tanh(x);
    }
    return Nan();
}
double __cdecl CrtCI2(int op, double x, double y)
{
    switch (op) {
    case 0: return msvcrt_pow(x, y);
    case 1: return msvcrt_atan2(x, y);
    case 2: return msvcrt_fmod(x, y);
    }
    return Nan();
}

/* ------------------------------------------------------------ the control word */
static ULONG FromX87(USHORT cw)
{
    ULONG r = 0;
    if (cw & 0x01) r |= 0x10;       /* _EM_INVALID */
    if (cw & 0x02) r |= 0x80000;    /* _EM_DENORMAL */
    if (cw & 0x04) r |= 0x08;       /* _EM_ZERODIVIDE */
    if (cw & 0x08) r |= 0x04;       /* _EM_OVERFLOW */
    if (cw & 0x10) r |= 0x02;       /* _EM_UNDERFLOW */
    if (cw & 0x20) r |= 0x01;       /* _EM_INEXACT */
    switch (cw & 0x0C00) { case 0x0400: r |= 0x100; break; case 0x0800: r |= 0x200; break; case 0x0C00: r |= 0x300; break; }
    switch (cw & 0x0300) { case 0x0000: r |= 0x20000; break; case 0x0200: r |= 0x10000; break; }
    if (cw & 0x1000) r |= 0x40000;
    return r;
}
static USHORT ToX87(ULONG v, USHORT cw)
{
    cw &= ~0x1F3F;
    if (v & 0x10) cw |= 0x01;
    if (v & 0x80000) cw |= 0x02;
    if (v & 0x08) cw |= 0x04;
    if (v & 0x04) cw |= 0x08;
    if (v & 0x02) cw |= 0x10;
    if (v & 0x01) cw |= 0x20;
    switch (v & 0x300) { case 0x100: cw |= 0x0400; break; case 0x200: cw |= 0x0800; break; case 0x300: cw |= 0x0C00; break; }
    switch (v & 0x30000) { case 0x00000: cw |= 0x0300; break; case 0x10000: cw |= 0x0200; break; }
    if (v & 0x40000) cw |= 0x1000;
    return cw;
}
unsigned int __cdecl msvcrt__control87(unsigned int v, unsigned int mask)
{
    USHORT cw;
    __asm__ volatile("fnstcw %0" : "=m"(cw));
    ULONG cur = FromX87(cw);
    if (mask) {
        cur = (cur & ~mask) | (v & mask);
        cw = ToX87(cur, cw);
        __asm__ volatile("fldcw %0" :: "m"(cw));
    }
    return cur;
}
unsigned int __cdecl msvcrt__controlfp(unsigned int v, unsigned int mask) { return msvcrt__control87(v, mask & ~0x80000u); }
int __cdecl msvcrt__controlfp_s(unsigned int *cur, unsigned int v, unsigned int mask) { unsigned r = msvcrt__controlfp(v, mask); if (cur) *cur = r; return 0; }
void __cdecl msvcrt___control87_2(unsigned v, unsigned m, unsigned *x87, unsigned *sse) { if (x87) *x87 = msvcrt__control87(v, m); if (sse) *sse = 0; }
static ULONG StatusMap(USHORT sw)
{
    ULONG r = 0;
    if (sw & 0x01) r |= 0x10;
    if (sw & 0x02) r |= 0x80000;
    if (sw & 0x04) r |= 0x08;
    if (sw & 0x08) r |= 0x04;
    if (sw & 0x10) r |= 0x02;
    if (sw & 0x20) r |= 0x01;
    return r;
}
unsigned int __cdecl msvcrt__statusfp(VOID) { USHORT sw; __asm__ volatile("fnstsw %0" : "=m"(sw)); return StatusMap(sw); }
unsigned int __cdecl msvcrt__clearfp(VOID) { USHORT sw; __asm__ volatile("fnstsw %0; fnclex" : "=m"(sw)); return StatusMap(sw); }
void __cdecl msvcrt__fpreset(VOID) { USHORT cw = 0x27F; __asm__ volatile("fninit; fldcw %0" :: "m"(cw)); }

/* ------------------------------------------------------------ text to numbers and back */
double __cdecl msvcrt_strtod(const char *s, char **end)
{
    ULONG used = 0;
    double v = W32StrToD(s, FALSE, &used);
    if (end) *end = (char *)s + used;
    if (IsInf(v)) Range();
    return v;
}
double __cdecl msvcrt_wcstod(const wchar_t *s, wchar_t **end)
{
    ULONG used = 0;
    double v = W32StrToD(s, TRUE, &used);
    if (end) *end = (wchar_t *)s + used;
    if (IsInf(v)) Range();
    return v;
}
double __cdecl msvcrt__strtod_l(const char *s, char **e, PVOID l) { UNREFERENCED_PARAMETER(l); return msvcrt_strtod(s, e); }
double __cdecl msvcrt_atof(const char *s) { return msvcrt_strtod(s, NULL); }
double __cdecl msvcrt__wtof(const wchar_t *s) { return msvcrt_wcstod(s, NULL); }
double __cdecl msvcrt__atof_l(const char *s, PVOID l) { UNREFERENCED_PARAMETER(l); return msvcrt_strtod(s, NULL); }
float __cdecl msvcrt_strtof(const char *s, char **e) { return (float)msvcrt_strtod(s, e); }
typedef struct { double x; } CRT_DOUBLE;
typedef struct { float f; } CRT_FLOAT;
int __cdecl msvcrt__atodbl(CRT_DOUBLE *r, char *s) { r->x = msvcrt_strtod(s, NULL); return 0; }
int __cdecl msvcrt__atoflt(CRT_FLOAT *r, char *s) { r->f = (float)msvcrt_strtod(s, NULL); return 0; }
int __cdecl msvcrt__atoldbl(PVOID r, char *s) { double d = msvcrt_strtod(s, NULL); long double ld = d; memcpy(r, &ld, 10); return 0; }

/* _ecvt: digits only, with the decimal point position and the sign */
static char *Cvt(double v, int ndig, int *dec, int *sign, BOOLEAN Fixed)
{
    CRT *c = Crt();
    char *out = c->EcvtBuf;
    char tmp[340];
    *sign = v < 0 || (v == 0 && msvcrt__copysign(1, v) < 0);
    if (v < 0) v = -v;
    if (ndig < 0) ndig = 0;
    if (ndig > 300) ndig = 300;
    if (v == 0) {
        *dec = Fixed ? 0 : 1;
        int n = Fixed ? ndig : MAX(ndig, 1);
        for (int i = 0; i < n; i++) out[i] = '0';
        out[n] = 0;
        if (!Fixed) *dec = 1;
        return out;
    }
    if (Fixed) {
        /* %f with ndig decimals, then the digits without the point */
        W32Sprintf(tmp, sizeof(tmp), "%.*f", ndig, v);
        char *dot = strchr(tmp, '.');
        int ip = dot ? (int)(dot - tmp) : (int)strlen(tmp);
        int k = 0;
        for (char *p = tmp; *p; p++) if (*p != '.') out[k++] = *p;
        out[k] = 0;
        /* leading zeros move the point */
        int lead = 0;
        while (out[lead] == '0' && lead < ip) lead++;
        memmove(out, out + lead, k - lead + 1);
        *dec = ip - lead;
        if (!out[0]) *dec = -ndig;
        return out;
    }
    W32Sprintf(tmp, sizeof(tmp), "%.*e", MAX(ndig - 1, 0), v);
    char *e = strchr(tmp, 'e');
    int __cdecl msvcrt_atoi(const char *);
    int ex = e ? msvcrt_atoi(e + 1) : 0;
    int k = 0;
    for (char *p = tmp; p < (e ? e : tmp + strlen(tmp)); p++) if (*p >= '0' && *p <= '9') out[k++] = *p;
    if (!ndig) k = 0;
    out[k] = 0;
    *dec = ex + 1;
    return out;
}
char *__cdecl msvcrt__ecvt(double v, int n, int *dec, int *sign) { return Cvt(v, n, dec, sign, FALSE); }
char *__cdecl msvcrt__fcvt(double v, int n, int *dec, int *sign) { return Cvt(v, n, dec, sign, TRUE); }
char *__cdecl msvcrt__gcvt(double v, int n, char *buf)
{
    W32Sprintf(buf, 340, "%.*g", n, v);
    return buf;
}
int __cdecl msvcrt__ecvt_s(char *b, size_t n, double v, int d, int *dec, int *sign) { char *r = Cvt(v, d, dec, sign, FALSE); return msvcrt_strcpy_s(b, n, r); }
int __cdecl msvcrt__fcvt_s(char *b, size_t n, double v, int d, int *dec, int *sign) { char *r = Cvt(v, d, dec, sign, TRUE); return msvcrt_strcpy_s(b, n, r); }
int __cdecl msvcrt__gcvt_s(char *b, size_t n, double v, int d) { W32Sprintf(b, (ULONG)n, "%.*g", d, v); return 0; }

double __cdecl msvcrt_difftime(CLONG a, CLONG b) { return (double)a - (double)b; }
double __cdecl msvcrt__difftime64(LONGLONG a, LONGLONG b) { return (double)(a - b); }
double __cdecl msvcrt__difftime32(CLONG a, CLONG b) { return (double)a - (double)b; }

/* ------------------------------------------------------------ C99 maths, as the Universal CRT exports it
   (float forms work in double; long double is double in Visual C++) */
float __cdecl msvcrt_tanf(float x) { return (float)(msvcrt_tan(x)); }
float __cdecl msvcrt_asinf(float x) { return (float)(msvcrt_asin(x)); }
float __cdecl msvcrt_acosf(float x) { return (float)(msvcrt_acos(x)); }
float __cdecl msvcrt_atanf(float x) { return (float)(msvcrt_atan(x)); }
float __cdecl msvcrt_expf(float x) { return (float)(msvcrt_exp(x)); }
float __cdecl msvcrt_logf(float x) { return (float)(msvcrt_log(x)); }
float __cdecl msvcrt_log10f(float x) { return (float)(msvcrt_log10(x)); }
float __cdecl msvcrt_log2f(float x) { return (float)(msvcrt_log2(x)); }
float __cdecl msvcrt_sinhf(float x) { return (float)(msvcrt_sinh(x)); }
float __cdecl msvcrt_coshf(float x) { return (float)(msvcrt_cosh(x)); }
float __cdecl msvcrt_tanhf(float x) { return (float)(msvcrt_tanh(x)); }
double __cdecl msvcrt_rint(double x) { return IsNan(x) || IsInf(x) ? x : Frnd(x, 0x0000); }      /* round to nearest even */
double __cdecl msvcrt_nearbyint(double x) { return msvcrt_rint(x); }
float __cdecl msvcrt_rintf(float x) { return (float)(msvcrt_rint(x)); }
float __cdecl msvcrt_roundf(float x) { return (float)(msvcrt_round(x)); }
float __cdecl msvcrt_truncf(float x) { return (float)(msvcrt_trunc(x)); }
CLONG __cdecl msvcrt_lround(double x) { return (CLONG)msvcrt_round(x); }
CLONG __cdecl msvcrt_lroundf(float x) { return (CLONG)msvcrt_round(x); }
LONGLONG __cdecl msvcrt_llround(double x) { return (LONGLONG)msvcrt_round(x); }
LONGLONG __cdecl msvcrt_llroundf(float x) { return (LONGLONG)msvcrt_round(x); }
CLONG __cdecl msvcrt_lrint(double x) { return (CLONG)msvcrt_rint(x); }
CLONG __cdecl msvcrt_lrintf(float x) { return (CLONG)msvcrt_rint(x); }
LONGLONG __cdecl msvcrt_llrint(double x) { return (LONGLONG)msvcrt_rint(x); }
double __cdecl msvcrt_cbrt(double x) { if (x == 0 || IsNan(x) || IsInf(x)) return x; double r = msvcrt_pow(msvcrt_fabs(x), 1.0 / 3.0); return x < 0 ? -r : r; }
float __cdecl msvcrt_cbrtf(float x) { return (float)(msvcrt_cbrt(x)); }
double __cdecl msvcrt_fmax(double a, double b) { return IsNan(a) ? b : IsNan(b) ? a : a > b ? a : b; }
double __cdecl msvcrt_fmin(double a, double b) { return IsNan(a) ? b : IsNan(b) ? a : a < b ? a : b; }
float __cdecl msvcrt_fmaxf(float a, float b) { return (float)msvcrt_fmax(a, b); }
float __cdecl msvcrt_fminf(float a, float b) { return (float)msvcrt_fmin(a, b); }
double __cdecl msvcrt_fdim(double a, double b) { return a > b ? a - b : 0; }
float __cdecl msvcrt__hypotf(float a, float b) { return (float)msvcrt_hypot(a, b); }
float __cdecl msvcrt_hypotf(float a, float b) { return (float)msvcrt_hypot(a, b); }
double __cdecl msvcrt_exp2(double x) { return Fexp2(x); }
float __cdecl msvcrt_exp2f(float x) { return (float)(Fexp2(x)); }
double __cdecl msvcrt_log1p(double x) { return msvcrt_log(1 + x); }
float __cdecl msvcrt_log1pf(float x) { return (float)(msvcrt_log(1 + x)); }
double __cdecl msvcrt_expm1(double x) { return msvcrt_exp(x) - 1; }
float __cdecl msvcrt_expm1f(float x) { return (float)(msvcrt_exp(x) - 1); }
double __cdecl msvcrt_nan(const char *t) { UNREFERENCED_PARAMETER(t); return Nan(); }
float __cdecl msvcrt_nanf(const char *t) { UNREFERENCED_PARAMETER(t); return (float)Nan(); }
float __cdecl msvcrt_copysignf(float a, float b) { return (float)msvcrt__copysign(a, b); }
double __cdecl msvcrt_remainder(double a, double b) { return a - msvcrt_rint(a / b) * b; }
double __cdecl msvcrt_remquo(double a, double b, int *q) { double n = msvcrt_rint(a / b); *q = (int)n; return a - n * b; }
double __cdecl msvcrt_fma(double a, double b, double c) { return a * b + c; }
float __cdecl msvcrt_fmaf(float a, float b, float c) { return a * b + c; }
double __cdecl msvcrt_scalbn(double x, int e) { return msvcrt_ldexp(x, e); }
float __cdecl msvcrt_scalbnf(float x, int e) { return (float)msvcrt_ldexp(x, e); }
float __cdecl msvcrt_ldexpf(float x, int e) { return (float)msvcrt_ldexp(x, e); }
float __cdecl msvcrt_frexpf(float x, int *e) { return (float)msvcrt_frexp(x, e); }
float __cdecl msvcrt_modff(float x, float *ip) { double i; float r = (float)msvcrt_modf(x, &i); *ip = (float)i; return r; }
int __cdecl msvcrt_ilogb(double x) { return (int)msvcrt__logb(x); }
double __cdecl msvcrt_logb(double x) { return msvcrt__logb(x); }
float __cdecl msvcrt__logbf(float x) { return (float)msvcrt__logb(x); }
double __cdecl msvcrt_acosh(double x) { return msvcrt_log(x + Fsqrt(x * x - 1)); }
double __cdecl msvcrt_asinh(double x) { return x < 0 ? -msvcrt_log(-x + Fsqrt(x * x + 1)) : msvcrt_log(x + Fsqrt(x * x + 1)); }
double __cdecl msvcrt_atanh(double x) { return 0.5 * msvcrt_log((1 + x) / (1 - x)); }
/* erf: Abramowitz and Stegun 7.1.26 (about 1e-7), good enough for the programs that ask */
double __cdecl msvcrt_erf(double x)
{
    double s = x < 0 ? -1 : 1, a = msvcrt_fabs(x), t = 1 / (1 + 0.3275911 * a);
    double y = 1 - (((((1.061405429 * t - 1.453152027) * t) + 1.421413741) * t - 0.284496736) * t + 0.254829592) * t * msvcrt_exp(-a * a);
    return s * y;
}
double __cdecl msvcrt_erfc(double x) { return 1 - msvcrt_erf(x); }
/* the gamma function: Lanczos */
double __cdecl msvcrt_lgamma(double x);
double __cdecl msvcrt_tgamma(double x)
{
    static const double g[] = { 0.99999999999980993, 676.5203681218851, -1259.1392167224028, 771.32342877765313, -176.61502916214059,
                                12.507343278686905, -0.13857109526572012, 9.9843695780195716e-6, 1.5056327351493116e-7 };
    if (x < 0.5) return 3.14159265358979323846 / (msvcrt_sin(3.14159265358979323846 * x) * msvcrt_tgamma(1 - x));
    x -= 1;
    double a = g[0], t = x + 7.5;
    for (int i = 1; i < 9; i++) a += g[i] / (x + i);
    return 2.5066282746310002 * msvcrt_pow(t, x + 0.5) * msvcrt_exp(-t) * a;
}
double __cdecl msvcrt_lgamma(double x) { return msvcrt_log(msvcrt_fabs(msvcrt_tgamma(x))); }
/* classification (FP_NAN 2, FP_INFINITE 1, FP_ZERO 0, FP_SUBNORMAL -2, FP_NORMAL -1) */
short __cdecl msvcrt__dclass(double x)
{
    DBITS b = { x };
    ULONG ex = (b.w.hi >> 20) & 0x7FF, man = (b.w.hi & 0xFFFFF) | b.w.lo;
    if (ex == 0x7FF) return man ? 2 : 1;
    if (ex == 0) return man ? -2 : 0;
    return -1;
}
short __cdecl msvcrt__fdclass(float x) { return msvcrt__dclass(x); }
short __cdecl msvcrt__ldclass(double x) { return msvcrt__dclass(x); }
short __cdecl msvcrt__dtest(double *x) { return msvcrt__dclass(*x); }
short __cdecl msvcrt__fdtest(float *x) { return msvcrt__dclass(*x); }
short __cdecl msvcrt__ldtest(double *x) { return msvcrt__dclass(*x); }
int __cdecl msvcrt__dsign(double x) { DBITS b = { x }; return (b.w.hi >> 31) != 0; }
int __cdecl msvcrt__fdsign(float x) { return x < 0 || (x == 0 && 1 / x < 0); }
int __cdecl msvcrt__ldsign(double x) { return msvcrt__dsign(x); }
double __cdecl msvcrt_strtold(const char *s, char **e) { return msvcrt_strtod(s, e); }
float __cdecl msvcrt_wcstof(const wchar_t *s, wchar_t **e) { return (float)msvcrt_wcstod(s, e); }
double __cdecl msvcrt_wcstold(const wchar_t *s, wchar_t **e) { return msvcrt_wcstod(s, e); }
