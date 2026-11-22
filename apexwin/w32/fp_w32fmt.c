/*
 * fp_w32fmt.c - printf and scanf for Windows programs (msvcrt and wsprintf), and strtod.
 * Built with the x87 FPU allowed (the fp_ prefix), so %f, %e and %g work.
 *
 * One engine serves every variant: narrow or wide format strings, narrow or wide output.
 * As in msvcrt, %s means the format's own width (char in printf, wchar_t in wprintf),
 * %S the other one, %hs always narrow and %ls / %ws always wide.
 */
#include "w32.h"

double floor(double);
double pow(double, double);
double log(double);
double fabs(double);

typedef struct {
    PWCHAR OutW;
    PCHAR OutA;
    ULONG Max, Len;
    VOID (*Sink)(PVOID Ctx, WCHAR c);
    PVOID SinkCtx;
} OUTP;

static VOID Put(OUTP *o, WCHAR c)
{
    if (o->Sink) { o->Sink(o->SinkCtx, c); o->Len++; return; }
    if (o->Len + 1 < o->Max) {
        if (o->OutW) o->OutW[o->Len] = c;
        else if (o->OutA) {
            CHAR a;
            W32WtoA(&a, 1, &c, 1);
            o->OutA[o->Len] = c < 0x100 && (c < 0x80 || c >= 0xA0) ? (CHAR)c : a;
        }
    }
    o->Len++;
}

static VOID PutPad(OUTP *o, int n, WCHAR c) { while (n-- > 0) Put(o, c); }

/* ------------------------------------------------------------ floating point */
/* the decimal digits of |v|: up to 18 significant ones, and the exponent of the first */
static int Digits(double v, char *d, int *exp10)
{
    if (v == 0) { d[0] = '0'; *exp10 = 0; return 1; }
    long double x = v;
    int e = (int)floor(log(v) / 2.302585092994045684);
    long double scale = pow(10.0, (double)(e < -300 ? -e - 20 : -e));
    if (e < -300) { x *= 1e20L; }
    x *= scale;
    while (x >= 10.0L) { x /= 10.0L; e++; }
    while (x < 1.0L) { x *= 10.0L; e--; }
    int n = 0;
    for (; n < 18; n++) {
        int k = (int)x;
        if (k > 9) k = 9;
        d[n] = (char)('0' + k);
        x = (x - k) * 10.0L;
    }
    *exp10 = e;
    return n;
}

/* round the digit string at position Keep (digits before it stay); returns the new exponent change */
static int Round(char *d, int n, int Keep)
{
    if (Keep < 0) return 0;
    if (Keep >= n || d[Keep] < '5') return 0;
    int i = Keep - 1;
    for (; i >= 0; i--) {
        if (d[i] == '9') d[i] = '0';
        else { d[i]++; return 0; }
    }
    /* 9.99 -> 10.0 */
    memmove(d + 1, d, n - 1);
    d[0] = '1';
    return 1;
}

static int FormatFloat(char *out, double v, char conv, int prec, BOOLEAN alt, BOOLEAN plus, BOOLEAN space)
{
    int o = 0;
    union { double d; ULONGLONG u; } bits = { v };
    BOOLEAN neg = (bits.u >> 63) != 0;
    ULONG ex = (ULONG)((bits.u >> 52) & 0x7FF);
    if (neg) out[o++] = '-';
    else if (plus) out[o++] = '+';
    else if (space) out[o++] = ' ';
    if (ex == 0x7FF) {
        /* msvcrt's spellings */
        PCSTR s = (bits.u & 0xFFFFFFFFFFFFFULL) ? "1.#QNAN0" : "1.#INF00";
        while (*s) out[o++] = *s++;
        return o;
    }
    if (neg) v = -v;
    if (prec < 0) prec = 6;
    if (prec > 60) prec = 60;
    char d[64];
    int e, n = Digits(v, d, &e);
    for (int i = n; i < 64; i++) d[i] = '0';
    n = 64;
    BOOLEAN upper = conv == 'E' || conv == 'G';
    char c = conv | 0x20;
    if (c == 'g') {
        int p = prec ? prec : 1;
        char t[64];
        memcpy(t, d, 64);
        int te = e + Round(t, n, p);
        if (te < -4 || te >= p) { c = 'e'; prec = p - 1; }
        else { c = 'f'; prec = p - 1 - te; }
        if (!alt) {
            /* %g drops trailing zeros: work out how many digits really matter */
            int sig = p;
            memcpy(t, d, 64);
            te = e + Round(t, n, p);
            while (sig > 1 && t[sig - 1] == '0') sig--;
            if (c == 'f') prec = MAX(sig - 1 - te, 0);
            else prec = sig - 1;
        }
    }
    if (c == 'e') {
        e += Round(d, n, prec + 1);
        out[o++] = d[0];
        if (prec || alt) out[o++] = '.';
        for (int i = 0; i < prec; i++) out[o++] = d[1 + i];
        out[o++] = upper ? 'E' : 'e';
        int ae = e < 0 ? -e : e;
        out[o++] = e < 0 ? '-' : '+';
        /* msvcrt writes three exponent digits */
        out[o++] = (char)('0' + ae / 100);
        out[o++] = (char)('0' + ae / 10 % 10);
        out[o++] = (char)('0' + ae % 10);
        return o;
    }
    /* f: digits before the point are e + 1 */
    int keep = e + 1 + prec;
    if (keep < 0) {
        out[o++] = '0';
        if (prec || alt) out[o++] = '.';
        for (int i = 0; i < prec; i++) out[o++] = '0';
        return o;
    }
    e += Round(d, n, keep);
    if (e < 0) {
        out[o++] = '0';
        if (prec || alt) out[o++] = '.';
        for (int i = 0; i < prec; i++) {
            int pos = i + 1;                 /* places after the point */
            int idx = pos - (-e);            /* d[0] sits at place -e */
            out[o++] = idx >= 0 && idx < 64 ? d[idx] : '0';
            if (o > 360) break;
        }
        return o;
    }
    for (int i = 0; i <= e && o < 330; i++) out[o++] = i < 64 ? d[i] : '0';
    if (prec || alt) out[o++] = '.';
    for (int i = 0; i < prec && o < 380; i++) out[o++] = e + 1 + i < 64 ? d[e + 1 + i] : '0';
    return o;
}

/* ------------------------------------------------------------ printf */
static int Engine(OUTP *o, BOOLEAN WideFmt, const VOID *Fmt, va_list ap, BOOLEAN WinApi)
{
    const CHAR *fa = (const CHAR *)Fmt;
    const WCHAR *fw = (const WCHAR *)Fmt;
#define CH(i) (WideFmt ? fw[i] : (WCHAR)(UCHAR)fa[i])
    ULONG i = 0;
    while (CH(i)) {
        WCHAR c = CH(i++);
        if (c != L'%') { Put(o, c); continue; }
        if (CH(i) == L'%') { Put(o, L'%'); i++; continue; }
        BOOLEAN left = FALSE, plus = FALSE, space = FALSE, alt = FALSE, zero = FALSE;
        for (;; i++) {
            WCHAR f = CH(i);
            if (f == L'-') left = TRUE;
            else if (f == L'+') plus = TRUE;
            else if (f == L' ') space = TRUE;
            else if (f == L'#') alt = TRUE;
            else if (f == L'0') zero = TRUE;
            else break;
        }
        int width = 0, prec = -1;
        if (CH(i) == L'*') { width = va_arg(ap, int); if (width < 0) { left = TRUE; width = -width; } i++; }
        else while (CH(i) >= L'0' && CH(i) <= L'9') width = width * 10 + (CH(i++) - L'0');
        if (CH(i) == L'.') {
            i++;
            prec = 0;
            if (CH(i) == L'*') { prec = va_arg(ap, int); i++; }
            else while (CH(i) >= L'0' && CH(i) <= L'9') prec = prec * 10 + (CH(i++) - L'0');
        }
        /* sizes */
        int size = 0;            /* 0 int, 1 short, 2 long, 3 long long, 'L' long double */
        int strw = 0;            /* 0 the format's own, 1 narrow, 2 wide */
        for (;;) {
            WCHAR s = CH(i);
            if (s == L'h') { size = 1; strw = 1; i++; if (CH(i) == L'h') i++; }
            else if (s == L'l') { i++; if (CH(i) == L'l') { size = 3; i++; } else { size = 2; strw = 2; } }
            else if (s == L'w') { strw = 2; i++; }
            else if (s == L'L') { size = 'L'; i++; }
            else if (s == L'I' && CH(i + 1) == L'6' && CH(i + 2) == L'4') { size = 3; i += 3; }
            else if (s == L'I' && CH(i + 1) == L'3' && CH(i + 2) == L'2') { size = 0; i += 3; }
            else if (s == L'I') { size = sizeof(PVOID) == 8 ? 3 : 0; i++; }
            else if (s == L'z' || s == L'j' || s == L't') { size = s == L'j' || sizeof(PVOID) == 8 ? 3 : 0; i++; }
            else break;
        }
        WCHAR conv = CH(i);
        if (!conv) break;
        i++;
        CHAR num[400];
        int nl = 0;
        BOOLEAN neg = FALSE;
        switch (conv) {
        case L'd': case L'i': case L'u': case L'x': case L'X': case L'o': case L'p': case L'b': {
            ULONGLONG v;
            BOOLEAN sgn = conv == L'd' || conv == L'i';
            if (conv == L'p') { v = (ULONG_PTR)va_arg(ap, PVOID); if (prec < 0) prec = 2 * (int)sizeof(PVOID); }
            else if (size == 3) v = va_arg(ap, ULONGLONG);
            else v = va_arg(ap, ULONG);
            if (sgn) {
                LONGLONG s = size == 3 ? (LONGLONG)v : size == 1 ? (SHORT)v : (LONG)(ULONG)v;
                if (s < 0) { neg = TRUE; v = (ULONGLONG)-s; } else v = (ULONGLONG)s;
            } else if (size == 1) v = (USHORT)v;
            ULONG base = (conv == L'x' || conv == L'X' || conv == L'p') ? 16 : conv == L'o' ? 8 : conv == L'b' ? 2 : 10;
            PCSTR digs = (conv == L'X' || conv == L'p') ? "0123456789ABCDEF" : "0123456789abcdef";
            CHAR rev[70];
            int rn = 0;
            while (v) { rev[rn++] = digs[v % base]; v /= base; }
            if (prec < 0 && !rn) rev[rn++] = '0';
            while (rn < prec && rn < 64) rev[rn++] = '0';
            if (alt && conv == L'o' && (rn == 0 || rev[rn - 1] != '0')) rev[rn++] = '0';
            CHAR pre[3] = { 0 };
            int pn = 0;
            if (neg) pre[pn++] = '-';
            else if (sgn && plus) pre[pn++] = '+';
            else if (sgn && space) pre[pn++] = ' ';
            if (alt && (conv == L'x' || conv == L'X') && rn && !(rn == 1 && rev[0] == '0')) { pre[pn++] = '0'; pre[pn++] = (CHAR)conv; }
            int total = pn + rn;
            if (!left && !(zero && prec < 0)) PutPad(o, width - total, L' ');
            for (int k = 0; k < pn; k++) Put(o, (UCHAR)pre[k]);
            if (!left && zero && prec < 0) PutPad(o, width - total, L'0');
            while (rn) Put(o, (UCHAR)rev[--rn]);
            if (left) PutPad(o, width - total, L' ');
            continue;
        }
        case L'f': case L'F': case L'e': case L'E': case L'g': case L'G': case L'a': case L'A': {
            if (WinApi) { va_arg(ap, double); continue; }      /* wsprintf has no floating point */
#ifdef __x86_64__
            double v = va_arg(ap, double);                  /* Win64: long double is double */
#else
            double v = size == 'L' ? (double)va_arg(ap, long double) : va_arg(ap, double);
#endif
            nl = FormatFloat(num, v, (CHAR)(conv == L'F' ? 'f' : conv == L'a' ? 'e' : conv == L'A' ? 'E' : conv), prec, alt, plus, space);
            int sign = nl && (num[0] == '-' || num[0] == '+' || num[0] == ' ');
            if (!left && !zero) PutPad(o, width - nl, L' ');
            if (sign) Put(o, (UCHAR)num[0]);
            if (!left && zero) PutPad(o, width - nl, L'0');
            for (int k = sign; k < nl; k++) Put(o, (UCHAR)num[k]);
            if (left) PutPad(o, width - nl, L' ');
            continue;
        }
        case L'c': case L'C': {
            BOOLEAN wide = strw == 2 || (strw == 0 && ((conv == L'c') == WideFmt));
            WCHAR ch;
            if (wide) ch = (WCHAR)va_arg(ap, int);
            else { CHAR a = (CHAR)va_arg(ap, int); W32AtoW(&ch, 1, &a, 1); }
            if (!left) PutPad(o, width - 1, L' ');
            Put(o, ch);
            if (left) PutPad(o, width - 1, L' ');
            continue;
        }
        case L's': case L'S': case L'Z': {
            BOOLEAN wide = strw == 2 || (strw == 0 && ((conv == L's') == WideFmt));
            const VOID *s = va_arg(ap, const VOID *);
            if (conv == L'Z' && s) {            /* ANSI_STRING / UNICODE_STRING */
                const USHORT *us = s;
                s = *(const VOID *const *)(us + 2);
            }
            if (!s || !W32IsMapped((ULONG)s, 1)) s = wide ? (const VOID *)L"(null)" : (const VOID *)"(null)";
            int len = 0;
            if (wide) { const WCHAR *w = s; while ((prec < 0 || len < prec) && w[len]) len++; }
            else { const CHAR *a = s; while ((prec < 0 || len < prec) && a[len]) len++; }
            if (!left) PutPad(o, width - len, L' ');
            for (int k = 0; k < len; k++) {
                WCHAR ch;
                if (wide) ch = ((const WCHAR *)s)[k];
                else W32AtoW(&ch, 1, (const CHAR *)s + k, 1);
                Put(o, ch);
            }
            if (left) PutPad(o, width - len, L' ');
            continue;
        }
        case L'n': {
            PVOID p = va_arg(ap, PVOID);
            if (p && !WinApi) { if (size == 1) *(PSHORT)p = (SHORT)o->Len; else *(PLONG)p = (LONG)o->Len; }
            continue;
        }
        default:
            Put(o, conv);
        }
    }
#undef CH
    return (int)o->Len;
}

/* Max counts characters, the NUL included; returns the full length (it may not all fit) */
int W32FormatV(PWCHAR OutW, PCHAR OutA, ULONG Max, BOOLEAN WideFmt, const VOID *Fmt, va_list ap, BOOLEAN WinApi)
{
    OUTP o = { OutW, OutA, Max, 0, NULL, NULL };
    if (!Fmt) { if (Max) { if (OutW) OutW[0] = 0; else if (OutA) OutA[0] = 0; } return 0; }
    int n = Engine(&o, WideFmt, Fmt, ap, WinApi);
    if (Max) {
        ULONG end = MIN((ULONG)n, Max - 1);
        if (OutW) OutW[end] = 0; else if (OutA) OutA[end] = 0;
    }
    return n;
}

/* to a callback (fprintf to a file, the console) */
int W32FormatToSink(VOID (*Sink)(PVOID Ctx, WCHAR c), PVOID Ctx, BOOLEAN WideFmt, const VOID *Fmt, va_list ap)
{
    OUTP o = { NULL, NULL, 0, 0, Sink, Ctx };
    return Engine(&o, WideFmt, Fmt, ap, FALSE);
}

int WINAPIV W32Swprintf(PWCHAR Out, ULONG Max, LPCWSTR Fmt, ...)
{
    va_list ap;
    va_start(ap, Fmt);
    int n = W32FormatV(Out, NULL, Max, TRUE, Fmt, ap, FALSE);
    va_end(ap);
    return MIN(n, (int)Max - 1);
}

int WINAPIV W32Sprintf(PCHAR Out, ULONG Max, LPCSTR Fmt, ...)
{
    va_list ap;
    va_start(ap, Fmt);
    int n = W32FormatV(NULL, Out, Max, FALSE, Fmt, ap, FALSE);
    va_end(ap);
    return MIN(n, (int)Max - 1);
}

/* ------------------------------------------------------------ strtod */
static int Digit(WCHAR c, int base)
{
    int v = c >= L'0' && c <= L'9' ? c - L'0' : (c | 0x20) >= L'a' && (c | 0x20) <= L'z' ? (c | 0x20) - L'a' + 10 : 99;
    return v < base ? v : -1;
}

double W32StrToD(const VOID *s, BOOLEAN Wide, ULONG *Used)
{
    const CHAR *a = s;
    const WCHAR *w = s;
#define C(i) (Wide ? w[i] : (WCHAR)(UCHAR)a[i])
    ULONG i = 0;
    while (C(i) == L' ' || (C(i) >= 9 && C(i) <= 13)) i++;
    BOOLEAN neg = FALSE;
    if (C(i) == L'+' || C(i) == L'-') neg = C(i++) == L'-';
    long double v = 0;
    int digits = 0, exp = 0;
    ULONG start = i;
    if ((C(i) | 0x20) == L'i' && (C(i + 1) | 0x20) == L'n' && (C(i + 2) | 0x20) == L'f') {
        i += 3;
        if ((C(i) | 0x20) == L'i') i += 5;
        if (Used) *Used = i;
        return neg ? -1.0 / 0.0 : 1.0 / 0.0;
    }
    if ((C(i) | 0x20) == L'n' && (C(i + 1) | 0x20) == L'a' && (C(i + 2) | 0x20) == L'n') {
        if (Used) *Used = i + 3;
        return 0.0 / 0.0;
    }
    if (C(i) == L'0' && (C(i + 1) | 0x20) == L'x') {
        i += 2;
        int hd = 0;
        while (Digit(C(i), 16) >= 0) { v = v * 16 + Digit(C(i), 16); i++; hd++; }
        if (C(i) == L'.') { i++; while (Digit(C(i), 16) >= 0) { v = v * 16 + Digit(C(i), 16); exp -= 4; i++; hd++; } }
        if (!hd) { if (Used) *Used = 0; return 0; }
        if ((C(i) | 0x20) == L'p') {
            ULONG save = i++;
            BOOLEAN en = FALSE;
            if (C(i) == L'+' || C(i) == L'-') en = C(i++) == L'-';
            if (C(i) < L'0' || C(i) > L'9') i = save;
            else { int x = 0; while (C(i) >= L'0' && C(i) <= L'9') x = x * 10 + (C(i++) - L'0'); exp += en ? -x : x; }
        }
        double r = (double)v * pow(2.0, exp);
        if (Used) *Used = i;
        return neg ? -r : r;
    }
    while (C(i) >= L'0' && C(i) <= L'9') { if (digits < 19) v = v * 10 + (C(i) - L'0'); else exp++; digits++; i++; }
    if (C(i) == L'.') {
        i++;
        while (C(i) >= L'0' && C(i) <= L'9') { if (digits < 19) { v = v * 10 + (C(i) - L'0'); exp--; } digits++; i++; }
    }
    if (!digits || (i == start + 1 && C(start) == L'.')) { if (Used) *Used = 0; return 0; }
    if ((C(i) | 0x20) == L'e' || (C(i) | 0x20) == L'd') {
        ULONG save = i++;
        BOOLEAN en = FALSE;
        if (C(i) == L'+' || C(i) == L'-') en = C(i++) == L'-';
        if (C(i) < L'0' || C(i) > L'9') i = save;
        else { int x = 0; while (C(i) >= L'0' && C(i) <= L'9') { if (x < 10000) x = x * 10 + (C(i) - L'0'); i++; } exp += en ? -x : x; }
    }
#undef C
    if (Used) *Used = i;
    double r;
    if (exp > 308 + 19) r = 1.0 / 0.0;
    else if (exp < -340) r = 0;
    else if (exp < -300) r = (double)(v * (long double)pow(10.0, exp + 30) / 1e30L);
    else if (exp < 0 && exp >= -27) {
        /* divide by an exact power of ten: 2.5 comes out as exactly 2.5 */
        long double p10 = 1;
        for (int k = 0; k < -exp; k++) p10 *= 10;
        r = (double)(v / p10);
    } else if (exp >= 0 && exp <= 27) {
        long double p10 = 1;
        for (int k = 0; k < exp; k++) p10 *= 10;
        r = (double)(v * p10);
    } else r = (double)(v * (long double)pow(10.0, exp));
    return neg ? -r : r;
}

/* ------------------------------------------------------------ scanf */
typedef struct { const VOID *S; BOOLEAN Wide; ULONG Pos; WCHAR (*Get)(PVOID); VOID (*Unget)(PVOID, WCHAR); PVOID Ctx; } INP;

static WCHAR In(INP *in)
{
    if (in->Get) { WCHAR c = in->Get(in->Ctx); in->Pos++; return c; }
    WCHAR c = in->Wide ? ((const WCHAR *)in->S)[in->Pos] : (WCHAR)(UCHAR)((const CHAR *)in->S)[in->Pos];
    if (c) in->Pos++;
    return c;
}
static VOID Back(INP *in, WCHAR c)
{
    if (!c) return;
    in->Pos--;
    if (in->Get && in->Unget) in->Unget(in->Ctx, c);
}

static int ScanEngine(INP *in, BOOLEAN WideFmt, const VOID *Fmt, va_list ap)
{
    const CHAR *fa = Fmt;
    const WCHAR *fw = Fmt;
#define F(k) (WideFmt ? fw[k] : (WCHAR)(UCHAR)fa[k])
    int assigned = 0;
    ULONG i = 0;
    WCHAR c;
    BOOLEAN anyInput = FALSE;
    while (F(i)) {
        WCHAR f = F(i);
        if (f == L' ' || (f >= 9 && f <= 13)) {
            while (F(i) == L' ' || (F(i) >= 9 && F(i) <= 13)) i++;
            do c = In(in); while (c == L' ' || (c >= 9 && c <= 13));
            Back(in, c);
            continue;
        }
        if (f != L'%' || F(i + 1) == L'%') {
            if (f == L'%') i++;
            c = In(in);
            if (c != F(i)) { Back(in, c); break; }
            anyInput = TRUE;
            i++;
            continue;
        }
        i++;
        BOOLEAN skip = FALSE;
        if (F(i) == L'*') { skip = TRUE; i++; }
        int width = 0;
        while (F(i) >= L'0' && F(i) <= L'9') width = width * 10 + (F(i++) - L'0');
        int size = 0, strw = 0;
        for (;;) {
            WCHAR s = F(i);
            if (s == L'h') { size = 1; strw = 1; i++; if (F(i) == L'h') { size = 4; i++; } }
            else if (s == L'l') { i++; if (F(i) == L'l') { size = 3; i++; } else { size = 2; strw = 2; } }
            else if (s == L'L') { size = 'L'; i++; }
            else if (s == L'w') { strw = 2; i++; }
            else if (s == L'I' && F(i + 1) == L'6' && F(i + 2) == L'4') { size = 3; i += 3; }
            else break;
        }
        WCHAR conv = F(i++);
        if (!conv) break;
        if (conv != L'c' && conv != L'[' && conv != L'n') {
            do c = In(in); while (c == L' ' || (c >= 9 && c <= 13));
            Back(in, c);
        }
        if (!width) width = conv == L'c' ? 1 : 0x7FFFFFFF;
        switch (conv) {
        case L'd': case L'i': case L'u': case L'x': case L'X': case L'o': case L'p': {
            int base = conv == L'x' || conv == L'X' || conv == L'p' ? 16 : conv == L'o' ? 8 : 10;
            BOOLEAN neg = FALSE;
            ULONGLONG v = 0;
            int n = 0;
            c = In(in);
            if ((c == L'-' || c == L'+') && width > 0) { neg = c == L'-'; c = In(in); width--; }
            if (conv == L'i' && c == L'0' && width > 1) {
                WCHAR c2 = In(in);
                if ((c2 | 0x20) == L'x') { base = 16; c = In(in); width -= 2; }
                else { Back(in, c2); base = 8; }
            } else if (base == 16 && c == L'0' && width > 1) {
                WCHAR c2 = In(in);
                if ((c2 | 0x20) == L'x') { c = In(in); width -= 2; } else { Back(in, c2); }
            }
            while (width-- > 0 && Digit(c, base) >= 0) { v = v * base + Digit(c, base); n++; c = In(in); }
            Back(in, c);
            if (!n) goto done;
            anyInput = TRUE;
            if (neg) v = (ULONGLONG)-(LONGLONG)v;
            if (!skip) {
                PVOID p = va_arg(ap, PVOID);
                if (size == 3) *(PULONGLONG)p = v;
                else if (size == 1) *(PUSHORT)p = (USHORT)v;
                else if (size == 4) *(PUCHAR)p = (UCHAR)v;
                else *(PULONG)p = (ULONG)v;
                assigned++;
            }
            break;
        }
        case L'e': case L'E': case L'f': case L'g': case L'G': case L'a': {
            WCHAR buf[128];
            int n = 0;
            c = In(in);
            while (width-- > 0 && n < 127 && ((c >= L'0' && c <= L'9') || c == L'.' || c == L'-' || c == L'+' || (c | 0x20) == L'e' ||
                                               (c | 0x20) == L'x' || (c | 0x20) == L'p' || ((c | 0x20) >= L'a' && (c | 0x20) <= L'f') ||
                                               (c | 0x20) == L'i' || (c | 0x20) == L'n')) {
                if ((c == L'-' || c == L'+') && n && (buf[n - 1] | 0x20) != L'e' && (buf[n - 1] | 0x20) != L'p') break;
                buf[n++] = c;
                c = In(in);
            }
            buf[n] = 0;
            ULONG used;
            double v = W32StrToD(buf, TRUE, &used);
            /* give back what strtod didn't use */
            Back(in, c);
            for (int k = n - 1; k >= (int)used; k--) Back(in, buf[k]);
            if (!used) goto done;
            anyInput = TRUE;
            if (!skip) {
                PVOID p = va_arg(ap, PVOID);
                if (size == 2 || size == 'L') *(double *)p = v; else *(float *)p = (float)v;
                assigned++;
            }
            break;
        }
        case L's': case L'S': case L'c': case L'C': case L'[': {
            BOOLEAN wide = strw == 2 || (strw == 0 && (((conv == L's' || conv == L'c' || conv == L'[') == WideFmt)));
            BOOLEAN set[256] = { 0 }, invert = FALSE;
            if (conv == L'[') {
                if (F(i) == L'^') { invert = TRUE; i++; }
                if (F(i) == L']') { set[']'] = TRUE; i++; }
                while (F(i) && F(i) != L']') {
                    WCHAR a = F(i);
                    if (F(i + 1) == L'-' && F(i + 2) && F(i + 2) != L']') { for (WCHAR k = a; k <= F(i + 2) && k < 256; k++) set[k] = TRUE; i += 3; }
                    else { if (a < 256) set[a] = TRUE; i++; }
                }
                if (F(i) == L']') i++;
            }
            PVOID p = skip ? NULL : va_arg(ap, PVOID);
            int n = 0;
            c = In(in);
            while (width-- > 0 && c) {
                if (conv == L's' || conv == L'S') { if (c == L' ' || (c >= 9 && c <= 13)) break; }
                else if (conv == L'[') { BOOLEAN m = c < 256 && set[c]; if (m == invert) break; }
                if (p) { if (wide) ((PWCHAR)p)[n] = c; else W32WtoA((PCHAR)p + n, 1, &c, 1); }
                n++;
                c = In(in);
            }
            Back(in, c);
            if (!n) goto done;
            anyInput = TRUE;
            if (p && conv != L'c' && conv != L'C') { if (wide) ((PWCHAR)p)[n] = 0; else ((PCHAR)p)[n] = 0; }
            if (p) assigned++;
            break;
        }
        case L'n':
            if (!skip) *va_arg(ap, PLONG) = (LONG)in->Pos;
            break;
        default:
            goto done;
        }
    }
done:
#undef F
    if (!anyInput && !assigned) {
        /* nothing read at all: EOF when the input was already at its end */
        c = In(in);
        if (!c) return -1;
        Back(in, c);
    }
    return assigned;
}

int W32ScanV(const VOID *Input, BOOLEAN WideInput, BOOLEAN WideFmt, const VOID *Fmt, va_list ap)
{
    INP in = { Input, WideInput, 0, NULL, NULL, NULL };
    return ScanEngine(&in, WideFmt, Fmt, ap);
}

int W32ScanFromSource(WCHAR (*Get)(PVOID), VOID (*Unget)(PVOID, WCHAR), PVOID Ctx, BOOLEAN WideFmt, const VOID *Fmt, va_list ap)
{
    INP in = { NULL, FALSE, 0, Get, Unget, Ctx };
    return ScanEngine(&in, WideFmt, Fmt, ap);
}
