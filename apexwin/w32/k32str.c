/*
 * k32str.c - kernel32: strings, code pages, locales (English - United States) and
 * FormatMessage.
 */
#include "w32.h"

#define CP_ACP          0
#define CP_OEMCP        1
#define CP_MACCP        2
#define CP_THREAD_ACP   3
#define CP_UTF7         65000
#define CP_UTF8         65001

static BOOLEAN Readable(LPCVOID p) { return p && W32IsMapped((ULONG)p, 1); }

/* ------------------------------------------------------------ lstr */
int WINAPI kernel32_lstrlenA(LPCSTR s) { return Readable(s) ? (int)strlen(s) : 0; }
int WINAPI kernel32_lstrlenW(LPCWSTR s) { return Readable(s) ? (int)wcslen(s) : 0; }
LPSTR WINAPI kernel32_lstrcpyA(LPSTR d, LPCSTR s) { if (!d || !s) return NULL; return strcpy(d, s); }
LPWSTR WINAPI kernel32_lstrcpyW(LPWSTR d, LPCWSTR s) { if (!d || !s) return NULL; return wcscpy(d, s); }
LPSTR WINAPI kernel32_lstrcpynA(LPSTR d, LPCSTR s, int n)
{
    if (!d || n <= 0) return d;
    int i = 0;
    for (; i < n - 1 && s && s[i]; i++) d[i] = s[i];
    d[i] = 0;
    return d;
}
LPWSTR WINAPI kernel32_lstrcpynW(LPWSTR d, LPCWSTR s, int n)
{
    if (!d || n <= 0) return d;
    int i = 0;
    for (; i < n - 1 && s && s[i]; i++) d[i] = s[i];
    d[i] = 0;
    return d;
}
LPSTR WINAPI kernel32_lstrcatA(LPSTR d, LPCSTR s) { if (!d || !s) return NULL; return strcat(d, s); }
LPWSTR WINAPI kernel32_lstrcatW(LPWSTR d, LPCWSTR s) { if (!d || !s) return NULL; return wcscat(d, s); }

/* the order Windows sorts in, roughly: case folds, then the case decides */
static int CmpW(LPCWSTR a, int na, LPCWSTR b, int nb, BOOLEAN IgnoreCase)
{
    if (na < 0) na = a ? (int)wcslen(a) : 0;
    if (nb < 0) nb = b ? (int)wcslen(b) : 0;
    int n = MIN(na, nb), tie = 0;
    for (int i = 0; i < n; i++) {
        WCHAR x = W32Lower(a[i]), y = W32Lower(b[i]);
        if (x != y) return x < y ? -1 : 1;
        if (!tie && a[i] != b[i] && !IgnoreCase) tie = a[i] > b[i] ? -1 : 1;    /* lower case first */
    }
    if (na != nb) return na < nb ? -1 : 1;
    return tie;
}
static int CmpA(LPCSTR a, int na, LPCSTR b, int nb, BOOLEAN IgnoreCase)
{
    if (na < 0) na = a ? (int)strlen(a) : 0;
    if (nb < 0) nb = b ? (int)strlen(b) : 0;
    PWCHAR wa = W32Alloc((na + 1) * 2), wb = W32Alloc((nb + 1) * 2);
    int r = 0;
    if (wa && wb) {
        W32AtoW(wa, na + 1, a, na);
        W32AtoW(wb, nb + 1, b, nb);
        r = CmpW(wa, na, wb, nb, IgnoreCase);
    }
    W32Free(wa); W32Free(wb);
    return r;
}
int WINAPI kernel32_lstrcmpA(LPCSTR a, LPCSTR b) { return CmpA(a, -1, b, -1, FALSE); }
int WINAPI kernel32_lstrcmpW(LPCWSTR a, LPCWSTR b) { return CmpW(a, -1, b, -1, FALSE); }
int WINAPI kernel32_lstrcmpiA(LPCSTR a, LPCSTR b) { return CmpA(a, -1, b, -1, TRUE); }
int WINAPI kernel32_lstrcmpiW(LPCWSTR a, LPCWSTR b) { return CmpW(a, -1, b, -1, TRUE); }

#define NORM_IGNORECASE 0x00000001
#define LINGUISTIC_IGNORECASE 0x00000010
int WINAPI kernel32_CompareStringW(LCID l, DWORD f, LPCWSTR a, int na, LPCWSTR b, int nb)
{
    UNREFERENCED_PARAMETER(l);
    if (!a || !b) { W32SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    return CmpW(a, na, b, nb, (f & (NORM_IGNORECASE | LINGUISTIC_IGNORECASE)) != 0) + 2;
}
int WINAPI kernel32_CompareStringA(LCID l, DWORD f, LPCSTR a, int na, LPCSTR b, int nb)
{
    UNREFERENCED_PARAMETER(l);
    if (!a || !b) { W32SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    return CmpA(a, na, b, nb, (f & (NORM_IGNORECASE | LINGUISTIC_IGNORECASE)) != 0) + 2;
}
int WINAPI kernel32_CompareStringEx(LPCWSTR n, DWORD f, LPCWSTR a, int na, LPCWSTR b, int nb, PVOID v, PVOID r, LPARAM h)
{
    UNREFERENCED_PARAMETER(n); UNREFERENCED_PARAMETER(v); UNREFERENCED_PARAMETER(r); UNREFERENCED_PARAMETER(h);
    return kernel32_CompareStringW(0x409, f, a, na, b, nb);
}
int WINAPI kernel32_CompareStringOrdinal(LPCWSTR a, int na, LPCWSTR b, int nb, BOOL ic)
{
    if (na < 0) na = (int)wcslen(a);
    if (nb < 0) nb = (int)wcslen(b);
    for (int i = 0; i < MIN(na, nb); i++) {
        WCHAR x = ic ? W32Upper(a[i]) : a[i], y = ic ? W32Upper(b[i]) : b[i];
        if (x != y) return x < y ? 1 : 3;
    }
    return na < nb ? 1 : na > nb ? 3 : 2;
}

/* ------------------------------------------------------------ code pages */
static ULONG Utf8Decode(LPCSTR s, int n, PWCHAR out, ULONG max)
{
    ULONG o = 0;
    for (int i = 0; i < n;) {
        UCHAR c = (UCHAR)s[i];
        ULONG cp;
        int len = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 1;
        if (len == 1) cp = c < 0x80 ? c : 0xFFFD;
        else {
            cp = c & (0xFF >> (len + 1));
            for (int k = 1; k < len; k++) {
                if (i + k >= n || ((UCHAR)s[i + k] & 0xC0) != 0x80) { cp = 0xFFFD; len = k; break; }
                cp = (cp << 6) | ((UCHAR)s[i + k] & 0x3F);
            }
        }
        i += len;
        if (cp >= 0x10000) {
            if (out && o + 1 < max) { out[o] = (WCHAR)(0xD800 + ((cp - 0x10000) >> 10)); out[o + 1] = (WCHAR)(0xDC00 + ((cp - 0x10000) & 0x3FF)); }
            o += 2;
        } else {
            if (out && o < max) out[o] = (WCHAR)cp;
            o++;
        }
    }
    return o;
}

static ULONG Utf8Encode(LPCWSTR s, int n, PCHAR out, ULONG max)
{
    ULONG o = 0;
    for (int i = 0; i < n; i++) {
        ULONG cp = s[i];
        if (cp >= 0xD800 && cp < 0xDC00 && i + 1 < n && s[i + 1] >= 0xDC00 && s[i + 1] < 0xE000) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (s[i + 1] - 0xDC00);
            i++;
        }
        UCHAR b[4];
        int len;
        if (cp < 0x80) { b[0] = (UCHAR)cp; len = 1; }
        else if (cp < 0x800) { b[0] = 0xC0 | (cp >> 6); b[1] = 0x80 | (cp & 0x3F); len = 2; }
        else if (cp < 0x10000) { b[0] = 0xE0 | (cp >> 12); b[1] = 0x80 | ((cp >> 6) & 0x3F); b[2] = 0x80 | (cp & 0x3F); len = 3; }
        else { b[0] = 0xF0 | (cp >> 18); b[1] = 0x80 | ((cp >> 12) & 0x3F); b[2] = 0x80 | ((cp >> 6) & 0x3F); b[3] = 0x80 | (cp & 0x3F); len = 4; }
        for (int k = 0; k < len; k++) { if (out && o < max) out[o] = (CHAR)b[k]; o++; }
    }
    return o;
}

int WINAPI kernel32_MultiByteToWideChar(UINT cp, DWORD Flags, LPCSTR s, int n, LPWSTR d, int dn)
{
    UNREFERENCED_PARAMETER(Flags);
    if (!s || dn < 0 || (d && !dn && 0)) { W32SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    if (n < 0) n = (int)strlen(s) + 1;
    ULONG need = cp == CP_UTF8 ? Utf8Decode(s, n, NULL, 0) : (ULONG)n;
    if (!dn) return (int)need;
    if ((ULONG)dn < need) { W32SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
    if (cp == CP_UTF8) Utf8Decode(s, n, d, dn);
    else W32AtoW(d, dn, s, n);
    return (int)need;
}
int WINAPI kernel32_WideCharToMultiByte(UINT cp, DWORD Flags, LPCWSTR s, int n, LPSTR d, int dn, LPCSTR Def, LPBOOL Used)
{
    UNREFERENCED_PARAMETER(Flags);
    if (!s || dn < 0) { W32SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    if (n < 0) n = (int)wcslen(s) + 1;
    if (Used) *Used = FALSE;
    if (cp == CP_UTF8) {
        ULONG need = Utf8Encode(s, n, NULL, 0);
        if (!dn) return (int)need;
        if ((ULONG)dn < need) { W32SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
        Utf8Encode(s, n, d, dn);
        return (int)need;
    }
    if (!dn) return n;
    if (dn < n) { W32SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
    W32WtoA(d, dn, s, n);
    for (int i = 0; i < n; i++)
        if (d[i] == '?' && s[i] != L'?') { if (Used) *Used = TRUE; if (Def) d[i] = *Def; }
    return n;
}
UINT WINAPI kernel32_GetACP(VOID) { return 1252; }
UINT WINAPI kernel32_GetOEMCP(VOID) { return 437; }
typedef struct { UINT MaxCharSize; BYTE DefaultChar[2]; BYTE LeadByte[12]; } CPINFO;
typedef struct { UINT MaxCharSize; BYTE DefaultChar[2]; BYTE LeadByte[12]; WCHAR UnicodeDefaultChar; UINT CodePage; CHAR CodePageName[MAX_PATH]; } CPINFOEXA;
typedef struct { UINT MaxCharSize; BYTE DefaultChar[2]; BYTE LeadByte[12]; WCHAR UnicodeDefaultChar; UINT CodePage; WCHAR CodePageName[MAX_PATH]; } CPINFOEXW;
BOOL WINAPI kernel32_GetCPInfo(UINT cp, CPINFO *i)
{
    memset(i, 0, sizeof(*i));
    i->MaxCharSize = cp == CP_UTF8 ? 4 : 1;
    i->DefaultChar[0] = '?';
    return TRUE;
}
BOOL WINAPI kernel32_GetCPInfoExW(UINT cp, DWORD f, CPINFOEXW *i)
{
    UNREFERENCED_PARAMETER(f);
    memset(i, 0, sizeof(*i));
    kernel32_GetCPInfo(cp, (CPINFO *)i);
    i->UnicodeDefaultChar = L'?';
    i->CodePage = cp == CP_ACP ? 1252 : cp;
    wcscpy(i->CodePageName, cp == CP_UTF8 ? L"65001 (UTF-8)" : L"1252 (ANSI - Latin I)");
    return TRUE;
}
BOOL WINAPI kernel32_GetCPInfoExA(UINT cp, DWORD f, CPINFOEXA *i)
{
    UNREFERENCED_PARAMETER(f);
    memset(i, 0, sizeof(*i));
    kernel32_GetCPInfo(cp, (CPINFO *)i);
    i->UnicodeDefaultChar = L'?';
    i->CodePage = cp == CP_ACP ? 1252 : cp;
    strcpy(i->CodePageName, cp == CP_UTF8 ? "65001 (UTF-8)" : "1252 (ANSI - Latin I)");
    return TRUE;
}
BOOL WINAPI kernel32_IsValidCodePage(UINT cp) { return cp == 1252 || cp == 437 || cp == 850 || cp == CP_UTF8 || cp == 20127 || cp == 28591; }
BOOL WINAPI kernel32_IsDBCSLeadByte(BYTE b) { UNREFERENCED_PARAMETER(b); return FALSE; }
BOOL WINAPI kernel32_IsDBCSLeadByteEx(UINT cp, BYTE b) { UNREFERENCED_PARAMETER(cp); UNREFERENCED_PARAMETER(b); return FALSE; }

/* ------------------------------------------------------------ character types */
#define CT_CTYPE1 1
#define CT_CTYPE2 2
#define CT_CTYPE3 4
static WORD Ctype1(WCHAR c)
{
    WORD t = 0;
    if (c < 0x20 || c == 0x7F) t |= 0x20;                                        /* C1_CNTRL */
    if (c == ' ' || (c >= 9 && c <= 13) || c == 0xA0) t |= 0x08;                 /* C1_SPACE */
    if (c == ' ' || c == '\t' || c == 0xA0) t |= 0x40;                           /* C1_BLANK */
    if (c >= '0' && c <= '9') t |= 0x04 | 0x80;                                  /* DIGIT | XDIGIT */
    if ((c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) t |= 0x80;
    if (W32Upper(c) != c || (c >= 0xDF && c <= 0xFF && c != 0xF7)) t |= 0x02 | 0x100;   /* LOWER | ALPHA */
    else if (W32Lower(c) != c) t |= 0x01 | 0x100;                                /* UPPER | ALPHA */
    else if (c >= 0x100 && c < 0x2000) t |= 0x100;
    if (!(t & 0x13F) && c > 0x20 && c != 0x7F && !(c >= 0x80 && c < 0xA0)) t |= 0x10;  /* C1_PUNCT */
    if (c) t |= 0x200;                                                           /* C1_DEFINED */
    return t;
}
BOOL WINAPI kernel32_GetStringTypeW(DWORD Type, LPCWSTR s, int n, LPWORD Out)
{
    if (n < 0) n = (int)wcslen(s) + 1;
    for (int i = 0; i < n; i++) Out[i] = Type == CT_CTYPE1 ? Ctype1(s[i]) : Type == CT_CTYPE2 ? (s[i] < 0x80 ? 1 : 0) : 0;
    return TRUE;
}
BOOL WINAPI kernel32_GetStringTypeExW(LCID l, DWORD t, LPCWSTR s, int n, LPWORD o) { UNREFERENCED_PARAMETER(l); return kernel32_GetStringTypeW(t, s, n, o); }
BOOL WINAPI kernel32_GetStringTypeA(LCID l, DWORD t, LPCSTR s, int n, LPWORD o)
{
    UNREFERENCED_PARAMETER(l);
    if (n < 0) n = (int)strlen(s) + 1;
    for (int i = 0; i < n; i++) {
        WCHAR w;
        W32AtoW(&w, 1, s + i, 1);
        kernel32_GetStringTypeW(t, &w, 1, o + i);
    }
    return TRUE;
}
BOOL WINAPI kernel32_GetStringTypeExA(LCID l, DWORD t, LPCSTR s, int n, LPWORD o) { return kernel32_GetStringTypeA(l, t, s, n, o); }

#define LCMAP_LOWERCASE 0x00000100
#define LCMAP_UPPERCASE 0x00000200
#define LCMAP_SORTKEY   0x00000400
int WINAPI kernel32_LCMapStringW(LCID l, DWORD f, LPCWSTR s, int n, LPWSTR d, int dn)
{
    UNREFERENCED_PARAMETER(l);
    if (n < 0) n = (int)wcslen(s) + 1;
    if (f & LCMAP_SORTKEY) {
        /* bytes that compare like the strings do: the case-folded text, then a terminator */
        int need = n * 2 + 2;
        if (!dn) return need;
        PBYTE out = (PBYTE)d;
        int o = 0;
        for (int i = 0; i < n && s[i] && o + 2 < dn; i++) { WCHAR c = (f & NORM_IGNORECASE) ? W32Lower(s[i]) : s[i]; out[o++] = (BYTE)(c >> 8); out[o++] = (BYTE)c; }
        if (o < dn) out[o++] = 0;
        return o;
    }
    if (!dn) return n;
    if (dn < n) { W32SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
    for (int i = 0; i < n; i++) d[i] = (f & LCMAP_LOWERCASE) ? W32Lower(s[i]) : (f & LCMAP_UPPERCASE) ? W32Upper(s[i]) : s[i];
    return n;
}
int WINAPI kernel32_LCMapStringA(LCID l, DWORD f, LPCSTR s, int n, LPSTR d, int dn)
{
    if (n < 0) n = (int)strlen(s) + 1;
    PWCHAR w = W32Alloc((n + 1) * 2), o = W32Alloc((n * 2 + 4) * 2);
    if (!w || !o) { W32Free(w); W32Free(o); return 0; }
    W32AtoW(w, n + 1, s, n);
    int r;
    if (f & LCMAP_SORTKEY) {
        r = kernel32_LCMapStringW(l, f, w, n, (LPWSTR)d, dn);
    } else {
        r = kernel32_LCMapStringW(l, f, w, n, o, n);
        if (dn && r) { if (dn < r) { W32SetLastError(ERROR_INSUFFICIENT_BUFFER); r = 0; } else W32WtoA(d, dn, o, r); }
    }
    W32Free(w); W32Free(o);
    return r;
}
int WINAPI kernel32_LCMapStringEx(LPCWSTR n, DWORD f, LPCWSTR s, int sn, LPWSTR d, int dn, PVOID v, PVOID r, LPARAM h)
{
    UNREFERENCED_PARAMETER(n); UNREFERENCED_PARAMETER(v); UNREFERENCED_PARAMETER(r); UNREFERENCED_PARAMETER(h);
    return kernel32_LCMapStringW(0x409, f, s, sn, d, dn);
}
int WINAPI kernel32_FoldStringW(DWORD f, LPCWSTR s, int n, LPWSTR d, int dn) { UNREFERENCED_PARAMETER(f); return kernel32_LCMapStringW(0, 0, s, n, d, dn); }

/* ------------------------------------------------------------ the locale */
static PCWSTR const Days[7] = { L"Sunday", L"Monday", L"Tuesday", L"Wednesday", L"Thursday", L"Friday", L"Saturday" };
static PCWSTR const Months[12] = { L"January", L"February", L"March", L"April", L"May", L"June", L"July", L"August",
                                   L"September", L"October", L"November", L"December" };
#define LOCALE_RETURN_NUMBER 0x20000000
#define LOCALE_NOUSEROVERRIDE 0x80000000

static BOOLEAN LocaleValue(LCID l, DWORD Type, PWCHAR Out)
{
    UNREFERENCED_PARAMETER(l);
    WCHAR day[16];
    Type &= ~(LOCALE_RETURN_NUMBER | LOCALE_NOUSEROVERRIDE | 0x40000000 /* LOCALE_USE_CP_ACP */);
    if (Type >= 0x2A && Type <= 0x30) { wcscpy(Out, Days[(Type - 0x2A + 1) % 7]); return TRUE; }      /* SDAYNAME1 = Monday */
    if (Type >= 0x31 && Type <= 0x37) { wcsncpy(day, Days[(Type - 0x31 + 1) % 7], 3); day[3] = 0; wcscpy(Out, day); return TRUE; }
    if (Type >= 0x38 && Type <= 0x43) { wcscpy(Out, Months[Type - 0x38]); return TRUE; }
    if (Type >= 0x44 && Type <= 0x4F) { wcsncpy(day, Months[Type - 0x44], 3); day[3] = 0; wcscpy(Out, day); return TRUE; }
    static const struct { DWORD T; PCWSTR V; } tab[] = {
        { 0x01, L"0409" }, { 0x02, L"English (United States)" }, { 0x03, L"ENU" }, { 0x04, L"English" }, { 0x05, L"1" },
        { 0x06, L"United States" }, { 0x07, L"USA" }, { 0x08, L"United States" }, { 0x09, L"0409" }, { 0x0A, L"1" },
        { 0x0B, L"437" }, { 0x0C, L"," }, { 0x0D, L"1" }, { 0x0E, L"." }, { 0x0F, L"," }, { 0x10, L"3;0" }, { 0x11, L"2" },
        { 0x12, L"1" }, { 0x13, L"0123456789" }, { 0x14, L"$" }, { 0x15, L"USD" }, { 0x16, L"." }, { 0x17, L"," },
        { 0x18, L"3;0" }, { 0x19, L"2" }, { 0x1A, L"2" }, { 0x1B, L"0" }, { 0x1C, L"0" }, { 0x1D, L"/" }, { 0x1E, L":" },
        { 0x1F, L"M/d/yyyy" }, { 0x20, L"dddd, MMMM dd, yyyy" }, { 0x21, L"0" }, { 0x22, L"0" }, { 0x23, L"0" },
        { 0x24, L"0" }, { 0x25, L"0" }, { 0x26, L"0" }, { 0x27, L"0" }, { 0x28, L"AM" }, { 0x29, L"PM" },
        { 0x50, L"" }, { 0x51, L"-" }, { 0x52, L"0" }, { 0x53, L"0" }, { 0x54, L"3" }, { 0x55, L"0" }, { 0x56, L"0" },
        { 0x57, L"1" }, { 0x59, L"en" }, { 0x5A, L"US" }, { 0x5C, L"en-US" }, { 0x1001, L"English" }, { 0x1002, L"United States" },
        { 0x1003, L"h:mm:ss tt" }, { 0x1004, L"1252" }, { 0x1005, L"0" }, { 0x1006, L"0" }, { 0x1007, L"English" },
        { 0x1008, L"United States" }, { 0x1009, L"1" }, { 0x100A, L"1" }, { 0x100B, L"1" }, { 0x100C, L"6" },
        { 0x100D, L"0" }, { 0x1010, L"1" }, { 0x1011, L"2" }, { 0x1014, L"US Dollar" }, { 0x1015, L"US Dollar" },
        { 0x1016, L"0" }, { 0x1017, L"0" }, { 0x1018, L"0" }, { 0x101A, L"1" }, { 0x1019, L"0" }, { 0x1006, L"0" },
        { 0x1074, L"0" }, { 0x1078, L"MMMM yyyy" }, { 0x1079, L"h:mm tt" }, { 0x1063, L"Normal" }, { 0x1066, L"0" },
    };
    for (ULONG i = 0; i < ARRAYSIZE(tab); i++) if (tab[i].T == Type) { wcscpy(Out, tab[i].V); return TRUE; }
    return FALSE;
}

int WINAPI kernel32_GetLocaleInfoW(LCID l, DWORD Type, LPWSTR Out, int n)
{
    WCHAR v[64];
    if (!LocaleValue(l, Type, v)) { W32SetLastError(1004); return 0; }
    if (Type & LOCALE_RETURN_NUMBER) {
        if (n < 2 && Out) { W32SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
        DWORD x = 0;
        for (PWCHAR p = v; *p >= L'0' && *p <= L'9'; p++) x = x * 10 + (*p - L'0');
        if (Out) *(PDWORD)Out = x;
        return 2;
    }
    int len = (int)wcslen(v) + 1;
    if (!n) return len;
    if (n < len) { W32SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
    wcscpy(Out, v);
    return len;
}
int WINAPI kernel32_GetLocaleInfoA(LCID l, DWORD Type, LPSTR Out, int n)
{
    WCHAR v[64];
    int r = kernel32_GetLocaleInfoW(l, Type, v, 64);
    if (!r) return 0;
    if (Type & LOCALE_RETURN_NUMBER) { if (Out) memcpy(Out, v, 4); return 4; }
    if (!n) return r;
    if (n < r) { W32SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
    W32WtoA(Out, n, v, -1);
    return r;
}
int WINAPI kernel32_GetLocaleInfoEx(LPCWSTR Name, DWORD Type, LPWSTR Out, int n) { UNREFERENCED_PARAMETER(Name); return kernel32_GetLocaleInfoW(0x409, Type, Out, n); }
BOOL WINAPI kernel32_SetLocaleInfoW(LCID l, DWORD t, LPCWSTR v) { UNREFERENCED_PARAMETER(l); UNREFERENCED_PARAMETER(t); UNREFERENCED_PARAMETER(v); return TRUE; }
BOOL WINAPI kernel32_SetLocaleInfoA(LCID l, DWORD t, LPCSTR v) { UNREFERENCED_PARAMETER(l); UNREFERENCED_PARAMETER(t); UNREFERENCED_PARAMETER(v); return TRUE; }
BOOL WINAPI kernel32_EnumSystemLocalesW(BOOL (CALLBACK *Fn)(LPWSTR), DWORD f) { UNREFERENCED_PARAMETER(f); WCHAR s[] = L"00000409"; Fn(s); return TRUE; }
BOOL WINAPI kernel32_EnumSystemLocalesA(BOOL (CALLBACK *Fn)(LPSTR), DWORD f) { UNREFERENCED_PARAMETER(f); CHAR s[] = "00000409"; Fn(s); return TRUE; }
LCID WINAPI kernel32_LocaleNameToLCID(LPCWSTR n, DWORD f) { UNREFERENCED_PARAMETER(n); UNREFERENCED_PARAMETER(f); return 0x409; }
int WINAPI kernel32_LCIDToLocaleName(LCID l, LPWSTR n, int c, DWORD f) { UNREFERENCED_PARAMETER(l); UNREFERENCED_PARAMETER(f); if (!n || c < 6) return 6; wcscpy(n, L"en-US"); return 6; }
int WINAPI kernel32_GetUserDefaultLocaleName(LPWSTR n, int c) { if (!n || c < 6) return 0; wcscpy(n, L"en-US"); return 6; }

/* dates and times through a picture ("dddd, MMMM dd, yyyy" / "h:mm:ss tt") */
static int Picture(PCWSTR Pic, const SYSTEMTIME *st, PWCHAR Out, int n, BOOLEAN Time, DWORD Flags)
{
    WCHAR buf[128];
    int o = 0;
    for (PCWSTR p = Pic; *p && o < 120;) {
        if (*p == L'\'') {
            for (p++; *p && *p != L'\''; p++) buf[o++] = *p;
            if (*p) p++;
            continue;
        }
        WCHAR c = *p;
        int run = 0;
        while (p[run] == c) run++;
        if (!Time && (c == L'd' || c == L'M' || c == L'y' || c == L'g')) {
            if (c == L'd') {
                if (run <= 2) o += W32Swprintf(buf + o, 8, run == 1 ? L"%u" : L"%02u", st->wDay);
                else { PCWSTR d = Days[st->wDayOfWeek % 7]; o += W32Swprintf(buf + o, 16, L"%.*s", run == 3 ? 3 : 16, d); }
            } else if (c == L'M') {
                if (run <= 2) o += W32Swprintf(buf + o, 8, run == 1 ? L"%u" : L"%02u", st->wMonth);
                else { PCWSTR m = Months[(st->wMonth + 11) % 12]; o += W32Swprintf(buf + o, 16, L"%.*s", run == 3 ? 3 : 16, m); }
            } else if (c == L'y') {
                if (run <= 2) o += W32Swprintf(buf + o, 8, run == 1 ? L"%u" : L"%02u", st->wYear % 100);
                else o += W32Swprintf(buf + o, 8, L"%u", st->wYear);
            } else o += W32Swprintf(buf + o, 8, L"A.D.");
        } else if (Time && (c == L'h' || c == L'H' || c == L'm' || c == L's' || c == L't')) {
            UINT h12 = st->wHour % 12 ? st->wHour % 12 : 12;
            if ((c == L'm' || c == L's') && (Flags & 1)) { /* no minutes or seconds */ }
            else if (c == L's' && (Flags & 2)) {
                /* drop the separator before the seconds too */
                while (o > 0 && buf[o - 1] == L':') o--;
            } else if (c == L't') { if (!(Flags & 4)) o += W32Swprintf(buf + o, 4, L"%.*s", run == 1 ? 1 : 2, st->wHour < 12 ? L"AM" : L"PM"); }
            else {
                UINT v = c == L'h' ? ((Flags & 8) ? st->wHour : h12) : c == L'H' ? st->wHour : c == L'm' ? st->wMinute : st->wSecond;
                o += W32Swprintf(buf + o, 8, run == 1 ? L"%u" : L"%02u", v);
            }
        } else for (int k = 0; k < run; k++) buf[o++] = c;
        p += run;
    }
    while (o > 0 && buf[o - 1] == L' ') o--;
    buf[o++] = 0;
    if (!n) return o;
    if (n < o) { W32SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
    memcpy(Out, buf, o * 2);
    return o;
}
VOID WINAPI kernel32_GetLocalTime(LPSYSTEMTIME st);
int WINAPI kernel32_GetDateFormatW(LCID l, DWORD Flags, const SYSTEMTIME *Date, LPCWSTR Fmt, LPWSTR Out, int n)
{
    UNREFERENCED_PARAMETER(l);
    SYSTEMTIME now;
    if (!Date) { kernel32_GetLocalTime(&now); Date = &now; }
    PCWSTR pic = Fmt ? Fmt : (Flags & 2) ? L"dddd, MMMM dd, yyyy" : (Flags & 8) ? L"MMMM yyyy" : L"M/d/yyyy";
    return Picture(pic, Date, Out, n, FALSE, 0);
}
int WINAPI kernel32_GetDateFormatA(LCID l, DWORD Flags, const SYSTEMTIME *Date, LPCSTR Fmt, LPSTR Out, int n)
{
    WCHAR f[128], o[128];
    if (Fmt) W32AtoW(f, 128, Fmt, -1);
    int r = kernel32_GetDateFormatW(l, Flags, Date, Fmt ? f : NULL, o, 128);
    if (!r) return 0;
    if (!n) return r;
    if (n < r) { W32SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
    W32WtoA(Out, n, o, -1);
    return r;
}
int WINAPI kernel32_GetTimeFormatW(LCID l, DWORD Flags, const SYSTEMTIME *Time, LPCWSTR Fmt, LPWSTR Out, int n)
{
    UNREFERENCED_PARAMETER(l);
    SYSTEMTIME now;
    if (!Time) { kernel32_GetLocalTime(&now); Time = &now; }
    return Picture(Fmt ? Fmt : L"h:mm:ss tt", Time, Out, n, TRUE, Flags);
}
int WINAPI kernel32_GetTimeFormatA(LCID l, DWORD Flags, const SYSTEMTIME *Time, LPCSTR Fmt, LPSTR Out, int n)
{
    WCHAR f[128], o[128];
    if (Fmt) W32AtoW(f, 128, Fmt, -1);
    int r = kernel32_GetTimeFormatW(l, Flags, Time, Fmt ? f : NULL, o, 128);
    if (!r) return 0;
    if (!n) return r;
    if (n < r) { W32SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
    W32WtoA(Out, n, o, -1);
    return r;
}
int WINAPI kernel32_GetDateFormatEx(LPCWSTR nm, DWORD f, const SYSTEMTIME *d, LPCWSTR fmt, LPWSTR o, int n, LPCWSTR c) { UNREFERENCED_PARAMETER(nm); UNREFERENCED_PARAMETER(c); return kernel32_GetDateFormatW(0x409, f, d, fmt, o, n); }
int WINAPI kernel32_GetTimeFormatEx(LPCWSTR nm, DWORD f, const SYSTEMTIME *t, LPCWSTR fmt, LPWSTR o, int n) { UNREFERENCED_PARAMETER(nm); return kernel32_GetTimeFormatW(0x409, f, t, fmt, o, n); }

/* "1234567.891" -> "1,234,567.89" */
static int NumberFormat(LPCWSTR Value, PWCHAR Out, int n, BOOLEAN Currency)
{
    WCHAR intp[64], frac[16], buf[96];
    int ni = 0, nf = 0, o = 0;
    BOOLEAN neg = FALSE, dot = FALSE;
    for (LPCWSTR p = Value; *p; p++) {
        if (*p == L'-' && !ni && !dot) neg = TRUE;
        else if (*p == L'.') dot = TRUE;
        else if (*p >= L'0' && *p <= L'9') { if (dot) { if (nf < 15) frac[nf++] = *p; } else if (ni < 60) intp[ni++] = *p; }
        else { W32SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    }
    /* two decimals, rounded */
    while (nf < 3) frac[nf++] = L'0';
    if (frac[2] >= L'5') {
        int k = 1;
        for (; k >= 0; k--) { if (frac[k] == L'9') frac[k] = L'0'; else { frac[k]++; break; } }
        if (k < 0) {
            int j = ni - 1;
            for (; j >= 0; j--) { if (intp[j] == L'9') intp[j] = L'0'; else { intp[j]++; break; } }
            if (j < 0) { memmove(intp + 1, intp, ni * 2); intp[0] = L'1'; ni++; }
        }
    }
    if (!ni) intp[ni++] = L'0';
    if (neg) buf[o++] = Currency ? L'(' : L'-';
    if (Currency) buf[o++] = L'$';
    for (int i = 0; i < ni; i++) {
        buf[o++] = intp[i];
        if ((ni - i - 1) % 3 == 0 && i != ni - 1) buf[o++] = L',';
    }
    buf[o++] = L'.'; buf[o++] = frac[0]; buf[o++] = frac[1];
    if (neg && Currency) buf[o++] = L')';
    buf[o++] = 0;
    if (!n) return o;
    if (n < o) { W32SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
    memcpy(Out, buf, o * 2);
    return o;
}
int WINAPI kernel32_GetNumberFormatW(LCID l, DWORD f, LPCWSTR v, PVOID fmt, LPWSTR o, int n) { UNREFERENCED_PARAMETER(l); UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(fmt); return NumberFormat(v, o, n, FALSE); }
int WINAPI kernel32_GetCurrencyFormatW(LCID l, DWORD f, LPCWSTR v, PVOID fmt, LPWSTR o, int n) { UNREFERENCED_PARAMETER(l); UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(fmt); return NumberFormat(v, o, n, TRUE); }
int WINAPI kernel32_GetNumberFormatA(LCID l, DWORD f, LPCSTR v, PVOID fmt, LPSTR o, int n)
{
    WCHAR wv[64], wo[96];
    W32AtoW(wv, 64, v, -1);
    int r = kernel32_GetNumberFormatW(l, f, wv, fmt, wo, 96);
    if (r && n) { if (n < r) { W32SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; } W32WtoA(o, n, wo, -1); }
    return r;
}
int WINAPI kernel32_GetCurrencyFormatA(LCID l, DWORD f, LPCSTR v, PVOID fmt, LPSTR o, int n)
{
    WCHAR wv[64], wo[96];
    W32AtoW(wv, 64, v, -1);
    int r = kernel32_GetCurrencyFormatW(l, f, wv, fmt, wo, 96);
    if (r && n) { if (n < r) { W32SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; } W32WtoA(o, n, wo, -1); }
    return r;
}

/* ------------------------------------------------------------ FormatMessage */
#define FORMAT_MESSAGE_ALLOCATE_BUFFER 0x00000100
#define FORMAT_MESSAGE_IGNORE_INSERTS  0x00000200
#define FORMAT_MESSAGE_FROM_STRING     0x00000400
#define FORMAT_MESSAGE_FROM_HMODULE    0x00000800
#define FORMAT_MESSAGE_FROM_SYSTEM     0x00001000
#define FORMAT_MESSAGE_ARGUMENT_ARRAY  0x00002000
#define FORMAT_MESSAGE_MAX_WIDTH_MASK  0x000000FF

static PCWSTR SystemMessage(DWORD id)
{
    static const struct { DWORD Id; PCWSTR Text; } msgs[] = {
        { 0, L"The operation completed successfully.\r\n" }, { 1, L"Incorrect function.\r\n" },
        { 2, L"The system cannot find the file specified.\r\n" }, { 3, L"The system cannot find the path specified.\r\n" },
        { 4, L"The system cannot open the file.\r\n" }, { 5, L"Access is denied.\r\n" }, { 6, L"The handle is invalid.\r\n" },
        { 8, L"Not enough storage is available to process this command.\r\n" }, { 13, L"The data is invalid.\r\n" },
        { 14, L"Not enough storage is available to complete this operation.\r\n" }, { 15, L"The system cannot find the drive specified.\r\n" },
        { 18, L"There are no more files.\r\n" }, { 19, L"The media is write protected.\r\n" }, { 21, L"The device is not ready.\r\n" },
        { 32, L"The process cannot access the file because it is being used by another process.\r\n" },
        { 38, L"Reached the end of the file.\r\n" }, { 50, L"The request is not supported.\r\n" },
        { 80, L"The file exists.\r\n" }, { 87, L"The parameter is incorrect.\r\n" }, { 112, L"There is not enough space on the disk.\r\n" },
        { 120, L"This function is not supported on this system.\r\n" }, { 122, L"The data area passed to a system call is too small.\r\n" },
        { 123, L"The filename, directory name, or volume label syntax is incorrect.\r\n" },
        { 126, L"The specified module could not be found.\r\n" }, { 127, L"The specified procedure could not be found.\r\n" },
        { 145, L"The directory is not empty.\r\n" }, { 183, L"Cannot create a file when that file already exists.\r\n" },
        { 203, L"The system could not find the environment option that was entered.\r\n" },
        { 234, L"More data is available.\r\n" }, { 259, L"No more data is available.\r\n" },
        { 487, L"Attempt to access invalid address.\r\n" }, { 998, L"Invalid access to memory location.\r\n" },
        { 1223, L"The operation was canceled by the user.\r\n" }, { 1400, L"Invalid window handle.\r\n" },
        { 1460, L"This operation returned because the timeout period expired.\r\n" },
    };
    for (ULONG i = 0; i < ARRAYSIZE(msgs); i++) if (msgs[i].Id == id) return msgs[i].Text;
    return NULL;
}

/* the message-table resource (RT_MESSAGETABLE = 11) */
static PWCHAR ModuleMessage(HMODULE h, DWORD id, PWCHAR Buf, ULONG Max)
{
    PW32_MODULE m = W32ModuleFromHandle(h);
    ULONG size;
    PUCHAR d = W32ResourceFind(m, (LPCWSTR)1, (LPCWSTR)11, 0, &size);
    if (!d || size < 4) return NULL;
    ULONG blocks = *(PULONG)d;
    for (ULONG b = 0; b < blocks && 4 + b * 12 + 12 <= size; b++) {
        PULONG blk = (PULONG)(d + 4 + b * 12);
        if (id < blk[0] || id > blk[1]) continue;
        PUCHAR e = d + blk[2];
        for (ULONG k = blk[0]; k < id && e < d + size; k++) e += *(PUSHORT)e;
        if (e + 4 > d + size) return NULL;
        USHORT len = *(PUSHORT)e, flags = *(PUSHORT)(e + 2);
        if (flags & 1) {
            ULONG n = MIN((ULONG)(len - 4) / 2, Max - 1);
            memcpy(Buf, e + 4, n * 2);
            Buf[n] = 0;
        } else W32AtoW(Buf, Max, (PCSTR)(e + 4), MIN((ULONG)len - 4, Max - 1));
        Buf[Max - 1] = 0;
        return Buf;
    }
    return NULL;
}

static DWORD FormatCore(DWORD Flags, LPCVOID Source, DWORD Id, PWCHAR Out, DWORD Size, va_list *Args, BOOLEAN Ansi, PVOID *Alloc)
{
    WCHAR tmpl[2048];
    PCWSTR t = NULL;
    if (Flags & FORMAT_MESSAGE_FROM_STRING) {
        if (Ansi) { W32AtoW(tmpl, ARRAYSIZE(tmpl), (LPCSTR)Source, -1); t = tmpl; }
        else t = (LPCWSTR)Source;
    } else {
        if (Flags & FORMAT_MESSAGE_FROM_HMODULE) t = ModuleMessage((HMODULE)Source, Id, tmpl, ARRAYSIZE(tmpl));
        if (!t && (Flags & FORMAT_MESSAGE_FROM_SYSTEM)) t = SystemMessage(Id);
        if (!t && (Flags & FORMAT_MESSAGE_FROM_SYSTEM)) { W32Swprintf(tmpl, ARRAYSIZE(tmpl), L"Error %u.\r\n", Id); t = tmpl; }
    }
    if (!t) { W32SetLastError(317); return 0; }          /* ERROR_MR_MID_NOT_FOUND */
    WCHAR out[4096];
    ULONG o = 0;
    ULONG_PTR *arr = (Flags & FORMAT_MESSAGE_ARGUMENT_ARRAY) ? (ULONG_PTR *)Args : NULL;
    ULONG_PTR seq[100];
    ULONG got = 0;
    for (PCWSTR p = t; *p && o < ARRAYSIZE(out) - 64;) {
        if (*p != L'%' || (Flags & FORMAT_MESSAGE_IGNORE_INSERTS)) {
            if ((Flags & FORMAT_MESSAGE_IGNORE_INSERTS) && *p == L'%' && p[1] >= L'1' && p[1] <= L'9') { out[o++] = *p++; continue; }
            out[o++] = *p++;
            continue;
        }
        p++;
        if (*p >= L'1' && *p <= L'9') {
            ULONG n = *p++ - L'0';
            if (*p >= L'0' && *p <= L'9') n = n * 10 + (*p++ - L'0');
            WCHAR spec[16] = L"%s";
            if (*p == L'!') {
                PCWSTR e = wcschr(p + 1, L'!');
                if (e && e - p < 14) { spec[0] = L'%'; memcpy(spec + 1, p + 1, (e - p - 1) * 2); spec[e - p] = 0; p = e + 1; }
            }
            /* arguments are taken in order from a va_list, by number from an array */
            ULONG_PTR v;
            if (arr) v = arr[n - 1];
            else {
                while (got < n && got < 100 && Args) seq[got++] = va_arg(*Args, ULONG_PTR);
                v = n <= got ? seq[n - 1] : 0;
            }
            WCHAR piece[512];
            BOOLEAN isStr = spec[wcslen(spec) - 1] == L's' || spec[wcslen(spec) - 1] == L'S';
            if (isStr && Ansi && spec[wcslen(spec) - 1] == L's' && !wcschr(spec, L'l') && !wcschr(spec, L'w')) spec[wcslen(spec) - 1] = L'S';
            if (isStr && !v) wcscpy(piece, L"(null)");
            else W32Swprintf(piece, ARRAYSIZE(piece), spec, v);
            for (PWCHAR c = piece; *c && o < ARRAYSIZE(out) - 2; c++) out[o++] = *c;
        } else if (*p == L'n') { out[o++] = L'\r'; out[o++] = L'\n'; p++; }
        else if (*p == L't') { out[o++] = L'\t'; p++; }
        else if (*p == L'0') break;
        else if (*p) out[o++] = *p++;
    }
    out[o] = 0;
    if (Flags & FORMAT_MESSAGE_ALLOCATE_BUFFER) {
        HLOCAL WINAPI kernel32_LocalAlloc(UINT f, SIZE_T n);
        PVOID b = kernel32_LocalAlloc(0x40, (MAX(o + 1, Size)) * (Ansi ? 1 : 2));
        if (!b) return 0;
        if (Ansi) W32WtoA(b, o + 1, out, -1); else memcpy(b, out, (o + 1) * 2);
        *Alloc = b;
        return o;
    }
    if (Size <= o) { W32SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
    if (Ansi) W32WtoA((PCHAR)Out, Size, out, -1); else memcpy(Out, out, (o + 1) * 2);
    return o;
}

DWORD WINAPI kernel32_FormatMessageW(DWORD Flags, LPCVOID Source, DWORD Id, DWORD Lang, LPWSTR Buf, DWORD Size, va_list *Args)
{
    UNREFERENCED_PARAMETER(Lang);
    PVOID a = NULL;
    DWORD r = FormatCore(Flags, Source, Id, Buf, Size, Args, FALSE, &a);
    if (r && (Flags & FORMAT_MESSAGE_ALLOCATE_BUFFER)) *(PVOID *)Buf = a;
    return r;
}
DWORD WINAPI kernel32_FormatMessageA(DWORD Flags, LPCVOID Source, DWORD Id, DWORD Lang, LPSTR Buf, DWORD Size, va_list *Args)
{
    UNREFERENCED_PARAMETER(Lang);
    PVOID a = NULL;
    DWORD r = FormatCore(Flags, Source, Id, (PWCHAR)Buf, Size, Args, TRUE, &a);
    if (r && (Flags & FORMAT_MESSAGE_ALLOCATE_BUFFER)) *(PVOID *)Buf = a;
    return r;
}
