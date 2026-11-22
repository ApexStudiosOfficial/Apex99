/*
 * sprintf.c - formatted output for DbgPrint and the UI
 * Supports: %d %i %u %x %X %p %c %s %S (wide) %wZ (PUNICODE_STRING) %%,
 * flags '-' '0', width, precision for strings, 'l' 'll' 'I64' length.
 */
#include "../inc/apex.h"

typedef struct { char *buf; SIZE_T size; SIZE_T pos; } OUTBUF;

static void put(OUTBUF *o, char c)
{
    if (o->pos + 1 < o->size)
        o->buf[o->pos] = c;
    o->pos++;
}

static void put_padded(OUTBUF *o, const char *s, int len, int width, int left, char padc)
{
    int pad = width > len ? width - len : 0;
    if (!left) while (pad-- > 0) put(o, padc);
    for (int i = 0; i < len; i++) put(o, s[i]);
    if (left) while (pad-- > 0) put(o, ' ');
}

int _vsnprintf(char *buf, SIZE_T size, const char *fmt, va_list ap)
{
    OUTBUF o = { buf, size, 0 };
    char tmp[32];

    for (; *fmt; fmt++) {
        if (*fmt != '%') { put(&o, *fmt); continue; }
        fmt++;
        int left = 0, width = 0, prec = -1, longlong = 0;
        char padc = ' ';
        for (;; fmt++) {
            if (*fmt == '-') left = 1;
            else if (*fmt == '0') padc = '0';
            else break;
        }
        if (*fmt == '*') { width = va_arg(ap, int); fmt++; }
        else while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (*fmt++ - '0');
        if (*fmt == '.') {
            fmt++;
            prec = 0;
            if (*fmt == '*') { prec = va_arg(ap, int); fmt++; }
            else while (*fmt >= '0' && *fmt <= '9') prec = prec * 10 + (*fmt++ - '0');
        }
        if (*fmt == 'l') { fmt++; if (*fmt == 'l') { longlong = 1; fmt++; } }
        else if (*fmt == 'h') fmt++;
        else if (fmt[0] == 'I' && fmt[1] == '6' && fmt[2] == '4') { longlong = 1; fmt += 3; }

        switch (*fmt) {
        case 'd': case 'i': case 'u': case 'x': case 'X': case 'p': {
            ULONGLONG v;
            int neg = 0, base = (*fmt == 'x' || *fmt == 'X' || *fmt == 'p') ? 16 : 10;
            if (*fmt == 'p') { v = (ULONG_PTR)va_arg(ap, void *); width = 8; padc = '0'; }
            else if (longlong) v = va_arg(ap, ULONGLONG);
            else if (*fmt == 'd' || *fmt == 'i') { LONG s = va_arg(ap, LONG); v = (ULONGLONG)(LONGLONG)s; }
            else v = va_arg(ap, ULONG);
            if ((*fmt == 'd' || *fmt == 'i') && (LONGLONG)v < 0) { neg = 1; v = -(LONGLONG)v; }
            const char *digits = (*fmt == 'X') ? "0123456789ABCDEF" : "0123456789abcdef";
            int n = 0;
            do { tmp[n++] = digits[v % base]; v /= base; } while (v && n < 30);
            char out[34];
            int k = 0;
            if (neg && padc != '0') out[k++] = '-';
            while (n) out[k++] = tmp[--n];
            if (neg && padc == '0') { put(&o, '-'); width--; }
            put_padded(&o, out, k, width, left, padc);
            break;
        }
        case 'c': {
            char c = (char)va_arg(ap, int);
            put_padded(&o, &c, 1, width, left, ' ');
            break;
        }
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            int len = (int)strlen(s);
            if (prec >= 0 && len > prec) len = prec;
            put_padded(&o, s, len, width, left, ' ');
            break;
        }
        case 'S': {
            PCWSTR s = va_arg(ap, PCWSTR);
            if (!s) s = (PCWSTR)L"(null)";
            int len = (int)wcslen(s);
            if (prec >= 0 && len > prec) len = prec;
            if (!left) for (int i = len; i < width; i++) put(&o, ' ');
            for (int i = 0; i < len; i++) put(&o, s[i] < 0x80 ? (char)s[i] : '?');
            if (left) for (int i = len; i < width; i++) put(&o, ' ');
            break;
        }
        case 'w':
            if (fmt[1] == 'Z') {
                fmt++;
                PUNICODE_STRING u = va_arg(ap, PUNICODE_STRING);
                if (u && u->Buffer)
                    for (int i = 0; i < u->Length / 2; i++)
                        put(&o, u->Buffer[i] < 0x80 ? (char)u->Buffer[i] : '?');
                else
                    for (const char *p = "(null)"; *p; p++) put(&o, *p);
            }
            break;
        case '%':
            put(&o, '%');
            break;
        case 0:
            fmt--;
            break;
        default:
            put(&o, '%');
            put(&o, *fmt);
            break;
        }
    }
    if (o.size)
        o.buf[o.pos < o.size ? o.pos : o.size - 1] = 0;
    return (int)o.pos;
}

int _snprintf(char *buf, SIZE_T size, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = _vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return r;
}

/* wide formatting, for building paths: the format is ASCII and %s takes a wide string (as in MSVC) */
int _snwprintf(PWSTR buf, SIZE_T count, PCWSTR fmt, ...)
{
    char nfmt[128], out[512];
    SIZE_T n = 0;
    PCWSTR f = fmt;
    for (; *f && n + 2 < sizeof(nfmt); f++) {
        nfmt[n++] = (char)*f;
        if (*f == '%') {                         /* copy flags/width, then turn s into S */
            f++;
            while ((*f == '-' || *f == '0' || (*f >= '1' && *f <= '9') || *f == '.') && n + 2 < sizeof(nfmt))
                nfmt[n++] = (char)*f++;
            if (!*f) break;
            nfmt[n++] = *f == 's' ? 'S' : (char)*f;
        }
    }
    nfmt[n] = 0;
    va_list ap;
    va_start(ap, fmt);
    int r = _vsnprintf(out, sizeof(out), nfmt, ap);
    va_end(ap);
    if (!count) return r;
    SIZE_T i = 0;
    for (; out[i] && i + 1 < count; i++) buf[i] = (UCHAR)out[i];
    buf[i] = 0;
    return r;
}
