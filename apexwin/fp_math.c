/*
 * fp_math.c - the few maths functions the bundled codecs need, on the x87 FPU.
 * The kernel is built without floating point (-mgeneral-regs-only) and doesn't
 * save FPU state on thread switches, so only the Desktop thread may use these
 * (it switches the FPU on with ShFpuEnable before decoding anything).
 */
double sqrt(double x) { double r; __asm__("fsqrt" : "=t"(r) : "0"(x)); return r; }
double sin(double x) { double r; __asm__("fsin" : "=t"(r) : "0"(x)); return r; }
double cos(double x) { double r; __asm__("fcos" : "=t"(r) : "0"(x)); return r; }
double fabs(double x) { return x < 0 ? -x : x; }
double floor(double x)
{
    double r;
    unsigned short cw, ncw;
    __asm__ volatile("fnstcw %0" : "=m"(cw));
    ncw = (unsigned short)((cw & ~0x0C00) | 0x0400);          /* round down */
    __asm__ volatile("fldcw %0" :: "m"(ncw));
    __asm__("frndint" : "=t"(r) : "0"(x));
    __asm__ volatile("fldcw %0" :: "m"(cw));
    return r;
}
double ceil(double x) { return -floor(-x); }
double ldexp(double x, int e) { double r; __asm__("fscale" : "=t"(r) : "0"(x), "u"((double)e)); return r; }
static double exp2_(double x)                      /* 2^x */
{
    double i = floor(x), f = x - i, r;
    __asm__("f2xm1" : "=t"(r) : "0"(f));
    return ldexp(r + 1.0, (int)i);
}
static double log2_(double x) { double r; __asm__("fyl2x" : "=t"(r) : "0"(x), "u"(1.0) : "st(1)"); return r; }
double log(double x) { return log2_(x) * 0.69314718055994530942; }
double exp(double x) { return exp2_(x * 1.44269504088896340736); }
double pow(double x, double y)
{
    if (y == 0) return 1;
    if (x == 0) return 0;
    if (x < 0) {                                         /* only whole powers of negatives */
        long n = (long)y;
        double r = exp2_(y * log2_(-x));
        return (n & 1) ? -r : r;
    }
    return exp2_(y * log2_(x));
}
float sqrtf(float x) { return (float)sqrt(x); }
float sinf(float x) { return (float)sin(x); }
float cosf(float x) { return (float)cos(x); }
float powf(float x, float y) { return (float)pow(x, y); }
float floorf(float x) { return (float)floor(x); }
float fabsf(float x) { return x < 0 ? -x : x; }

/* clear CR0.EM and TS, set MP and NE, and reset the FPU */
void ShFpuEnable(void)
{
    static int done;
    if (done) return;
    unsigned long cr0;
    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    cr0 &= ~((1UL << 2) | (1UL << 3));
    cr0 |= (1UL << 1) | (1UL << 5);
    __asm__ volatile("mov %0, %%cr0" :: "r"(cr0));
    __asm__ volatile("fninit");
    done = 1;
}

/* for Space Cadet Pinball */
double atan2(double y, double x) { double r; __asm__("fpatan" : "=t"(r) : "0"(x), "u"(y) : "st(1)"); return r; }
double atan(double x) { return atan2(x, 1.0); }
double acos(double x) { return atan2(sqrt((1.0 - x) * (1.0 + x)), x); }
double asin(double x) { return atan2(x, sqrt((1.0 - x) * (1.0 + x))); }
double tan(double x) { return sin(x) / cos(x); }
double fmod(double x, double y)
{
    double r;
    __asm__("1: fprem\n\tfnstsw %%ax\n\ttestb $4, %%ah\n\tjnz 1b" : "=t"(r) : "0"(x), "u"(y) : "ax", "cc");
    return r;
}
float fmodf(float x, float y) { return (float)fmod(x, y); }
double round(double x) { return x < 0 ? -floor(-x + 0.5) : floor(x + 0.5); }
float roundf(float x) { return (float)round(x); }
float atan2f(float y, float x) { return (float)atan2(y, x); }
float acosf(float x) { return (float)acos(x); }
float ceilf(float x) { return (float)ceil(x); }
double trunc(double x) { return x < 0 ? -floor(-x) : floor(x); }
float truncf(float x) { return (float)trunc(x); }
float expf(float x) { return (float)exp(x); }
