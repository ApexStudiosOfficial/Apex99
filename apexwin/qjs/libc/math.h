#pragma once
double sqrt(double), sin(double), cos(double), tan(double), asin(double), acos(double), atan(double), atan2(double, double);
double pow(double, double), exp(double), log(double), log10(double), log2(double), floor(double), ceil(double), fabs(double);
double fmod(double, double), trunc(double), round(double), cbrt(double), ldexp(double, int), frexp(double, int *);
double sinh(double), cosh(double), tanh(double), asinh(double), acosh(double), atanh(double), expm1(double), log1p(double), hypot(double, double);
double nearbyint(double), rint(double), scalbn(double, int), copysign(double, double), fmin(double, double), fmax(double, double);
long lrint(double);
float fabsf(float);
#define NAN (__builtin_nan(""))
#define INFINITY (__builtin_inf())
#define HUGE_VAL (__builtin_huge_val())
#define isnan(x) __builtin_isnan(x)
#define isinf(x) __builtin_isinf(x)
#define isfinite(x) __builtin_isfinite(x)
#define signbit(x) __builtin_signbit(x)
#define fpclassify(x) __builtin_fpclassify(FP_NAN, FP_INFINITE, FP_NORMAL, FP_SUBNORMAL, FP_ZERO, (x))
#define FP_NAN 0
#define FP_INFINITE 1
#define FP_ZERO 2
#define FP_SUBNORMAL 3
#define FP_NORMAL 4
