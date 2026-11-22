/* x87 maths for the bundled codecs (only the Desktop thread uses the FPU) */
#ifndef _APEX_SHIM_MATH_H
#define _APEX_SHIM_MATH_H
double sqrt(double x);
double sin(double x);
double cos(double x);
double pow(double x, double y);
double ldexp(double x, int e);
double floor(double x);
double ceil(double x);
double fabs(double x);
double exp(double x);
double log(double x);
float  sqrtf(float x);
float  sinf(float x);
float  cosf(float x);
float  powf(float x, float y);
float  floorf(float x);
float  fabsf(float x);
#endif
